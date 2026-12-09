#pragma once

#include <stdint.h>

#define TASK_MAX 64
#define TASK_NAME_MAX 24

#define TASK_UNUSED   0
#define TASK_READY    1
#define TASK_RUNNING  2
#define TASK_SLEEPING 3
#define TASK_BLOCKED  4
#define TASK_ZOMBIE   5

#define TASK_LOCAL_SLOTS 4

#define NICE_MIN (-20)
#define NICE_MAX 19

typedef void (*TASK_ENTRY)(void *Arg);

typedef struct TASK TASK;

typedef struct {
    TASK *Head;
    TASK *Tail;
} WAIT_QUEUE;

typedef struct {
    TASK *Owner;
    int Depth;
    WAIT_QUEUE Waiters;
} MUTEX;

typedef struct {
    int Count;
    WAIT_QUEUE Waiters;
} SEMAPHORE;

typedef struct {
    int Id;
    int State;
    int Nice;
    int RtPrio;
    uint32_t Permille;
    uint64_t CpuTicks;
    uint64_t StartTick;
    uint32_t StackFreeBytes;
    char Name[TASK_NAME_MAX];
    const char *WaitReason;
} TASK_INFO;

void SchedInit(void);
int SchedStarted(void);
void SchedTick(void);
void SchedIrqTail(void);
void SchedIrqEnter(void);

int TaskCreate(const char *Name, TASK_ENTRY Entry, void *Arg, int Nice, int RtPrio);
void TaskExit(void);
void TaskYield(void);
void TaskSleep(uint32_t Milliseconds);
int TaskKill(int Id);
int TaskJoin(int Id);
int TaskExists(int Id);
int TaskSetNice(int Id, int Nice);
int TaskSetRealtime(int Id, int RtPrio);
int TaskCurrentId(void);
void TaskSetName(const char *Name);
void *TaskLocalGet(int Slot);
void TaskLocalSet(int Slot, void *Value);
int TaskList(TASK_INFO *Out, int Max);
uint32_t TaskCount(void);

void PreemptDisable(void);
void PreemptEnable(void);

void MutexLock(MUTEX *M);
int MutexTryLock(MUTEX *M);
void MutexUnlock(MUTEX *M);

void SemInit(SEMAPHORE *S, int Count);
void SemWait(SEMAPHORE *S);
int SemWaitTimeout(SEMAPHORE *S, uint32_t Milliseconds);
void SemPost(SEMAPHORE *S);

extern MUTEX StorageMutex;
void StorageLock(void);
void StorageUnlock(void);
