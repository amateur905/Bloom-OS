#pragma once

#include <stdint.h>
#include "kernel_api.h"

extern const KERNEL_API *K __attribute__((visibility("hidden")));

static inline void
KLog(const char *Text)
{
    K->Log(Text);
}

static inline void
KLogUInt(uint64_t Value)
{
    K->LogUInt(Value);
}

static inline void
KLogHex(uint64_t Value, int MinDigits)
{
    K->LogHex(Value, MinDigits);
}

static inline void
Sleep(uint64_t Milliseconds)
{
    K->SleepMs((uint32_t)Milliseconds);
}

static inline void *
AllocPage(void)
{
    return K->AllocPage();
}

static inline void *
AllocPageBelow4G(void)
{
    return K->AllocPageBelow4G();
}

static inline void
FreePage(void *Page)
{
    K->FreePage(Page);
}

static inline void
KLogPci(const char *Tag, const PCI_DEVICE_INFO *Dev)
{
    KLog(Tag);
    KLog(": found at ");
    KLogHex(Dev->Bus, 2);
    KLog(":");
    KLogHex(Dev->Device, 2);
    KLog(".");
    KLogUInt(Dev->Function);
    KLog(" id ");
    KLogHex(Dev->VendorId, 4);
    KLog(":");
    KLogHex(Dev->DeviceId, 4);
    KLog("\n");
}
