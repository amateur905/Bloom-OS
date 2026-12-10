#include "kernel_api.h"
#include "hda.h"
#include "kenv.h"

const KERNEL_API *K;

static HDA_STATUS Status;

static int
Ready(void)
{
    return Status.StreamStarted;
}

static void
KeyValue(const char *Key, uint64_t Value)
{
    K->Print(Key);
    K->Print(": ");
    K->PrintUInt(Value);
}

static void
Gap(void)
{
    K->Print("  ");
}

static void
PrintStatus(void)
{
    KeyValue("codec", (uint64_t)Status.CodecFound);
    Gap();
    KeyValue("corb", Status.CorbEntriesUsed);
    Gap();
    KeyValue("rirb", Status.RirbEntriesUsed);
    K->PrintChar('\n');
    KeyValue("fgcount", Status.RootFgCount);
    Gap();
    KeyValue("fgstart", Status.FgStartNid);
    Gap();
    KeyValue("afg", (uint64_t)Status.AfgFound);
    K->Print("  fgtype: 0x");
    K->PrintHex(Status.LastFgTypeRaw, 1);
    K->PrintChar('\n');
    KeyValue("wp1", Status.WpAfterFirst);
    Gap();
    KeyValue("wp2", Status.WpBeforeSecond);
    Gap();
    KeyValue("corbwp", Status.CorbWpReadback);
    Gap();
    KeyValue("corbrp", Status.CorbRpAfterFirst);
    Gap();
    KeyValue("corbsts", Status.CorbSts);
    K->Print("  repeat: 0x");
    K->PrintHex(Status.RepeatSameCallRaw, 1);
    K->PrintChar('\n');
    KeyValue("widgets", Status.WidgetCount);
    Gap();
    KeyValue("dac", (uint64_t)Status.DacFound);
    Gap();
    KeyValue("pin", (uint64_t)Status.PinFound);
    Gap();
    KeyValue("path", (uint64_t)Status.PathLinked);
    Gap();
    KeyValue("stream", (uint64_t)Status.StreamStarted);
    K->PrintChar('\n');
}

static void
LogStatus(void)
{
    KLog("HDA: codec=");
    KLogUInt((uint64_t)Status.CodecFound);
    KLog(" corb=");
    KLogUInt(Status.CorbEntriesUsed);
    KLog(" rirb=");
    KLogUInt(Status.RirbEntriesUsed);
    KLog(" fgcount=");
    KLogUInt(Status.RootFgCount);
    KLog(" afg=");
    KLogUInt((uint64_t)Status.AfgFound);
    KLog(" widgets=");
    KLogUInt(Status.WidgetCount);
    KLog(" dac=");
    KLogUInt((uint64_t)Status.DacFound);
    KLog(" pin=");
    KLogUInt((uint64_t)Status.PinFound);
    KLog(" path=");
    KLogUInt((uint64_t)Status.PathLinked);
    KLog(" stream=");
    KLogUInt((uint64_t)Status.StreamStarted);
    KLog("\n");
}

static const AUDIO_OPS Ops = {
    "Intel HDA",
    Ready,
    HdaStreamOpen,
    HdaStreamNextPage,
    HdaStreamCommit,
    HdaStreamStart,
    HdaStreamFilled,
    HdaStreamPlayed,
    HdaStreamClose,
    HdaStreamPause,
    HdaStreamResume,
    HdaSetVolume,
    HdaPlayTestTone,
    PrintStatus,
};

int
module_init(const KERNEL_API *Api)
{
    K = Api;

    if (Api->Size < sizeof(KERNEL_API) || Api->Version < 2) {
        return BLM_INIT_API_TOO_OLD;
    }

    PCI_DEVICE_INFO Dev;

    if (!Api->PciFindByClass(0x04, 0x03, -1, 0, &Dev)) {
        KLog("HDA: no controller found\n");
        return BLM_INIT_NO_DEVICE;
    }

    KLog("HDA: controller ");
    KLogHex(Dev.VendorId, 4);
    KLog(":");
    KLogHex(Dev.DeviceId, 4);
    KLog(" at ");
    KLogUInt(Dev.Bus);
    KLog(":");
    KLogUInt(Dev.Device);
    KLog(".");
    KLogUInt(Dev.Function);
    KLog(", bar0 ");
    KLogHex(Dev.Bar0, 8);
    KLog(", pci command was ");
    KLogHex(Api->PciEnable(Dev.Bus, Dev.Device, Dev.Function), 4);
    KLog("\n");

    if (Dev.VendorId == 0x8086) {
        uint32_t Tcsel = Api->PciRead32(Dev.Bus, Dev.Device, Dev.Function, 0x44);
        uint32_t Devc = Api->PciRead32(Dev.Bus, Dev.Device, Dev.Function, 0x78);

        KLog("HDA: pci 0x44 was ");
        KLogHex(Tcsel, 8);
        KLog(", 0x78 was ");
        KLogHex(Devc, 8);
        KLog("\n");

        Api->PciWrite32(Dev.Bus, Dev.Device, Dev.Function, 0x44, Tcsel & ~0x07u);
        Api->PciWrite32(Dev.Bus, Dev.Device, Dev.Function, 0x78, Devc & 0x0000F7FFu);
    }

    Status = HdaInit((uint32_t)(Dev.Bar0 & 0xFFFFFFF0u));
    LogStatus();

    if (Api->RegisterAudio(&Ops) != 0) {
        KLog("HDA: another sound driver is already registered\n");
        return BLM_INIT_BUSY;
    }

    if (Status.StreamStarted) {
        HdaPlayTestTone();
    }

    return BLM_INIT_OK;
}
