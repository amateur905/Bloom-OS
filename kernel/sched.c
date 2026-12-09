#include <stdint.h>
#include "sched.h"
#include "idt.h"
#include "pmm.h"
#include "klog.h"
#include "irqflags.h"

#define STACK_PAGES 16
#define IDLE_STACK_PAGES 4
#define PAGE_BYTES 4096
#define SLICE_TICKS 6
#define RT_SLICE_TICKS 10
#define WAKE_GRAN 3072
#define SLEEPER_BONUS 4096
#define STACK_CANARY 0xC0FFEE5AFEBABEULL

struct TASK {
    int Id;
    int State;
    char Name[TASK_NAME_MAX];
    int Nice;
    int RtPrio;
    int Inherit;
    uint32_t Weight;
    uint64_t Vruntime;
    uint64_t CpuTicks;
    uint64_t StatBase;
    uint32_t Permille;
    uint64_t StartTick;
    uint64_t WakeTick;
    int TimedOut;
    int SliceLeft;
    uint64_t RtSeq;
    uint64_t Rsp;
    uint8_t *Stack;
    uint32_t StackPages;
    TASK_ENTRY Entry;
    void *Arg;
    TASK *QNext;
    WAIT_QUEUE *QOwner;
    const char *WaitReason;
    int LocksHeld;
    int KillPending;
    int IsIdle;
    void *Local[TASK_LOCAL_SLOTS];
    WAIT_QUEUE Joiners;
};

extern void SwitchContext(uint64_t *OldRsp, uint64_t NewRsp);

static const uint32_t NiceWeight[40] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
    9548, 7620, 6100, 4904, 3906, 3121, 2501, 1991, 1586, 1277,
    1024, 820, 655, 526, 423, 335, 272, 215, 172, 137,
    110, 87, 70, 56, 45, 36, 29, 23, 18, 15
};

static TASK Tasks[TASK_MAX];
static TASK *Current;
static TASK *IdleTask;
static TASK *BootTask;
static int Started;
static int NextId = 1;
static volatile int NeedResched;
static volatile int PreemptCount;
static volatile int IrqDepth;
static uint64_t MinVruntime;
static uint64_t SeqCounter;
static uint64_t LastStat;

MUTEX StorageMutex;

static int
EffPrio(const TASK *T)
{
    return T->RtPrio > T->Inherit ? T->RtPrio : T->Inherit;
}

static uint32_t
WeightForNice(int Nice)
{
    if (Nice < NICE_MIN) {
        Nice = NICE_MIN;
    }
    if (Nice > NICE_MAX) {
        Nice = NICE_MAX;
    }
    return NiceWeight[Nice + 20];
}

static void
CopyName(char *Out, const char *Name)
{
    int i = 0;

    while (Name[i] && i < TASK_NAME_MAX - 1) {
        Out[i] = Name[i];
        i++;
    }

    Out[i] = 0;
}

static void
QueuePush(WAIT_QUEUE *Q, TASK *T)
{
    T->QNext = 0;
    T->QOwner = Q;

    if (Q->Tail) {
        Q->Tail->QNext = T;
    } else {
        Q->Head = T;
    }

    Q->Tail = T;
}

static void
QueueRemove(TASK *T)
{
    WAIT_QUEUE *Q = T->QOwner;

    if (!Q) {
        return;
    }

    TASK *Prev = 0;
    TASK *It = Q->Head;

    while (It && It != T) {
        Prev = It;
        It = It->QNext;
    }

    if (It) {
        if (Prev) {
            Prev->QNext = T->QNext;
        } else {
            Q->Head = T->QNext;
        }

        if (Q->Tail == T) {
            Q->Tail = Prev;
        }
    }

    T->QNext = 0;
    T->QOwner = 0;
}

static int
ShouldPreempt(const TASK *New, const TASK *Cur)
{
    if (Cur->IsIdle) {
        return 1;
    }

    if (EffPrio(New) > EffPrio(Cur)) {
        return 1;
    }

    if (EffPrio(New) == 0 && EffPrio(Cur) == 0 && New->Vruntime + WAKE_GRAN < Cur->Vruntime) {
        return 1;
    }

    return 0;
}

static void
MakeReady(TASK *T)
{
    T->State = TASK_READY;
    T->WaitReason = 0;
    T->WakeTick = 0;

    if (EffPrio(T) > 0) {
        T->RtSeq = ++SeqCounter;
    } else if (!T->IsIdle) {
        uint64_t Floor = MinVruntime > SLEEPER_BONUS ? MinVruntime - SLEEPER_BONUS : 0;

        if (T->Vruntime < Floor) {
            T->Vruntime = Floor;
        }
    }

    if (Current && T != Current && ShouldPreempt(T, Current)) {
        NeedResched = 1;
    }
}

static void
WakeJoiners(TASK *T)
{
    while (T->Joiners.Head) {
        TASK *W = T->Joiners.Head;
        QueueRemove(W);
        MakeReady(W);
    }
}

static TASK *
PickNext(void)
{
    TASK *Best = 0;

    for (int i = 0; i < TASK_MAX; i++) {
        TASK *T = &Tasks[i];

        if (T->IsIdle) {
            continue;
        }

        if (T->State != TASK_READY && !(T == Current && T->State == TASK_RUNNING)) {
            continue;
        }

        if (!Best) {
            Best = T;
            continue;
        }

        int Pt = EffPrio(T);
        int Pb = EffPrio(Best);

        if (Pt != Pb) {
            if (Pt > Pb) {
                Best = T;
            }
            continue;
        }

        if (Pt > 0) {
            if (T->RtSeq < Best->RtSeq) {
                Best = T;
            }
        } else if (T->Vruntime < Best->Vruntime) {
            Best = T;
        }
    }

    return Best ? Best : IdleTask;
}

static void
UpdateMinVruntime(void)
{
    uint64_t Min = 0;
    int Found = 0;

    for (int i = 0; i < TASK_MAX; i++) {
        TASK *T = &Tasks[i];

        if (T->IsIdle || EffPrio(T) > 0) {
            continue;
        }

        if (T->State != TASK_READY && T->State != TASK_RUNNING) {
            continue;
        }

        if (!Found || T->Vruntime < Min) {
            Min = T->Vruntime;
            Found = 1;
        }
    }

    if (Found && Min > MinVruntime) {
        MinVruntime = Min;
    }
}

static void
Schedule(void)
{
    TASK *Prev = Current;

    if (Prev->Stack && *(uint64_t *)Prev->Stack != STACK_CANARY) {
        KLog("SCHED: stack overflow in task ");
        KLog(Prev->Name);
        KLog("\n");
        Prev->State = TASK_ZOMBIE;
        WakeJoiners(Prev);
    }

    UpdateMinVruntime();

    TASK *Next = PickNext();

    NeedResched = 0;

    if (Next == Prev && Prev->State == TASK_RUNNING) {
        Prev->SliceLeft = EffPrio(Prev) > 0 ? RT_SLICE_TICKS : SLICE_TICKS;
        return;
    }

    if (Prev->State == TASK_RUNNING) {
        Prev->State = TASK_READY;

        if (EffPrio(Prev) > 0) {
            Prev->RtSeq = ++SeqCounter;
        }
    }

    Next->State = TASK_RUNNING;
    Next->SliceLeft = EffPrio(Next) > 0 ? RT_SLICE_TICKS : SLICE_TICKS;
    Current = Next;

    SwitchContext(&Prev->Rsp, Next->Rsp);
}

static void
ReapZombies(void)
{
    uint64_t Saved = IrqSave();

    for (int i = 0; i < TASK_MAX; i++) {
        TASK *T = &Tasks[i];

        if (T->State == TASK_ZOMBIE && T != Current && T->Joiners.Head == 0) {
            uint8_t *Stack = T->Stack;
            uint32_t Pages = T->StackPages;

            T->Stack = 0;
            T->State = TASK_UNUSED;
            T->Id = 0;

            if (Stack) {
                IrqRestore(Saved);
                FreePageRun(Stack, Pages);
                Saved = IrqSave();
            }
        }
    }

    IrqRestore(Saved);
}

static void
TaskTrampoline(void)
{
    Current->Entry(Current->Arg);
    TaskExit();
}

static void
IdleLoop(void *Arg)
{
    (void)Arg;

    for (;;) {
        ReapZombies();
        __asm__ __volatile__("sti; hlt");
    }
}

static void
BuildFrame(TASK *T)
{
    uint64_t Top = (uint64_t)(uintptr_t)T->Stack + (uint64_t)T->StackPages * PAGE_BYTES;
    uint64_t *Ret = (uint64_t *)(Top - 32);

    Ret[0] = (uint64_t)(uintptr_t)TaskTrampoline;
    Ret[-1] = 0x202;
    Ret[-2] = 0;
    Ret[-3] = 0;
    Ret[-4] = 0;
    Ret[-5] = 0;
    Ret[-6] = 0;
    Ret[-7] = 0;

    T->Rsp = (uint64_t)(uintptr_t)&Ret[-7];
    *(uint64_t *)T->Stack = STACK_CANARY;
}

static TASK *
AllocSlot(void)
{
    for (int i = 0; i < TASK_MAX; i++) {
        if (Tasks[i].State == TASK_UNUSED) {
            return &Tasks[i];
        }
    }

    return 0;
}

static void
InitTask(TASK *T, const char *Name, int Nice, int RtPrio)
{
    T->Id = NextId++;
    CopyName(T->Name, Name);
    T->Nice = Nice;
    T->RtPrio = RtPrio;
    T->Inherit = 0;
    T->Weight = WeightForNice(Nice);
    T->Vruntime = MinVruntime;
    T->CpuTicks = 0;
    T->StatBase = 0;
    T->Permille = 0;
    T->StartTick = TickCount;
    T->WakeTick = 0;
    T->TimedOut = 0;
    T->SliceLeft = SLICE_TICKS;
    T->RtSeq = ++SeqCounter;
    T->QNext = 0;
    T->QOwner = 0;
    T->WaitReason = 0;
    T->LocksHeld = 0;
    T->KillPending = 0;
    T->IsIdle = 0;
    for (int i = 0; i < TASK_LOCAL_SLOTS; i++) {
        T->Local[i] = 0;
    }
    T->Joiners.Head = 0;
    T->Joiners.Tail = 0;
}

void
SchedInit(void)
{
    uint64_t Saved = IrqSave();

    for (int i = 0; i < TASK_MAX; i++) {
        Tasks[i].State = TASK_UNUSED;
    }

    TASK *Idle = &Tasks[0];
    InitTask(Idle, "idle", NICE_MAX, 0);
    Idle->Id = 0;
    NextId = 1;
    Idle->IsIdle = 1;
    Idle->StackPages = IDLE_STACK_PAGES;
    Idle->Stack = (uint8_t *)AllocPages(IDLE_STACK_PAGES);
    Idle->Entry = IdleLoop;
    Idle->State = TASK_READY;
    BuildFrame(Idle);
    IdleTask = Idle;

    TASK *Boot = &Tasks[1];
    InitTask(Boot, "shell", 0, 0);
    Boot->State = TASK_RUNNING;
    Boot->Stack = 0;
    Boot->StackPages = 0;
    BootTask = Boot;
    Current = Boot;

    LastStat = TickCount;
    Started = 1;

    IrqRestore(Saved);
}

int
SchedStarted(void)
{
    return Started;
}

void
SchedIrqEnter(void)
{
    IrqDepth++;
}

void
SchedIrqTail(void)
{
    IrqDepth--;

    if (Started && NeedResched && PreemptCount == 0 && IrqDepth == 0) {
        Schedule();
    }
}

void
SchedTick(void)
{
    if (!Started) {
        return;
    }

    uint64_t Now = TickCount;
    TASK *C = Current;

    C->CpuTicks++;

    if (!C->IsIdle && EffPrio(C) == 0) {
        C->Vruntime += (1024ULL * 1024ULL) / C->Weight;
    }

    for (int i = 0; i < TASK_MAX; i++) {
        TASK *T = &Tasks[i];

        if (T->State == TASK_SLEEPING && T->WakeTick <= Now) {
            MakeReady(T);
        } else if (T->State == TASK_BLOCKED && T->WakeTick != 0 && T->WakeTick <= Now) {
            QueueRemove(T);
            T->TimedOut = 1;
            MakeReady(T);
        }
    }

    if (Now - LastStat >= 1000) {
        LastStat = Now;

        for (int i = 0; i < TASK_MAX; i++) {
            TASK *T = &Tasks[i];

            T->Permille = (uint32_t)(T->CpuTicks - T->StatBase);
            T->StatBase = T->CpuTicks;
        }
    }

    if (--C->SliceLeft <= 0) {
        NeedResched = 1;
        return;
    }

    for (int i = 0; i < TASK_MAX; i++) {
        TASK *T = &Tasks[i];

        if (T->State == TASK_READY && !T->IsIdle && ShouldPreempt(T, C)) {
            NeedResched = 1;
            return;
        }
    }
}

static void
CheckKill(void)
{
    if (Current->KillPending && Current->LocksHeld == 0) {
        TaskExit();
    }
}

int
TaskCreate(const char *Name, TASK_ENTRY Entry, void *Arg, int Nice, int RtPrio)
{
    if (!Started) {
        return -1;
    }

    ReapZombies();

    uint8_t *Stack = (uint8_t *)AllocPages(STACK_PAGES);

    if (!Stack) {
        return -1;
    }

    uint64_t Saved = IrqSave();
    TASK *T = AllocSlot();

    if (!T) {
        IrqRestore(Saved);
        FreePageRun(Stack, STACK_PAGES);
        return -1;
    }

    InitTask(T, Name, Nice, RtPrio);
    T->Stack = Stack;
    T->StackPages = STACK_PAGES;
    T->Entry = Entry;
    T->Arg = Arg;
    BuildFrame(T);

    int Id = T->Id;

    MakeReady(T);
    IrqRestore(Saved);

    if (NeedResched && PreemptCount == 0 && IrqDepth == 0) {
        TaskYield();
    }

    return Id;
}

void
TaskExit(void)
{
    IrqSave();

    TASK *Me = Current;

    Me->State = TASK_ZOMBIE;
    WakeJoiners(Me);
    Schedule();

    for (;;) {
        __asm__ __volatile__("hlt");
    }
}

void
TaskYield(void)
{
    if (!Started || IrqDepth) {
        return;
    }

    uint64_t Saved = IrqSave();

    if (EffPrio(Current) > 0) {
        Current->RtSeq = ++SeqCounter;
    } else if (!Current->IsIdle) {
        Current->Vruntime += 1024;
    }

    Schedule();
    IrqRestore(Saved);
    CheckKill();
}

void
TaskSleep(uint32_t Milliseconds)
{
    if (!Started || IrqDepth) {
        uint64_t Target = TickCount + Milliseconds;

        while (TickCount < Target) {
            __asm__ __volatile__("hlt");
        }

        return;
    }

    if (Milliseconds == 0) {
        TaskYield();
        return;
    }

    uint64_t Saved = IrqSave();

    Current->WakeTick = TickCount + Milliseconds;
    Current->State = TASK_SLEEPING;
    Current->WaitReason = "sleep";
    Schedule();
    IrqRestore(Saved);
    CheckKill();
}

static TASK *
FindTask(int Id)
{
    if (Id <= 0) {
        return 0;
    }

    for (int i = 0; i < TASK_MAX; i++) {
        if (Tasks[i].State != TASK_UNUSED && Tasks[i].Id == Id) {
            return &Tasks[i];
        }
    }

    return 0;
}

int
TaskExists(int Id)
{
    uint64_t Saved = IrqSave();
    TASK *T = FindTask(Id);
    int Alive = T && T->State != TASK_ZOMBIE;

    IrqRestore(Saved);
    return Alive;
}

int
TaskKill(int Id)
{
    uint64_t Saved = IrqSave();
    TASK *T = FindTask(Id);

    if (!T || T->State == TASK_ZOMBIE || T->IsIdle || T == BootTask) {
        IrqRestore(Saved);
        return 0;
    }

    if (T == Current) {
        IrqRestore(Saved);
        TaskExit();
    }

    if (T->LocksHeld > 0) {
        T->KillPending = 1;
        IrqRestore(Saved);
        return 1;
    }

    QueueRemove(T);
    T->State = TASK_ZOMBIE;
    WakeJoiners(T);
    IrqRestore(Saved);
    return 1;
}

int
TaskJoin(int Id)
{
    if (!Started || IrqDepth) {
        return 0;
    }

    uint64_t Saved = IrqSave();
    TASK *T = FindTask(Id);

    if (!T || T->State == TASK_ZOMBIE || T == Current) {
        IrqRestore(Saved);
        return 1;
    }

    Current->State = TASK_BLOCKED;
    Current->WaitReason = "join";
    Current->WakeTick = 0;
    QueuePush(&T->Joiners, Current);
    Schedule();
    IrqRestore(Saved);
    CheckKill();
    return 1;
}

int
TaskSetNice(int Id, int Nice)
{
    uint64_t Saved = IrqSave();
    TASK *T = FindTask(Id);

    if (!T || T->State == TASK_ZOMBIE) {
        IrqRestore(Saved);
        return 0;
    }

    if (Nice < NICE_MIN) {
        Nice = NICE_MIN;
    }
    if (Nice > NICE_MAX) {
        Nice = NICE_MAX;
    }

    T->Nice = Nice;
    T->Weight = WeightForNice(Nice);
    IrqRestore(Saved);
    return 1;
}

int
TaskSetRealtime(int Id, int RtPrio)
{
    uint64_t Saved = IrqSave();
    TASK *T = FindTask(Id);

    if (!T || T->State == TASK_ZOMBIE || T->IsIdle) {
        IrqRestore(Saved);
        return 0;
    }

    if (RtPrio < 0) {
        RtPrio = 0;
    }
    if (RtPrio > 99) {
        RtPrio = 99;
    }

    T->RtPrio = RtPrio;
    T->RtSeq = ++SeqCounter;
    IrqRestore(Saved);
    return 1;
}

int
TaskCurrentId(void)
{
    return Started ? Current->Id : 0;
}

void *
TaskLocalGet(int Slot)
{
    if (!Started || Slot < 0 || Slot >= TASK_LOCAL_SLOTS) {
        return 0;
    }

    return Current->Local[Slot];
}

void
TaskLocalSet(int Slot, void *Value)
{
    if (Started && Slot >= 0 && Slot < TASK_LOCAL_SLOTS) {
        Current->Local[Slot] = Value;
    }
}

void
TaskSetName(const char *Name)
{
    if (Started) {
        CopyName(Current->Name, Name);
    }
}

uint32_t
TaskCount(void)
{
    uint32_t Count = 0;

    for (int i = 0; i < TASK_MAX; i++) {
        if (Tasks[i].State != TASK_UNUSED && Tasks[i].State != TASK_ZOMBIE) {
            Count++;
        }
    }

    return Count;
}

int
TaskList(TASK_INFO *Out, int Max)
{
    uint64_t Saved = IrqSave();
    int Count = 0;

    for (int i = 0; i < TASK_MAX && Count < Max; i++) {
        TASK *T = &Tasks[i];

        if (T->State == TASK_UNUSED || T->State == TASK_ZOMBIE) {
            continue;
        }

        TASK_INFO *I = &Out[Count++];

        I->Id = T->Id;
        I->State = T->State;
        I->Nice = T->Nice;
        I->RtPrio = EffPrio(T) > T->RtPrio ? EffPrio(T) : T->RtPrio;
        I->Permille = T->Permille;
        I->CpuTicks = T->CpuTicks;
        I->StartTick = T->StartTick;
        I->WaitReason = T->WaitReason;
        CopyName(I->Name, T->Name);

        I->StackFreeBytes = 0;

        if (T->Stack) {
            uint64_t *P = (uint64_t *)T->Stack + 1;
            uint64_t *End = (uint64_t *)(T->Stack + (uint64_t)T->StackPages * PAGE_BYTES);
            uint32_t Free = 8;

            while (P < End && *P == 0) {
                Free += 8;
                P++;
            }

            I->StackFreeBytes = Free;
        }
    }

    IrqRestore(Saved);
    return Count;
}

void
PreemptDisable(void)
{
    PreemptCount++;
    __asm__ __volatile__("" : : : "memory");
}

void
PreemptEnable(void)
{
    __asm__ __volatile__("" : : : "memory");

    if (--PreemptCount == 0 && NeedResched && Started && IrqDepth == 0) {
        TaskYield();
    }
}

static void
BlockCurrent(WAIT_QUEUE *Q, uint32_t TimeoutMs, const char *Why)
{
    Current->State = TASK_BLOCKED;
    Current->WaitReason = Why;
    Current->TimedOut = 0;
    Current->WakeTick = TimeoutMs ? TickCount + TimeoutMs : 0;
    QueuePush(Q, Current);
    Schedule();
}

static void
WakeOne(WAIT_QUEUE *Q)
{
    TASK *T = Q->Head;

    if (T) {
        QueueRemove(T);
        MakeReady(T);
    }
}

void
MutexLock(MUTEX *M)
{
    if (!Started || IrqDepth) {
        return;
    }

    TASK *Me = Current;

    for (;;) {
        uint64_t Saved = IrqSave();

        if (!M->Owner) {
            M->Owner = Me;
            M->Depth = 1;
            Me->LocksHeld++;
            IrqRestore(Saved);
            return;
        }

        if (M->Owner == Me) {
            M->Depth++;
            IrqRestore(Saved);
            return;
        }

        if (EffPrio(Me) > EffPrio(M->Owner)) {
            M->Owner->Inherit = EffPrio(Me);
        }

        BlockCurrent(&M->Waiters, 0, "mutex");
        IrqRestore(Saved);
    }
}

int
MutexTryLock(MUTEX *M)
{
    if (!Started || IrqDepth) {
        return 1;
    }

    uint64_t Saved = IrqSave();
    int Got = 0;

    if (!M->Owner) {
        M->Owner = Current;
        M->Depth = 1;
        Current->LocksHeld++;
        Got = 1;
    } else if (M->Owner == Current) {
        M->Depth++;
        Got = 1;
    }

    IrqRestore(Saved);
    return Got;
}

void
MutexUnlock(MUTEX *M)
{
    if (!Started || IrqDepth) {
        return;
    }

    uint64_t Saved = IrqSave();
    TASK *Me = Current;

    if (M->Owner != Me) {
        IrqRestore(Saved);
        return;
    }

    if (--M->Depth == 0) {
        M->Owner = 0;
        Me->LocksHeld--;

        if (Me->LocksHeld == 0) {
            Me->Inherit = 0;
        }

        WakeOne(&M->Waiters);
    }

    IrqRestore(Saved);

    if (NeedResched && PreemptCount == 0) {
        TaskYield();
    }

    CheckKill();
}

void
SemInit(SEMAPHORE *S, int Count)
{
    S->Count = Count;
    S->Waiters.Head = 0;
    S->Waiters.Tail = 0;
}

int
SemWaitTimeout(SEMAPHORE *S, uint32_t Milliseconds)
{
    if (!Started || IrqDepth) {
        return S->Count > 0 ? (S->Count--, 1) : 0;
    }

    for (;;) {
        uint64_t Saved = IrqSave();

        if (S->Count > 0) {
            S->Count--;
            IrqRestore(Saved);
            return 1;
        }

        BlockCurrent(&S->Waiters, Milliseconds, "semaphore");

        int TimedOut = Current->TimedOut;

        IrqRestore(Saved);
        CheckKill();

        if (TimedOut) {
            uint64_t Again = IrqSave();
            int Got = 0;

            if (S->Count > 0) {
                S->Count--;
                Got = 1;
            }

            IrqRestore(Again);
            return Got;
        }
    }
}

void
SemWait(SEMAPHORE *S)
{
    SemWaitTimeout(S, 0);
}

void
SemPost(SEMAPHORE *S)
{
    uint64_t Saved = IrqSave();

    S->Count++;
    WakeOne(&S->Waiters);
    IrqRestore(Saved);
}

void
StorageLock(void)
{
    MutexLock(&StorageMutex);
}

void
StorageUnlock(void)
{
    MutexUnlock(&StorageMutex);
}
