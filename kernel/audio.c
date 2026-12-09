#include "audio.h"

static const AUDIO_OPS *Driver;

int
AudioRegister(const AUDIO_OPS *Ops)
{
    if (Driver) {
        return -1;
    }

    Driver = Ops;
    return 0;
}

int
AudioDriverLoaded(void)
{
    return Driver != 0;
}

int
AudioAvailable(void)
{
    return Driver && Driver->Ready && Driver->Ready();
}

const char *
AudioName(void)
{
    return Driver && Driver->Name ? Driver->Name : "none";
}

int
AudioStreamOpen(uint32_t SampleRate)
{
    if (!AudioAvailable()) {
        return AUDIO_ERR_UNAVAILABLE;
    }
    return Driver->StreamOpen(SampleRate);
}

void *
AudioStreamNextPage(void)
{
    return Driver ? Driver->StreamNextPage() : 0;
}

void
AudioStreamCommit(void)
{
    if (Driver) {
        Driver->StreamCommit();
    }
}

void
AudioStreamStart(void)
{
    if (Driver) {
        Driver->StreamStart();
    }
}

uint32_t
AudioStreamFilled(void)
{
    return Driver ? Driver->StreamFilled() : 0;
}

uint32_t
AudioStreamPlayed(void)
{
    return Driver ? Driver->StreamPlayed() : 0;
}

void
AudioStreamClose(void)
{
    if (Driver) {
        Driver->StreamClose();
    }
}

void
AudioStreamPause(void)
{
    if (Driver) {
        Driver->StreamPause();
    }
}

void
AudioStreamResume(void)
{
    if (Driver) {
        Driver->StreamResume();
    }
}

int
AudioSetVolume(int Percent, int Muted)
{
    return Driver ? Driver->SetVolume(Percent, Muted) : 0;
}

void
AudioPlayTestTone(void)
{
    if (AudioAvailable() && Driver->PlayTestTone) {
        Driver->PlayTestTone();
    }
}

void
AudioPrintStatus(void)
{
    if (Driver && Driver->PrintStatus) {
        Driver->PrintStatus();
    }
}
