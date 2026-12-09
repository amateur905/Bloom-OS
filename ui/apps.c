#include <stdint.h>
#include "apps.h"
#include "wm.h"
#include "ui.h"
#include "editor.h"
#include "program.h"
#include "explorer.h"
#include "fs.h"
#include "sched.h"
#include "pmm.h"
#include "idt.h"

#define PATH_MAX_LEN 250

static int
HasExtension(const char *Path, const char *Ext)
{
    int n = UiStrLen(Path);
    int e = UiStrLen(Ext);

    if (n < e) {
        return 0;
    }

    for (int i = 0; i < e; i++) {
        char C = Path[n - e + i];

        if (C >= 'A' && C <= 'Z') {
            C = (char)(C + 32);
        }

        if (C != Ext[i]) {
            return 0;
        }
    }

    return 1;
}

static const char *
BaseOf(const char *Path)
{
    const char *Last = Path;

    for (const char *p = Path; *p; p++) {
        if (*p == '/' || *p == ':') {
            Last = p + 1;
        }
    }

    return Last;
}

static int
OpenByExtension(const char *Path)
{
    if (HasExtension(Path, ".bap")) {
        return ProgramSpawn(Path, BaseOf(Path), 0);
    }

    if (HasExtension(Path, ".bdr")) {
        return ProgramSpawn(Path, BaseOf(Path), 1);
    }

    return EditorSpawn(Path, 0);
}

static void
OpenDialogTask(void *Arg)
{
    (void)Arg;

    WINDOW *Win = WmCreate("Open or run", 520, 170);

    if (!Win) {
        return;
    }

    char Path[PATH_MAX_LEN + 6];
    char Note[96];
    int Len = 0;
    int Dirty = 1;

    Path[0] = 0;
    Note[0] = 0;

    if (FsHasCwd()) {
        UiStrCopy(Path, FsCwdVolume(), PATH_MAX_LEN);
        UiStrAppend(Path, ":", PATH_MAX_LEN);
        UiStrAppend(Path, FsCwdPath(), PATH_MAX_LEN);

        int n = UiStrLen(Path);

        if (n > 0 && Path[n - 1] != '/') {
            UiStrAppend(Path, "/", PATH_MAX_LEN);
        }
    }

    Len = UiStrLen(Path);

    for (;;) {
        if (Dirty) {
            GfxBegin();
            FillRect(0, 0, 520, 170, COL_BG);
            UiText(16, 14, "Open a file, or run a .BAP program or .BDR driver", COL_TEXT, 60);
            UiText(16, 36, "Path, for example usb0p1:/notes.txt", COL_DIM, 60);
            FillRect(16, 62, 488, 30, 0x00FFFFFF);
            FillRect(16, 62, 488, 1, COL_HOVER_EDGE);
            FillRect(16, 91, 488, 1, COL_HOVER_EDGE);
            FillRect(16, 62, 1, 30, COL_HOVER_EDGE);
            FillRect(503, 62, 1, 30, COL_HOVER_EDGE);

            int Fit = 58;
            int Start = Len > Fit ? Len - Fit : 0;

            UiText(24, 69, &Path[Start], COL_TEXT, Fit + 1);
            FillRect((uint32_t)(24 + (Len - Start) * FONT_WIDTH), 67, 2, 18, COL_ACCENT);

            if (Note[0]) {
                UiText(16, 100, Note, COL_ERROR, 60);
            }

            FillRect(300, 126, 96, 30, COL_ACCENT);
            UiText(300 + 28, 133, "Open", 0x00FFFFFF, 6);
            FillRect(408, 126, 96, 30, COL_BUTTON);
            UiText(408 + 20, 133, "Cancel", COL_TEXT, 8);
            GfxEnd();
            Dirty = 0;
        }

        WM_EVENT Ev;

        if (!WmWait(Win, &Ev, 0)) {
            continue;
        }

        int Submit = 0;
        int Cancel = 0;

        if (Ev.Type == WE_CLOSE) {
            Cancel = 1;
        } else if (Ev.Type == WE_KEY) {
            if (Ev.A == 27) {
                Cancel = 1;
            } else if (Ev.A == '\n') {
                Submit = 1;
            } else if (Ev.A == '\b') {
                if (Len > 0) {
                    Path[--Len] = 0;
                    Note[0] = 0;
                    Dirty = 1;
                }
            } else if (Ev.A >= 32 && Ev.A <= 126 && Len < PATH_MAX_LEN) {
                Path[Len++] = (char)Ev.A;
                Path[Len] = 0;
                Note[0] = 0;
                Dirty = 1;
            }
        } else if (Ev.Type == WE_MOUSE_DOWN && (Ev.C & 1)) {
            if (UiInside(Ev.A, Ev.B, 300, 126, 96, 30)) {
                Submit = 1;
            } else if (UiInside(Ev.A, Ev.B, 408, 126, 96, 30)) {
                Cancel = 1;
            }
        }

        if (Submit) {
            if (Len == 0) {
                UiStrCopy(Note, "Type a path first", (int)sizeof(Note));
                Dirty = 1;
            } else if (OpenByExtension(Path) == 0) {
                break;
            } else {
                UiStrCopy(Note, "Could not start the editor", (int)sizeof(Note));
                Dirty = 1;
            }
        }

        if (Cancel) {
            break;
        }
    }

    WmDestroy(Win);
}

void
AppOpenDialog(void)
{
    WmSpawn("open", OpenDialogTask, 0);
}

static void
Row(uint32_t Y, const char *Label, const char *Value)
{
    UiText(24, Y, Label, COL_DIM, 16);
    UiText(168, Y, Value, COL_TEXT, 24);
}

static void
SystemTask(void *Arg)
{
    (void)Arg;

    WINDOW *Win = WmCreate("System", 380, 210);

    if (!Win) {
        return;
    }

    for (;;) {
        char Text[48];
        char Num[24];

        GfxBegin();
        FillRect(0, 0, 380, 210, COL_BG);
        UiText(24, 18, "Bloom-OS", COL_ACCENT, 20);

        UiFormatTime((uint32_t)(TickCount / 1000), Text);
        Row(52, "Uptime", Text);

        UiUIntToText((uint64_t)TaskCount(), Text);
        Row(78, "Tasks", Text);

        UiUIntToText(GetFreePageCount() / 256, Text);
        UiStrAppend(Text, " MB free of ", (int)sizeof(Text));
        UiUIntToText(GetTotalPageCount() / 256, Num);
        UiStrAppend(Text, Num, (int)sizeof(Text));
        UiStrAppend(Text, " MB", (int)sizeof(Text));
        Row(104, "Memory", Text);

        UiUIntToText((uint64_t)WmWindowCount(), Text);
        Row(130, "Windows", Text);

        UiUIntToText((uint64_t)UiW, Text);
        UiStrAppend(Text, " x ", (int)sizeof(Text));
        UiUIntToText((uint64_t)UiH, Num);
        UiStrAppend(Text, Num, (int)sizeof(Text));
        Row(156, "Screen", Text);
        GfxEnd();

        WM_EVENT Ev;

        if (WmWait(Win, &Ev, 500) && Ev.Type == WE_CLOSE) {
            break;
        }
    }

    WmDestroy(Win);
}

void
AppSystemMonitor(void)
{
    WmSpawn("system", SystemTask, 0);
}

void
AppExplorer(void)
{
    if (ExplorerSpawn() != 0) {
        WmPostMessage("Explorer is already open");
    }
}
