#pragma once

#include <stdint.h>
#include "audio_ops.h"

int AudioRegister(const AUDIO_OPS *Ops);
int AudioAvailable(void);
int AudioDriverLoaded(void);
const char *AudioName(void);
int AudioStreamOpen(uint32_t SampleRate);
void *AudioStreamNextPage(void);
void AudioStreamCommit(void);
void AudioStreamStart(void);
uint32_t AudioStreamFilled(void);
uint32_t AudioStreamPlayed(void);
void AudioStreamClose(void);
void AudioStreamPause(void);
void AudioStreamResume(void);
int AudioSetVolume(int Percent, int Muted);
void AudioPlayTestTone(void);
void AudioPrintStatus(void);
