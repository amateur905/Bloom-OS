#include <stdint.h>
#include "hotplug.h"
#include "sched.h"
#include "idt.h"
#include "xhci.h"
#include "usbmsc.h"
#include "blockdev.h"
#include "fs.h"
#include "klog.h"

#define QUEUE_MAX 8
#define POLL_MS 400
#define DEBOUNCE_MS 300
#define RETRY_MS 4000
#define MAX_AUTO_TRIES 3
#define MAX_TRACKED 64
#define MAX_NAMES 3

typedef struct {
    char Text[HOTPLUG_TEXT];
    uint64_t Tick;
} HOTPLUG_EVENT;

static HOTPLUG_EVENT Queue[QUEUE_MAX];
static int QueueHead;
static int QueueTail;
static MUTEX QueueMutex;

static void
Post(const char *Text)
{
    MutexLock(&QueueMutex);

    int Next = (QueueTail + 1) % QUEUE_MAX;

    if (Next == QueueHead) {
        QueueHead = (QueueHead + 1) % QUEUE_MAX;
    }

    int i = 0;

    while (Text[i] && i < HOTPLUG_TEXT - 1) {
        Queue[QueueTail].Text[i] = Text[i];
        i++;
    }

    Queue[QueueTail].Text[i] = 0;
    Queue[QueueTail].Tick = TickCount;
    QueueTail = Next;

    MutexUnlock(&QueueMutex);
}

int
HotplugTake(char *Out, int Max, uint64_t *Tick)
{
    MutexLock(&QueueMutex);

    if (QueueHead == QueueTail) {
        MutexUnlock(&QueueMutex);
        return 0;
    }

    int i = 0;

    while (Queue[QueueHead].Text[i] && i < Max - 1) {
        Out[i] = Queue[QueueHead].Text[i];
        i++;
    }

    Out[i] = 0;

    if (Tick) {
        *Tick = Queue[QueueHead].Tick;
    }

    QueueHead = (QueueHead + 1) % QUEUE_MAX;
    MutexUnlock(&QueueMutex);
    return 1;
}

static int
AppendText(char *Out, int Pos, const char *Text)
{
    while (*Text && Pos < HOTPLUG_TEXT - 1) {
        Out[Pos++] = *Text++;
    }

    Out[Pos] = 0;
    return Pos;
}

static int
AppendUInt(char *Out, int Pos, uint64_t Value)
{
    char Digits[21];
    int N = 20;
    Digits[N] = 0;

    if (Value == 0) {
        Digits[--N] = '0';
    } else {
        while (Value > 0) {
            Digits[--N] = (char)('0' + Value % 10);
            Value /= 10;
        }
    }

    return AppendText(Out, Pos, &Digits[N]);
}

static int
AppendSize(char *Out, int Pos, uint64_t Sectors512)
{
    uint64_t Bytes = Sectors512 * 512;

    if (Bytes >= (1ULL << 30)) {
        Pos = AppendUInt(Out, Pos, (Bytes + (1ULL << 29)) >> 30);
        return AppendText(Out, Pos, " GB");
    }

    Pos = AppendUInt(Out, Pos, (Bytes + (1ULL << 19)) >> 20);
    return AppendText(Out, Pos, " MB");
}

static int
IsUsbName(const char *Name)
{
    return Name[0] == 'u' && Name[1] == 's' && Name[2] == 'b';
}

static void
AnnounceNew(int Device)
{
    char Text[HOTPLUG_TEXT];
    int Pos = 0;

    Pos = AppendText(Text, Pos, "USB ");
    Pos = AppendText(Text, Pos, BlockDeviceName(Device));
    Pos = AppendText(Text, Pos, " connected: ");
    Pos = AppendSize(Text, Pos, BlockSize512(Device));

    int Names = 0;

    for (int v = 0; v < FsVolumeCount(); v++) {
        if (FsVolumeDevice(v) != Device) {
            continue;
        }

        if (Names == 0) {
            Pos = AppendText(Text, Pos, ", ");
        } else {
            Pos = AppendText(Text, Pos, " ");
        }

        if (Names == MAX_NAMES) {
            Pos = AppendText(Text, Pos, "...");
            Names++;
            break;
        }

        Pos = AppendText(Text, Pos, FsVolumeName(v));
        Names++;
    }

    if (Names == 0) {
        AppendText(Text, Pos, ", no readable volumes");
    }

    Post(Text);
}

static void
ScanNow(void)
{
    int Before[MAX_TRACKED];
    int PreCount = BlockDeviceCount();

    if (PreCount > MAX_TRACKED) {
        PreCount = MAX_TRACKED;
    }

    for (int i = 0; i < PreCount; i++) {
        Before[i] = IsUsbName(BlockDeviceName(i)) && BlockIsOnline(i);
    }

    int New[32];
    int Removed = 0;
    int Count = UsbScan(New, 32, &Removed);

    if (Count < 0) {
        return;
    }

    for (int i = 0; i < Count; i++) {
        FsMountDevice(New[i]);
        AnnounceNew(New[i]);
    }

    for (int i = 0; i < PreCount; i++) {
        if (Before[i] && !BlockIsOnline(i)) {
            char Text[HOTPLUG_TEXT];
            int Pos = AppendText(Text, 0, "USB ");
            Pos = AppendText(Text, Pos, BlockDeviceName(i));
            AppendText(Text, Pos, " removed");
            Post(Text);
        }
    }

    if (FsRecoverCwd()) {
        char Text[HOTPLUG_TEXT];
        int Pos = 0;

        if (FsHasCwd()) {
            Pos = AppendText(Text, Pos, "Current folder moved to ");
            Pos = AppendText(Text, Pos, FsCwdVolume());
            AppendText(Text, Pos, ":/");
        } else {
            AppendText(Text, Pos, "No volumes left");
        }

        Post(Text);
    }

    KLog("HOTPLUG: scan done, ");
    KLogUInt((uint64_t)Count);
    KLog(" new, ");
    KLogUInt((uint64_t)Removed);
    KLog(" removed\n");
}

static void
WatchTask(void *Arg)
{
    (void)Arg;

    uint64_t LastMask = 0;
    int IgnoreChanged = 0;
    int Tries = 0;
    uint64_t NextTry = 0;

    TaskSleep(1500);

    for (;;) {
        uint64_t Mask;
        int Changed;
        int Pending;
        int State = XhciPortState(&Mask, &Changed, &Pending);
        int Need = 0;

        if (State == 0) {
            Need = 1;
        } else if (State < 0) {
            TaskExit();
        } else if (Mask != LastMask || (Changed && !IgnoreChanged)) {
            TaskSleep(DEBOUNCE_MS);

            uint64_t Mask2;
            int Changed2;
            int Pending2;

            XhciPortState(&Mask2, &Changed2, &Pending2);

            if (Mask2 == Mask) {
                if (Mask != LastMask) {
                    IgnoreChanged = 0;
                    Tries = 0;
                }

                Need = 1;
            }
        } else if (Pending && Tries < MAX_AUTO_TRIES && TickCount >= NextTry) {
            Need = 1;
        }

        if (Need) {
            ScanNow();

            if (XhciPortState(&LastMask, &Changed, &Pending) > 0) {
                IgnoreChanged = Changed;

                if (Pending) {
                    Tries++;
                    NextTry = TickCount + (uint64_t)RETRY_MS * (uint64_t)Tries;
                } else {
                    Tries = 0;
                }
            }
        }

        TaskSleep(POLL_MS);
    }
}

void
HotplugInit(void)
{
    QueueHead = 0;
    QueueTail = 0;
    TaskCreate("usbwatch", WatchTask, 0, 5, 0);
}
