#include <stdint.h>
#include "heap.h"
#include "pmm.h"
#include "klog.h"
#include "irqflags.h"

#define PAGE_SIZE 4096
#define HEADER_SIZE 32
#define MIN_BLOCK 64
#define ARENA_MIN_PAGES 16
#define CANARY_SIZE 8
#define BLOCK_MAGIC 0xB10CB10Cu
#define STATE_FREE 0
#define STATE_USED 1
#define STATE_END 2
#define CANARY_BYTE 0xC5

typedef struct BLOCK {
    uint64_t Size;
    uint64_t PrevSize;
    uint32_t Magic;
    uint32_t State;
    uint64_t Requested;
} BLOCK;

typedef struct FREE_LINKS {
    BLOCK *Next;
    BLOCK *Prev;
} FREE_LINKS;

typedef struct ARENA {
    struct ARENA *Next;
    uint64_t Pages;
    uint64_t Reserved[2];
} ARENA;

static ARENA *Arenas;
static BLOCK *FreeHead;
static uint64_t ArenaCount;
static uint64_t ArenaPages;
static uint64_t UsedBytes;
static uint64_t UsedBlocks;
static uint64_t FreeBytes;
static uint64_t FreeBlocks;
static uint64_t PeakUsedBytes;
static uint64_t AllocCount;
static uint64_t FreeCount;
static uint64_t FailureCount;
static uint64_t CorruptionCount;
static int Ready;

static FREE_LINKS *
Links(BLOCK *B)
{
    return (FREE_LINKS *)((uint8_t *)B + HEADER_SIZE);
}

static uint8_t *
Payload(BLOCK *B)
{
    return (uint8_t *)B + HEADER_SIZE;
}

static BLOCK *
NextBlock(BLOCK *B)
{
    return (BLOCK *)((uint8_t *)B + B->Size);
}

static BLOCK *
PrevBlock(BLOCK *B)
{
    return (BLOCK *)((uint8_t *)B - B->PrevSize);
}

static uint64_t
RoundUp16(uint64_t Value)
{
    return (Value + 15) & ~(uint64_t)15;
}

static void
ListInsert(BLOCK *B)
{
    FREE_LINKS *L = Links(B);

    L->Prev = 0;
    L->Next = FreeHead;

    if (FreeHead) {
        Links(FreeHead)->Prev = B;
    }

    FreeHead = B;
    FreeBlocks++;
    FreeBytes += B->Size - HEADER_SIZE;
}

static void
ListRemove(BLOCK *B)
{
    FREE_LINKS *L = Links(B);

    if (L->Prev) {
        Links(L->Prev)->Next = L->Next;
    } else {
        FreeHead = L->Next;
    }

    if (L->Next) {
        Links(L->Next)->Prev = L->Prev;
    }

    FreeBlocks--;
    FreeBytes -= B->Size - HEADER_SIZE;
}

static void
InitBlock(BLOCK *B, uint64_t Size, uint64_t PrevSize, uint32_t State)
{
    B->Size = Size;
    B->PrevSize = PrevSize;
    B->Magic = BLOCK_MAGIC;
    B->State = State;
    B->Requested = 0;
}

static void
WriteCanary(BLOCK *B)
{
    uint8_t *P = Payload(B) + B->Requested;

    for (int i = 0; i < CANARY_SIZE; i++) {
        P[i] = CANARY_BYTE;
    }
}

static int
CanaryIntact(BLOCK *B)
{
    uint8_t *P = Payload(B) + B->Requested;

    for (int i = 0; i < CANARY_SIZE; i++) {
        if (P[i] != CANARY_BYTE) {
            return 0;
        }
    }

    return 1;
}

static int
GrowLocked(uint64_t Need)
{
    uint64_t Pages = (Need + 2 * HEADER_SIZE + sizeof(ARENA) - HEADER_SIZE + PAGE_SIZE - 1) / PAGE_SIZE;

    if (Pages < ARENA_MIN_PAGES) {
        Pages = ARENA_MIN_PAGES;
    }

    void *Mem = AllocPages((uint32_t)Pages);

    if (!Mem) {
        uint64_t Exact = (Need + 2 * HEADER_SIZE + sizeof(ARENA) + PAGE_SIZE - 1) / PAGE_SIZE;

        if (Exact >= Pages) {
            return 0;
        }

        Pages = Exact;
        Mem = AllocPages((uint32_t)Pages);

        if (!Mem) {
            return 0;
        }
    }

    ARENA *A = (ARENA *)Mem;
    A->Next = Arenas;
    A->Pages = Pages;
    A->Reserved[0] = 0;
    A->Reserved[1] = 0;
    Arenas = A;
    ArenaCount++;
    ArenaPages += Pages;

    uint64_t Total = Pages * PAGE_SIZE;
    uint64_t RegionSize = Total - sizeof(ARENA) - HEADER_SIZE;

    BLOCK *First = (BLOCK *)((uint8_t *)A + sizeof(ARENA));
    InitBlock(First, RegionSize, 0, STATE_FREE);

    BLOCK *End = NextBlock(First);
    InitBlock(End, 0, RegionSize, STATE_END);

    ListInsert(First);
    return 1;
}

static BLOCK *
FindBestFit(uint64_t Need)
{
    BLOCK *Best = 0;

    for (BLOCK *B = FreeHead; B; B = Links(B)->Next) {
        if (B->Size < Need) {
            continue;
        }

        if (B->Size == Need) {
            return B;
        }

        if (!Best || B->Size < Best->Size) {
            Best = B;
        }
    }

    return Best;
}

static void *
AllocLocked(uint64_t Size)
{
    uint64_t Need = RoundUp16(Size + CANARY_SIZE) + HEADER_SIZE;

    if (Need < MIN_BLOCK) {
        Need = MIN_BLOCK;
    }

    BLOCK *B = FindBestFit(Need);

    if (!B) {
        if (!GrowLocked(Need)) {
            FailureCount++;
            return 0;
        }

        B = FindBestFit(Need);

        if (!B) {
            FailureCount++;
            return 0;
        }
    }

    ListRemove(B);

    if (B->Size - Need >= MIN_BLOCK) {
        BLOCK *Rest = (BLOCK *)((uint8_t *)B + Need);
        InitBlock(Rest, B->Size - Need, Need, STATE_FREE);
        NextBlock(Rest)->PrevSize = Rest->Size;
        B->Size = Need;
        ListInsert(Rest);
    }

    B->State = STATE_USED;
    B->Requested = Size;
    WriteCanary(B);

    UsedBlocks++;
    UsedBytes += Size;
    AllocCount++;

    if (UsedBytes > PeakUsedBytes) {
        PeakUsedBytes = UsedBytes;
    }

    return Payload(B);
}

static ARENA *
FindArena(void *Ptr)
{
    for (ARENA *A = Arenas; A; A = A->Next) {
        uint8_t *Start = (uint8_t *)A + sizeof(ARENA) + HEADER_SIZE;
        uint8_t *End = (uint8_t *)A + A->Pages * PAGE_SIZE;

        if ((uint8_t *)Ptr >= Start && (uint8_t *)Ptr < End) {
            return A;
        }
    }

    return 0;
}

static void
ReleaseArena(ARENA *A)
{
    ARENA **Link = &Arenas;

    while (*Link && *Link != A) {
        Link = &(*Link)->Next;
    }

    if (!*Link) {
        return;
    }

    *Link = A->Next;
    ArenaCount--;
    ArenaPages -= A->Pages;
    FreePageRun(A, (uint32_t)A->Pages);
}

static void
FreeLocked(void *Ptr)
{
    if (!Ptr) {
        return;
    }

    if (((uint64_t)Ptr & 15) != 0) {
        CorruptionCount++;
        KLog("HEAP: kfree of misaligned pointer\n");
        return;
    }

    ARENA *A = FindArena(Ptr);

    if (!A) {
        CorruptionCount++;
        KLog("HEAP: kfree of pointer outside the heap\n");
        return;
    }

    BLOCK *B = (BLOCK *)((uint8_t *)Ptr - HEADER_SIZE);

    if (B->Magic != BLOCK_MAGIC || B->State != STATE_USED) {
        CorruptionCount++;

        if (B->Magic == BLOCK_MAGIC && B->State == STATE_FREE) {
            KLog("HEAP: double free detected\n");
        } else {
            KLog("HEAP: kfree of a block with a damaged header\n");
        }

        return;
    }

    if (!CanaryIntact(B)) {
        CorruptionCount++;
        KLog("HEAP: buffer overflow detected after a block of ");
        KLogUInt(B->Requested);
        KLog(" bytes\n");
    }

    UsedBlocks--;
    UsedBytes -= B->Requested;
    FreeCount++;
    B->State = STATE_FREE;
    B->Requested = 0;

    BLOCK *Next = NextBlock(B);

    if (Next->State == STATE_FREE && Next->Magic == BLOCK_MAGIC) {
        ListRemove(Next);
        B->Size += Next->Size;
        NextBlock(B)->PrevSize = B->Size;
    }

    if (B->PrevSize != 0) {
        BLOCK *Prev = PrevBlock(B);

        if (Prev->State == STATE_FREE && Prev->Magic == BLOCK_MAGIC) {
            ListRemove(Prev);
            Prev->Size += B->Size;
            NextBlock(Prev)->PrevSize = Prev->Size;
            B = Prev;
        }
    }

    uint64_t Region = A->Pages * PAGE_SIZE - sizeof(ARENA) - HEADER_SIZE;

    if (B->Size == Region && B->PrevSize == 0 && (ArenaCount > 1 || A->Pages > ARENA_MIN_PAGES)) {
        ReleaseArena(A);
        return;
    }

    ListInsert(B);
}

void
HeapInit(void)
{
    uint64_t Flags = IrqSave();

    Arenas = 0;
    FreeHead = 0;
    ArenaCount = 0;
    ArenaPages = 0;
    UsedBytes = 0;
    UsedBlocks = 0;
    FreeBytes = 0;
    FreeBlocks = 0;
    PeakUsedBytes = 0;
    AllocCount = 0;
    FreeCount = 0;
    FailureCount = 0;
    CorruptionCount = 0;
    Ready = GrowLocked(ARENA_MIN_PAGES * PAGE_SIZE - 2 * HEADER_SIZE - sizeof(ARENA));

    IrqRestore(Flags);

    if (Ready) {
        KLog("HEAP: ready, ");
        KLogUInt(ArenaPages * PAGE_SIZE / 1024);
        KLog(" KB\n");
    } else {
        KLog("HEAP: no memory for the first arena\n");
    }
}

void *
kmalloc(uint64_t Size)
{
    if (!Ready || Size == 0) {
        return 0;
    }

    uint64_t Flags = IrqSave();
    void *Result = AllocLocked(Size);
    IrqRestore(Flags);
    return Result;
}

void *
kzalloc(uint64_t Size)
{
    uint8_t *P = (uint8_t *)kmalloc(Size);

    if (!P) {
        return 0;
    }

    uint64_t Words = (Size + 7) / 8;
    uint64_t *W = (uint64_t *)P;

    for (uint64_t i = 0; i < Words; i++) {
        W[i] = 0;
    }

    return P;
}

void
kfree(void *Ptr)
{
    if (!Ready || !Ptr) {
        return;
    }

    uint64_t Flags = IrqSave();
    FreeLocked(Ptr);
    IrqRestore(Flags);
}

void *
krealloc(void *Ptr, uint64_t Size)
{
    if (!Ptr) {
        return kmalloc(Size);
    }

    if (Size == 0) {
        kfree(Ptr);
        return 0;
    }

    uint64_t Flags = IrqSave();

    BLOCK *B = (BLOCK *)((uint8_t *)Ptr - HEADER_SIZE);
    int Valid = FindArena(Ptr) && B->Magic == BLOCK_MAGIC && B->State == STATE_USED;

    if (!Valid) {
        CorruptionCount++;
        KLog("HEAP: krealloc of an invalid pointer\n");
        IrqRestore(Flags);
        return 0;
    }

    uint64_t Capacity = B->Size - HEADER_SIZE - CANARY_SIZE;
    uint64_t Old = B->Requested;

    if (Size <= Capacity) {
        UsedBytes = UsedBytes - Old + Size;

        if (UsedBytes > PeakUsedBytes) {
            PeakUsedBytes = UsedBytes;
        }

        B->Requested = Size;
        WriteCanary(B);
        IrqRestore(Flags);
        return Ptr;
    }

    void *New = AllocLocked(Size);

    if (New) {
        uint8_t *Src = (uint8_t *)Ptr;
        uint8_t *Dst = (uint8_t *)New;

        for (uint64_t i = 0; i < Old; i++) {
            Dst[i] = Src[i];
        }

        FreeLocked(Ptr);
    }

    IrqRestore(Flags);
    return New;
}

void
HeapGetStats(HEAP_STATS *Out)
{
    uint64_t Flags = IrqSave();

    uint64_t Largest = 0;

    for (BLOCK *B = FreeHead; B; B = Links(B)->Next) {
        if (B->Size - HEADER_SIZE > Largest) {
            Largest = B->Size - HEADER_SIZE;
        }
    }

    Out->ArenaCount = ArenaCount;
    Out->ArenaBytes = ArenaPages * PAGE_SIZE;
    Out->UsedBytes = UsedBytes;
    Out->UsedBlocks = UsedBlocks;
    Out->FreeBytes = FreeBytes;
    Out->FreeBlocks = FreeBlocks;
    Out->LargestFree = Largest;
    Out->PeakUsedBytes = PeakUsedBytes;
    Out->Allocs = AllocCount;
    Out->Frees = FreeCount;
    Out->Failures = FailureCount;
    Out->Corruptions = CorruptionCount;

    IrqRestore(Flags);
}

uint64_t
HeapCheck(void)
{
    uint64_t Flags = IrqSave();
    uint64_t Errors = 0;
    uint64_t FreeSeen = 0;

    for (ARENA *A = Arenas; A; A = A->Next) {
        BLOCK *B = (BLOCK *)((uint8_t *)A + sizeof(ARENA));
        uint8_t *End = (uint8_t *)A + A->Pages * PAGE_SIZE - HEADER_SIZE;
        uint64_t Prev = 0;

        while ((uint8_t *)B < End) {
            if (B->Magic != BLOCK_MAGIC || B->Size < MIN_BLOCK || (B->Size & 15) != 0 || B->PrevSize != Prev) {
                Errors++;
                break;
            }

            if (B->State == STATE_USED) {
                if (!CanaryIntact(B)) {
                    Errors++;
                }
            } else if (B->State == STATE_FREE) {
                FreeSeen++;
            } else {
                Errors++;
                break;
            }

            Prev = B->Size;
            B = NextBlock(B);
        }

        if ((uint8_t *)B != End || B->Magic != BLOCK_MAGIC || B->State != STATE_END || B->PrevSize != Prev) {
            Errors++;
        }
    }

    uint64_t Listed = 0;

    for (BLOCK *B = FreeHead; B; B = Links(B)->Next) {
        Listed++;

        if (Listed > FreeSeen + 1) {
            break;
        }
    }

    if (Listed != FreeSeen || Listed != FreeBlocks) {
        Errors++;
    }

    IrqRestore(Flags);
    return Errors + CorruptionCount;
}
