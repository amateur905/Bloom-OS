#include <stdint.h>
#include "fbwc.h"
#include "klog.h"

#define PAT_MSR        0x277u
#define ENT_P          0x1ULL
#define ENT_RW         0x2ULL
#define ENT_US         0x4ULL
#define ENT_PWT        0x8ULL
#define ENT_PCD        0x10ULL
#define ENT_PS         0x80ULL
#define ENT_PAT_LARGE  (1ULL << 12)
#define ENT_NX         (1ULL << 63)
#define ADDR_MASK_4K   0x000FFFFFFFFFF000ULL
#define ADDR_MASK_1G   0x000FFFFFC0000000ULL
#define CHUNK          0x200000ULL
#define MAX_CHUNKS     64
#define MAX_SPLITS     4
#define TEST_PIXELS    65536

static uint64_t SplitPool[MAX_SPLITS][512] __attribute__((aligned(4096)));
static int SplitUsed;
static uint64_t *Slots[MAX_CHUNKS];
static uint64_t Originals[MAX_CHUNKS];
static int SlotCount;

static uint64_t
ReadCr3(void)
{
    uint64_t Value;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(Value));
    return Value;
}

static void
WriteCr3(uint64_t Value)
{
    __asm__ __volatile__("mov %0, %%cr3" : : "r"(Value) : "memory");
}

static uint64_t
ReadMsr(uint32_t Msr)
{
    uint32_t Low;
    uint32_t High;
    __asm__ __volatile__("rdmsr" : "=a"(Low), "=d"(High) : "c"(Msr));
    return ((uint64_t)High << 32) | Low;
}

static void
WriteMsr(uint32_t Msr, uint64_t Value)
{
    __asm__ __volatile__("wrmsr" : : "c"(Msr), "a"((uint32_t)Value), "d"((uint32_t)(Value >> 32)));
}

static uint64_t
ReadTsc(void)
{
    uint32_t Low;
    uint32_t High;
    __asm__ __volatile__("rdtsc" : "=a"(Low), "=d"(High));
    return ((uint64_t)High << 32) | Low;
}

static int
HasPat(void)
{
    uint32_t A = 1;
    uint32_t B;
    uint32_t C = 0;
    uint32_t D;

    __asm__ __volatile__("cpuid" : "+a"(A), "=b"(B), "+c"(C), "=d"(D));
    return (D >> 16) & 1;
}

static void
FlushRange(uint64_t Start, uint64_t End)
{
    __asm__ __volatile__("wbinvd" : : : "memory");

    for (uint64_t A = Start; A < End; A += CHUNK) {
        __asm__ __volatile__("invlpg (%0)" : : "r"(A) : "memory");
    }

    WriteCr3(ReadCr3());
}

static uint64_t *
FindPde(uint64_t Addr)
{
    uint64_t *Pml4 = (uint64_t *)(ReadCr3() & ADDR_MASK_4K);
    uint64_t E = Pml4[(Addr >> 39) & 511];

    if (!(E & ENT_P)) {
        return 0;
    }

    uint64_t *Pdpt = (uint64_t *)(E & ADDR_MASK_4K);
    uint64_t *PdptSlot = &Pdpt[(Addr >> 30) & 511];

    E = *PdptSlot;

    if (!(E & ENT_P)) {
        return 0;
    }

    if (E & ENT_PS) {
        if (SplitUsed >= MAX_SPLITS) {
            return 0;
        }

        uint64_t *Table = SplitPool[SplitUsed++];
        uint64_t Base = E & ADDR_MASK_1G;
        uint64_t Flags = E & ~ADDR_MASK_1G;

        for (int i = 0; i < 512; i++) {
            Table[i] = (Base + (uint64_t)i * CHUNK) | Flags;
        }

        *PdptSlot = (uint64_t)(uintptr_t)Table | ENT_P | ENT_RW | (E & ENT_US) | (E & ENT_NX);
        E = *PdptSlot;
    }

    uint64_t *Pd = (uint64_t *)(E & ADDR_MASK_4K);
    return &Pd[(Addr >> 21) & 511];
}

static uint64_t
MeasureWrite(volatile uint32_t *Target)
{
    uint64_t Start = ReadTsc();

    for (uint32_t i = 0; i < TEST_PIXELS; i++) {
        Target[i] = 0;
    }

    return ReadTsc() - Start;
}

static int
EnableInner(uint64_t Base, uint64_t Size)
{
    if (Size == 0 || !HasPat()) {
        KLog("GFX: write combining unavailable\n");
        return 0;
    }

    uint64_t Start = Base & ~(CHUNK - 1);
    uint64_t End = (Base + Size + CHUNK - 1) & ~(CHUNK - 1);

    if ((End - Start) / CHUNK > MAX_CHUNKS) {
        KLog("GFX: framebuffer too large for write combining\n");
        return 0;
    }

    SlotCount = 0;

    for (uint64_t A = Start; A < End; A += CHUNK) {
        uint64_t *Slot = FindPde(A);

        if (!Slot || !(*Slot & ENT_P) || !(*Slot & ENT_PS)) {
            KLog("GFX: framebuffer mapping not suitable for write combining\n");
            return 0;
        }

        Slots[SlotCount] = Slot;
        Originals[SlotCount] = *Slot;
        SlotCount++;
    }

    volatile uint32_t *Test = (volatile uint32_t *)(uintptr_t)Base;
    uint64_t Before = MeasureWrite(Test);
    uint64_t OldPat = ReadMsr(PAT_MSR);

    WriteMsr(PAT_MSR, (OldPat & ~(0xFFULL << 32)) | (0x01ULL << 32));

    for (int i = 0; i < SlotCount; i++) {
        *Slots[i] = (Originals[i] & ~(ENT_PWT | ENT_PCD)) | ENT_PAT_LARGE;
    }

    FlushRange(Start, End);

    uint64_t After = MeasureWrite(Test);

    KLog("GFX: framebuffer write test before ");
    KLogUInt(Before);
    KLog(" cycles, after ");
    KLogUInt(After);
    KLog(" cycles\n");

    if (After >= Before) {
        for (int i = 0; i < SlotCount; i++) {
            *Slots[i] = Originals[i];
        }

        WriteMsr(PAT_MSR, OldPat);
        FlushRange(Start, End);
        KLog("GFX: write combining gave no speedup, reverted\n");
        return 0;
    }

    KLog("GFX: framebuffer write combining enabled\n");
    return 1;
}

static uint64_t
ReadCr0(void)
{
    uint64_t Value;
    __asm__ __volatile__("mov %%cr0, %0" : "=r"(Value));
    return Value;
}

static void
WriteCr0(uint64_t Value)
{
    __asm__ __volatile__("mov %0, %%cr0" : : "r"(Value) : "memory");
}

int
FbEnableWriteCombining(uint64_t Base, uint64_t Size)
{
    uint64_t Cr0 = ReadCr0();

    WriteCr0(Cr0 & ~(1ULL << 16));

    int Result = EnableInner(Base, Size);

    WriteCr0(Cr0);

    return Result;
}
