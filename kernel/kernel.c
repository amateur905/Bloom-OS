#include <stdint.h>
#include "boot_info.h"
#include "logo.h"
#include "gfx.h"
#include "fbwc.h"
#include "console.h"
#include "shell.h"
#include "idt.h"
#include "sched.h"
#include "player.h"
#include "keyboard.h"
#include "mouse.h"
#include "pmm.h"
#include "heap.h"
#include "modules.h"
#include "modload.h"
#include "hotplug.h"
#include "pci.h"
#include "fs.h"
#include "part.h"
#include "blockdev.h"
#include "klog.h"
#include "power.h"

static void
DrawLogo(uint32_t OffsetX, uint32_t OffsetY)
{
    for (uint32_t y = 0; y < LOGO_HEIGHT; y++) {
        for (uint32_t x = 0; x < LOGO_WIDTH; x++) {
            uint32_t Pixel = BloomLogo[y * LOGO_WIDTH + x];
            uint8_t Alpha = (Pixel >> 24) & 0xFF;
            if (Alpha == 0) {
                continue;
            }
            PutPixel(OffsetX + x, OffsetY + y, Pixel & 0x00FFFFFF);
        }
    }
}

static int
StrLen(const char *s)
{
    int len = 0;
    while (s[len]) {
        len++;
    }
    return len;
}

static void
OutB(uint16_t port, uint8_t value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static uint8_t
InB(uint16_t port)
{
    uint8_t ret;
    __asm__ __volatile__("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void
PlayPhrase(const uint32_t *Freqs, const uint64_t *Durations, int Count)
{
    uint32_t Divisor = 1193180 / Freqs[0];

    OutB(0x43, 0xB6);
    OutB(0x42, (uint8_t)(Divisor & 0xFF));
    OutB(0x42, (uint8_t)((Divisor >> 8) & 0xFF));

    uint8_t Tmp = InB(0x61);
    OutB(0x61, Tmp | 0x03);

    for (int i = 0; i < Count; i++) {
        int Steps = 6;
        uint32_t StartFreq = Freqs[i];
        uint32_t EndFreq = (i + 1 < Count) ? Freqs[i + 1] : Freqs[i];
        uint64_t StepDuration = Durations[i] / Steps;

        for (int s = 0; s < Steps; s++) {
            uint32_t CurrentFreq = StartFreq + (EndFreq - StartFreq) * s / Steps;
            Divisor = 1193180 / CurrentFreq;
            OutB(0x42, (uint8_t)(Divisor & 0xFF));
            OutB(0x42, (uint8_t)((Divisor >> 8) & 0xFF));
            Sleep(StepDuration);
        }
    }

    Tmp = InB(0x61);
    OutB(0x61, Tmp & 0xFC);
}

static const uint32_t Group1Freqs[] = {220, 262, 330};
static const uint64_t Group1Durations[] = {350, 350, 450};

static const uint32_t Group2Freqs[] = {294, 349, 440};
static const uint64_t Group2Durations[] = {300, 300, 450};

static const uint32_t Group3Freqs[] = {392, 330};
static const uint64_t Group3Durations[] = {300, 300};

static const uint32_t Group4Freqs[] = {523};
static const uint64_t Group4Durations[] = {500};

static const uint32_t Group5Freqs[] = {440, 659, 880};
static const uint64_t Group5Durations[] = {250, 250, 900};

static void
PlayStartupChime(void)
{
    PlayPhrase(Group1Freqs, Group1Durations, 3);
    Sleep(150);

    PlayPhrase(Group2Freqs, Group2Durations, 3);
    Sleep(150);

    PlayPhrase(Group3Freqs, Group3Durations, 2);
    Sleep(200);

    PlayPhrase(Group4Freqs, Group4Durations, 1);
    Sleep(250);

    PlayPhrase(Group5Freqs, Group5Durations, 3);
}

void
kmain(BOOT_INFO *Info)
{
    GfxInit(Info);

    {
        uint64_t FbBytes = (uint64_t)Info->PixelsPerScanLine * Info->Height * 4;

        if (Info->FrameBufferSize > FbBytes) {
            FbBytes = Info->FrameBufferSize;
        }

        FbEnableWriteCombining(Info->FrameBufferBase, FbBytes);
    }

    FillScreen(0x00FF0000);

    InitIdt();
    FillScreen(0x00FF8000);
    InitKeyboard();
    FillScreen(0x00FFFF00);
    InitMouse();
    FillScreen(0x0000FF00);
    EnableInterrupts();
    InitPmm(Info);
    SchedInit();

    KLog("Bloom-OS boot log\n");
    KLog("PMM: pages free ");
    KLogUInt(GetFreePageCount());
    KLog(" / total ");
    KLogUInt(GetTotalPageCount());
    KLog("\n");

    HeapInit();
    GfxBackInit();

    ModulesInit(Info);
    ModLoadInit();

    PowerInit(Info->AcpiRsdp);

    FillScreen(0x000000FF);

    uint32_t BackgroundColor = 0x00000000;
    uint32_t TextColor = 0x00F0F0F0;

    FillScreen(BackgroundColor);

    const char *Message = "Welcome to Bloom-OS";
    int Len = StrLen(Message);
    uint32_t TextWidth = Len * FONT_WIDTH;
    uint32_t TextX = (ScreenWidth - TextWidth) / 2;
    uint32_t TextY = (ScreenHeight - FONT_HEIGHT) / 2;

    uint32_t Gap = 30;
    uint32_t LogoX = (ScreenWidth - LOGO_WIDTH) / 2;
    uint32_t LogoY = TextY - Gap - LOGO_HEIGHT;

    DrawLogo(LogoX, LogoY);

    DrawString(20, 10, "Free pages: ", TextColor);
    DrawUInt64(20 + 12 * FONT_WIDTH, 10, GetFreePageCount(), TextColor);
    DrawString(20 + 20 * FONT_WIDTH, 10, "/", TextColor);
    DrawUInt64(20 + 21 * FONT_WIDTH, 10, GetTotalPageCount(), TextColor);

    ModLoadDrivers();

    if (BlockDeviceCount() == 0) {
        KLog("Disk: no block device\n");
    }

    int Mounted = FsInit();

    DrawString(20, 50, "Block devices: ", TextColor);
    DrawUInt64(20 + 15 * FONT_WIDTH, 50, (uint64_t)BlockDeviceCount(), TextColor);
    DrawString(20, 70, "FAT32 volumes mounted: ", TextColor);
    DrawUInt64(20 + 23 * FONT_WIDTH, 70, (uint64_t)Mounted, TextColor);

    DrawString(20, 250, "Modules usable: ", TextColor);
    {
        int Usable = 0;
        for (int i = 0; i < ModuleCount(); i++) {
            if (ModuleUsable(ModuleAt(i))) {
                Usable++;
            }
        }
        DrawUInt64(20 + 16 * FONT_WIDTH, 250, (uint64_t)Usable, TextColor);
        DrawString(20 + 17 * FONT_WIDTH, 250, "/", TextColor);
        DrawUInt64(20 + 18 * FONT_WIDTH, 250, (uint64_t)ModuleCount(), TextColor);
    }

    PlayerServiceStart();

    PlayStartupChime();

    for (int i = 0; i < Len; i++) {
        DrawChar(TextX + i * FONT_WIDTH, TextY, Message[i], TextColor);
        Sleep(40);
    }

    Sleep(3000);
    ConsoleInit();
    ModLoadConsoleUp();
    HotplugInit();
    ShellRun();
}
