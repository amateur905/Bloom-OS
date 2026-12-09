# 5. Multitasking

Bloom-OS runs **preemptive kernel threads on a single CPU**. The scheduler is in `kernel/sched.c` with the context switch in `kernel/switch.asm`. There are no processes with separate address spaces: a task is a function with its own stack, running in kernel mode.

## 5.1 Tasks

A task has an id, a name (up to 23 characters), a state, a priority, a 64 KiB stack and a few bookkeeping fields. At most 64 task slots exist (`TASK_MAX`), slot 0 being the idle task.

States: `UNUSED`, `READY`, `RUNNING`, `SLEEPING`, `BLOCKED`, `ZOMBIE`. The `ps` command prints `run`, `ready`, `sleep` and `wait` (blocked), with the reason (sleep, mutex, semaphore, join) in the last column.

Special tasks:

| Task | Id | Notes |
|------|----|-------|
| `idle` | 0 | Runs `sti; hlt` in a loop and frees the stacks of finished tasks. Lowest priority. Cannot be killed. |
| `shell` | 1 | The boot thread, which has no stack of its own allocated by the scheduler (it uses the boot stack). Cannot be killed. |
| `audio` | assigned | Real-time priority 20; feeds the sound controller. |
| `usbwatch` | assigned | Nice 5; watches USB ports (see [Hardware drivers](07-hardware-drivers.md)). |
| background jobs | assigned | Nice 5; started by `cp &`, `sum &`, `spin &`, `sleep &`. |
| window tasks | assigned | One per window or program, nice 0. |

Task ids are never reused while the system runs; a task that ended is a zombie until the idle task (or the next `TaskCreate`) frees its stack.

### Creating and ending tasks

`TaskCreate(name, entry, arg, nice, rtprio)` allocates a 16-page stack, fills a first frame so the task starts in a trampoline that calls the entry function and then `TaskExit`, and makes it ready. It returns the new id or -1 (not started, no memory, or no free slot). A task ends by returning from its entry, calling `TaskExit`, or being killed.

## 5.2 Scheduling policy

### Normal tasks: weighted fair scheduling

Normal tasks (real-time priority 0) are scheduled like Linux's CFS in simplified form:

- Each task has a **virtual runtime**. Every timer tick the running task's virtual runtime grows by `1048576 / weight`. The ready task with the **smallest virtual runtime** runs next.
- The **weight** comes from the nice value (-20 to 19) through the same table Linux uses: nice 0 has weight 1024, nice -20 has 88761, nice 19 has 15. A heavy task's clock runs slowly so it gets more CPU.
- A task gets a **time slice of 6 ticks** (6 ms). When it runs out, the scheduler is invoked again.
- **Sleeper bonus:** a task that becomes ready is not allowed to have a virtual runtime lower than the minimum of the others minus 4096. This gives a task coming back from sleep a short head start so the shell and the explorer stay responsive, without letting it starve others after a long sleep.
- **Wake-up preemption:** a woken task preempts the current one if its virtual runtime is lower by more than 3072.

### Real-time tasks

A task with real-time priority 1 to 99 always runs before any normal task. Among real-time tasks the highest priority wins; equal priorities share the CPU round-robin with a **10 tick slice**. A real-time task that never blocks will starve everything below it, so real-time priorities are meant for short, event-driven work like audio feeding.

`rt <pid> <0..99>` sets the priority (0 returns to normal), `nice <pid> <-20..19>` sets the nice value.

### Preemption

The timer interrupt (1000 Hz) calls `SchedTick`, which counts CPU time, wakes sleepers whose time has come, recalculates the per-second CPU share, and sets a flag when the slice is used up or a better task is ready. The actual switch happens in `SchedIrqTail` when the outermost interrupt returns, and only if preemption is not disabled (`PreemptDisable` and `PreemptEnable` nest) and no other interrupt is being handled.

## 5.3 Context switch

`SwitchContext(&OldRsp, NewRsp)` in `switch.asm` pushes the flags register and `rbx`, `rbp`, `r12` to `r15` on the old stack, stores `rsp`, loads the new `rsp`, pops the same registers and returns. Only callee-saved registers need saving because the switch is an ordinary function call from `Schedule`. The kernel is compiled without SSE, so there is no floating-point state to save.

A task preempted by an interrupt is switched from inside `IrqDispatchC`; the interrupt stub's saved registers stay on that task's stack, so the whole interrupt frame survives until the task runs again.

## 5.4 Synchronisation

| Primitive | Behaviour |
|-----------|-----------|
| `MUTEX` (`MutexLock`, `MutexTryLock`, `MutexUnlock`) | Recursive: the owner can lock again and must unlock the same number of times. Waiters queue in FIFO order. |
| `SEMAPHORE` (`SemWait`, `SemWaitTimeout`, `SemPost`) | Counting semaphore; the timeout version returns 1 if the semaphore was obtained and 0 on timeout. |
| `TaskSleep(ms)` / `Sleep(ms)` | Sleeps at least that many milliseconds; 0 yields. |
| `TaskJoin(id)` | Blocks until the task ends. |
| `PreemptDisable/Enable` | Defers task switches without disabling interrupts. |

Called from an interrupt handler, or before the scheduler has started, `MutexLock`, `MutexUnlock` and `TaskJoin` do nothing and `TaskSleep` busy-waits with `hlt`. Do not rely on mutexes inside interrupt handlers.

**Priority inheritance.** If a task wants a mutex owned by a lower-priority task, the owner temporarily runs at the waiter's priority until it releases its last lock. This prevents a real-time task from being delayed indefinitely by a normal task holding a lock.

**Global storage lock.** `StorageMutex` (`StorageLock`, `StorageUnlock`) protects the file system layer, the volume table and the partition table. USB scanning does not take this lock: the xHCI driver has its own lock around every single command and transfer, so a scan waits for one short operation at a time and the audio task can keep reading music from a disk meanwhile.

## 5.5 Killing tasks

`kill <pid>` calls `TaskKill`:

- A task holding **no mutex** is removed immediately: taken out of any wait queue, marked zombie, joiners woken.
- A task **holding a mutex** is marked with a pending kill and ends the next time it unlocks a mutex or reaches a scheduling point after releasing all locks. This is why file systems are never left half-updated by a kill.
- The idle task and the boot `shell` task cannot be killed.
- Whatever the killed task allocated on the heap, or any window or device it owned, is **not** cleaned up automatically. The desktop cleans up windows itself when it force-closes a program.

## 5.6 Stack safety

Every task's lowest 8 bytes hold a canary (`0xC0FFEE5AFEBABE`). On every task switch the scheduler checks the outgoing task's canary. If it is damaged the kernel logs `SCHED: stack overflow in task NAME` and turns the task into a zombie. `ps` shows `STACK`, the number of bytes at the bottom of the stack that are still zero, as a measure of headroom.

## 5.7 Per-task local slots

Each task has four pointer slots (`TaskLocalGet` and `TaskLocalSet`). The UI code uses them for per-task state:

| Slot | Use |
|------|-----|
| 0 | The drawing surface of the window the task paints into (see [Graphics and desktop](10-graphics-and-desktop.md)). |
| 1 | State of a windowed editor. |
| 2 | State of a windowed viewer. |
| 3 | Terminal of a program running in a window. |

## 5.8 Statistics and tools

- `ps` lists tasks with state, priority (`rt20` or the nice value), CPU share over the last second, total CPU time, free stack and wait reason.
- `spin [seconds] [nice]` burns CPU and reports how much work it got, which is how the fairness of the nice values can be checked: two `spin &` jobs with different nice values get CPU in proportion to their weights.
- `sleep <seconds>` waits, and with `&` runs in the background.

## 5.9 Limits

One CPU only, no multi-core start-up. At most 64 tasks. No user mode and no memory protection between tasks, so any task can corrupt any other.
