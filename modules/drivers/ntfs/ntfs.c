#include <stdint.h>
#include "ntfs.h"
#include "blockdev.h"
#include "klog.h"
#include "pmm.h"

#define ATTR_LIST 0x20
#define ATTR_DATA 0x80
#define ATTR_INDEX_ROOT 0x90
#define ATTR_INDEX_ALLOC 0xA0
#define ATTR_END 0xFFFFFFFFu
#define RUNS_PER_PAGE 256
#define RUN_SPARSE 0xFFFFFFFFFFFFFFFFULL
#define ROOT_RECORD 5
#define COPY_CHUNK 1024

typedef struct {
    uint32_t Vcn;
    uint32_t Len;
    uint64_t Lcn;
} NTFS_RUN;

typedef struct {
    const char *Want;
    FAT_ENTRY *Out;
    int Found;
} LOOKUP_CONTEXT;

typedef struct {
    NTFS_VOLUME *V;
    FAT_DIR_CB Callback;
    void *Context;
    int Stop;
    int Error;
} WALK_CONTEXT;

static uint16_t
Le16(const uint8_t *P)
{
    return (uint16_t)(P[0] | (P[1] << 8));
}

static uint32_t
Le32(const uint8_t *P)
{
    return (uint32_t)P[0] | ((uint32_t)P[1] << 8) | ((uint32_t)P[2] << 16) | ((uint32_t)P[3] << 24);
}

static uint64_t
Le64(const uint8_t *P)
{
    return (uint64_t)Le32(P) | ((uint64_t)Le32(P + 4) << 32);
}

static NTFS_RUN *
RunAt(NTFS_RUNS *R, uint32_t Index)
{
    return &((NTFS_RUN *)R->Pages[Index / RUNS_PER_PAGE])[Index % RUNS_PER_PAGE];
}

static int
AddRun(NTFS_RUNS *R, uint32_t Vcn, uint32_t Len, uint64_t Lcn)
{
    uint32_t Page = R->Count / RUNS_PER_PAGE;

    if (Page >= NTFS_RUN_PAGES) {
        return 0;
    }

    if (!R->Pages[Page]) {
        R->Pages[Page] = (uint8_t *)AllocPage();

        if (!R->Pages[Page]) {
            return 0;
        }
    }

    NTFS_RUN *Run = RunAt(R, R->Count);
    Run->Vcn = Vcn;
    Run->Len = Len;
    Run->Lcn = Lcn;
    R->Count++;

    return 1;
}

static int
ParseRuns(NTFS_RUNS *R, const uint8_t *P, const uint8_t *End, uint32_t StartVcn)
{
    uint64_t Vcn = StartVcn;
    int64_t Lcn = 0;

    while (P < End && *P) {
        uint8_t Header = *P++;
        uint32_t LenBytes = Header & 0x0F;
        uint32_t OffBytes = Header >> 4;

        if (LenBytes == 0 || LenBytes > 8 || OffBytes > 8 || P + LenBytes + OffBytes > End) {
            return 0;
        }

        uint64_t Len = 0;

        for (uint32_t i = 0; i < LenBytes; i++) {
            Len |= (uint64_t)P[i] << (8 * i);
        }

        P += LenBytes;

        if (Len == 0 || Len > 0xFFFFFFFFULL || Vcn + Len > 0xFFFFFFFFULL) {
            return 0;
        }

        if (OffBytes == 0) {
            if (!AddRun(R, (uint32_t)Vcn, (uint32_t)Len, RUN_SPARSE)) {
                return 0;
            }
        } else {
            int64_t Delta = 0;

            for (uint32_t i = 0; i < OffBytes; i++) {
                Delta |= (int64_t)P[i] << (8 * i);
            }

            if (P[OffBytes - 1] & 0x80) {
                for (uint32_t i = OffBytes; i < 8; i++) {
                    Delta |= (int64_t)0xFF << (8 * i);
                }
            }

            P += OffBytes;
            Lcn += Delta;

            if (Lcn < 0 || !AddRun(R, (uint32_t)Vcn, (uint32_t)Len, (uint64_t)Lcn)) {
                return 0;
            }
        }

        Vcn += Len;
    }

    return 1;
}

static NTFS_RUN *
FindRun(NTFS_RUNS *R, NTFS_STREAM *S, uint32_t Vcn)
{
    if (R->Count == 0) {
        return 0;
    }

    if (S->Hint < R->Count) {
        NTFS_RUN *H = RunAt(R, S->Hint);

        if (Vcn >= H->Vcn && Vcn - H->Vcn < H->Len) {
            return H;
        }

        if (S->Hint + 1 < R->Count) {
            NTFS_RUN *N = RunAt(R, S->Hint + 1);

            if (Vcn >= N->Vcn && Vcn - N->Vcn < N->Len) {
                S->Hint++;
                return N;
            }
        }
    }

    uint32_t Lo = 0;
    uint32_t Hi = R->Count;

    while (Lo < Hi) {
        uint32_t Mid = (Lo + Hi) / 2;
        NTFS_RUN *M = RunAt(R, Mid);

        if (Vcn < M->Vcn) {
            Hi = Mid;
        } else if (Vcn - M->Vcn >= M->Len) {
            Lo = Mid + 1;
        } else {
            S->Hint = Mid;
            return M;
        }
    }

    return 0;
}

static uint32_t
StreamRead(NTFS_VOLUME *V, NTFS_STREAM *S, NTFS_RUNS *R, uint64_t Offset, uint32_t Length, uint8_t *Out)
{
    if (!S->Valid || S->Unsupported || Offset >= S->Size) {
        return 0;
    }

    if (Length > S->Size - Offset) {
        Length = (uint32_t)(S->Size - Offset);
    }

    if (S->Resident) {
        for (uint32_t i = 0; i < Length; i++) {
            Out[i] = S->ResData[Offset + i];
        }
        return Length;
    }

    uint32_t ClusterBytes = V->ClusterSectors * 512;
    uint32_t Done = 0;

    while (Done < Length) {
        uint64_t Pos = Offset + Done;
        uint32_t Left = Length - Done;

        if (Pos >= S->InitSize) {
            for (uint32_t i = 0; i < Left; i++) {
                Out[Done + i] = 0;
            }
            Done += Left;
            break;
        }

        if (Left > S->InitSize - Pos) {
            Left = (uint32_t)(S->InitSize - Pos);
        }

        uint32_t Vcn = (uint32_t)(Pos / ClusterBytes);
        uint32_t Within = (uint32_t)(Pos % ClusterBytes);
        NTFS_RUN *Run = FindRun(R, S, Vcn);

        if (!Run) {
            break;
        }

        uint32_t IntoRun = Vcn - Run->Vcn;
        uint64_t RunBytes = (uint64_t)(Run->Len - IntoRun) * ClusterBytes - Within;
        uint32_t Take = Left;

        if (Take > RunBytes) {
            Take = (uint32_t)RunBytes;
        }

        if (Run->Lcn == RUN_SPARSE) {
            for (uint32_t i = 0; i < Take; i++) {
                Out[Done + i] = 0;
            }
            Done += Take;
            continue;
        }

        uint64_t Lba = V->StartLba + (Run->Lcn + IntoRun) * V->ClusterSectors + Within / 512;
        uint32_t SectorOffset = Within % 512;

        if (SectorOffset == 0 && Take >= 512) {
            uint32_t Whole = Take / 512;

            if (Whole > COPY_CHUNK) {
                Whole = COPY_CHUNK;
            }

            if (!BlockReadFrom(V->Device, Lba, Whole, Out + Done)) {
                break;
            }

            Done += Whole * 512;
        } else {
            if (!BlockReadFrom(V->Device, Lba, 1, V->Sector)) {
                break;
            }

            uint32_t Part = 512 - SectorOffset;

            if (Part > Take) {
                Part = Take;
            }

            for (uint32_t i = 0; i < Part; i++) {
                Out[Done + i] = V->Sector[SectorOffset + i];
            }

            Done += Part;
        }
    }

    return Done;
}

static int
ApplyFixups(uint8_t *Buf, uint32_t Size, const uint8_t *Magic)
{
    for (int i = 0; i < 4; i++) {
        if (Buf[i] != Magic[i]) {
            return 0;
        }
    }

    uint32_t UsaOff = Le16(Buf + 4);
    uint32_t UsaCount = Le16(Buf + 6);

    if (UsaCount < 2 || UsaOff + UsaCount * 2 > Size) {
        return 0;
    }

    for (uint32_t i = 1; i < UsaCount; i++) {
        uint32_t Pos = i * 512 - 2;

        if (Pos + 2 > Size) {
            break;
        }

        if (Buf[Pos] != Buf[UsaOff] || Buf[Pos + 1] != Buf[UsaOff + 1]) {
            return 0;
        }

        Buf[Pos] = Buf[UsaOff + i * 2];
        Buf[Pos + 1] = Buf[UsaOff + i * 2 + 1];
    }

    return 1;
}

static int
ReadRecord(NTFS_VOLUME *V, uint64_t Record, uint8_t *Buf)
{
    static const uint8_t Magic[4] = {'F', 'I', 'L', 'E'};

    if (StreamRead(V, &V->Mft, &V->MftRuns, Record * V->RecordSize, V->RecordSize, Buf) != V->RecordSize) {
        return 0;
    }

    if (!ApplyFixups(Buf, V->RecordSize, Magic)) {
        return 0;
    }

    return (Le16(Buf + 0x16) & 1) != 0;
}

static int
NameIsI30(const uint8_t *Attr)
{
    if (Attr[9] != 4) {
        return 0;
    }

    const uint8_t *N = Attr + Le16(Attr + 0xA);

    return N[0] == '$' && N[1] == 0 && N[2] == 'I' && N[3] == 0 && N[4] == '3' && N[5] == 0 && N[6] == '0' && N[7] == 0;
}

static int
AttrMatches(const uint8_t *Attr, uint32_t Type, int IsI30)
{
    if (Le32(Attr) != Type) {
        return 0;
    }

    return IsI30 ? NameIsI30(Attr) : Attr[9] == 0;
}

static int
ApplyFragment(NTFS_STREAM *S, NTFS_RUNS *Store, const uint8_t *Attr, uint32_t AttrLen)
{
    if (!Attr[8]) {
        uint32_t Len = Le32(Attr + 0x10);
        uint32_t Off = Le16(Attr + 0x14);

        if (Off + Len > AttrLen || Len > 4096) {
            return 0;
        }

        for (uint32_t i = 0; i < Len; i++) {
            S->ResData[i] = Attr[Off + i];
        }

        S->Resident = 1;
        S->Size = Len;
        S->InitSize = Len;
        S->Valid = 1;

        return 1;
    }

    uint16_t Flags = Le16(Attr + 0xC);
    uint64_t StartVcn = Le64(Attr + 0x10);
    uint32_t RunOff = Le16(Attr + 0x20);

    if ((Flags & 0x0001) || (Flags & 0x4000)) {
        S->Unsupported = 1;
    }

    if (StartVcn == 0) {
        S->Size = Le64(Attr + 0x30);
        S->InitSize = Le64(Attr + 0x38);
        S->Valid = 1;
    }

    if (RunOff >= AttrLen) {
        return 0;
    }

    return ParseRuns(Store, Attr + RunOff, Attr + AttrLen, (uint32_t)StartVcn);
}

static const uint8_t *
FindAttr(const uint8_t *Rec, uint32_t Type, int IsI30, int64_t StartVcn, uint32_t *AttrLen)
{
    uint32_t Used = Le32(Rec + 0x18);
    uint32_t Off = Le16(Rec + 0x14);

    while (Off + 16 <= Used) {
        uint32_t T = Le32(Rec + Off);

        if (T == ATTR_END) {
            break;
        }

        uint32_t Len = Le32(Rec + Off + 4);

        if (Len < 16 || Off + Len > Used) {
            break;
        }

        const uint8_t *Attr = Rec + Off;

        if (AttrMatches(Attr, Type, IsI30)) {
            if (StartVcn < 0 || !Attr[8] || (int64_t)Le64(Attr + 0x10) == StartVcn) {
                *AttrLen = Len;
                return Attr;
            }
        }

        Off += Len;
    }

    return 0;
}

static void
ResetStream(NTFS_STREAM *S, NTFS_RUNS *Store, uint64_t Record, uint8_t *Res)
{
    S->Record = Record;
    S->Valid = 0;
    S->Resident = 0;
    S->Unsupported = 0;
    S->Size = 0;
    S->InitSize = 0;
    S->ResData = Res;
    S->Hint = 0;
    Store->Count = 0;
}

static int
LoadStream(NTFS_VOLUME *V, uint64_t Record, uint32_t Type, int IsI30, NTFS_STREAM *S, NTFS_RUNS *Store, uint8_t *Res)
{
    ResetStream(S, Store, Record, Res);

    if (!ReadRecord(V, Record, V->Rec)) {
        return 0;
    }

    uint32_t ListLen = 0;
    const uint8_t *ListAttr = FindAttr(V->Rec, ATTR_LIST, 0, -1, &ListLen);

    if (!ListAttr) {
        uint32_t Len = 0;
        const uint8_t *Attr = FindAttr(V->Rec, Type, IsI30, -1, &Len);

        if (!Attr) {
            return 0;
        }

        return ApplyFragment(S, Store, Attr, Len) && S->Valid;
    }

    ResetStream(&V->List, &V->ListRuns, Record, V->ResList);

    if (!ApplyFragment(&V->List, &V->ListRuns, ListAttr, ListLen) || !V->List.Valid) {
        return 0;
    }

    uint64_t Off = 0;
    int Found = 0;

    while (Off + 26 <= V->List.Size) {
        uint8_t Head[32];

        if (StreamRead(V, &V->List, &V->ListRuns, Off, 32, Head) < 26) {
            break;
        }

        uint32_t EntryType = Le32(Head);
        uint32_t RecLen = Le16(Head + 4);
        uint32_t NameLen = Head[6];
        uint64_t Segment = Le64(Head + 0x10) & 0xFFFFFFFFFFFFULL;
        uint64_t StartVcn = Le64(Head + 8);

        if (RecLen < 26) {
            break;
        }

        int Match = EntryType == Type;

        if (Match) {
            if (IsI30) {
                Match = NameLen == 4;

                if (Match) {
                    uint8_t Name[8];
                    uint32_t NameOff = Head[7];

                    if (StreamRead(V, &V->List, &V->ListRuns, Off + NameOff, 8, Name) != 8) {
                        Match = 0;
                    } else {
                        Match = Name[0] == '$' && Name[1] == 0 && Name[2] == 'I' && Name[3] == 0 && Name[4] == '3' && Name[5] == 0 && Name[6] == '0' && Name[7] == 0;
                    }
                }
            } else {
                Match = NameLen == 0;
            }
        }

        if (Match) {
            if (!ReadRecord(V, Segment, V->Rec2)) {
                return 0;
            }

            uint32_t Len = 0;
            const uint8_t *Attr = FindAttr(V->Rec2, Type, IsI30, (int64_t)StartVcn, &Len);

            if (Attr) {
                if (!ApplyFragment(S, Store, Attr, Len)) {
                    return 0;
                }
                Found = 1;
            }
        }

        Off += RecLen;
    }

    return Found && S->Valid;
}

int
NtfsBootSectorValid(const uint8_t *S)
{
    static const char Name[8] = {'N', 'T', 'F', 'S', ' ', ' ', ' ', ' '};

    for (int i = 0; i < 8; i++) {
        if ((char)S[3 + i] != Name[i]) {
            return 0;
        }
    }

    uint16_t Bps = Le16(S + 0x0B);

    if (Bps != 512 && Bps != 1024 && Bps != 2048 && Bps != 4096) {
        return 0;
    }

    return S[0x0D] != 0;
}

static uint8_t *
NewPage(void)
{
    uint8_t *P = (uint8_t *)AllocPage();

    if (P) {
        for (int i = 0; i < 4096; i++) {
            P[i] = 0;
        }
    }

    return P;
}

int
NtfsMount(NTFS_VOLUME *V, int Device, uint64_t StartLba)
{
    uint8_t *Boot = NewPage();

    if (!Boot) {
        return 0;
    }

    if (!BlockReadFrom(Device, StartLba, 1, Boot) || !NtfsBootSectorValid(Boot)) {
        FreePage(Boot);
        return 0;
    }

    uint32_t Bps = Le16(Boot + 0x0B);
    uint32_t Spc = Boot[0x0D];

    if (Spc > 0x80) {
        Spc = 1u << (256 - Spc);
    }

    uint32_t ClusterBytes = Bps * Spc;
    int8_t RecCode = (int8_t)Boot[0x40];
    int8_t IdxCode = (int8_t)Boot[0x44];
    uint32_t RecordSize = RecCode > 0 ? (uint32_t)RecCode * ClusterBytes : (1u << (uint32_t)(-RecCode));
    uint32_t IndexSize = IdxCode > 0 ? (uint32_t)IdxCode * ClusterBytes : (1u << (uint32_t)(-IdxCode));
    uint64_t MftLcn = Le64(Boot + 0x30);

    FreePage(Boot);

    if (ClusterBytes < 512 || ClusterBytes > (1u << 22) || RecordSize < 512 || RecordSize > 4096 || IndexSize < 512 || IndexSize > 4096) {
        KLog("NTFS: unsupported geometry\n");
        return 0;
    }

    V->Device = Device;
    V->StartLba = StartLba;
    V->ClusterSectors = (Bps / 512) * Spc;
    V->RecordSize = RecordSize;
    V->IndexSize = IndexSize;

    V->Rec = NewPage();
    V->Rec2 = NewPage();
    V->Sector = NewPage();
    V->ResFile = NewPage();
    V->ResRoot = NewPage();
    V->ResList = NewPage();

    for (int i = 0; i < NTFS_INDEX_DEPTH; i++) {
        V->Index[i] = 0;
    }

    for (int i = 0; i < NTFS_RUN_PAGES; i++) {
        V->MftRuns.Pages[i] = 0;
        V->FileRuns.Pages[i] = 0;
        V->DirRuns.Pages[i] = 0;
        V->ListRuns.Pages[i] = 0;
        V->RootRuns.Pages[i] = 0;
    }

    V->MftRuns.Count = 0;
    V->FileRuns.Count = 0;
    V->DirRuns.Count = 0;
    V->ListRuns.Count = 0;
    V->RootRuns.Count = 0;
    V->File.Valid = 0;
    V->File.Record = 0;

    if (!V->Rec || !V->Rec2 || !V->Sector || !V->ResFile || !V->ResRoot || !V->ResList) {
        return 0;
    }

    static const uint8_t Magic[4] = {'F', 'I', 'L', 'E'};
    uint64_t Lba = StartLba + MftLcn * V->ClusterSectors;

    if (!BlockReadFrom(Device, Lba, RecordSize / 512, V->Rec) || !ApplyFixups(V->Rec, RecordSize, Magic)) {
        KLog("NTFS: cannot read mft record\n");
        return 0;
    }

    uint32_t Len = 0;
    const uint8_t *Data = FindAttr(V->Rec, ATTR_DATA, 0, -1, &Len);

    if (!Data || !Data[8]) {
        KLog("NTFS: mft data attribute missing\n");
        return 0;
    }

    ResetStream(&V->Mft, &V->MftRuns, 0, 0);

    if (!ApplyFragment(&V->Mft, &V->MftRuns, Data, Len) || !V->Mft.Valid) {
        KLog("NTFS: bad mft run list\n");
        return 0;
    }

    uint64_t Covered = 0;

    if (V->MftRuns.Count > 0) {
        NTFS_RUN *Last = RunAt(&V->MftRuns, V->MftRuns.Count - 1);
        Covered = ((uint64_t)Last->Vcn + Last->Len) * ClusterBytes;
    }

    if (Covered < V->Mft.Size) {
        KLog("NTFS: fragmented mft beyond record 0 is not supported\n");
        return 0;
    }

    if (!ReadRecord(V, ROOT_RECORD, V->Rec)) {
        KLog("NTFS: cannot read root directory record\n");
        return 0;
    }

    return 1;
}

void
NtfsRoot(const NTFS_VOLUME *V, FAT_ENTRY *Out)
{
    (void)V;

    Out->Name[0] = 0;
    Out->Attr = FAT_ATTR_DIRECTORY;
    Out->Size = 0;
    Out->Cluster = ROOT_RECORD;
    Out->NoChain = 0;
}

static int
EmitKey(WALK_CONTEXT *W, const uint8_t *Entry, uint32_t KeyLen)
{
    static FAT_ENTRY Out;

    if (KeyLen < 0x42) {
        return 0;
    }

    const uint8_t *Key = Entry + 0x10;
    uint32_t NameLen = Key[0x40];
    uint8_t Space = Key[0x41];

    if (Space == 2 || NameLen == 0 || 0x42 + NameLen * 2 > KeyLen) {
        return 0;
    }

    uint32_t Pos = 0;

    for (uint32_t i = 0; i < NameLen && Pos < FAT_NAME_MAX - 1; i++) {
        uint16_t Ch = Le16(Key + 0x42 + i * 2);
        Out.Name[Pos++] = (Ch >= 0x20 && Ch < 0x7F) ? (char)Ch : '?';
    }

    Out.Name[Pos] = 0;

    if (Pos == 1 && Out.Name[0] == '.') {
        return 0;
    }

    uint32_t Flags = Le32(Key + 0x38);
    uint64_t Size = Le64(Key + 0x30);
    uint64_t Ref = Le64(Entry) & 0xFFFFFFFFFFFFULL;

    Out.Attr = (uint8_t)(Flags & 0x07);

    if (Flags & 0x10000000u) {
        Out.Attr |= FAT_ATTR_DIRECTORY;
    }

    Out.Size = Size > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)Size;
    Out.Cluster = (uint32_t)Ref;
    Out.NoChain = 0;

    return W->Callback(&Out, W->Context);
}

static void
WalkEntries(WALK_CONTEXT *W, const uint8_t *Entries, const uint8_t *End, int Depth);

static void
WalkChild(WALK_CONTEXT *W, uint64_t Vcn, int Depth)
{
    NTFS_VOLUME *V = W->V;

    if (Depth + 1 >= NTFS_INDEX_DEPTH) {
        W->Error = 1;
        return;
    }

    if (!V->Index[Depth + 1]) {
        V->Index[Depth + 1] = NewPage();

        if (!V->Index[Depth + 1]) {
            W->Error = 1;
            return;
        }
    }

    uint8_t *Buf = V->Index[Depth + 1];
    uint32_t Unit = V->IndexSize >= V->ClusterSectors * 512 ? V->ClusterSectors * 512 : 512;
    static const uint8_t Magic[4] = {'I', 'N', 'D', 'X'};

    if (StreamRead(V, &V->Alloc, &V->DirRuns, Vcn * Unit, V->IndexSize, Buf) != V->IndexSize || !ApplyFixups(Buf, V->IndexSize, Magic)) {
        W->Error = 1;
        return;
    }

    const uint8_t *Hdr = Buf + 0x18;
    uint32_t First = Le32(Hdr);
    uint32_t Total = Le32(Hdr + 4);

    if (First < 16 || First > Total || 0x18 + Total > V->IndexSize) {
        W->Error = 1;
        return;
    }

    WalkEntries(W, Hdr + First, Hdr + Total, Depth + 1);
}

static void
WalkEntries(WALK_CONTEXT *W, const uint8_t *Entries, const uint8_t *End, int Depth)
{
    const uint8_t *E = Entries;

    while (!W->Stop && !W->Error && E + 16 <= End) {
        uint32_t EntryLen = Le16(E + 8);
        uint32_t KeyLen = Le16(E + 0xA);
        uint32_t Flags = Le16(E + 0xC);

        if (EntryLen < 16 || E + EntryLen > End) {
            W->Error = 1;
            return;
        }

        if (Flags & 1) {
            if (EntryLen < 24) {
                W->Error = 1;
                return;
            }

            WalkChild(W, Le64(E + EntryLen - 8), Depth);

            if (W->Stop || W->Error) {
                return;
            }
        }

        if (Flags & 2) {
            return;
        }

        if (EmitKey(W, E, KeyLen)) {
            W->Stop = 1;
            return;
        }

        E += EntryLen;
    }
}

int
NtfsListDir(NTFS_VOLUME *V, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context)
{
    if (!(Dir->Attr & FAT_ATTR_DIRECTORY)) {
        return 0;
    }

    uint64_t Record = Dir->Cluster;

    if (!LoadStream(V, Record, ATTR_INDEX_ROOT, 1, &V->Root, &V->RootRuns, V->ResRoot) || !V->Root.Resident || V->Root.Size < 0x20) {
        return 0;
    }

    V->Alloc.Valid = 0;
    V->DirRuns.Count = 0;

    uint32_t IndexSize = Le32(V->ResRoot + 8);
    const uint8_t *Hdr = V->ResRoot + 0x10;
    uint32_t First = Le32(Hdr);
    uint32_t Total = Le32(Hdr + 4);
    uint32_t Flags = Le32(Hdr + 12);

    if (IndexSize != V->IndexSize && IndexSize >= 512 && IndexSize <= 4096) {
        V->IndexSize = IndexSize;
    }

    if (First < 16 || First > Total || 0x10 + Total > V->Root.Size) {
        return 0;
    }

    if (Flags & 1) {
        if (!LoadStream(V, Record, ATTR_INDEX_ALLOC, 1, &V->Alloc, &V->DirRuns, V->ResRoot + 2048)) {
            return 0;
        }

        if (V->Alloc.Resident) {
            return 0;
        }
    }

    WALK_CONTEXT W;
    W.V = V;
    W.Callback = Callback;
    W.Context = Context;
    W.Stop = 0;
    W.Error = 0;

    WalkEntries(&W, Hdr + First, Hdr + Total, 0);

    return !W.Error;
}

static char
LowerAscii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static int
NamesEqual(const char *A, const char *B)
{
    while (*A && *B) {
        if (LowerAscii(*A) != LowerAscii(*B)) {
            return 0;
        }
        A++;
        B++;
    }
    return *A == *B;
}

static int
LookupCallback(const FAT_ENTRY *Entry, void *Context)
{
    LOOKUP_CONTEXT *Ctx = (LOOKUP_CONTEXT *)Context;

    if (NamesEqual(Entry->Name, Ctx->Want)) {
        *Ctx->Out = *Entry;
        Ctx->Found = 1;
        return 1;
    }

    return 0;
}

int
NtfsLookup(NTFS_VOLUME *V, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out)
{
    LOOKUP_CONTEXT Ctx;

    Ctx.Want = Name;
    Ctx.Out = Out;
    Ctx.Found = 0;

    NtfsListDir(V, Dir, LookupCallback, &Ctx);

    return Ctx.Found;
}

uint32_t
NtfsReadAt(NTFS_VOLUME *V, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    if (File->Attr & FAT_ATTR_DIRECTORY) {
        return 0;
    }

    uint64_t Record = File->Cluster;

    if (!V->File.Valid || V->File.Record != Record) {
        if (!LoadStream(V, Record, ATTR_DATA, 0, &V->File, &V->FileRuns, V->ResFile)) {
            V->File.Valid = 0;
            return 0;
        }

        if (V->File.Unsupported) {
            KLog("NTFS: compressed or encrypted file is not supported\n");
        }
    }

    return StreamRead(V, &V->File, &V->FileRuns, Offset, Length, (uint8_t *)Buffer);
}
