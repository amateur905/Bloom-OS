#pragma once

#include <stdint.h>

#define HOTPLUG_TEXT 100

void HotplugInit(void);
int HotplugTake(char *Out, int Max, uint64_t *Tick);
