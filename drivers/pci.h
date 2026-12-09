#pragma once

#include <stdint.h>
#include "pci_info.h"

int PciFindByClass(uint8_t ClassCode, uint8_t SubClass, int ProgIf, int Skip, PCI_DEVICE_INFO *Out);

uint16_t PciEnableDevice(uint8_t Bus, uint8_t Device, uint8_t Function);
uint32_t PciConfigRead32(uint8_t Bus, uint8_t Device, uint8_t Function, uint8_t Offset);
void PciConfigWrite32(uint8_t Bus, uint8_t Device, uint8_t Function, uint8_t Offset, uint32_t Value);
