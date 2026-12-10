#include "kernel_api.h"
#include "ahci.h"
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

    if (!Api->PciFindByClass(0x01, 0x06, 0x01, 0, &Dev)) {
        KLog("AHCI: not found\n");
        return BLM_INIT_NO_DEVICE;
    }

    uint32_t Abar = Api->PciRead32(Dev.Bus, Dev.Device, Dev.Function, 0x24) & 0xFFFFFFF0u;

    KLogPci("AHCI", &Dev);
    KLog("AHCI: abar ");
    KLogHex(Abar, 8);
    KLog(", pci command was ");
    KLogHex(Api->PciEnable(Dev.Bus, Dev.Device, Dev.Function), 4);
    KLog("\n");

    if (!AhciInit(Abar)) {
        KLog("AHCI: init failed\n");
        return BLM_INIT_FAILED;
    }

    Api->BlockRegister("sata0", AhciReadSectors);
    KLog("AHCI: init ok\n");
    return BLM_INIT_OK;
}
