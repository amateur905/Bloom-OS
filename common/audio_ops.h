#pragma once

#include <stdint.h>

#define AUDIO_PAGE_BYTES        4096
#define AUDIO_PAGE_FRAMES       (AUDIO_PAGE_BYTES / 4)
#define AUDIO_ERR_UNAVAILABLE   (-1)
#define AUDIO_ERR_RATE          (-2)
#define AUDIO_ERR_MEMORY        (-3)

typedef struct {
    const char *Name;
    int         (*Ready)(void);
    int         (*StreamOpen)(uint32_t SampleRate);
    void       *(*StreamNextPage)(void);
    void        (*StreamCommit)(void);
    void        (*StreamStart)(void);
    uint32_t    (*StreamFilled)(void);
    uint32_t    (*StreamPlayed)(void);
    void        (*StreamClose)(void);
    void        (*StreamPause)(void);
    void        (*StreamResume)(void);
    int         (*SetVolume)(int Percent, int Muted);
    void        (*PlayTestTone)(void);
    void        (*PrintStatus)(void);
} AUDIO_OPS;
