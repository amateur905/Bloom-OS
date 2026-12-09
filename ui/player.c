#include "player.h"
#include "wav.h"
#include "fs.h"
#include "audio.h"
#include "console.h"
#include "keyboard.h"
#include "idt.h"
#include "sched.h"

static void PlayerLock(void);
static void PlayerUnlock(void);

static FS_NODE PlayNode;
static WAV_INFO Info;
static PLAYER_INFO Public;
static uint8_t SourceBuffer[AUDIO_PAGE_FRAMES * 32];

static int LastError;
static int Finished;
static int Active;
static int Started;
static int ReadFailed;
static int Paused;
static int VolumePercent = 100;
static int MutedFlag;
static int HardwareVolume;
static uint32_t StateStamp;
static uint32_t TotalFrames;
static uint32_t FramesDone;
static uint32_t DataPages;

static void
ApplyVolume(void)
{
    HardwareVolume = AudioSetVolume(VolumePercent, MutedFlag);
    StateStamp++;
}

static void
SoftwareScale(int16_t *Samples, uint32_t Count)
{
    int Factor = MutedFlag ? 0 : VolumePercent;

    if (HardwareVolume || Factor >= 100) {
        return;
    }

    for (uint32_t i = 0; i < Count; i++) {
        Samples[i] = (int16_t)(((int32_t)Samples[i] * Factor) / 100);
    }
}

static int
PlayerStartImpl(const char *Path, const char **Error)
{
    const char *Dummy;

    if (Error == 0) {
        Error = &Dummy;
    }

    PlayerStop();
    LastError = PLAYER_ERR_NONE;
    Finished = 0;
    Paused = 0;

    int Status = FsResolve(Path, &PlayNode);

    if (Status != FS_OK) {
        *Error = FsErrorText(Status);
        LastError = PLAYER_ERR_FS;
        return 0;
    }

    if (PlayNode.IsDir) {
        *Error = "is a directory";
        LastError = PLAYER_ERR_DIR;
        return 0;
    }

    Status = WavParse(&PlayNode, &Info);

    if (Status != 1) {
        *Error = WavErrorText(Status);
        LastError = Status == WAV_ERR_NOTWAV ? PLAYER_ERR_NOTWAV :
                    Status == WAV_ERR_NODATA ? PLAYER_ERR_NODATA :
                    Status == WAV_ERR_READ ? PLAYER_ERR_READ : PLAYER_ERR_FORMAT;
        return 0;
    }

    Status = AudioStreamOpen(Info.SampleRate);

    if (Status == AUDIO_ERR_RATE) {
        *Error = "sample rate is not supported by the audio driver";
        LastError = PLAYER_ERR_RATE;
        return 0;
    }

    if (Status == AUDIO_ERR_MEMORY) {
        *Error = "not enough low memory for audio buffers";
        LastError = PLAYER_ERR_MEMORY;
        return 0;
    }

    if (Status != 1) {
        *Error = "audio output is not available, is a sound driver module loaded?";
        LastError = PLAYER_ERR_DEVICE;
        return 0;
    }

    ApplyVolume();

    TotalFrames = Info.DataBytes / Info.BlockAlign;
    FramesDone = 0;
    DataPages = 0;
    Started = 0;
    ReadFailed = 0;
    Active = 1;

    Public.SampleRate = Info.SampleRate;
    Public.BitsPerSample = Info.BitsPerSample;
    Public.Channels = Info.Channels;
    Public.TotalSeconds = TotalFrames / Info.SampleRate;

    PlayerPoll();
    return 1;
}

static void
PlayerPollImpl(void)
{
    if (!Active) {
        return;
    }

    void *Page;

    while (FramesDone < TotalFrames && !ReadFailed && (Page = AudioStreamNextPage()) != 0) {
        uint32_t Frames = TotalFrames - FramesDone;

        if (Frames > AUDIO_PAGE_FRAMES) {
            Frames = AUDIO_PAGE_FRAMES;
        }

        uint32_t Got = FsRead(&PlayNode, Info.DataOffset + FramesDone * Info.BlockAlign,
                              SourceBuffer, Frames * Info.BlockAlign);

        if (Got < Info.BlockAlign) {
            ReadFailed = 1;
            break;
        }

        Frames = Got / Info.BlockAlign;

        int16_t *Out = (int16_t *)Page;
        WavConvert(&Info, SourceBuffer, Frames, Out);
        SoftwareScale(Out, Frames * 2);

        for (uint32_t i = Frames * 2; i < AUDIO_PAGE_FRAMES * 2; i++) {
            Out[i] = 0;
        }

        AudioStreamCommit();
        FramesDone += Frames;
        DataPages++;

        if (!Started && !Paused && AudioStreamFilled() >= 16) {
            AudioStreamStart();
            Started = 1;
        }
    }

    int InputDone = FramesDone >= TotalFrames || ReadFailed;

    if (!Started && !Paused && DataPages > 0 && InputDone) {
        AudioStreamStart();
        Started = 1;
    }

    if (DataPages == 0 && InputDone) {
        Finished = 1;
        PlayerStop();
        return;
    }

    if (Started && !Paused && InputDone && AudioStreamPlayed() >= DataPages) {
        Finished = 1;
        PlayerStop();
    }
}

static void
PlayerStopImpl(void)
{
    if (!Active) {
        return;
    }

    AudioStreamClose();
    Active = 0;
    Started = 0;
    Paused = 0;
    StateStamp++;
}

static void
PlayerPauseImpl(void)
{
    if (!Active || Paused) {
        return;
    }

    if (Started) {
        AudioStreamPause();
    }

    Paused = 1;
    StateStamp++;
}

static void
PlayerResumeImpl(void)
{
    if (!Active || !Paused) {
        return;
    }

    Paused = 0;

    if (Started) {
        AudioStreamResume();
    }

    StateStamp++;
}

static void
PlayerSetVolumeImpl(int Percent)
{
    if (Percent < 0) {
        Percent = 0;
    }

    if (Percent > 100) {
        Percent = 100;
    }

    VolumePercent = Percent;

    if (Percent > 0) {
        MutedFlag = 0;
    }

    ApplyVolume();
}

static void
PlayerToggleMuteImpl(void)
{
    MutedFlag = !MutedFlag;

    if (!MutedFlag && VolumePercent == 0) {
        VolumePercent = 5;
    }

    ApplyVolume();
}

static int
PlayerTakeFinishedImpl(void)
{
    int Value = Finished;
    Finished = 0;
    return Value;
}

static int
PlayerLastErrorImpl(void)
{
    return LastError;
}

static int
PlayerActiveImpl(void)
{
    return Active;
}

static int
PlayerReadFailedImpl(void)
{
    return ReadFailed;
}

static uint32_t
PlayerElapsedSecondsImpl(void)
{
    if (!Active || !Started) {
        return 0;
    }

    uint64_t Frames = (uint64_t)AudioStreamPlayed() * AUDIO_PAGE_FRAMES;
    uint32_t Seconds = (uint32_t)(Frames / Info.SampleRate);

    return Seconds > Public.TotalSeconds ? Public.TotalSeconds : Seconds;
}

static const PLAYER_INFO *
PlayerGetInfoImpl(void)
{
    return &Public;
}

static void
PrintError(const char *Text)
{
    ConsoleLock();
    ConsoleSetAttr(CONSOLE_ATTR_ERROR);
    ConsolePrint(Text);
    ConsolePutChar('\n');
    ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
    ConsoleUnlock();
}

static void
PrintTime(uint32_t Seconds)
{
    ConsolePrintUInt(Seconds / 60);
    ConsolePutChar(':');
    if ((Seconds % 60) < 10) {
        ConsolePutChar('0');
    }
    ConsolePrintUInt(Seconds % 60);
}

int
PlayWavFile(const char *Path)
{
    const char *Error = "";

    if (!PlayerStart(Path, &Error)) {
        PrintError(Error);
        return 0;
    }

    const PLAYER_INFO *P = PlayerGetInfo();

    ConsoleLock();
    ConsolePrintUInt(P->SampleRate);
    ConsolePrint(" Hz, ");
    ConsolePrintUInt(P->BitsPerSample);
    ConsolePrint("-bit, ");
    ConsolePrintUInt(P->Channels);
    ConsolePrint(P->Channels == 1 ? " channel, " : " channels, ");
    PrintTime(P->TotalSeconds);
    ConsolePrint("\n");
    ConsolePrint("Playing in the background, type 'stop' to stop\n");
    ConsoleUnlock();
    return 1;
}

static MUTEX PlayerMutex;

static void
PlayerLock(void)
{
    MutexLock(&PlayerMutex);
}

static void
PlayerUnlock(void)
{
    MutexUnlock(&PlayerMutex);
}

static void
HandleMediaKey(int Action)
{
    switch (Action) {
    case MEDIA_VOLUME_UP:
        PlayerAdjustVolume(5);
        break;
    case MEDIA_VOLUME_DOWN:
        PlayerAdjustVolume(-5);
        break;
    case MEDIA_MUTE:
        PlayerToggleMute();
        break;
    case MEDIA_PLAY_PAUSE:
        PlayerTogglePause();
        break;
    case MEDIA_STOP:
        PlayerStop();
        break;
    default:
        break;
    }
}

static void
AudioTask(void *Arg)
{
    (void)Arg;

    for (;;) {
        int Action;

        while ((Action = KeyboardTakeMedia()) != MEDIA_NONE) {
            HandleMediaKey(Action);
        }

        if (PlayerActive()) {
            PlayerPoll();
            TaskSleep(4);
        } else {
            TaskSleep(40);
        }
    }
}

void
PlayerServiceStart(void)
{
    TaskCreate("audio", AudioTask, 0, 0, 20);
}

int
PlayerStart(const char *Path, const char **Error)
{
    PlayerLock();
    int Result = PlayerStartImpl(Path, Error);
    PlayerUnlock();
    return Result;
}

void
PlayerPoll(void)
{
    PlayerLock();
    PlayerPollImpl();
    PlayerUnlock();
}

void
PlayerStop(void)
{
    PlayerLock();
    PlayerStopImpl();
    PlayerUnlock();
}

int
PlayerTakeFinished(void)
{
    PlayerLock();
    int Result = PlayerTakeFinishedImpl();
    PlayerUnlock();
    return Result;
}

int
PlayerLastError(void)
{
    PlayerLock();
    int Result = PlayerLastErrorImpl();
    PlayerUnlock();
    return Result;
}

int
PlayerActive(void)
{
    PlayerLock();
    int Result = PlayerActiveImpl();
    PlayerUnlock();
    return Result;
}

int
PlayerReadFailed(void)
{
    PlayerLock();
    int Result = PlayerReadFailedImpl();
    PlayerUnlock();
    return Result;
}

uint32_t
PlayerElapsedSeconds(void)
{
    PlayerLock();
    uint32_t Result = PlayerElapsedSecondsImpl();
    PlayerUnlock();
    return Result;
}

const PLAYER_INFO *
PlayerGetInfo(void)
{
    PlayerLock();
    const PLAYER_INFO * Result = PlayerGetInfoImpl();
    PlayerUnlock();
    return Result;
}

void
PlayerPause(void)
{
    PlayerLock();
    PlayerPauseImpl();
    PlayerUnlock();
}

void
PlayerResume(void)
{
    PlayerLock();
    PlayerResumeImpl();
    PlayerUnlock();
}

void
PlayerTogglePause(void)
{
    PlayerLock();

    if (Paused) {
        PlayerResumeImpl();
    } else {
        PlayerPauseImpl();
    }

    PlayerUnlock();
}

int
PlayerPaused(void)
{
    PlayerLock();
    int Result = Active && Paused;
    PlayerUnlock();
    return Result;
}

void
PlayerSetVolume(int Percent)
{
    PlayerLock();
    PlayerSetVolumeImpl(Percent);
    PlayerUnlock();
}

void
PlayerAdjustVolume(int Delta)
{
    PlayerLock();

    if (MutedFlag && Delta < 0) {
        PlayerUnlock();
        return;
    }

    MutedFlag = 0;
    PlayerSetVolumeImpl(VolumePercent + Delta);

    PlayerUnlock();
}

void
PlayerToggleMute(void)
{
    PlayerLock();
    PlayerToggleMuteImpl();
    PlayerUnlock();
}

int
PlayerVolume(void)
{
    PlayerLock();
    int Result = VolumePercent;
    PlayerUnlock();
    return Result;
}

int
PlayerMuted(void)
{
    PlayerLock();
    int Result = MutedFlag;
    PlayerUnlock();
    return Result;
}

int
PlayerVolumeHardware(void)
{
    PlayerLock();
    int Result = HardwareVolume;
    PlayerUnlock();
    return Result;
}

uint32_t
PlayerStateStamp(void)
{
    PlayerLock();
    uint32_t Result = StateStamp;
    PlayerUnlock();
    return Result;
}
