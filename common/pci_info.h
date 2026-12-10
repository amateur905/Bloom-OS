#pragma once

#include <stdint.h>

typedef struct {
    uint8_t Bus;
    uint8_t Device;
    uint8_t Function;
    uint16_t VendorId;
    uint16_t DeviceId;
    uint8_t ClassCode;
    uint8_t SubClass;
    uint8_t ProgIf;
    uint64_t Bar0;
} PCI_DEVICE_INFO;
