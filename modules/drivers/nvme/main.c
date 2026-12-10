#include "kernel_api.h"
#include "nvme.h"
#include "kenv.h"

const KERNEL_API *K;

int
module_init(const KERNEL_API *Api)
{
    K = Api;

    if (Api->Size < sizeof(KERNEL_API) || Api->Version < 3) {
        return BLM_INIT_API_TOO_OLD;
    }

    PCI_DEVICE_INFO Dev;

    if (!Api->PciFindByClass(0x01, 0x08, 0x02, 0, &Dev)) {
        KLog("NVMe: not found\n");
        return BLM_INIT_NO_DEVICE;
    }

    KLogPci("NVMe", &Dev);
    KLog("NVMe: bar0 ");
    KLogHex(Dev.Bar0, 8);
    KLog(", pci command was ");
    KLogHex(Api->PciEnable(Dev.Bus, Dev.Device, Dev.Function), 4);
    KLog("\n");

    if (!NvmeInit(Dev.Bar0)) {
        KLog("NVMe: init failed, stage ");
        KLogUInt((uint64_t)NvmeDbgStage);
        KLog(", status ");
        KLogHex(NvmeDbgStatus, 1);
        KLog(", cap ");
        KLogHex(NvmeDbgCap, 1);
        KLog(", csts ");
        KLogHex(NvmeDbgCsts, 1);
        KLog("\n");
        return BLM_INIT_FAILED;
    }

    Api->BlockRegister("nvme0", NvmeReadSectors);
    KLog("NVMe: init ok\n");
    return BLM_INIT_OK;
}
