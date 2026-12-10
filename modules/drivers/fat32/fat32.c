#include <stdint.h>
#include "fat32.h"
#include "blockdev.h"
#include "pmm.h"
#include "rtc.h"

#define FAT_EOC_MIN 0x0FFFFFF8
#define FAT_EOC_MARK 0x0FFFFFFF
#define FAT_CLEAN_BIT 0x08000000
#define MAX_LFN_ENTRIES 20
#define MAX_CHAIN 1048576
#define MAX_DIR_SLOTS 65536
#define NO_SLOT 0xFFFFFFFFu

static uint8_t ZeroBlock[4096] __attribute__((aligned(16)));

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

static void
Put16(uint8_t *P, uint16_t V)
{
    P[0] = (uint8_t)V;
    P[1] = (uint8_t)(V >> 8);
}

static void
Put32(uint8_t *P, uint32_t V)
{
    P[0] = (uint8_t)V;
    P[1] = (uint8_t)(V >> 8);
    P[2] = (uint8_t)(V >> 16);
    P[3] = (uint8_t)(V >> 24);
}

int
FatBootSectorValid(const uint8_t *S)
{
    if (S[510] != 0x55 || S[511] != 0xAA) {
        return 0;
    }

    uint8_t Spc = S[0x0D];

    uint16_t Bps = Le16(S + 0x0B);

    if (Bps != 512 && Bps != 1024 && Bps != 2048 && Bps != 4096) {
        return 0;
    }

    if (Spc == 0 || (Spc & (Spc - 1)) != 0 || Spc > 128) {
        return 0;
    }

    if (Le16(S + 0x0E) == 0 || S[0x10] == 0 || S[0x10] > 2) {
        return 0;
    }

    if (Le16(S + 0x11) != 0 || Le32(S + 0x24) == 0 || Le32(S + 0x2C) < 2) {
        return 0;
    }

    return 1;
}

int
FatMount(FAT_VOLUME *V, int Device, uint64_t StartLba)
{
    uint8_t *SectorBuffer = (uint8_t *)AllocPage();
    uint8_t *FatBuffer = (uint8_t *)AllocPage();
    uint8_t *Scratch = (uint8_t *)AllocPage();

    if (!SectorBuffer || !FatBuffer || !Scratch) {
        if (SectorBuffer) {
            FreePage(SectorBuffer);
        }
        if (FatBuffer) {
            FreePage(FatBuffer);
        }
        if (Scratch) {
            FreePage(Scratch);
        }
        return 0;
    }

    if (!BlockReadFrom(Device, StartLba, 1, SectorBuffer) || !FatBootSectorValid(SectorBuffer)) {
        FreePage(SectorBuffer);
        FreePage(FatBuffer);
        FreePage(Scratch);
        return 0;
    }

    const uint8_t *S = SectorBuffer;
    uint32_t Bps = Le16(S + 0x0B);
    uint32_t Scale = Bps / 512;
    uint32_t Reserved = Le16(S + 0x0E);
    uint32_t Fats = S[0x10];
    uint32_t FatSz = Le32(S + 0x24);
    uint32_t Spc = S[0x0D];
    uint32_t TotalSectors = Le16(S + 0x13) ? Le16(S + 0x13) : Le32(S + 0x20);
    uint16_t ExtFlags = Le16(S + 0x28);
    uint32_t FsInfo = Le16(S + 0x30);

    V->SectorBuffer = SectorBuffer;
    V->FatBuffer = FatBuffer;
    V->Scratch = Scratch;
    V->Device = Device;
    V->StartLba = StartLba;
    V->SectorsPerCluster = (uint16_t)(Spc * Scale);
    V->FatStart = Reserved * Scale;
    V->FirstData = V->FatStart + Fats * FatSz * Scale;
    V->RootCluster = Le32(S + 0x2C);
    V->FatBufferValid = 0;
    V->CursorFirst = 0;
    V->CursorIndex = 0;
    V->CursorCluster = 0;
    V->FatSectors = FatSz * Scale;
    V->FatCount = Fats;
    V->FatEntries = V->FatSectors * 128;
    V->FatDirty = 0;
    V->WriteDepth = 0;
    V->WasClean = 0;
    V->IoFail = 0;
    V->NoSpace = 0;
    V->MirrorAll = (ExtFlags & 0x80) == 0;
    V->CanWrite = V->MirrorAll || (ExtFlags & 0x0F) == 0;
    V->FreeCount = 0xFFFFFFFFu;
    V->NextFree = 2;
    V->FsInfoSector = 0;

    uint32_t DataSectors = 0;

    if (TotalSectors > Reserved + Fats * FatSz) {
        DataSectors = TotalSectors - Reserved - Fats * FatSz;
    }

    uint32_t Clusters = DataSectors / Spc;

    if (V->FatEntries >= 2 && Clusters > V->FatEntries - 2) {
        Clusters = V->FatEntries - 2;
    }

    if (Clusters > 0x0FFFFFF0u) {
        Clusters = 0x0FFFFFF0u;
    }

    V->TotalClusters = Clusters;

    if (FsInfo != 0 && FsInfo != 0xFFFF && FsInfo < Reserved) {
        uint64_t FsLba = StartLba + (uint64_t)FsInfo * Scale;

        if (BlockReadFrom(Device, FsLba, 1, Scratch) && Le32(Scratch) == 0x41615252u && Le32(Scratch + 484) == 0x61417272u && Le32(Scratch + 508) == 0xAA550000u) {
            uint32_t Free = Le32(Scratch + 488);
            uint32_t Next = Le32(Scratch + 492);

            V->FsInfoSector = FsInfo * Scale;

            if (Free <= Clusters) {
                V->FreeCount = Free;
            }

            if (Next >= 2 && Next < Clusters + 2) {
                V->NextFree = Next;
            }
        }
    }

    return 1;
}

int
FatCanWrite(const FAT_VOLUME *V)
{
    return V->CanWrite;
}

static uint64_t
ClusterLba(const FAT_VOLUME *V, uint32_t Cluster)
{
    return V->StartLba + V->FirstData + (uint64_t)(Cluster - 2) * V->SectorsPerCluster;
}

static int
FatFlushCache(FAT_VOLUME *V)
{
    if (!V->FatBufferValid || !V->FatDirty) {
        return 1;
    }

    uint64_t Index = V->FatBufferLba - V->StartLba - V->FatStart;
    uint32_t Copies = V->MirrorAll ? V->FatCount : 1;
    int Ok = 1;

    for (uint32_t k = 0; k < Copies; k++) {
        uint64_t Lba = V->StartLba + V->FatStart + (uint64_t)k * V->FatSectors + Index;

        if (!BlockWriteTo(V->Device, Lba, 1, V->FatBuffer)) {
            Ok = 0;
        }
    }

    if (Ok) {
        V->FatDirty = 0;
    } else {
        V->IoFail = 1;
    }

    return Ok;
}

static int
FatLoad(FAT_VOLUME *V, uint64_t Lba)
{
    if (V->FatBufferValid && V->FatBufferLba == Lba) {
        return 1;
    }

    if (!FatFlushCache(V)) {
        return 0;
    }

    if (!BlockReadFrom(V->Device, Lba, 1, V->FatBuffer)) {
        V->FatBufferValid = 0;
        return 0;
    }

    V->FatBufferLba = Lba;
    V->FatBufferValid = 1;
    V->FatDirty = 0;

    return 1;
}

static uint32_t
NextCluster(FAT_VOLUME *V, uint32_t Cluster)
{
    if (Cluster >= V->FatEntries) {
        return FAT_EOC_MIN;
    }

    uint32_t ByteOffset = Cluster * 4;
    uint64_t Lba = V->StartLba + V->FatStart + ByteOffset / 512;

    if (!FatLoad(V, Lba)) {
        return FAT_EOC_MIN;
    }

    return Le32(V->FatBuffer + (ByteOffset % 512)) & 0x0FFFFFFF;
}

static int
FatSet(FAT_VOLUME *V, uint32_t Cluster, uint32_t Value)
{
    if (Cluster >= V->FatEntries) {
        return 0;
    }

    uint32_t ByteOffset = Cluster * 4;
    uint64_t Lba = V->StartLba + V->FatStart + ByteOffset / 512;

    if (!FatLoad(V, Lba)) {
        V->IoFail = 1;
        return 0;
    }

    uint8_t *P = V->FatBuffer + (ByteOffset % 512);
    uint32_t Old = Le32(P);
    uint32_t New = (Old & 0xF0000000u) | (Value & 0x0FFFFFFFu);

    if (New != Old) {
        Put32(P, New);
        V->FatDirty = 1;
    }

    return 1;
}

static int
ClusterValid(uint32_t Cluster)
{
    return Cluster >= 2 && Cluster < FAT_EOC_MIN;
}

static uint8_t
ShortChecksum(const uint8_t *Name)
{
    uint8_t Sum = 0;

    for (int i = 0; i < 11; i++) {
        Sum = (uint8_t)(((Sum & 1) << 7) + (Sum >> 1) + Name[i]);
    }

    return Sum;
}

static char
LowerAscii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static char
UpperAscii(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - 'a' + 'A');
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

static void
BuildShortName(const uint8_t *E, char *Out)
{
    int Pos = 0;
    int LowerBase = (E[12] & 0x08) != 0;
    int LowerExt = (E[12] & 0x10) != 0;

    for (int i = 0; i < 8 && E[i] != ' '; i++) {
        char c = (char)E[i];
        if (i == 0 && E[0] == 0x05) {
            c = (char)0xE5;
        }
        Out[Pos++] = LowerBase ? LowerAscii(c) : c;
    }

    if (E[8] != ' ') {
        Out[Pos++] = '.';
        for (int i = 8; i < 11 && E[i] != ' '; i++) {
            char c = (char)E[i];
            Out[Pos++] = LowerExt ? LowerAscii(c) : c;
        }
    }

    Out[Pos] = 0;
}

static const uint8_t LfnOffsets[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

int
FatListDir(FAT_VOLUME *V, uint32_t DirCluster, FAT_DIR_CB Callback, void *Context)
{
    static uint16_t Lfn[MAX_LFN_ENTRIES * 13];
    static FAT_ENTRY Entry;

    int LfnValid = 0;
    uint8_t LfnSum = 0;
    int LfnCount = 0;
    uint32_t LfnStart = 0;
    uint32_t Cluster = DirCluster;
    uint32_t Guard = 0;
    uint32_t SlotsPerCluster = (uint32_t)V->SectorsPerCluster * 16;

    while (ClusterValid(Cluster) && Guard < MAX_CHAIN) {
        for (uint32_t s = 0; s < V->SectorsPerCluster; s++) {
            if (!BlockReadFrom(V->Device, ClusterLba(V, Cluster) + s, 1, V->SectorBuffer)) {
                return 0;
            }

            for (int e = 0; e < 16; e++) {
                const uint8_t *E = V->SectorBuffer + e * 32;
                uint32_t ThisSlot = Guard * SlotsPerCluster + s * 16 + (uint32_t)e;

                if (E[0] == 0x00) {
                    return 1;
                }

                if (E[0] == 0xE5) {
                    LfnValid = 0;
                    continue;
                }

                if (E[11] == 0x0F) {
                    int Seq = E[0] & 0x1F;

                    if (E[0] & 0x40) {
                        LfnValid = 1;
                        LfnSum = E[13];
                        LfnCount = Seq;
                        LfnStart = ThisSlot;
                        for (int i = 0; i < MAX_LFN_ENTRIES * 13; i++) {
                            Lfn[i] = 0xFFFF;
                        }
                    }

                    if (LfnValid && Seq >= 1 && Seq <= MAX_LFN_ENTRIES && E[13] == LfnSum) {
                        for (int k = 0; k < 13; k++) {
                            Lfn[(Seq - 1) * 13 + k] = Le16(E + LfnOffsets[k]);
                        }
                    } else {
                        LfnValid = 0;
                    }
                    continue;
                }

                if (E[11] & 0x08) {
                    LfnValid = 0;
                    continue;
                }

                int UsedLfn = 0;

                if (LfnValid && ShortChecksum(E) == LfnSum) {
                    int Pos = 0;
                    int Max = LfnCount * 13;
                    if (Max > MAX_LFN_ENTRIES * 13) {
                        Max = MAX_LFN_ENTRIES * 13;
                    }
                    for (int i = 0; i < Max && Pos < FAT_NAME_MAX - 1; i++) {
                        if (Lfn[i] == 0x0000 || Lfn[i] == 0xFFFF) {
                            break;
                        }
                        Entry.Name[Pos++] = Lfn[i] < 0x80 ? (char)Lfn[i] : '?';
                    }
                    Entry.Name[Pos] = 0;
                    UsedLfn = 1;
                } else {
                    BuildShortName(E, Entry.Name);
                }

                LfnValid = 0;

                if (Entry.Name[0] == '.' && (Entry.Name[1] == 0 || (Entry.Name[1] == '.' && Entry.Name[2] == 0))) {
                    continue;
                }

                Entry.Attr = E[11];
                Entry.Size = Le32(E + 28);
                Entry.Cluster = ((uint32_t)Le16(E + 20) << 16) | Le16(E + 26);
                Entry.NoChain = 0;
                Entry.DirCluster = DirCluster;

                if (UsedLfn) {
                    Entry.Slot = LfnStart;
                    Entry.SlotCount = (uint8_t)(ThisSlot - LfnStart + 1);
                } else {
                    Entry.Slot = ThisSlot;
                    Entry.SlotCount = 1;
                }

                if (Callback(&Entry, Context)) {
                    return 1;
                }
            }
        }

        Cluster = NextCluster(V, Cluster);
        Guard++;
    }

    return 1;
}

typedef struct {
    const char *Want;
    FAT_ENTRY *Out;
    int Found;
} LOOKUP_CONTEXT;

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
FatLookup(FAT_VOLUME *V, uint32_t DirCluster, const char *Name, FAT_ENTRY *Out)
{
    LOOKUP_CONTEXT Ctx;
    Ctx.Want = Name;
    Ctx.Out = Out;
    Ctx.Found = 0;

    FatListDir(V, DirCluster, LookupCallback, &Ctx);

    return Ctx.Found;
}

uint32_t
FatReadAt(FAT_VOLUME *V, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    if ((File->Attr & FAT_ATTR_DIRECTORY) || Offset >= File->Size || !ClusterValid(File->Cluster)) {
        return 0;
    }

    if (Length > File->Size - Offset) {
        Length = File->Size - Offset;
    }

    uint32_t ClusterBytes = (uint32_t)V->SectorsPerCluster * 512;
    uint32_t WantIndex = Offset / ClusterBytes;
    uint32_t Index = 0;
    uint32_t Cluster = File->Cluster;

    if (V->CursorFirst == File->Cluster && V->CursorIndex <= WantIndex && ClusterValid(V->CursorCluster)) {
        Index = V->CursorIndex;
        Cluster = V->CursorCluster;
    }

    while (Index < WantIndex) {
        Cluster = NextCluster(V, Cluster);
        if (!ClusterValid(Cluster)) {
            return 0;
        }
        Index++;
    }

    uint8_t *Out = (uint8_t *)Buffer;
    uint32_t Done = 0;

    while (Done < Length) {
        uint32_t InCluster = (Offset + Done) % ClusterBytes;
        uint32_t SectorInCluster = InCluster / 512;
        uint32_t SectorOffset = InCluster % 512;
        uint32_t SectorsLeft = V->SectorsPerCluster - SectorInCluster;
        uint32_t Chunk = SectorsLeft > 8 ? 8 : SectorsLeft;

        if (!BlockReadFrom(V->Device, ClusterLba(V, Cluster) + SectorInCluster, Chunk, V->SectorBuffer)) {
            break;
        }

        uint32_t Available = Chunk * 512 - SectorOffset;
        uint32_t Take = Length - Done < Available ? Length - Done : Available;

        for (uint32_t i = 0; i < Take; i++) {
            Out[Done + i] = V->SectorBuffer[SectorOffset + i];
        }

        Done += Take;

        if (Done < Length && (Offset + Done) % ClusterBytes == 0) {
            uint32_t Next = NextCluster(V, Cluster);
            if (!ClusterValid(Next)) {
                break;
            }
            Cluster = Next;
            Index++;
        }
    }

    V->CursorFirst = File->Cluster;
    V->CursorIndex = Index;
    V->CursorCluster = Cluster;

    return Done;
}

static int
StrLen(const char *S)
{
    int N = 0;
    while (S[N]) {
        N++;
    }
    return N;
}

static void
Stamp(uint16_t *Time, uint16_t *Date)
{
    RTC_TIME T;
    RtcNow(&T);
    *Time = (uint16_t)((T.Hour << 11) | (T.Minute << 5) | (T.Second / 2));
    *Date = (uint16_t)(((T.Year - 1980) << 9) | (T.Month << 5) | T.Day);
}

static void
RawInit(uint8_t *Raw, uint8_t Attr, uint32_t Cluster, uint32_t Size)
{
    uint16_t T;
    uint16_t D;

    Stamp(&T, &D);

    for (int i = 0; i < 32; i++) {
        Raw[i] = 0;
    }

    Raw[11] = Attr;
    Put16(Raw + 14, T);
    Put16(Raw + 16, D);
    Put16(Raw + 18, D);
    Put16(Raw + 20, (uint16_t)(Cluster >> 16));
    Put16(Raw + 22, T);
    Put16(Raw + 24, D);
    Put16(Raw + 26, (uint16_t)Cluster);
    Put32(Raw + 28, Size);
}

static int
UpdateFsInfo(FAT_VOLUME *V)
{
    if (!V->FsInfoSector) {
        return 1;
    }

    uint64_t Lba = V->StartLba + V->FsInfoSector;

    if (!BlockReadFrom(V->Device, Lba, 1, V->Scratch)) {
        return 0;
    }

    if (Le32(V->Scratch) != 0x41615252u || Le32(V->Scratch + 484) != 0x61417272u) {
        return 1;
    }

    if (Le32(V->Scratch + 488) == V->FreeCount && Le32(V->Scratch + 492) == V->NextFree) {
        return 1;
    }

    Put32(V->Scratch + 488, V->FreeCount);
    Put32(V->Scratch + 492, V->NextFree);

    return BlockWriteTo(V->Device, Lba, 1, V->Scratch);
}

static int
SetCleanBit(FAT_VOLUME *V, int Clean)
{
    if (!FatLoad(V, V->StartLba + V->FatStart)) {
        return 0;
    }

    uint32_t Raw = Le32(V->FatBuffer + 4);

    if (Clean) {
        Raw |= FAT_CLEAN_BIT;
    } else {
        Raw &= ~(uint32_t)FAT_CLEAN_BIT;
    }

    Put32(V->FatBuffer + 4, Raw);
    V->FatDirty = 1;

    return FatFlushCache(V);
}

static int
BeginWrite(FAT_VOLUME *V)
{
    if (!V->CanWrite) {
        return 0;
    }

    if (V->WriteDepth > 0) {
        V->WriteDepth++;
        return 1;
    }

    V->IoFail = 0;
    V->NoSpace = 0;
    V->WasClean = 0;

    if (!FatLoad(V, V->StartLba + V->FatStart)) {
        V->IoFail = 1;
        return 0;
    }

    if (Le32(V->FatBuffer + 4) & FAT_CLEAN_BIT) {
        V->WasClean = 1;

        if (!SetCleanBit(V, 0)) {
            V->IoFail = 1;
            return 0;
        }
    }

    V->WriteDepth = 1;

    return 1;
}

static int
EndWrite(FAT_VOLUME *V)
{
    if (V->WriteDepth <= 0) {
        return 1;
    }

    if (--V->WriteDepth > 0) {
        return 1;
    }

    int Ok = FatFlushCache(V);

    if (!UpdateFsInfo(V)) {
        Ok = 0;
        V->IoFail = 1;
    }

    if (V->WasClean && !V->IoFail) {
        if (!SetCleanBit(V, 1)) {
            Ok = 0;
        }
    }

    V->WasClean = 0;

    return Ok && !V->IoFail;
}

static uint32_t
AllocCluster(FAT_VOLUME *V, uint32_t Link)
{
    uint32_t Count = V->TotalClusters;

    if (Count == 0) {
        V->NoSpace = 1;
        return 0;
    }

    uint32_t C = V->NextFree;

    if (C < 2 || C >= Count + 2) {
        C = 2;
    }

    for (uint32_t n = 0; n < Count; n++) {
        if (NextCluster(V, C) == 0) {
            if (!FatSet(V, C, FAT_EOC_MARK)) {
                return 0;
            }

            if (Link && !FatSet(V, Link, C)) {
                FatSet(V, C, 0);
                return 0;
            }

            if (V->FreeCount != 0xFFFFFFFFu && V->FreeCount > 0) {
                V->FreeCount--;
            }

            V->NextFree = (C + 1 >= Count + 2) ? 2 : C + 1;

            return C;
        }

        if (V->IoFail) {
            return 0;
        }

        C++;

        if (C >= Count + 2) {
            C = 2;
        }
    }

    V->NoSpace = 1;

    return 0;
}

static void
FreeChain(FAT_VOLUME *V, uint32_t Start)
{
    uint32_t Max = V->TotalClusters + 2;
    uint32_t C = Start;
    uint32_t N = 0;

    while (C >= 2 && C < Max && N <= V->TotalClusters) {
        uint32_t Next = NextCluster(V, C);

        if (!FatSet(V, C, 0)) {
            break;
        }

        if (V->FreeCount != 0xFFFFFFFFu && V->FreeCount < V->TotalClusters) {
            V->FreeCount++;
        }

        N++;

        if (Next < 2 || Next >= FAT_EOC_MIN) {
            break;
        }

        C = Next;
    }

    if (Start >= 2 && Start < V->NextFree) {
        V->NextFree = Start;
    }
}

static int
ZeroCluster(FAT_VOLUME *V, uint32_t Cluster)
{
    uint64_t Lba = ClusterLba(V, Cluster);
    uint32_t Left = V->SectorsPerCluster;

    while (Left > 0) {
        uint32_t N = Left > 8 ? 8 : Left;

        if (!BlockWriteTo(V->Device, Lba, N, ZeroBlock)) {
            V->IoFail = 1;
            return 0;
        }

        Lba += N;
        Left -= N;
    }

    return 1;
}

static int
SlotsApply(FAT_VOLUME *V, uint32_t DirCluster, uint32_t First, uint32_t Count, const uint8_t *Data)
{
    uint32_t Spc = (uint32_t)V->SectorsPerCluster * 16;
    uint32_t Ordinal = 0;
    uint32_t Cluster = DirCluster;
    uint64_t Loaded = ~0ULL;
    int Dirty = 0;

    if (!ClusterValid(DirCluster)) {
        return 0;
    }

    for (uint32_t i = 0; i < Count; i++) {
        uint32_t Slot = First + i;
        uint32_t Want = Slot / Spc;

        while (Ordinal < Want) {
            Cluster = NextCluster(V, Cluster);

            if (!ClusterValid(Cluster)) {
                return 0;
            }

            Ordinal++;
        }

        uint32_t In = Slot % Spc;
        uint64_t Lba = ClusterLba(V, Cluster) + In / 16;

        if (Lba != Loaded) {
            if (Dirty) {
                if (!BlockWriteTo(V->Device, Loaded, 1, V->SectorBuffer)) {
                    V->IoFail = 1;
                    return 0;
                }
                Dirty = 0;
            }

            if (!BlockReadFrom(V->Device, Lba, 1, V->SectorBuffer)) {
                V->IoFail = 1;
                return 0;
            }

            Loaded = Lba;
        }

        uint8_t *Dst = V->SectorBuffer + (In % 16) * 32;

        if (Data) {
            for (int k = 0; k < 32; k++) {
                Dst[k] = Data[i * 32 + (uint32_t)k];
            }
        } else {
            Dst[0] = 0xE5;
        }

        Dirty = 1;
    }

    if (Dirty) {
        if (!BlockWriteTo(V->Device, Loaded, 1, V->SectorBuffer)) {
            V->IoFail = 1;
            return 0;
        }
    }

    return 1;
}

static int
SlotRead(FAT_VOLUME *V, uint32_t DirCluster, uint32_t Slot, uint8_t *Out)
{
    uint32_t Spc = (uint32_t)V->SectorsPerCluster * 16;
    uint32_t Cluster = DirCluster;

    if (!ClusterValid(DirCluster)) {
        return 0;
    }

    for (uint32_t i = Slot / Spc; i > 0; i--) {
        Cluster = NextCluster(V, Cluster);

        if (!ClusterValid(Cluster)) {
            return 0;
        }
    }

    uint32_t In = Slot % Spc;

    if (!BlockReadFrom(V->Device, ClusterLba(V, Cluster) + In / 16, 1, V->SectorBuffer)) {
        return 0;
    }

    const uint8_t *Src = V->SectorBuffer + (In % 16) * 32;

    for (int k = 0; k < 32; k++) {
        Out[k] = Src[k];
    }

    return 1;
}

static int
CommitEntry(FAT_VOLUME *V, const FAT_ENTRY *E, int Touch)
{
    uint8_t Raw[32];

    if (E->SlotCount == 0) {
        return 0;
    }

    uint32_t Short = E->Slot + E->SlotCount - 1;

    if (!SlotRead(V, E->DirCluster, Short, Raw)) {
        return 0;
    }

    if (Raw[0] == 0x00 || Raw[0] == 0xE5 || Raw[11] == 0x0F) {
        return 0;
    }

    Put16(Raw + 20, (uint16_t)(E->Cluster >> 16));
    Put16(Raw + 26, (uint16_t)E->Cluster);
    Put32(Raw + 28, E->Size);

    if (Touch) {
        uint16_t T;
        uint16_t D;

        Stamp(&T, &D);
        Put16(Raw + 22, T);
        Put16(Raw + 24, D);
        Put16(Raw + 18, D);

        if (!(Raw[11] & FAT_ATTR_DIRECTORY)) {
            Raw[11] |= 0x20;
        }
    }

    return SlotsApply(V, E->DirCluster, Short, 1, Raw);
}

static int
IsReservedName(const char *Name)
{
    char Base[8];
    int N = 0;

    while (Name[N] && Name[N] != '.' && N < 7) {
        Base[N] = UpperAscii(Name[N]);
        N++;
    }

    if (Name[N] && Name[N] != '.') {
        return 0;
    }

    if (N == 3) {
        if ((Base[0] == 'C' && Base[1] == 'O' && Base[2] == 'N') ||
            (Base[0] == 'P' && Base[1] == 'R' && Base[2] == 'N') ||
            (Base[0] == 'A' && Base[1] == 'U' && Base[2] == 'X') ||
            (Base[0] == 'N' && Base[1] == 'U' && Base[2] == 'L')) {
            return 1;
        }
    }

    if (N == 4 && Base[3] >= '1' && Base[3] <= '9') {
        if ((Base[0] == 'C' && Base[1] == 'O' && Base[2] == 'M') ||
            (Base[0] == 'L' && Base[1] == 'P' && Base[2] == 'T')) {
            return 1;
        }
    }

    return 0;
}

static int
NameOk(const char *Name)
{
    int Len = 0;

    while (Name[Len]) {
        unsigned char c = (unsigned char)Name[Len];

        if (c < 0x20 || c >= 0x7F) {
            return 0;
        }

        if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return 0;
        }

        Len++;

        if (Len > 255) {
            return 0;
        }
    }

    if (Len == 0 || Name[Len - 1] == ' ' || Name[Len - 1] == '.') {
        return 0;
    }

    return !IsReservedName(Name);
}

static int
ShortCharOk(char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
        return 1;
    }

    const char *Extra = "$%'-_@~!(){}^#&";

    for (int i = 0; Extra[i]; i++) {
        if (Extra[i] == c) {
            return 1;
        }
    }

    return 0;
}

static int
ShortFit(const char *Name, uint8_t *Out, uint8_t *Nt, int *NeedLfn)
{
    int Len = StrLen(Name);
    int Dot = -1;

    for (int i = 0; i < Len; i++) {
        if (Name[i] == '.') {
            if (Dot >= 0) {
                return 0;
            }
            Dot = i;
        }
    }

    int BaseLen = Dot >= 0 ? Dot : Len;
    int ExtLen = Dot >= 0 ? Len - Dot - 1 : 0;

    if (BaseLen < 1 || BaseLen > 8 || ExtLen > 3 || (Dot >= 0 && ExtLen == 0)) {
        return 0;
    }

    int BaseUpper = 0;
    int BaseLower = 0;
    int ExtUpper = 0;
    int ExtLower = 0;

    for (int i = 0; i < 11; i++) {
        Out[i] = ' ';
    }

    for (int i = 0; i < BaseLen; i++) {
        char c = Name[i];

        if (c >= 'a' && c <= 'z') {
            BaseLower = 1;
            c = UpperAscii(c);
        } else if (c >= 'A' && c <= 'Z') {
            BaseUpper = 1;
        }

        if (!ShortCharOk(c)) {
            return 0;
        }

        Out[i] = (uint8_t)c;
    }

    for (int i = 0; i < ExtLen; i++) {
        char c = Name[Dot + 1 + i];

        if (c >= 'a' && c <= 'z') {
            ExtLower = 1;
            c = UpperAscii(c);
        } else if (c >= 'A' && c <= 'Z') {
            ExtUpper = 1;
        }

        if (!ShortCharOk(c)) {
            return 0;
        }

        Out[8 + i] = (uint8_t)c;
    }

    *NeedLfn = (BaseUpper && BaseLower) || (ExtUpper && ExtLower);
    *Nt = 0;

    if (!*NeedLfn) {
        if (BaseLower) {
            *Nt |= 0x08;
        }
        if (ExtLower) {
            *Nt |= 0x10;
        }
    }

    return 1;
}

static void
MakeAlias(const char *Name, uint32_t Counter, uint8_t *Out)
{
    const char *S = Name;

    while (*S == '.' || *S == ' ') {
        S++;
    }

    int Len = StrLen(S);
    int Dot = -1;

    for (int i = 0; i < Len; i++) {
        if (S[i] == '.') {
            Dot = i;
        }
    }

    char Base[16];
    char Ext[4];
    int B = 0;
    int X = 0;
    int BaseEnd = Dot >= 0 ? Dot : Len;

    for (int i = 0; i < BaseEnd && B < 15; i++) {
        char c = UpperAscii(S[i]);

        if (c == ' ' || c == '.') {
            continue;
        }

        if (!ShortCharOk(c)) {
            c = '_';
        }

        Base[B++] = c;
    }

    if (Dot >= 0) {
        for (int i = Dot + 1; i < Len && X < 3; i++) {
            char c = UpperAscii(S[i]);

            if (c == ' ' || c == '.') {
                continue;
            }

            if (!ShortCharOk(c)) {
                c = '_';
            }

            Ext[X++] = c;
        }
    }

    if (B == 0) {
        Base[B++] = '_';
    }

    char Tail[10];
    int T = 0;
    char Digits[8];
    int D = 0;
    uint32_t Value = Counter;

    do {
        Digits[D++] = (char)('0' + Value % 10);
        Value /= 10;
    } while (Value > 0 && D < 7);

    Tail[T++] = '~';

    while (D > 0) {
        Tail[T++] = Digits[--D];
    }

    int Keep = 8 - T;

    if (Keep > B) {
        Keep = B;
    }

    if (Keep < 1) {
        Keep = 1;
    }

    for (int i = 0; i < 11; i++) {
        Out[i] = ' ';
    }

    for (int i = 0; i < Keep; i++) {
        Out[i] = (uint8_t)Base[i];
    }

    for (int i = 0; i < T && Keep + i < 8; i++) {
        Out[Keep + i] = (uint8_t)Tail[i];
    }

    for (int i = 0; i < X; i++) {
        Out[8 + i] = (uint8_t)Ext[i];
    }
}

static int
ShortExists(FAT_VOLUME *V, uint32_t DirCluster, const uint8_t *Short, uint32_t SkipSlot)
{
    uint32_t Spc = (uint32_t)V->SectorsPerCluster * 16;
    uint32_t Cluster = DirCluster;
    uint32_t Ordinal = 0;

    while (ClusterValid(Cluster) && Ordinal < MAX_CHAIN) {
        for (uint32_t s = 0; s < V->SectorsPerCluster; s++) {
            if (!BlockReadFrom(V->Device, ClusterLba(V, Cluster) + s, 1, V->SectorBuffer)) {
                V->IoFail = 1;
                return 1;
            }

            for (int e = 0; e < 16; e++) {
                const uint8_t *E = V->SectorBuffer + e * 32;
                uint32_t Slot = Ordinal * Spc + s * 16 + (uint32_t)e;

                if (E[0] == 0x00) {
                    return 0;
                }

                if (E[0] == 0xE5 || E[11] == 0x0F || (E[11] & 0x08) || Slot == SkipSlot) {
                    continue;
                }

                int Same = 1;

                for (int k = 0; k < 11; k++) {
                    if (E[k] != Short[k]) {
                        Same = 0;
                        break;
                    }
                }

                if (Same) {
                    return 1;
                }
            }
        }

        Cluster = NextCluster(V, Cluster);
        Ordinal++;
    }

    return 0;
}

static int
DirFindFree(FAT_VOLUME *V, uint32_t DirCluster, uint32_t Need, uint32_t *First)
{
    uint32_t Spc = (uint32_t)V->SectorsPerCluster * 16;
    uint32_t Cluster = DirCluster;
    uint32_t Ordinal = 0;
    uint32_t RunStart = 0;
    uint32_t RunLen = 0;
    uint32_t Start = 0;
    uint32_t Total = 0;
    uint32_t Last = DirCluster;
    int Found00 = 0;

    while (ClusterValid(Cluster) && Ordinal < MAX_CHAIN) {
        Last = Cluster;

        for (uint32_t s = 0; s < V->SectorsPerCluster && !Found00; s++) {
            if (!BlockReadFrom(V->Device, ClusterLba(V, Cluster) + s, 1, V->SectorBuffer)) {
                V->IoFail = 1;
                return FAT_W_IO;
            }

            for (int e = 0; e < 16; e++) {
                uint32_t Idx = Ordinal * Spc + s * 16 + (uint32_t)e;
                uint8_t B = V->SectorBuffer[e * 32];

                if (B == 0x00) {
                    Start = RunLen ? RunStart : Idx;
                    Found00 = 1;
                    break;
                }

                if (B == 0xE5) {
                    if (RunLen == 0) {
                        RunStart = Idx;
                    }

                    RunLen++;

                    if (RunLen >= Need) {
                        *First = RunStart;
                        return FAT_W_OK;
                    }
                } else {
                    RunLen = 0;
                }
            }
        }

        Ordinal++;

        if (Found00) {
            break;
        }

        Cluster = NextCluster(V, Cluster);
    }

    Total = Ordinal;

    if (Found00) {
        uint32_t Next = NextCluster(V, Cluster);

        while (ClusterValid(Next) && Total < MAX_CHAIN) {
            Last = Next;
            Total++;
            Next = NextCluster(V, Next);
        }
    } else {
        Start = RunLen ? RunStart : Total * Spc;
    }

    if (Start + Need > MAX_DIR_SLOTS) {
        return FAT_W_NOSPACE;
    }

    uint32_t Capacity = Total * Spc - Start;

    if (Capacity < Need) {
        uint32_t Extra = (Need - Capacity + Spc - 1) / Spc;

        for (uint32_t i = 0; i < Extra; i++) {
            uint32_t N = AllocCluster(V, 0);

            if (!N) {
                return V->IoFail ? FAT_W_IO : FAT_W_NOSPACE;
            }

            if (!ZeroCluster(V, N) || !FatSet(V, Last, N)) {
                return FAT_W_IO;
            }

            Last = N;
        }

        if (!FatFlushCache(V)) {
            return FAT_W_IO;
        }
    }

    *First = Start;

    return FAT_W_OK;
}

static int
InsertEntry(FAT_VOLUME *V, uint32_t DirCluster, const char *Name, const uint8_t *Template, uint32_t SkipSlot, FAT_ENTRY *Out)
{
    uint8_t Short[11];
    uint8_t Nt = 0;
    int NeedLfn = 0;
    int Fits = ShortFit(Name, Short, &Nt, &NeedLfn);
    int Len = StrLen(Name);
    int UseLfn;

    if (Fits && !NeedLfn) {
        if (ShortExists(V, DirCluster, Short, SkipSlot)) {
            return V->IoFail ? FAT_W_IO : FAT_W_EXISTS;
        }
        UseLfn = 0;
    } else {
        int Ok = 0;

        UseLfn = 1;
        Nt = 0;

        if (Fits && !ShortExists(V, DirCluster, Short, SkipSlot)) {
            Ok = 1;
        }

        for (uint32_t Counter = 1; !Ok && Counter <= 999999; Counter++) {
            MakeAlias(Name, Counter, Short);

            if (!ShortExists(V, DirCluster, Short, SkipSlot)) {
                Ok = 1;
            }
        }

        if (V->IoFail) {
            return FAT_W_IO;
        }

        if (!Ok) {
            return FAT_W_NOSPACE;
        }
    }

    uint32_t NLfn = UseLfn ? (uint32_t)((Len + 12) / 13) : 0;
    uint32_t Count = NLfn + 1;
    uint32_t First = 0;
    int R = DirFindFree(V, DirCluster, Count, &First);

    if (R != FAT_W_OK) {
        return R;
    }

    uint8_t Data[(MAX_LFN_ENTRIES + 1) * 32];
    uint8_t Sum = ShortChecksum(Short);

    for (uint32_t k = 0; k < NLfn; k++) {
        uint8_t *L = Data + k * 32;
        uint32_t Ord = NLfn - k;

        for (int i = 0; i < 32; i++) {
            L[i] = 0;
        }

        L[0] = (uint8_t)(Ord | (k == 0 ? 0x40u : 0u));
        L[11] = 0x0F;
        L[13] = Sum;

        for (int j = 0; j < 13; j++) {
            uint32_t Idx = (Ord - 1) * 13 + (uint32_t)j;
            uint16_t Ch = Idx < (uint32_t)Len ? (uint16_t)(uint8_t)Name[Idx] : (Idx == (uint32_t)Len ? 0x0000 : 0xFFFF);
            Put16(L + LfnOffsets[j], Ch);
        }
    }

    uint8_t *S = Data + NLfn * 32;

    for (int i = 0; i < 32; i++) {
        S[i] = Template[i];
    }

    for (int i = 0; i < 11; i++) {
        S[i] = Short[i];
    }

    S[12] = Nt;

    if (!FatFlushCache(V)) {
        return FAT_W_IO;
    }

    if (!SlotsApply(V, DirCluster, First, Count, Data)) {
        return FAT_W_IO;
    }

    if (Out) {
        int N = 0;

        while (Name[N] && N < FAT_NAME_MAX - 1) {
            Out->Name[N] = Name[N];
            N++;
        }

        Out->Name[N] = 0;
        Out->Attr = S[11];
        Out->Size = Le32(S + 28);
        Out->Cluster = ((uint32_t)Le16(S + 20) << 16) | Le16(S + 26);
        Out->NoChain = 0;
        Out->DirCluster = DirCluster;
        Out->Slot = First;
        Out->SlotCount = (uint8_t)Count;
    }

    return FAT_W_OK;
}

static int
Finish(FAT_VOLUME *V, int Result)
{
    int Ok = EndWrite(V);

    if (Result == FAT_W_OK && !Ok) {
        return FAT_W_IO;
    }

    return Result;
}

typedef struct {
    int Found;
} EMPTY_CONTEXT;

static int
EmptyCallback(const FAT_ENTRY *Entry, void *Context)
{
    (void)Entry;
    ((EMPTY_CONTEXT *)Context)->Found = 1;
    return 1;
}

int
FatDirIsEmpty(FAT_VOLUME *V, const FAT_ENTRY *Dir)
{
    EMPTY_CONTEXT Ctx;
    Ctx.Found = 0;

    FatListDir(V, Dir->Cluster, EmptyCallback, &Ctx);

    return !Ctx.Found;
}

int
FatCreate(FAT_VOLUME *V, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out)
{
    if (!V->CanWrite || !(Dir->Attr & FAT_ATTR_DIRECTORY) || !ClusterValid(Dir->Cluster)) {
        return FAT_W_BAD;
    }

    if (!NameOk(Name)) {
        return FAT_W_NAME;
    }

    FAT_ENTRY Existing;

    if (FatLookup(V, Dir->Cluster, Name, &Existing)) {
        return FAT_W_EXISTS;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    uint8_t Raw[32];
    uint32_t C = 0;
    int R = FAT_W_OK;

    if (IsDir) {
        C = AllocCluster(V, 0);

        if (!C) {
            return Finish(V, V->IoFail ? FAT_W_IO : FAT_W_NOSPACE);
        }

        if (!ZeroCluster(V, C)) {
            FreeChain(V, C);
            return Finish(V, FAT_W_IO);
        }

        uint8_t *Sec = V->Scratch;

        for (int i = 0; i < 512; i++) {
            Sec[i] = 0;
        }

        RawInit(Sec, FAT_ATTR_DIRECTORY, C, 0);
        RawInit(Sec + 32, FAT_ATTR_DIRECTORY, Dir->Cluster == V->RootCluster ? 0 : Dir->Cluster, 0);

        for (int i = 0; i < 11; i++) {
            Sec[i] = ' ';
            Sec[32 + i] = ' ';
        }

        Sec[0] = '.';
        Sec[32] = '.';
        Sec[33] = '.';

        if (!BlockWriteTo(V->Device, ClusterLba(V, C), 1, Sec)) {
            V->IoFail = 1;
            FreeChain(V, C);
            return Finish(V, FAT_W_IO);
        }
    }

    RawInit(Raw, IsDir ? FAT_ATTR_DIRECTORY : 0x20, C, 0);

    R = InsertEntry(V, Dir->Cluster, Name, Raw, NO_SLOT, Out);

    if (R != FAT_W_OK && C) {
        FreeChain(V, C);
    }

    return Finish(V, R);
}

int
FatRemove(FAT_VOLUME *V, const FAT_ENTRY *E)
{
    if (!V->CanWrite || E->SlotCount == 0 || !ClusterValid(E->DirCluster)) {
        return FAT_W_BAD;
    }

    if ((E->Attr & FAT_ATTR_DIRECTORY) && !FatDirIsEmpty(V, E)) {
        return FAT_W_NOTEMPTY;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    int R = FAT_W_OK;

    if (!SlotsApply(V, E->DirCluster, E->Slot, E->SlotCount, 0)) {
        R = FAT_W_IO;
    } else if (!FatFlushCache(V)) {
        R = FAT_W_IO;
    } else {
        if (ClusterValid(E->Cluster)) {
            FreeChain(V, E->Cluster);
        }
    }

    V->CursorFirst = 0;

    return Finish(V, R);
}

int
FatRename(FAT_VOLUME *V, const FAT_ENTRY *E, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out)
{
    if (!V->CanWrite || E->SlotCount == 0 || !ClusterValid(E->DirCluster) || !(NewDir->Attr & FAT_ATTR_DIRECTORY) || !ClusterValid(NewDir->Cluster)) {
        return FAT_W_BAD;
    }

    if (!NameOk(NewName)) {
        return FAT_W_NAME;
    }

    FAT_ENTRY Existing;

    if (FatLookup(V, NewDir->Cluster, NewName, &Existing)) {
        if (!(Existing.DirCluster == E->DirCluster && Existing.Slot == E->Slot)) {
            return FAT_W_EXISTS;
        }

        int Identical = 1;

        for (int i = 0; ; i++) {
            if (Existing.Name[i] != NewName[i]) {
                Identical = 0;
                break;
            }

            if (!NewName[i]) {
                break;
            }
        }

        if (Identical) {
            if (Out) {
                *Out = Existing;
            }
            return FAT_W_OK;
        }
    }

    uint8_t Raw[32];
    uint32_t ShortSlot = E->Slot + E->SlotCount - 1;

    if (!SlotRead(V, E->DirCluster, ShortSlot, Raw) || Raw[0] == 0x00 || Raw[0] == 0xE5) {
        return FAT_W_IO;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    uint32_t Skip = NewDir->Cluster == E->DirCluster ? ShortSlot : NO_SLOT;
    FAT_ENTRY Made;
    int R = InsertEntry(V, NewDir->Cluster, NewName, Raw, Skip, &Made);

    if (R == FAT_W_OK && (E->Attr & FAT_ATTR_DIRECTORY) && NewDir->Cluster != E->DirCluster && ClusterValid(E->Cluster)) {
        uint8_t Dd[32];

        if (SlotRead(V, E->Cluster, 1, Dd) && Dd[0] == '.' && Dd[1] == '.') {
            uint32_t Parent = NewDir->Cluster == V->RootCluster ? 0 : NewDir->Cluster;
            Put16(Dd + 20, (uint16_t)(Parent >> 16));
            Put16(Dd + 26, (uint16_t)Parent);

            if (!SlotsApply(V, E->Cluster, 1, 1, Dd)) {
                R = FAT_W_IO;
            }
        }
    }

    if (R == FAT_W_OK) {
        if (!SlotsApply(V, E->DirCluster, E->Slot, E->SlotCount, 0)) {
            R = FAT_W_IO;
        } else if (Out) {
            *Out = Made;
        }
    }

    V->CursorFirst = 0;

    return Finish(V, R);
}

static uint32_t
ClusterAtIndex(FAT_VOLUME *V, FAT_ENTRY *F, uint32_t Index, int Alloc)
{
    uint32_t Cluster;
    uint32_t I;

    if (!ClusterValid(F->Cluster) || F->Cluster > V->TotalClusters + 1) {
        if (!Alloc) {
            return 0;
        }

        Cluster = AllocCluster(V, 0);

        if (!Cluster) {
            return 0;
        }

        F->Cluster = Cluster;
        V->CursorFirst = Cluster;
        V->CursorIndex = 0;
        V->CursorCluster = Cluster;
        I = 0;
    } else if (V->CursorFirst == F->Cluster && V->CursorIndex <= Index && ClusterValid(V->CursorCluster)) {
        I = V->CursorIndex;
        Cluster = V->CursorCluster;
    } else {
        I = 0;
        Cluster = F->Cluster;
    }

    while (I < Index) {
        uint32_t N = NextCluster(V, Cluster);

        if (!ClusterValid(N) || N > V->TotalClusters + 1) {
            if (!Alloc) {
                return 0;
            }

            N = AllocCluster(V, Cluster);

            if (!N) {
                return 0;
            }
        }

        Cluster = N;
        I++;
        V->CursorFirst = F->Cluster;
        V->CursorIndex = I;
        V->CursorCluster = Cluster;
    }

    V->CursorFirst = F->Cluster;
    V->CursorIndex = I;
    V->CursorCluster = Cluster;

    return Cluster;
}

static int
WriteBytes(FAT_VOLUME *V, uint64_t Lba, uint32_t ByteInSector, const uint8_t *Buf, uint32_t Len)
{
    if (ByteInSector) {
        if (!BlockReadFrom(V->Device, Lba, 1, V->SectorBuffer)) {
            V->IoFail = 1;
            return 0;
        }

        uint32_t Take = 512 - ByteInSector;

        if (Take > Len) {
            Take = Len;
        }

        for (uint32_t i = 0; i < Take; i++) {
            V->SectorBuffer[ByteInSector + i] = Buf[i];
        }

        if (!BlockWriteTo(V->Device, Lba, 1, V->SectorBuffer)) {
            V->IoFail = 1;
            return 0;
        }

        Lba++;
        Buf += Take;
        Len -= Take;
    }

    uint32_t Full = Len / 512;

    if (Full) {
        if (!BlockWriteTo(V->Device, Lba, Full, Buf)) {
            V->IoFail = 1;
            return 0;
        }

        Lba += Full;
        Buf += (uint64_t)Full * 512;
        Len -= Full * 512;
    }

    if (Len) {
        if (!BlockReadFrom(V->Device, Lba, 1, V->SectorBuffer)) {
            V->IoFail = 1;
            return 0;
        }

        for (uint32_t i = 0; i < Len; i++) {
            V->SectorBuffer[i] = Buf[i];
        }

        if (!BlockWriteTo(V->Device, Lba, 1, V->SectorBuffer)) {
            V->IoFail = 1;
            return 0;
        }
    }

    return 1;
}

uint32_t
FatWriteAt(FAT_VOLUME *V, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length)
{
    if (!V->CanWrite || (File->Attr & FAT_ATTR_DIRECTORY) || Length == 0 || File->SlotCount == 0) {
        return 0;
    }

    if (Offset > File->Size) {
        uint32_t Pos = File->Size;

        while (Pos < Offset) {
            uint32_t N = Offset - Pos > 4096 ? 4096 : Offset - Pos;

            if (FatWriteAt(V, File, Pos, ZeroBlock, N) != N) {
                return 0;
            }

            Pos += N;
        }
    }

    if (Length > 0xFFFFFFFFu - Offset) {
        Length = 0xFFFFFFFFu - Offset;
    }

    if (Length == 0) {
        return 0;
    }

    if (!BeginWrite(V)) {
        return 0;
    }

    const uint8_t *In = (const uint8_t *)Buffer;
    uint32_t ClusterBytes = (uint32_t)V->SectorsPerCluster * 512;
    uint32_t Done = 0;

    while (Done < Length) {
        uint64_t Pos = (uint64_t)Offset + Done;
        uint32_t Index = (uint32_t)(Pos / ClusterBytes);
        uint32_t C = ClusterAtIndex(V, File, Index, 1);

        if (!C) {
            break;
        }

        uint32_t InCluster = (uint32_t)(Pos % ClusterBytes);
        uint32_t Remaining = Length - Done;
        uint32_t RunBytes = ClusterBytes - InCluster;

        if (RunBytes > Remaining) {
            RunBytes = Remaining;
        }

        uint32_t RunClusters = 1;
        uint32_t Last = C;

        while (RunBytes < Remaining && RunBytes < (1u << 20)) {
            uint32_t N = ClusterAtIndex(V, File, Index + RunClusters, 1);

            if (!N || N != Last + 1) {
                break;
            }

            Last = N;
            RunClusters++;
            RunBytes += (Remaining - RunBytes) < ClusterBytes ? (Remaining - RunBytes) : ClusterBytes;
        }

        if (!WriteBytes(V, ClusterLba(V, C) + InCluster / 512, InCluster % 512, In + Done, RunBytes)) {
            break;
        }

        Done += RunBytes;
    }

    FatFlushCache(V);

    if (Offset + Done > File->Size) {
        File->Size = Offset + Done;
    }

    if (!CommitEntry(V, File, 1)) {
        V->IoFail = 1;
    }

    EndWrite(V);

    return Done;
}

int
FatTruncate(FAT_VOLUME *V, FAT_ENTRY *File, uint32_t NewSize)
{
    if (!V->CanWrite || (File->Attr & FAT_ATTR_DIRECTORY) || File->SlotCount == 0) {
        return FAT_W_BAD;
    }

    if (NewSize > File->Size) {
        uint32_t Pos = File->Size;

        while (Pos < NewSize) {
            uint32_t N = NewSize - Pos > 4096 ? 4096 : NewSize - Pos;

            if (FatWriteAt(V, File, Pos, ZeroBlock, N) != N) {
                return V->NoSpace ? FAT_W_NOSPACE : FAT_W_IO;
            }

            Pos += N;
        }

        return FAT_W_OK;
    }

    if (NewSize == File->Size) {
        return FAT_W_OK;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    uint32_t ClusterBytes = (uint32_t)V->SectorsPerCluster * 512;
    uint32_t Need = (uint32_t)(((uint64_t)NewSize + ClusterBytes - 1) / ClusterBytes);
    uint32_t Tail = 0;
    uint32_t Rest = 0;
    int R = FAT_W_OK;

    if (Need == 0) {
        Rest = File->Cluster;
    } else {
        Tail = ClusterAtIndex(V, File, Need - 1, 0);

        if (!Tail) {
            R = FAT_W_IO;
        } else {
            Rest = NextCluster(V, Tail);
        }
    }

    if (R == FAT_W_OK) {
        FAT_ENTRY Updated = *File;

        Updated.Size = NewSize;

        if (Need == 0) {
            Updated.Cluster = 0;
        }

        if (!CommitEntry(V, &Updated, 1)) {
            R = FAT_W_IO;
        } else {
            *File = Updated;
            V->CursorFirst = 0;

            if (Need > 0) {
                FatSet(V, Tail, FAT_EOC_MARK);
            }

            if (ClusterValid(Rest) && Rest <= V->TotalClusters + 1) {
                FreeChain(V, Rest);
            }
        }
    }

    return Finish(V, R);
}

int
FatTouch(FAT_VOLUME *V, const FAT_ENTRY *E)
{
    if (!V->CanWrite || E->SlotCount == 0) {
        return FAT_W_BAD;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    int R = CommitEntry(V, E, 1) ? FAT_W_OK : FAT_W_IO;

    return Finish(V, R);
}

int
FatSync(FAT_VOLUME *V)
{
    int Ok = FatFlushCache(V);

    if (!BlockSync(V->Device)) {
        Ok = 0;
    }

    return Ok;
}

int
FatLastError(const FAT_VOLUME *V)
{
    if (V->IoFail) {
        return FAT_W_IO;
    }

    if (V->NoSpace) {
        return FAT_W_NOSPACE;
    }

    return FAT_W_OK;
}
