#include "kernel_api.h"

static void
Number(char *Out, uint64_t Value)
{
    char Tmp[24];
    int n = 0;

    do {
        Tmp[n++] = (char)('0' + Value % 10);
        Value /= 10;
    } while (Value > 0 && n < 22);

    for (int i = 0; i < n; i++) {
        Out[i] = Tmp[n - 1 - i];
    }

    Out[n] = 0;
}

static void
Join(char *Out, const char *A, const char *B)
{
    int n = 0;

    while (*A) {
        Out[n++] = *A++;
    }

    while (*B) {
        Out[n++] = *B++;
    }

    Out[n] = 0;
}

int
program_main(const KERNEL_API *Api, int Argc, char **Argv)
{
    (void)Argc;
    (void)Argv;

    if (Api->Size < sizeof(KERNEL_API) || !Api->WinCreate) {
        Api->Print("This program needs kernel API 5 (windows)\n");
        return 2;
    }

    void *Win = Api->WinCreate("Window demo", 480, 300);

    if (!Win) {
        Api->Print("No desktop is running. Start it with the desktop command.\n");
        return 1;
    }

    int W = 0;
    int H = 0;
    uint32_t *Pix = Api->WinPixels(Win, &W, &H);
    uint32_t Frame = 0;
    uint32_t Clicks = 0;
    int LastKey = 0;
    int MouseX = -1;
    int MouseY = -1;
    int Running = 1;

    while (Running) {
        for (int y = 0; y < 80; y++) {
            for (int x = 0; x < W; x++) {
                uint32_t R = (uint32_t)((x * 255) / W);
                uint32_t G = (uint32_t)((y * 255) / 80);
                uint32_t B = (uint32_t)(((x + Frame * 3) % 256));

                Pix[y * W + x] = (R << 16) | (G << 8) | B;
            }
        }

        Api->WinFillRect(Win, 0, 80, W, H - 80, 0x00F3F4F7);
        Api->WinText(Win, 16, 96, "Bloom-OS window API demo", 0x002F74C0);

        char Text[64];
        char Num[24];

        Number(Num, Frame);
        Join(Text, "Frames: ", Num);
        Api->WinText(Win, 16, 128, Text, 0x00262A33);

        Number(Num, Clicks);
        Join(Text, "Clicks: ", Num);
        Api->WinText(Win, 16, 150, Text, 0x00262A33);

        Number(Num, (uint64_t)LastKey);
        Join(Text, "Last key code: ", Num);
        Api->WinText(Win, 16, 172, Text, 0x00262A33);

        Api->WinText(Win, 16, 214, "Click inside the window, press keys.", 0x006B7385);
        Api->WinText(Win, 16, 234, "Esc or the red button closes it.", 0x006B7385);

        if (MouseX >= 0) {
            Api->WinFillRect(Win, MouseX - 3, MouseY - 3, 7, 7, 0x00E5484D);
        }

        Api->WinPresent(Win, 0, 0, W, H);

        KAPI_EVENT Ev;

        if (Api->WinWait(Win, &Ev, 40)) {
            if (Ev.Type == KE_CLOSE) {
                Running = 0;
            } else if (Ev.Type == KE_KEY) {
                LastKey = Ev.A;

                if (Ev.A == 27) {
                    Running = 0;
                }
            } else if (Ev.Type == KE_MOUSE_DOWN) {
                Clicks++;
                MouseX = Ev.A;
                MouseY = Ev.B;
            }
        }

        Frame++;
    }

    Api->WinDestroy(Win);
    return 0;
}
