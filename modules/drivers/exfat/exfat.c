#include <stdint.h>
#include "exfat.h"
#include "blockdev.h"
#include "pmm.h"
#include "rtc.h"

#define EOC 0xFFFFFFFFu
#define MAX_SET 19
#define VOLUME_DIRTY 0x0002
#define VOLUME_MEDIA_FAILURE 0x0004
#define MAX_DIR_BYTES 0x10000000u
#define SIZE_LIMIT 0xFFFFFFFFu

static uint8_t ZeroBlock[4096] __attribute__((aligned(16)));
static uint8_t SetA[MAX_SET * 32];
static uint8_t SetB[MAX_SET * 32];

typedef struct {
    uint32_t First;
    uint32_t Size;
    int NoChain;
} DIR_REF;

typedef struct {
    EXFAT_VOLUME *V;
    uint32_t Cluster;
    uint32_t SectorInCluster;
    uint32_t EntryInSector;
    int NoChain;
    uint64_t Remaining;
    int Loaded;
    int Done;
    int Error;
    uint32_t Count;
} DIR_READER;

typedef struct {
    const char *Want;
    FAT_ENTRY *Out;
    int Found;
} LOOKUP_CONTEXT;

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

static void
Put64(uint8_t *P, uint64_t V)
{
    Put32(P, (uint32_t)V);
    Put32(P + 4, (uint32_t)(V >> 32));
}

static int
ClusterValid(const EXFAT_VOLUME *V, uint32_t Cluster)
{
    return Cluster >= 2 && Cluster - 2 < V->ClusterCount;
}

static uint64_t
ClusterLba(const EXFAT_VOLUME *V, uint32_t Cluster)
{
    return V->StartLba + V->HeapStart + (uint64_t)(Cluster - 2) * V->SectorsPerCluster;
}

static uint32_t
ClusterBytes(const EXFAT_VOLUME *V)
{
    return V->SectorsPerCluster * 512;
}

static uint32_t
ClustersFor(const EXFAT_VOLUME *V, uint64_t Size)
{
    uint64_t CB = ClusterBytes(V);
    return (uint32_t)((Size + CB - 1) / CB);
}

static int
FatFlush(EXFAT_VOLUME *V)
{
    if (!V->FatBufferValid || !V->FatDirty) {
        return 1;
    }

    if (!BlockWriteTo(V->Device, V->FatBufferLba, 1, V->FatBuffer)) {
        V->IoFail = 1;
        return 0;
    }

    V->FatDirty = 0;
    return 1;
}

static int
FatLoad(EXFAT_VOLUME *V, uint64_t Lba)
{
    if (V->FatBufferValid && V->FatBufferLba == Lba) {
        return 1;
    }

    if (!FatFlush(V)) {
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
NextCluster(EXFAT_VOLUME *V, uint32_t Cluster)
{
    if (Cluster < 2 || Cluster - 2 >= V->ClusterCount) {
        return 0;
    }

    uint64_t ByteOffset = (uint64_t)Cluster * 4;
    uint64_t Lba = V->StartLba + V->FatStart + ByteOffset / 512;

    if (!FatLoad(V, Lba)) {
        return 0;
    }

    return Le32(V->FatBuffer + (uint32_t)(ByteOffset % 512));
}

static int
FatSet(EXFAT_VOLUME *V, uint32_t Cluster, uint32_t Value)
{
    uint64_t ByteOffset = (uint64_t)Cluster * 4;
    uint64_t Lba = V->StartLba + V->FatStart + ByteOffset / 512;

    if (!FatLoad(V, Lba)) {
        V->IoFail = 1;
        return 0;
    }

    Put32(V->FatBuffer + (uint32_t)(ByteOffset % 512), Value);
    V->FatDirty = 1;
    return 1;
}

static char
LowerAscii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static uint16_t
UpperAscii(uint16_t c)
{
    if (c >= 'a' && c <= 'z') {
        return (uint16_t)(c - 'a' + 'A');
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

static uint32_t
StrLen(const char *S)
{
    uint32_t N = 0;
    while (S[N]) {
        N++;
    }
    return N;
}

int
ExfatBootSectorValid(const uint8_t *S)
{
    static const char Name[8] = {'E', 'X', 'F', 'A', 'T', ' ', ' ', ' '};

    for (int i = 0; i < 8; i++) {
        if ((char)S[3 + i] != Name[i]) {
            return 0;
        }
    }

    if (S[510] != 0x55 || S[511] != 0xAA) {
        return 0;
    }

    uint8_t BpsShift = S[0x6C];
    uint8_t SpcShift = S[0x6D];

    if (BpsShift < 9 || BpsShift > 12 || BpsShift + SpcShift > 25) {
        return 0;
    }

    if (S[0x6E] < 1 || S[0x6E] > 2) {
        return 0;
    }

    return 1;
}

static void
ReaderStart(DIR_READER *R, EXFAT_VOLUME *V, uint32_t First, int NoChain, uint32_t Size)
{
    R->V = V;
    R->Cluster = First;
    R->SectorInCluster = 0;
    R->EntryInSector = 0;
    R->NoChain = NoChain;
    R->Remaining = Size;
    R->Loaded = 0;
    R->Done = 0;
    R->Error = 0;
    R->Count = 0;

    if (!ClusterValid(V, R->Cluster) || (R->NoChain && R->Remaining == 0)) {
        R->Done = 1;
    }
}

static int
NextEntry(DIR_READER *R, uint8_t *Out)
{
    EXFAT_VOLUME *V = R->V;

    if (R->Done) {
        return 0;
    }

    if (!R->Loaded) {
        if (!BlockReadFrom(V->Device, ClusterLba(V, R->Cluster) + R->SectorInCluster, 1, V->SectorBuffer)) {
            R->Error = 1;
            R->Done = 1;
            return 0;
        }
        R->Loaded = 1;
    }

    const uint8_t *E = V->SectorBuffer + R->EntryInSector * 32;

    for (int i = 0; i < 32; i++) {
        Out[i] = E[i];
    }

    R->Count++;

    if (R->NoChain) {
        if (R->Remaining <= 32) {
            R->Done = 1;
            return 1;
        }
        R->Remaining -= 32;
    }

    R->EntryInSector++;

    if (R->EntryInSector == 16) {
        R->EntryInSector = 0;
        R->SectorInCluster++;
        R->Loaded = 0;

        if (R->SectorInCluster == V->SectorsPerCluster) {
            R->SectorInCluster = 0;
            R->Cluster = R->NoChain ? R->Cluster + 1 : NextCluster(V, R->Cluster);

            if (!ClusterValid(V, R->Cluster)) {
                R->Done = 1;
            }
        }
    }

    return 1;
}

static int
LocateBitmap(EXFAT_VOLUME *V)
{
    DIR_READER R;
    uint8_t E[32];

    ReaderStart(&R, V, V->RootCluster, 0, 0);

    while (NextEntry(&R, E)) {
        if (E[0] == 0x00) {
            break;
        }

        if (E[0] != 0x81 || (E[1] & 1)) {
            continue;
        }

        uint32_t Cluster = Le32(E + 20);
        uint64_t Bytes = Le64(E + 24);

        if (!ClusterValid(V, Cluster) || Bytes > 0xFFFFFFFFULL || Bytes < ((uint64_t)V->ClusterCount + 7) / 8) {
            return 0;
        }

        uint64_t Span = (Bytes + ClusterBytes(V) - 1) / ClusterBytes(V);

        if ((uint64_t)(Cluster - 2) + Span > V->ClusterCount) {
            return 0;
        }

        V->BitmapCluster = Cluster;
        V->BitmapBytes = (uint32_t)Bytes;
        return 1;
    }

    return 0;
}

int
ExfatMount(EXFAT_VOLUME *V, int Device, uint64_t StartLba)
{
    uint8_t *SectorBuffer = (uint8_t *)AllocPage();
    uint8_t *FatBuffer = (uint8_t *)AllocPage();
    uint8_t *BitmapBuffer = (uint8_t *)AllocPage();

    if (!SectorBuffer || !FatBuffer) {
        if (SectorBuffer) {
            FreePage(SectorBuffer);
        }
        if (FatBuffer) {
            FreePage(FatBuffer);
        }
        if (BitmapBuffer) {
            FreePage(BitmapBuffer);
        }
        return 0;
    }

    if (!BlockReadFrom(Device, StartLba, 1, SectorBuffer) || !ExfatBootSectorValid(SectorBuffer)) {
        FreePage(SectorBuffer);
        FreePage(FatBuffer);
        if (BitmapBuffer) {
            FreePage(BitmapBuffer);
        }
        return 0;
    }

    const uint8_t *S = SectorBuffer;
    uint32_t BpsShift = S[0x6C];
    uint32_t SpcShift = S[0x6D];
    uint32_t Scale = 1u << (BpsShift - 9);
    uint32_t FatOffset = Le32(S + 0x50);
    uint32_t FatLength = Le32(S + 0x54);
    uint32_t HeapOffset = Le32(S + 0x58);
    uint32_t ClusterCount = Le32(S + 0x5C);
    uint32_t Root = Le32(S + 0x60);
    uint16_t Flags = Le16(S + 0x6A);
    uint8_t Fats = S[0x6E];

    if (Fats == 2 && (Flags & 1)) {
        FatOffset += FatLength;
    }

    V->SectorBuffer = SectorBuffer;
    V->FatBuffer = FatBuffer;
    V->BitmapBuffer = BitmapBuffer;
    V->Device = Device;
    V->StartLba = StartLba;
    V->SectorsPerCluster = (1u << SpcShift) * Scale;
    V->FatStart = FatOffset * Scale;
    V->HeapStart = HeapOffset * Scale;
    V->ClusterCount = ClusterCount;
    V->RootCluster = Root;
    V->FatBufferValid = 0;
    V->FatDirty = 0;
    V->CursorFirst = 0;
    V->CursorIndex = 0;
    V->CursorCluster = 0;
    V->BitmapCluster = 0;
    V->BitmapBytes = 0;
    V->BitmapPage = 0;
    V->BitmapValid = 0;
    V->BitmapDirty = 0;
    V->NextFree = 2;
    V->CanWrite = 0;
    V->WriteDepth = 0;
    V->WasClean = 0;
    V->IoFail = 0;
    V->NoSpace = 0;

    if (!ClusterValid(V, Root)) {
        FreePage(SectorBuffer);
        FreePage(FatBuffer);
        if (BitmapBuffer) {
            FreePage(BitmapBuffer);
        }
        return 0;
    }

    if (BitmapBuffer && Fats == 1 && !(Flags & VOLUME_MEDIA_FAILURE) && LocateBitmap(V)) {
        V->CanWrite = 1;
    }

    return 1;
}

int
ExfatCanWrite(const EXFAT_VOLUME *V)
{
    return V->CanWrite;
}

void
ExfatRoot(const EXFAT_VOLUME *V, FAT_ENTRY *Out)
{
    Out->Name[0] = 0;
    Out->Attr = FAT_ATTR_DIRECTORY;
    Out->Size = 0;
    Out->Cluster = V->RootCluster;
    Out->NoChain = 0;
    Out->DirCluster = 0;
    Out->Slot = 0;
    Out->SlotCount = 0;
    Out->DirNoChain = 0;
    Out->DirSize = 0;
}

int
ExfatListDir(EXFAT_VOLUME *V, const FAT_ENTRY *Dir, FAT_DIR_CB Callback, void *Context)
{
    static FAT_ENTRY Entry;
    DIR_READER R;
    uint8_t E[32];

    ReaderStart(&R, V, Dir->Cluster, Dir->NoChain, Dir->Size);

    while (NextEntry(&R, E)) {
        if (E[0] == 0x00) {
            return 1;
        }

        if (E[0] != 0x85) {
            continue;
        }

        uint32_t SetSlot = R.Count - 1;
        uint32_t Secondary = E[1];
        uint16_t Attr = Le16(E + 4);

        if (Secondary < 2 || Secondary > 18) {
            for (uint32_t k = 0; k < Secondary; k++) {
                if (!NextEntry(&R, E)) {
                    return !R.Error;
                }
            }
            continue;
        }

        uint8_t Stream[32];

        if (!NextEntry(&R, Stream)) {
            return !R.Error;
        }

        if (Stream[0] != 0xC0) {
            continue;
        }

        uint8_t Flags = Stream[1];
        uint32_t NameLength = Stream[3];
        uint32_t First = Le32(Stream + 20);
        uint64_t DataLength = Le64(Stream + 24);
        uint32_t Pos = 0;
        uint32_t Got = 0;

        for (uint32_t k = 0; k + 1 < Secondary; k++) {
            uint8_t N[32];

            if (!NextEntry(&R, N)) {
                return !R.Error;
            }

            if (N[0] != 0xC1) {
                continue;
            }

            for (int i = 0; i < 15 && Got < NameLength; i++, Got++) {
                uint16_t Ch = Le16(N + 2 + i * 2);

                if (Pos < FAT_NAME_MAX - 1) {
                    Entry.Name[Pos++] = (Ch >= 0x20 && Ch < 0x7F) ? (char)Ch : '?';
                }
            }
        }

        Entry.Name[Pos] = 0;

        if (Pos == 0) {
            continue;
        }

        Entry.Attr = (uint8_t)(Attr & 0x17);
        Entry.Size = DataLength >= 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)DataLength;
        Entry.Cluster = First;
        Entry.NoChain = (Flags & 0x02) ? 1 : 0;
        Entry.DirCluster = Dir->Cluster;
        Entry.DirNoChain = Dir->NoChain ? 1 : 0;
        Entry.DirSize = Dir->Size;
        Entry.Slot = SetSlot;
        Entry.SlotCount = (uint8_t)(Secondary + 1);

        if (Callback(&Entry, Context)) {
            return 1;
        }
    }

    return !R.Error;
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
ExfatLookup(EXFAT_VOLUME *V, const FAT_ENTRY *Dir, const char *Name, FAT_ENTRY *Out)
{
    LOOKUP_CONTEXT Ctx;

    Ctx.Want = Name;
    Ctx.Out = Out;
    Ctx.Found = 0;

    ExfatListDir(V, Dir, LookupCallback, &Ctx);

    return Ctx.Found;
}

uint32_t
ExfatReadAt(EXFAT_VOLUME *V, const FAT_ENTRY *File, uint32_t Offset, void *Buffer, uint32_t Length)
{
    if ((File->Attr & FAT_ATTR_DIRECTORY) || Offset >= File->Size || !ClusterValid(V, File->Cluster)) {
        return 0;
    }

    if (Length > File->Size - Offset) {
        Length = File->Size - Offset;
    }

    uint32_t CB = ClusterBytes(V);
    uint32_t WantIndex = Offset / CB;
    uint32_t Index = 0;
    uint32_t Cluster = File->Cluster;

    if (File->NoChain) {
        Index = WantIndex;
        Cluster = File->Cluster + WantIndex;

        if (!ClusterValid(V, Cluster)) {
            return 0;
        }
    } else {
        if (V->CursorFirst == File->Cluster && V->CursorIndex <= WantIndex && ClusterValid(V, V->CursorCluster)) {
            Index = V->CursorIndex;
            Cluster = V->CursorCluster;
        }

        while (Index < WantIndex) {
            Cluster = NextCluster(V, Cluster);

            if (!ClusterValid(V, Cluster)) {
                return 0;
            }

            Index++;
        }
    }

    uint8_t *Out = (uint8_t *)Buffer;
    uint32_t Done = 0;

    while (Done < Length) {
        uint32_t InCluster = (Offset + Done) % CB;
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

        if (Done < Length && (Offset + Done) % CB == 0) {
            uint32_t Next = File->NoChain ? Cluster + 1 : NextCluster(V, Cluster);

            if (!ClusterValid(V, Next)) {
                break;
            }

            Cluster = Next;
            Index++;
        }
    }

    if (!File->NoChain) {
        V->CursorFirst = File->Cluster;
        V->CursorIndex = Index;
        V->CursorCluster = Cluster;
    }

    return Done;
}

static int
BitmapSectorsInPage(const EXFAT_VOLUME *V, uint32_t Page)
{
    uint32_t Total = (V->BitmapBytes + 511) / 512;

    if (Page * 8 >= Total) {
        return 0;
    }

    uint32_t Left = Total - Page * 8;
    return (int)(Left > 8 ? 8 : Left);
}

static uint64_t
BitmapLba(const EXFAT_VOLUME *V, uint32_t Page)
{
    return V->StartLba + V->HeapStart + (uint64_t)(V->BitmapCluster - 2) * V->SectorsPerCluster + (uint64_t)Page * 8;
}

static int
BitmapFlush(EXFAT_VOLUME *V)
{
    if (!V->BitmapValid || !V->BitmapDirty) {
        return 1;
    }

    int Count = BitmapSectorsInPage(V, V->BitmapPage);

    if (Count == 0 || !BlockWriteTo(V->Device, BitmapLba(V, V->BitmapPage), (uint32_t)Count, V->BitmapBuffer)) {
        V->IoFail = 1;
        return 0;
    }

    V->BitmapDirty = 0;
    return 1;
}

static int
BitmapLoad(EXFAT_VOLUME *V, uint32_t Page)
{
    if (V->BitmapValid && V->BitmapPage == Page) {
        return 1;
    }

    if (!BitmapFlush(V)) {
        return 0;
    }

    int Count = BitmapSectorsInPage(V, Page);

    if (Count == 0 || !BlockReadFrom(V->Device, BitmapLba(V, Page), (uint32_t)Count, V->BitmapBuffer)) {
        V->BitmapValid = 0;
        V->IoFail = 1;
        return 0;
    }

    V->BitmapPage = Page;
    V->BitmapValid = 1;
    V->BitmapDirty = 0;
    return 1;
}

static int
BitmapGet(EXFAT_VOLUME *V, uint32_t Cluster)
{
    uint32_t Index = Cluster - 2;
    uint32_t Byte = Index >> 3;

    if (!BitmapLoad(V, Byte >> 12)) {
        return -1;
    }

    return (V->BitmapBuffer[Byte & 4095] >> (Index & 7)) & 1;
}

static int
BitmapPut(EXFAT_VOLUME *V, uint32_t Cluster, int Value)
{
    uint32_t Index = Cluster - 2;
    uint32_t Byte = Index >> 3;

    if (!BitmapLoad(V, Byte >> 12)) {
        return 0;
    }

    uint8_t Mask = (uint8_t)(1u << (Index & 7));

    if (Value) {
        V->BitmapBuffer[Byte & 4095] |= Mask;
    } else {
        V->BitmapBuffer[Byte & 4095] &= (uint8_t)~Mask;
    }

    V->BitmapDirty = 1;
    return 1;
}

static uint32_t
FindFree(EXFAT_VOLUME *V)
{
    uint32_t Total = V->ClusterCount;
    uint32_t Index = (V->NextFree >= 2 && V->NextFree - 2 < Total) ? V->NextFree - 2 : 0;
    uint32_t Left = Total;

    while (Left > 0) {
        uint32_t Byte = Index >> 3;

        if (!BitmapLoad(V, Byte >> 12)) {
            return 0;
        }

        uint8_t B = V->BitmapBuffer[Byte & 4095];

        if ((Index & 7) == 0 && B == 0xFF) {
            uint32_t Skip = 8;

            if (Index + Skip > Total) {
                Skip = Total - Index;
            }

            if (Skip > Left) {
                Skip = Left;
            }

            Index += Skip;
            Left -= Skip;

            if (Index >= Total) {
                Index = 0;
            }

            continue;
        }

        if (!(B & (1u << (Index & 7)))) {
            return Index + 2;
        }

        Index++;
        Left--;

        if (Index >= Total) {
            Index = 0;
        }
    }

    V->NoSpace = 1;
    return 0;
}

static uint32_t
AllocCluster(EXFAT_VOLUME *V, uint32_t Link)
{
    uint32_t C = FindFree(V);

    if (!C) {
        return 0;
    }

    if (!BitmapPut(V, C, 1)) {
        return 0;
    }

    if (!FatSet(V, C, EOC)) {
        BitmapPut(V, C, 0);
        return 0;
    }

    if (Link && !FatSet(V, Link, C)) {
        BitmapPut(V, C, 0);
        return 0;
    }

    V->NextFree = (C + 1 >= V->ClusterCount + 2) ? 2 : C + 1;
    return C;
}

static int
ClaimCluster(EXFAT_VOLUME *V, uint32_t Cluster)
{
    if (!ClusterValid(V, Cluster)) {
        return 0;
    }

    int Used = BitmapGet(V, Cluster);

    if (Used != 0) {
        return 0;
    }

    return BitmapPut(V, Cluster, 1);
}

static void
NoteFreed(EXFAT_VOLUME *V, uint32_t Cluster)
{
    if (Cluster >= 2 && Cluster < V->NextFree) {
        V->NextFree = Cluster;
    }
}

static void
FreeRun(EXFAT_VOLUME *V, uint32_t First, uint32_t Count)
{
    for (uint32_t i = 0; i < Count; i++) {
        if (!ClusterValid(V, First + i) || !BitmapPut(V, First + i, 0)) {
            break;
        }
    }

    NoteFreed(V, First);
}

static void
FreeChain(EXFAT_VOLUME *V, uint32_t Start)
{
    uint32_t C = Start;

    for (uint32_t n = 0; n < V->ClusterCount && ClusterValid(V, C); n++) {
        uint32_t Next = NextCluster(V, C);

        if (V->IoFail) {
            break;
        }

        if (!BitmapPut(V, C, 0) || !FatSet(V, C, 0)) {
            break;
        }

        C = Next;
    }

    NoteFreed(V, Start);
}

static int
ConvertToChain(EXFAT_VOLUME *V, uint32_t First, uint32_t Count)
{
    for (uint32_t i = 0; i < Count; i++) {
        if (!FatSet(V, First + i, i + 1 == Count ? EOC : First + i + 1)) {
            return 0;
        }
    }

    V->CursorFirst = 0;
    return 1;
}

static int
ZeroCluster(EXFAT_VOLUME *V, uint32_t Cluster)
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
SetVolumeDirty(EXFAT_VOLUME *V, int Dirty)
{
    if (!BlockReadFrom(V->Device, V->StartLba, 1, V->SectorBuffer)) {
        return 0;
    }

    uint16_t Flags = Le16(V->SectorBuffer + 0x6A);

    if (Dirty) {
        Flags |= VOLUME_DIRTY;
    } else {
        Flags &= (uint16_t)~VOLUME_DIRTY;
    }

    Put16(V->SectorBuffer + 0x6A, Flags);

    return BlockWriteTo(V->Device, V->StartLba, 1, V->SectorBuffer);
}

static int
BeginWrite(EXFAT_VOLUME *V)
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

    if (!BlockReadFrom(V->Device, V->StartLba, 1, V->SectorBuffer)) {
        V->IoFail = 1;
        return 0;
    }

    if (!(Le16(V->SectorBuffer + 0x6A) & VOLUME_DIRTY)) {
        V->WasClean = 1;

        if (!SetVolumeDirty(V, 1)) {
            V->IoFail = 1;
            return 0;
        }
    }

    V->WriteDepth = 1;
    return 1;
}

static int
EndWrite(EXFAT_VOLUME *V)
{
    if (V->WriteDepth <= 0) {
        return 1;
    }

    if (--V->WriteDepth > 0) {
        return 1;
    }

    int Ok = FatFlush(V);

    if (!BitmapFlush(V)) {
        Ok = 0;
    }

    if (V->WasClean && Ok && !V->IoFail) {
        if (!SetVolumeDirty(V, 0)) {
            Ok = 0;
        }
    }

    V->WasClean = 0;

    return Ok && !V->IoFail;
}

static int
Finish(EXFAT_VOLUME *V, int Result)
{
    int Ok = EndWrite(V);

    if (Result == FAT_W_OK && !Ok) {
        return FAT_W_IO;
    }

    return Result;
}

static int
SlotPos(EXFAT_VOLUME *V, const DIR_REF *D, uint32_t Slot, uint64_t *Lba, uint32_t *Entry)
{
    uint32_t PerCluster = V->SectorsPerCluster * 16;
    uint32_t Index = Slot / PerCluster;
    uint32_t Cluster = D->First;

    if (!ClusterValid(V, Cluster)) {
        return 0;
    }

    if (D->NoChain) {
        Cluster += Index;

        if (!ClusterValid(V, Cluster)) {
            return 0;
        }
    } else {
        for (uint32_t i = 0; i < Index; i++) {
            Cluster = NextCluster(V, Cluster);

            if (!ClusterValid(V, Cluster)) {
                return 0;
            }
        }
    }

    uint32_t In = Slot % PerCluster;
    *Lba = ClusterLba(V, Cluster) + In / 16;
    *Entry = In % 16;
    return 1;
}

static int
EntriesRead(EXFAT_VOLUME *V, const DIR_REF *D, uint32_t First, uint32_t Count, uint8_t *Out)
{
    uint64_t Loaded = ~0ULL;

    for (uint32_t i = 0; i < Count; i++) {
        uint64_t Lba;
        uint32_t In;

        if (!SlotPos(V, D, First + i, &Lba, &In)) {
            return 0;
        }

        if (Lba != Loaded) {
            if (!BlockReadFrom(V->Device, Lba, 1, V->SectorBuffer)) {
                V->IoFail = 1;
                return 0;
            }
            Loaded = Lba;
        }

        for (int k = 0; k < 32; k++) {
            Out[i * 32 + (uint32_t)k] = V->SectorBuffer[In * 32 + (uint32_t)k];
        }
    }

    return 1;
}

static int
EntriesWrite(EXFAT_VOLUME *V, const DIR_REF *D, uint32_t First, uint32_t Count, const uint8_t *Data)
{
    uint64_t Loaded = ~0ULL;
    int Dirty = 0;

    for (uint32_t i = 0; i < Count; i++) {
        uint64_t Lba;
        uint32_t In;

        if (!SlotPos(V, D, First + i, &Lba, &In)) {
            return 0;
        }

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

        uint8_t *Dst = V->SectorBuffer + In * 32;

        if (Data) {
            for (int k = 0; k < 32; k++) {
                Dst[k] = Data[i * 32 + (uint32_t)k];
            }
        } else {
            Dst[0] &= 0x7F;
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

static uint32_t
DirSlots(EXFAT_VOLUME *V, const DIR_REF *D)
{
    uint32_t PerCluster = V->SectorsPerCluster * 16;

    if (D->NoChain) {
        return D->Size / 32;
    }

    uint32_t Clusters = 0;
    uint32_t C = D->First;

    while (ClusterValid(V, C) && Clusters <= V->ClusterCount) {
        Clusters++;
        C = NextCluster(V, C);
    }

    return Clusters * PerCluster;
}

static DIR_REF
RefOf(const FAT_ENTRY *Dir)
{
    DIR_REF R;
    R.First = Dir->Cluster;
    R.Size = Dir->Size;
    R.NoChain = Dir->NoChain ? 1 : 0;
    return R;
}

static uint16_t
SetChecksum(const uint8_t *P, uint32_t Entries)
{
    uint16_t Sum = 0;
    uint32_t N = Entries * 32;

    for (uint32_t i = 0; i < N; i++) {
        if (i == 2 || i == 3) {
            continue;
        }

        Sum = (uint16_t)(((Sum & 1) ? 0x8000 : 0) | (Sum >> 1));
        Sum = (uint16_t)(Sum + P[i]);
    }

    return Sum;
}

static uint16_t
NameHash(const char *Name, uint32_t Length)
{
    uint16_t Hash = 0;

    for (uint32_t i = 0; i < Length; i++) {
        uint16_t C = UpperAscii((uint8_t)Name[i]);

        Hash = (uint16_t)(((Hash & 1) ? 0x8000 : 0) | (Hash >> 1));
        Hash = (uint16_t)(Hash + (uint8_t)(C & 0xFF));
        Hash = (uint16_t)(((Hash & 1) ? 0x8000 : 0) | (Hash >> 1));
        Hash = (uint16_t)(Hash + (uint8_t)(C >> 8));
    }

    return Hash;
}

static uint32_t
Stamp(uint8_t *Ten)
{
    RTC_TIME T;
    RtcNow(&T);

    uint32_t Year = T.Year < 1980 ? 1980 : T.Year;

    *Ten = (T.Second & 1) ? 100 : 0;

    return ((Year - 1980) << 25) | ((uint32_t)T.Month << 21) | ((uint32_t)T.Day << 16) |
           ((uint32_t)T.Hour << 11) | ((uint32_t)T.Minute << 5) | (uint32_t)(T.Second / 2);
}

static int
IsReservedName(const char *Name)
{
    char Base[8];
    int N = 0;

    while (Name[N] && Name[N] != '.' && N < 7) {
        Base[N] = (char)UpperAscii((uint8_t)Name[N]);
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

static void
MakeTemplates(uint8_t Attr, uint32_t First, uint64_t Size, uint8_t *P, uint8_t *S)
{
    uint8_t Ten;
    uint32_t T = Stamp(&Ten);

    for (int i = 0; i < 32; i++) {
        P[i] = 0;
        S[i] = 0;
    }

    P[0] = 0x85;
    Put16(P + 4, Attr);
    Put32(P + 8, T);
    Put32(P + 12, T);
    Put32(P + 16, T);
    P[20] = Ten;
    P[21] = Ten;

    S[0] = 0xC0;
    S[1] = 0x01;
    Put64(S + 8, Size);
    Put32(S + 20, First);
    Put64(S + 24, Size);
}

static uint32_t
BuildSet(uint8_t *Out, const uint8_t *P, const uint8_t *S, const char *Name)
{
    uint32_t Length = StrLen(Name);
    uint32_t Names = (Length + 14) / 15;
    uint32_t Count = 2 + Names;

    for (int i = 0; i < 32; i++) {
        Out[i] = P[i];
        Out[32 + i] = S[i];
    }

    Out[0] = 0x85;
    Out[1] = (uint8_t)(1 + Names);
    Out[32] = 0xC0;
    Out[32 + 3] = (uint8_t)Length;
    Put16(Out + 32 + 4, NameHash(Name, Length));

    for (uint32_t n = 0; n < Names; n++) {
        uint8_t *N = Out + (2 + n) * 32;

        for (int i = 0; i < 32; i++) {
            N[i] = 0;
        }

        N[0] = 0xC1;

        for (uint32_t k = 0; k < 15; k++) {
            uint32_t At = n * 15 + k;

            if (At < Length) {
                Put16(N + 2 + k * 2, (uint16_t)(uint8_t)Name[At]);
            }
        }
    }

    Put16(Out + 2, SetChecksum(Out, Count));
    return Count;
}

static int
CommitEntry(EXFAT_VOLUME *V, const FAT_ENTRY *E, int UpdateStream, int Touch)
{
    if (E->SlotCount < 3 || E->SlotCount > MAX_SET) {
        return 0;
    }

    DIR_REF D;
    D.First = E->DirCluster;
    D.Size = E->DirSize;
    D.NoChain = E->DirNoChain;

    if (!EntriesRead(V, &D, E->Slot, E->SlotCount, SetA)) {
        return 0;
    }

    if (SetA[0] != 0x85 || SetA[32] != 0xC0) {
        return 0;
    }

    uint8_t *S = SetA + 32;

    if (UpdateStream) {
        S[1] = E->NoChain ? 0x03 : 0x01;
        Put32(S + 20, E->Cluster);
        Put64(S + 8, E->Size);
        Put64(S + 24, E->Size);
    }

    if (Touch) {
        uint8_t Ten;
        uint32_t T = Stamp(&Ten);
        uint16_t Attr = Le16(SetA + 4);

        Put32(SetA + 12, T);
        Put32(SetA + 16, T);
        SetA[21] = Ten;
        SetA[23] = 0;
        SetA[24] = 0;

        if (!(Attr & FAT_ATTR_DIRECTORY)) {
            Put16(SetA + 4, (uint16_t)(Attr | 0x20));
        }
    }

    Put16(SetA + 2, SetChecksum(SetA, E->SlotCount));

    return EntriesWrite(V, &D, E->Slot, E->SlotCount, SetA);
}

static int
GrowDir(EXFAT_VOLUME *V, const FAT_ENTRY *Dir, DIR_REF *Ref, uint32_t Add)
{
    uint32_t PerCluster = V->SectorsPerCluster * 16;
    uint32_t Have = DirSlots(V, Ref) / PerCluster;

    if (Have == 0 || (uint64_t)(Have + Add) * ClusterBytes(V) > MAX_DIR_BYTES) {
        V->NoSpace = 1;
        return 0;
    }

    if (Ref->NoChain) {
        if (!ConvertToChain(V, Ref->First, Have)) {
            return 0;
        }
        Ref->NoChain = 0;
    }

    uint32_t Last = Ref->First;

    for (uint32_t i = 1; i < Have; i++) {
        Last = NextCluster(V, Last);

        if (!ClusterValid(V, Last)) {
            V->IoFail = 1;
            return 0;
        }
    }

    for (uint32_t a = 0; a < Add; a++) {
        uint32_t C = AllocCluster(V, 0);

        if (!C) {
            return 0;
        }

        if (!ZeroCluster(V, C) || !FatSet(V, Last, C)) {
            BitmapPut(V, C, 0);
            FatSet(V, C, 0);
            V->IoFail = 1;
            return 0;
        }

        Last = C;
        Have++;
    }

    Ref->Size = Have * ClusterBytes(V);

    if (!FatFlush(V) || !BitmapFlush(V)) {
        return 0;
    }

    if (Dir->SlotCount != 0) {
        FAT_ENTRY U = *Dir;

        U.Size = Ref->Size;
        U.NoChain = 0;

        if (!CommitEntry(V, &U, 1, 1)) {
            V->IoFail = 1;
            return 0;
        }
    }

    return 1;
}

static int
FindRun(EXFAT_VOLUME *V, const DIR_REF *D, uint32_t Need, uint32_t *First, uint32_t *Total)
{
    DIR_READER R;
    uint8_t E[32];
    uint32_t RunStart = 0;
    uint32_t RunLen = 0;

    ReaderStart(&R, V, D->First, D->NoChain, D->Size);

    while (NextEntry(&R, E)) {
        uint32_t Slot = R.Count - 1;

        if (E[0] == 0x00) {
            if (RunLen == 0) {
                RunStart = Slot;
            }

            *First = RunStart;
            *Total = DirSlots(V, D);
            return 1;
        }

        if (!(E[0] & 0x80)) {
            if (RunLen == 0) {
                RunStart = Slot;
            }

            RunLen++;

            if (RunLen == Need) {
                *First = RunStart;
                *Total = RunStart + Need;
                return 1;
            }
        } else {
            RunLen = 0;
        }
    }

    if (R.Error) {
        return 0;
    }

    *First = RunLen == 0 ? R.Count : RunStart;
    *Total = R.Count;
    return 1;
}

static int
InsertRaw(EXFAT_VOLUME *V, const FAT_ENTRY *Dir, const char *Name, const uint8_t *P, const uint8_t *S, FAT_ENTRY *Out)
{
    DIR_REF Ref = RefOf(Dir);
    uint32_t Length = StrLen(Name);
    uint32_t Need = 2 + (Length + 14) / 15;
    uint32_t First = 0;
    uint32_t Total = 0;

    if (!FindRun(V, &Ref, Need, &First, &Total)) {
        V->IoFail = 1;
        return FAT_W_IO;
    }

    if (First + Need > Total) {
        uint32_t PerCluster = V->SectorsPerCluster * 16;
        uint32_t Missing = First + Need - Total;
        uint32_t Add = (Missing + PerCluster - 1) / PerCluster;

        if (!GrowDir(V, Dir, &Ref, Add)) {
            return V->NoSpace ? FAT_W_NOSPACE : FAT_W_IO;
        }
    }

    if (!FatFlush(V) || !BitmapFlush(V)) {
        return FAT_W_IO;
    }

    BuildSet(SetA, P, S, Name);

    SetA[0] = 0x05;

    if (!EntriesWrite(V, &Ref, First, Need, SetA)) {
        return FAT_W_IO;
    }

    SetA[0] = 0x85;

    if (!EntriesWrite(V, &Ref, First, 1, SetA)) {
        return FAT_W_IO;
    }

    if (Out) {
        uint64_t Size = Le64(S + 24);

        for (uint32_t i = 0; i < Length; i++) {
            Out->Name[i] = Name[i];
        }
        Out->Name[Length] = 0;
        Out->Attr = (uint8_t)(Le16(P + 4) & 0x17);
        Out->Size = Size >= 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)Size;
        Out->Cluster = Le32(S + 20);
        Out->NoChain = (S[1] & 2) ? 1 : 0;
        Out->DirCluster = Ref.First;
        Out->DirNoChain = (uint8_t)Ref.NoChain;
        Out->DirSize = Ref.Size;
        Out->Slot = First;
        Out->SlotCount = (uint8_t)Need;
    }

    return FAT_W_OK;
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
ExfatDirIsEmpty(EXFAT_VOLUME *V, const FAT_ENTRY *Dir)
{
    EMPTY_CONTEXT Ctx;
    Ctx.Found = 0;

    ExfatListDir(V, Dir, EmptyCallback, &Ctx);

    return !Ctx.Found;
}

int
ExfatCreate(EXFAT_VOLUME *V, const FAT_ENTRY *Dir, const char *Name, int IsDir, FAT_ENTRY *Out)
{
    if (!V->CanWrite || !(Dir->Attr & FAT_ATTR_DIRECTORY) || !ClusterValid(V, Dir->Cluster)) {
        return FAT_W_BAD;
    }

    if (!NameOk(Name)) {
        return FAT_W_NAME;
    }

    FAT_ENTRY Existing;

    if (ExfatLookup(V, Dir, Name, &Existing)) {
        return FAT_W_EXISTS;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    uint32_t C = 0;
    uint8_t P[32];
    uint8_t S[32];

    if (IsDir) {
        C = AllocCluster(V, 0);

        if (!C) {
            return Finish(V, V->IoFail ? FAT_W_IO : FAT_W_NOSPACE);
        }

        if (!ZeroCluster(V, C)) {
            FreeChain(V, C);
            return Finish(V, FAT_W_IO);
        }
    }

    MakeTemplates(IsDir ? FAT_ATTR_DIRECTORY : 0x20, C, IsDir ? ClusterBytes(V) : 0, P, S);

    int R = InsertRaw(V, Dir, Name, P, S, Out);

    if (R != FAT_W_OK && C) {
        FreeChain(V, C);
    }

    return Finish(V, R);
}

static void
ReleaseData(EXFAT_VOLUME *V, const uint8_t *Stream)
{
    uint32_t First = Le32(Stream + 20);
    uint64_t Length = Le64(Stream + 24);

    if (!ClusterValid(V, First)) {
        return;
    }

    if (Stream[1] & 0x02) {
        uint64_t Clusters = (Length + ClusterBytes(V) - 1) / ClusterBytes(V);

        if (Clusters > V->ClusterCount) {
            Clusters = V->ClusterCount;
        }

        FreeRun(V, First, (uint32_t)Clusters);
    } else {
        FreeChain(V, First);
    }
}

int
ExfatRemove(EXFAT_VOLUME *V, const FAT_ENTRY *E)
{
    if (!V->CanWrite || E->SlotCount < 3 || E->SlotCount > MAX_SET || !ClusterValid(V, E->DirCluster)) {
        return FAT_W_BAD;
    }

    if ((E->Attr & FAT_ATTR_DIRECTORY) && !ExfatDirIsEmpty(V, E)) {
        return FAT_W_NOTEMPTY;
    }

    DIR_REF D;
    D.First = E->DirCluster;
    D.Size = E->DirSize;
    D.NoChain = E->DirNoChain;

    if (!EntriesRead(V, &D, E->Slot, 2, SetB) || SetB[0] != 0x85 || SetB[32] != 0xC0) {
        return FAT_W_IO;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    int R = FAT_W_OK;

    if (!EntriesWrite(V, &D, E->Slot, E->SlotCount, 0)) {
        R = FAT_W_IO;
    } else {
        ReleaseData(V, SetB + 32);
    }

    V->CursorFirst = 0;

    return Finish(V, R);
}

int
ExfatRename(EXFAT_VOLUME *V, const FAT_ENTRY *E, const FAT_ENTRY *NewDir, const char *NewName, FAT_ENTRY *Out)
{
    if (!V->CanWrite || E->SlotCount < 3 || E->SlotCount > MAX_SET || !ClusterValid(V, E->DirCluster) ||
        !(NewDir->Attr & FAT_ATTR_DIRECTORY) || !ClusterValid(V, NewDir->Cluster)) {
        return FAT_W_BAD;
    }

    if (!NameOk(NewName)) {
        return FAT_W_NAME;
    }

    FAT_ENTRY Existing;

    if (ExfatLookup(V, NewDir, NewName, &Existing)) {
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

    DIR_REF Old;
    Old.First = E->DirCluster;
    Old.Size = E->DirSize;
    Old.NoChain = E->DirNoChain;

    if (!EntriesRead(V, &Old, E->Slot, 2, SetB) || SetB[0] != 0x85 || SetB[32] != 0xC0) {
        return FAT_W_IO;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    FAT_ENTRY Made;
    int R = InsertRaw(V, NewDir, NewName, SetB, SetB + 32, &Made);

    if (R == FAT_W_OK) {
        if (!EntriesWrite(V, &Old, E->Slot, E->SlotCount, 0)) {
            R = FAT_W_IO;
        } else if (Out) {
            *Out = Made;
        }
    }

    V->CursorFirst = 0;

    return Finish(V, R);
}

static uint32_t
ChainAt(EXFAT_VOLUME *V, uint32_t First, uint32_t Index)
{
    uint32_t I = 0;
    uint32_t C = First;

    if (V->CursorFirst == First && V->CursorIndex <= Index && ClusterValid(V, V->CursorCluster)) {
        I = V->CursorIndex;
        C = V->CursorCluster;
    }

    while (I < Index) {
        C = NextCluster(V, C);

        if (!ClusterValid(V, C)) {
            return 0;
        }

        I++;
    }

    V->CursorFirst = First;
    V->CursorIndex = I;
    V->CursorCluster = C;

    return C;
}

static uint32_t
ClusterAtIndex(EXFAT_VOLUME *V, FAT_ENTRY *F, uint32_t Index, uint32_t *Have, int Alloc)
{
    if (Index < *Have) {
        if (F->NoChain) {
            return F->Cluster + Index;
        }

        uint32_t Found = ChainAt(V, F->Cluster, Index);

        if (!Found) {
            V->IoFail = 1;
        }

        return Found;
    }

    if (!Alloc || Index != *Have) {
        return 0;
    }

    uint32_t C;

    if (*Have == 0) {
        C = AllocCluster(V, 0);

        if (!C) {
            return 0;
        }

        F->Cluster = C;
        F->NoChain = 0;
        V->CursorFirst = 0;
    } else if (F->NoChain) {
        uint32_t Last = F->Cluster + *Have - 1;

        if (ClaimCluster(V, Last + 1)) {
            (*Have)++;
            return Last + 1;
        }

        if (V->IoFail) {
            return 0;
        }

        if (!ConvertToChain(V, F->Cluster, *Have)) {
            return 0;
        }

        F->NoChain = 0;
        C = AllocCluster(V, Last);

        if (!C) {
            return 0;
        }
    } else {
        uint32_t Last = ChainAt(V, F->Cluster, *Have - 1);

        if (!Last) {
            V->IoFail = 1;
            return 0;
        }

        C = AllocCluster(V, Last);

        if (!C) {
            return 0;
        }
    }

    (*Have)++;
    return C;
}

static int
WriteBytes(EXFAT_VOLUME *V, uint64_t Lba, uint32_t ByteInSector, const uint8_t *Buf, uint32_t Len)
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
ExfatWriteAt(EXFAT_VOLUME *V, FAT_ENTRY *File, uint32_t Offset, const void *Buffer, uint32_t Length)
{
    if (!V->CanWrite || (File->Attr & FAT_ATTR_DIRECTORY) || Length == 0 || File->SlotCount < 3 || File->Size == SIZE_LIMIT) {
        return 0;
    }

    if (Offset > File->Size) {
        uint32_t Pos = File->Size;

        while (Pos < Offset) {
            uint32_t N = Offset - Pos > 4096 ? 4096 : Offset - Pos;

            if (ExfatWriteAt(V, File, Pos, ZeroBlock, N) != N) {
                return 0;
            }

            Pos += N;
        }
    }

    if (Offset >= SIZE_LIMIT - 1) {
        return 0;
    }

    if (Length > SIZE_LIMIT - 1 - Offset) {
        Length = SIZE_LIMIT - 1 - Offset;
    }

    if (!BeginWrite(V)) {
        return 0;
    }

    const uint8_t *In = (const uint8_t *)Buffer;
    uint32_t CB = ClusterBytes(V);
    uint32_t Have = ClustersFor(V, File->Size);
    uint32_t Done = 0;

    while (Done < Length) {
        uint64_t Pos = (uint64_t)Offset + Done;
        uint32_t Index = (uint32_t)(Pos / CB);
        uint32_t C = ClusterAtIndex(V, File, Index, &Have, 1);

        if (!C) {
            break;
        }

        uint32_t InCluster = (uint32_t)(Pos % CB);
        uint32_t Remaining = Length - Done;
        uint32_t RunBytes = CB - InCluster;

        if (RunBytes > Remaining) {
            RunBytes = Remaining;
        }

        uint32_t RunClusters = 1;
        uint32_t Last = C;

        while (RunBytes < Remaining && RunBytes < (1u << 20)) {
            uint32_t N = ClusterAtIndex(V, File, Index + RunClusters, &Have, 1);

            if (!N || N != Last + 1) {
                break;
            }

            Last = N;
            RunClusters++;
            RunBytes += (Remaining - RunBytes) < CB ? (Remaining - RunBytes) : CB;
        }

        if (!WriteBytes(V, ClusterLba(V, C) + InCluster / 512, InCluster % 512, In + Done, RunBytes)) {
            break;
        }

        Done += RunBytes;
    }

    FatFlush(V);
    BitmapFlush(V);

    if (Offset + Done > File->Size) {
        File->Size = Offset + Done;
    }

    if (!CommitEntry(V, File, 1, 1)) {
        V->IoFail = 1;
    }

    EndWrite(V);

    return Done;
}

int
ExfatTruncate(EXFAT_VOLUME *V, FAT_ENTRY *File, uint32_t NewSize)
{
    if (!V->CanWrite || (File->Attr & FAT_ATTR_DIRECTORY) || File->SlotCount < 3 || File->Size == SIZE_LIMIT || NewSize >= SIZE_LIMIT) {
        return FAT_W_BAD;
    }

    if (NewSize > File->Size) {
        uint32_t Pos = File->Size;

        while (Pos < NewSize) {
            uint32_t N = NewSize - Pos > 4096 ? 4096 : NewSize - Pos;

            if (ExfatWriteAt(V, File, Pos, ZeroBlock, N) != N) {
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

    uint32_t Have = ClustersFor(V, File->Size);
    uint32_t Need = ClustersFor(V, NewSize);
    int WasNoChain = File->NoChain;
    FAT_ENTRY U = *File;
    uint32_t Tail = 0;
    uint32_t Rest = 0;
    int R = FAT_W_OK;

    U.Size = NewSize;

    if (Need == 0) {
        Rest = File->Cluster;
        U.Cluster = 0;
        U.NoChain = 0;
    } else if (WasNoChain) {
        Rest = File->Cluster + Need;
    } else {
        Tail = ChainAt(V, File->Cluster, Need - 1);

        if (!Tail) {
            R = FAT_W_IO;
        } else {
            Rest = NextCluster(V, Tail);
        }
    }

    if (R == FAT_W_OK) {
        if (!CommitEntry(V, &U, 1, 1)) {
            R = FAT_W_IO;
        } else {
            *File = U;
            V->CursorFirst = 0;

            if (WasNoChain) {
                FreeRun(V, Rest, Have - Need);
            } else {
                if (Need > 0) {
                    FatSet(V, Tail, EOC);
                }

                if (ClusterValid(V, Rest)) {
                    FreeChain(V, Rest);
                }
            }
        }
    }

    return Finish(V, R);
}

int
ExfatTouch(EXFAT_VOLUME *V, const FAT_ENTRY *E)
{
    if (!V->CanWrite || E->SlotCount < 3) {
        return FAT_W_BAD;
    }

    if (!BeginWrite(V)) {
        return FAT_W_IO;
    }

    int R = CommitEntry(V, E, 0, 1) ? FAT_W_OK : FAT_W_IO;

    return Finish(V, R);
}

int
ExfatSync(EXFAT_VOLUME *V)
{
    int Ok = FatFlush(V);

    if (!BitmapFlush(V)) {
        Ok = 0;
    }

    if (!BlockSync(V->Device)) {
        Ok = 0;
    }

    return Ok;
}

int
ExfatLastError(const EXFAT_VOLUME *V)
{
    if (V->IoFail) {
        return FAT_W_IO;
    }

    if (V->NoSpace) {
        return FAT_W_NOSPACE;
    }

    return FAT_W_OK;
}
