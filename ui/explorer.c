#include <stdint.h>
#include "explorer.h"
#include "ui.h"
#include "errors.h"
#include "viewer.h"
#include "editor.h"
#include "launch.h"
#include "wav.h"
#include "console.h"
#include "keyboard.h"
#include "fs.h"
#include "player.h"
#include "idt.h"
#include "hotplug.h"
#include "sched.h"
#include "klog.h"
#include "wm.h"
#include "heap.h"
#include "program.h"
#include "viewer.h"
#include "editor.h"

#define MAX_ENTRIES   1024
#define NAME_STORED   256
#define ROW_H         22
#define TITLE_H       28
#define PATH_H        32
#define HEAD_H        22
#define NOW_H         28
#define HINT_H        28
#define SIDE_W        200
#define SIDE_HEAD_H   26
#define SIDE_ROW_H    28
#define SCROLL_W      10
#define FULL_MAX      (FS_PATH_MAX + FAT_NAME_MAX + 40)

#define KIND_DIR  0
#define KIND_WAV  1
#define KIND_TEXT 2
#define KIND_FILE 3
#define KIND_PROG 4
#define KIND_DRV  5

#define SORT_NAME 0
#define SORT_SIZE 1
#define SORT_TYPE 2

#define MSG_INFO  0
#define MSG_ERROR 1
#define MSG_WARN  2

#define DF_PATH   0x01
#define DF_SIDE   0x02
#define DF_LIST   0x04
#define DF_NOW    0x08
#define DF_HINT   0x10
#define DF_MENU   0x20
#define DF_ALL    0x1F

#define MENU_W        176
#define MENU_ROW      28
#define MENU_MAX      10

#define CTRL_A 0x01
#define CTRL_C 0x03
#define CTRL_E 0x05
#define CTRL_V 0x16
#define CTRL_D 0x04
#define CTRL_N 0x0E
#define CTRL_P 0x10
#define CTRL_R 0x12
#define CTRL_S 0x13
#define CTRL_X 0x18

typedef struct {
    char Name[NAME_STORED];
    uint32_t Size;
    uint8_t Kind;
    uint8_t Usable;
    uint8_t Hidden;
} ENTRY;

static uint32_t ExW;
static uint32_t ExH;
static int ExMX;
static int ExMY;
static WINDOW *ExWin;
static volatile int ExplorerOpen;

static ENTRY Entries[MAX_ENTRIES];
static uint16_t Order[MAX_ENTRIES];
static int EntryCount;
static int Truncated;

static int Volume;
static char Dir[FS_PATH_MAX];
static FS_NODE DirNode;

static int SortMode;
static int ShowHidden;
static int Autoplay;

static int Selected;
static int Scroll;
static int RowDirtyA;
static int RowDirtyB;
static uint32_t Flags;

static char Message[220];
static int MessageKind;
static uint64_t MessageUntil;

static char PlayingFull[FULL_MAX];
static char PlayingDir[FS_PATH_MAX];
static char PlayingName[FAT_NAME_MAX];
static int PlayingVolume;
static int PlayingShown;
static uint32_t ShownSecond;
static uint32_t ShownStamp;
static int ShownVolume;
static int ShownMuted;

static int Visible;
static uint32_t ListY;
static uint32_t ListH;
static uint32_t SideTop;

static int MenuOpen;
static int MenuX;
static int MenuY;
static int MenuHover;
static int MenuCount;
static int MenuIds[MENU_MAX];

#define MI_NEWFILE   0
#define MI_NEWFOLDER 1
#define MI_PASTE     2
#define MI_OPEN      3
#define MI_RENAME    4
#define MI_DELETE    5
#define MI_COPY      6
#define MI_CUT       7
#define MI_EDIT      8

static int ClipActive;
static int ClipCut;
static char ClipFull[FULL_MAX];
static char ClipName[FAT_NAME_MAX];

static int ConfirmKind;
static char ConfirmName[FAT_NAME_MAX];

static uint8_t AutoWritable[64];

static int InputActive;
static int InputKind;
static int InputLen;
static char InputBuf[FAT_NAME_MAX];
static char InputNote[96];

static uint64_t LastClickTick;
static int LastClickItem;

static const char *const TextExtensions[] = {
    "txt", "md", "log", "ini", "cfg", "conf", "c", "h", "cpp", "hpp", "asm", "s", "py", "js",
    "json", "xml", "csv", "html", "htm", "css", "sh", "bat", "cmd", "yml", "yaml", "toml",
    "rs", "go", "java", "lua", "tex", "ld", "mk", "makefile", "license", "readme",
};

static const char *
ExtensionOf(const char *Name)
{
    const char *Dot = 0;

    for (const char *p = Name; *p; p++) {
        if (*p == '.') {
            Dot = p + 1;
        }
    }

    return Dot ? Dot : "";
}

static int
ExtIs(const char *Name, const char *Ext)
{
    return UiCompareNames(ExtensionOf(Name), Ext) == 0;
}

static int
ClassifyFile(const char *Name)
{
    if (ExtIs(Name, "wav")) {
        return KIND_WAV;
    }

    if (ExtIs(Name, "bap")) {
        return KIND_PROG;
    }

    if (ExtIs(Name, "bdr")) {
        return KIND_DRV;
    }

    for (unsigned i = 0; i < sizeof(TextExtensions) / sizeof(TextExtensions[0]); i++) {
        if (ExtIs(Name, TextExtensions[i]) || UiCompareNames(Name, TextExtensions[i]) == 0) {
            return KIND_TEXT;
        }
    }

    return KIND_FILE;
}

static int
AtRoot(void)
{
    return Dir[0] == '/' && Dir[1] == 0;
}

static int
ItemCount(void)
{
    return EntryCount + (AtRoot() ? 0 : 1);
}

static const ENTRY *
ItemEntry(int Index)
{
    int Shift = AtRoot() ? 0 : 1;

    if (Index < Shift || Index - Shift >= EntryCount) {
        return 0;
    }

    return &Entries[Order[Index - Shift]];
}

static void
SetMessage(const char *Text, int Kind)
{
    UiStrCopy(Message, Text, (int)sizeof(Message));
    MessageKind = Kind;
    MessageUntil = TickCount + (Kind == MSG_INFO ? 5000 : 7000);
    Flags |= DF_HINT;
}

static void
SetError(int Code, const char *Detail)
{
    char Text[220];

    ErrorFormat(Code, Detail, Text, (int)sizeof(Text));
    ErrorLog("explorer", Code, Detail);
    SetMessage(Text, ErrorIsWarning(Code) ? MSG_WARN : MSG_ERROR);
}

static void
BuildFull(char *Out, const char *Name)
{
    UiStrCopy(Out, FsVolumeName(Volume), FULL_MAX);
    UiStrAppend(Out, ":", FULL_MAX);
    UiStrAppend(Out, Dir, FULL_MAX);

    if (!AtRoot()) {
        UiStrAppend(Out, "/", FULL_MAX);
    }

    UiStrAppend(Out, Name, FULL_MAX);
}

static void
DirJoin(const char *Name)
{
    if (!AtRoot()) {
        UiStrAppend(Dir, "/", FS_PATH_MAX);
    }
    UiStrAppend(Dir, Name, FS_PATH_MAX);
}

static void
DirUp(char *Last, int Max)
{
    int n = UiStrLen(Dir);
    int Cut = n;

    while (Cut > 0 && Dir[Cut - 1] != '/') {
        Cut--;
    }

    UiStrCopy(Last, &Dir[Cut], Max);

    if (Cut <= 1) {
        Dir[0] = '/';
        Dir[1] = 0;
    } else {
        Dir[Cut - 1] = 0;
    }
}

static int
ListCallback(const FAT_ENTRY *E, void *Context)
{
    (void)Context;

    int Hidden = (E->Attr & (FAT_ATTR_HIDDEN | FAT_ATTR_SYSTEM)) != 0;

    if (Hidden && !ShowHidden) {
        return 0;
    }

    if (EntryCount >= MAX_ENTRIES) {
        Truncated = 1;
        return 1;
    }

    ENTRY *Dst = &Entries[EntryCount];

    Dst->Usable = UiStrLen(E->Name) < NAME_STORED;
    UiStrCopy(Dst->Name, E->Name, NAME_STORED);
    Dst->Size = E->Size;
    Dst->Hidden = (uint8_t)Hidden;
    Dst->Kind = (E->Attr & FAT_ATTR_DIRECTORY) ? KIND_DIR : (uint8_t)ClassifyFile(E->Name);

    EntryCount++;
    return 0;
}

static int
EntryLess(int a, int b)
{
    const ENTRY *A = &Entries[a];
    const ENTRY *B = &Entries[b];
    int AD = A->Kind == KIND_DIR;
    int BD = B->Kind == KIND_DIR;

    if (AD != BD) {
        return AD;
    }

    if (!AD && SortMode == SORT_SIZE && A->Size != B->Size) {
        return A->Size > B->Size;
    }

    if (!AD && SortMode == SORT_TYPE) {
        int Cmp = UiCompareNames(ExtensionOf(A->Name), ExtensionOf(B->Name));

        if (Cmp != 0) {
            return Cmp < 0;
        }
    }

    return UiCompareNames(A->Name, B->Name) < 0;
}

static void
SortEntries(void)
{
    for (int i = 0; i < EntryCount; i++) {
        Order[i] = (uint16_t)i;
    }

    for (int Gap = EntryCount / 2; Gap > 0; Gap /= 2) {
        for (int i = Gap; i < EntryCount; i++) {
            uint16_t Tmp = Order[i];
            int j = i;
            while (j >= Gap && EntryLess(Tmp, Order[j - Gap])) {
                Order[j] = Order[j - Gap];
                j -= Gap;
            }
            Order[j] = Tmp;
        }
    }
}

static void
ClampScroll(void)
{
    int Count = ItemCount();
    int MaxScroll = Count > Visible ? Count - Visible : 0;

    if (Selected < 0 || (Count > 0 && Selected >= Count)) {
        SetError(E_INTERNAL_SEL, "selection index out of range");
        Selected = Count > 0 ? Count - 1 : 0;
        if (Selected < 0) {
            Selected = 0;
        }
    }

    if (Scroll > MaxScroll) {
        Scroll = MaxScroll;
    }
    if (Scroll < 0) {
        Scroll = 0;
    }
    if (Selected < Scroll) {
        Scroll = Selected;
    }
    if (Selected >= Scroll + Visible) {
        Scroll = Selected - Visible + 1;
    }
}

static int
FindItemByName(const char *Name)
{
    for (int i = 0; i < ItemCount(); i++) {
        const ENTRY *E = ItemEntry(i);
        if (E && UiStrEqual(E->Name, Name)) {
            return i;
        }
    }

    return -1;
}

static int
OnlineVolumeCount(void)
{
    int Count = 0;

    for (int i = 0; i < FsVolumeCount(); i++) {
        if (FsVolumeOnline(i)) {
            Count++;
        }
    }

    return Count;
}

static int
OnlineVolumeAt(int Row)
{
    int Seen = 0;

    for (int i = 0; i < FsVolumeCount(); i++) {
        if (!FsVolumeOnline(i)) {
            continue;
        }

        if (Seen == Row) {
            return i;
        }

        Seen++;
    }

    return -1;
}

static int
NextOnlineVolume(int From)
{
    int Total = FsVolumeCount();

    for (int step = 1; step <= Total; step++) {
        int Candidate = (From + step) % Total;

        if (FsVolumeOnline(Candidate)) {
            return Candidate;
        }
    }

    return -1;
}

static int
LoadDir(const char *Focus)
{
    char Input[FULL_MAX];

    EntryCount = 0;
    Truncated = 0;
    Selected = 0;
    Scroll = 0;
    Flags |= DF_ALL;
    RowDirtyA = -1;
    RowDirtyB = -1;

    if (OnlineVolumeCount() == 0) {
        SetError(E_NO_VOLUMES, "");
        return 0;
    }

    UiStrCopy(Input, FsVolumeName(Volume), FULL_MAX);
    UiStrAppend(Input, ":", FULL_MAX);
    UiStrAppend(Input, Dir, FULL_MAX);

    int Status = FsResolve(Input, &DirNode);

    if (Status == FS_OK && !DirNode.IsDir) {
        Status = FS_ERR_NOTDIR;
    }

    if (Status == FS_OK) {
        Status = FsList(&DirNode, ListCallback, 0);
    }

    SortEntries();

    if (Focus && Focus[0]) {
        int Found = FindItemByName(Focus);
        if (Found >= 0) {
            Selected = Found;
        }
    } else if (!AtRoot() && ItemCount() > 1) {
        Selected = 1;
    }

    ClampScroll();

    if (Status != FS_OK) {
        SetError(E_FOLDER_READ, FsErrorText(Status));
        return 0;
    }

    if (Truncated) {
        SetError(E_FOLDER_LARGE, "");
    }

    return 1;
}

static void
Select(int Index)
{
    int Count = ItemCount();

    if (Count == 0) {
        return;
    }

    if (Index < 0) {
        Index = 0;
    }
    if (Index >= Count) {
        Index = Count - 1;
    }

    if (Index == Selected) {
        return;
    }

    int OldScroll = Scroll;
    int Old = Selected;

    Selected = Index;
    ClampScroll();

    if (Scroll != OldScroll) {
        Flags |= DF_LIST;
    } else {
        RowDirtyA = Old;
        RowDirtyB = Selected;
    }
}

static void
SwitchVolume(int Index)
{
    if (Index < 0 || Index >= FsVolumeCount() || !FsVolumeOnline(Index)) {
        return;
    }

    Volume = Index;
    Dir[0] = '/';
    Dir[1] = 0;
    LoadDir(0);
}

static void
GoUp(void)
{
    char Last[FAT_NAME_MAX];

    if (AtRoot()) {
        return;
    }

    DirUp(Last, FAT_NAME_MAX);
    LoadDir(Last);
}

static int
PlayerCodeToError(int PlayerCode)
{
    switch (PlayerCode) {
    case PLAYER_ERR_FS:
    case PLAYER_ERR_DIR:
        return E_FILE_OPEN;
    case PLAYER_ERR_NOTWAV:
        return E_AUDIO_NOTWAV;
    case PLAYER_ERR_RATE:
        return E_AUDIO_RATE;
    case PLAYER_ERR_MEMORY:
        return E_AUDIO_MEMORY;
    case PLAYER_ERR_DEVICE:
        return E_AUDIO_DEVICE;
    case PLAYER_ERR_READ:
        return E_AUDIO_READ;
    default:
        return E_AUDIO_FORMAT;
    }
}

static int
StartPlay(const ENTRY *E)
{
    char Full[FULL_MAX];
    const char *Error = "";

    if (!E->Usable) {
        SetError(E_NAME_LONG, E->Name);
        return 0;
    }

    BuildFull(Full, E->Name);

    if (!PlayerStart(Full, &Error)) {
        SetError(PlayerCodeToError(PlayerLastError()), E->Name);
        return 0;
    }

    UiStrCopy(PlayingFull, Full, FULL_MAX);
    UiStrCopy(PlayingDir, Dir, FS_PATH_MAX);
    UiStrCopy(PlayingName, E->Name, FAT_NAME_MAX);
    PlayingVolume = Volume;
    PlayingShown = 1;
    Flags |= DF_LIST | DF_NOW;
    return 1;
}

static void
OpenViewer(const ENTRY *E)
{
    char Full[FULL_MAX];

    if (!E->Usable) {
        SetError(E_NAME_LONG, E->Name);
        return;
    }

    BuildFull(Full, E->Name);

    if (ExWin) {
        if (ViewerSpawn(Full, E->Name) != 0) {
            SetMessage("Could not start the viewer", MSG_ERROR);
        }

        return;
    }

    int Code = ViewerRun(Full, E->Name);

    GfxFillScreenDeferred(COL_BG);
    Flags |= DF_ALL;

    if (Code != 0) {
        SetError(Code, ViewerDetail()[0] ? ViewerDetail() : E->Name);
    }
}

static int EnsureWritable(char *Detail, int Max);

static void
OpenEditor(const ENTRY *E)
{
    char Full[FULL_MAX];
    char Detail[96];
    char Name[FAT_NAME_MAX];

    if (!E || E->Kind == KIND_DIR) {
        return;
    }

    if (!E->Usable) {
        SetError(E_NAME_LONG, E->Name);
        return;
    }

    int Guard = EnsureWritable(Detail, (int)sizeof(Detail));

    if (Guard != 0) {
        SetError(Guard, Detail);
        return;
    }

    UiStrCopy(Name, E->Name, FAT_NAME_MAX);
    BuildFull(Full, Name);

    if (ExWin) {
        if (EditorSpawn(Full, Name) != 0) {
            SetMessage("Could not start the editor", MSG_ERROR);
        }

        return;
    }

    int Code = EditorRun(Full, Name);

    GfxFillScreenDeferred(COL_BG);
    Flags |= DF_ALL;

    if (Code != 0) {
        SetError(Code, EditorDetail()[0] ? EditorDetail() : Name);
        return;
    }

    LoadDir(Name);
}

static void
OpenModule(const ENTRY *E)
{
    char Full[FULL_MAX];

    if (!E->Usable) {
        SetError(E_NAME_LONG, E->Name);
        return;
    }

    BuildFull(Full, E->Name);

    if (ExWin) {
        if (ProgramSpawn(Full, E->Name, E->Kind == KIND_DRV) != 0) {
            SetMessage("Could not start the program", MSG_ERROR);
        }

        return;
    }

    UiCursorHide();
    UiCursorOff();

    int Loaded = LaunchModule(Full, E->Name, E->Kind == KIND_DRV);

    GfxFillScreenDeferred(COL_BG);
    Flags |= DF_ALL;

    if (Loaded) {
        LoadDir(0);
    }
}

static void
Activate(int Index)
{
    const ENTRY *E = ItemEntry(Index);

    if (!E) {
        GoUp();
        return;
    }

    if (E->Kind == KIND_DIR) {
        if (!E->Usable) {
            SetError(E_NAME_LONG, E->Name);
            return;
        }

        char Saved[FS_PATH_MAX];
        UiStrCopy(Saved, Dir, FS_PATH_MAX);
        DirJoin(E->Name);

        if (UiStrLen(Dir) >= FS_PATH_MAX - 2) {
            UiStrCopy(Dir, Saved, FS_PATH_MAX);
            SetError(E_PATH_LONG, E->Name);
            return;
        }

        if (!LoadDir(0)) {
            UiStrCopy(Dir, Saved, FS_PATH_MAX);
            LoadDir(0);
        }
        return;
    }

    if (E->Kind == KIND_WAV) {
        StartPlay(E);
        return;
    }

    if (E->Kind == KIND_PROG || E->Kind == KIND_DRV) {
        OpenModule(E);
        return;
    }

    OpenViewer(E);
}

static void
ShowInfo(void)
{
    const ENTRY *E = ItemEntry(Selected);
    char Text[220];
    char Num[24];

    if (!E) {
        SetMessage("Parent folder", MSG_INFO);
        return;
    }

    UiStrCopy(Text, E->Name, (int)sizeof(Text));

    if (E->Kind == KIND_DIR) {
        UiStrAppend(Text, ": folder", (int)sizeof(Text));
        SetMessage(Text, MSG_INFO);
        return;
    }

    UiStrAppend(Text, ": ", (int)sizeof(Text));
    UiUIntToText(E->Size, Num);
    UiStrAppend(Text, Num, (int)sizeof(Text));
    UiStrAppend(Text, " bytes", (int)sizeof(Text));

    if (E->Kind == KIND_WAV) {
        char Full[FULL_MAX];
        FS_NODE Node;
        WAV_INFO Info;

        BuildFull(Full, E->Name);

        if (FsResolve(Full, &Node) != FS_OK) {
            SetError(E_INFO_FAILED, E->Name);
            return;
        }

        int Status = WavParse(&Node, &Info);

        if (Status != 1) {
            SetError(Status == WAV_ERR_NOTWAV ? E_AUDIO_NOTWAV : E_AUDIO_FORMAT, E->Name);
            return;
        }

        UiStrAppend(Text, ", WAV ", (int)sizeof(Text));
        UiUIntToText(Info.SampleRate, Num);
        UiStrAppend(Text, Num, (int)sizeof(Text));
        UiStrAppend(Text, " Hz ", (int)sizeof(Text));
        UiUIntToText(Info.BitsPerSample, Num);
        UiStrAppend(Text, Num, (int)sizeof(Text));
        UiStrAppend(Text, "-bit ", (int)sizeof(Text));
        UiUIntToText(Info.Channels, Num);
        UiStrAppend(Text, Num, (int)sizeof(Text));
        UiStrAppend(Text, Info.Channels == 1 ? " channel, " : " channels, ", (int)sizeof(Text));
        UiFormatTime(Info.DataBytes / Info.BlockAlign / Info.SampleRate, Num);
        UiStrAppend(Text, Num, (int)sizeof(Text));
    } else {
        UiStrAppend(Text, E->Kind == KIND_TEXT ? ", text file" : (E->Kind == KIND_PROG ? ", program" : (E->Kind == KIND_DRV ? ", driver" : ", file")), (int)sizeof(Text));
    }

    SetMessage(Text, MSG_INFO);
}

static void
JumpToLetter(char Ch)
{
    int Count = ItemCount();
    char Wanted = UiLower(Ch);

    for (int Step = 1; Step <= Count; Step++) {
        int Index = (Selected + Step) % Count;
        const ENTRY *E = ItemEntry(Index);

        if (E && UiLower(E->Name[0]) == Wanted) {
            Select(Index);
            return;
        }
    }
}

static void
Refresh(void)
{
    char Focus[FAT_NAME_MAX];
    const ENTRY *E = ItemEntry(Selected);

    Focus[0] = 0;

    if (E) {
        UiStrCopy(Focus, E->Name, FAT_NAME_MAX);
    }

    LoadDir(Focus);
}

static void
CycleSort(void)
{
    char Focus[FAT_NAME_MAX];
    const ENTRY *E = ItemEntry(Selected);

    Focus[0] = 0;

    if (E) {
        UiStrCopy(Focus, E->Name, FAT_NAME_MAX);
    }

    SortMode = (SortMode + 1) % 3;
    SortEntries();

    int Found = Focus[0] ? FindItemByName(Focus) : -1;
    Selected = Found >= 0 ? Found : 0;
    Scroll = 0;
    ClampScroll();
    Flags |= DF_PATH | DF_LIST;
}

static void
AdvanceTrack(void)
{
    if (PlayingVolume != Volume || !UiStrEqual(PlayingDir, Dir)) {
        return;
    }

    int Current = FindItemByName(PlayingName);

    if (Current < 0) {
        return;
    }

    for (int i = Current + 1; i < ItemCount(); i++) {
        const ENTRY *E = ItemEntry(i);

        if (E && E->Kind == KIND_WAV) {
            Select(i);
            StartPlay(E);
            return;
        }
    }

    SetMessage("Autoplay: end of folder", MSG_INFO);
}

static int
CreateBlocked(char *Detail, int Max)
{
    Detail[0] = 0;

    if (OnlineVolumeCount() == 0) {
        return E_NO_VOLUMES;
    }

    if (!FsVolumeSupportsWrite(Volume)) {
        UiStrCopy(Detail, "this file system cannot be written", Max);
        return E_CREATE_UNSUPP;
    }

    if (FsVolumeWritable(Volume)) {
        return 0;
    }

    int Protection = FsVolumeProtection(Volume);

    if (Protection == FS_PROTECT_INTERNAL) {
        UiStrCopy(Detail, "only USB storage can be written", Max);
        return E_CREATE_UNSUPP;
    }

    if (Protection != FS_PROTECT_NONE && FsProtectEnabled()) {
        UiStrCopy(Detail, "the boot volume is protected, in the shell run: protect off", Max);
        return E_CREATE_READONLY;
    }

    return 0;
}

static int
EnsureWritable(char *Detail, int Max)
{
    int Code = CreateBlocked(Detail, Max);

    if (Code != 0 || FsVolumeWritable(Volume)) {
        return Code;
    }

    int Status = FsSetWritable(Volume, 1);

    if (Status != FS_OK) {
        UiStrCopy(Detail, FsErrorText(Status), Max);
        return E_CREATE_READONLY;
    }

    if (Volume < 64) {
        AutoWritable[Volume] = 1;
    }

    Flags |= DF_SIDE;
    return 0;
}

static void
RestoreReadOnly(void)
{
    for (int i = 0; i < 64 && i < FsVolumeCount(); i++) {
        if (AutoWritable[i]) {
            AutoWritable[i] = 0;

            if (FsVolumeOnline(i) && FsVolumeWritable(i) && FsSetWritable(i, 0) != FS_OK) {
                ErrorLog("explorer", E_CREATE_FAILED, "could not flush data to the device");
            }
        }
    }
}

static int
MenuHeight(void)
{
    return MenuCount * MENU_ROW + 4;
}

static int
MenuItemAt(int X, int Y)
{
    if (!MenuOpen) {
        return -1;
    }

    if (!UiInside(X, Y, (uint32_t)MenuX + 2, (uint32_t)MenuY + 2, MENU_W - 4, (uint32_t)MenuCount * MENU_ROW)) {
        return -1;
    }

    return (Y - MenuY - 2) / MENU_ROW;
}

static void
CloseMenu(void)
{
    if (MenuOpen) {
        MenuOpen = 0;
        Flags |= DF_LIST;
    }
}

static void
OpenMenu(int OnItem)
{
    CloseMenu();

    MenuCount = 0;

    if (OnItem) {
        MenuIds[MenuCount++] = MI_OPEN;

        {
            const ENTRY *Sel = ItemEntry(Selected);

            if (Sel && Sel->Kind != KIND_DIR) {
                MenuIds[MenuCount++] = MI_EDIT;
            }
        }

        MenuIds[MenuCount++] = MI_COPY;
        MenuIds[MenuCount++] = MI_CUT;
        MenuIds[MenuCount++] = MI_RENAME;
        MenuIds[MenuCount++] = MI_DELETE;
    } else {
        MenuIds[MenuCount++] = MI_NEWFILE;
        MenuIds[MenuCount++] = MI_NEWFOLDER;
    }

    if (ClipActive) {
        MenuIds[MenuCount++] = MI_PASTE;
    }

    MenuX = ExMX;
    MenuY = ExMY;

    if (MenuX + MENU_W > (int)(ExW - SCROLL_W)) {
        MenuX = (int)(ExW - SCROLL_W) - MENU_W;
    }
    if (MenuX < SIDE_W) {
        MenuX = SIDE_W;
    }
    if (MenuY + MenuHeight() > (int)(ListY + ListH)) {
        MenuY = (int)(ListY + ListH) - MenuHeight();
    }
    if (MenuY < (int)ListY) {
        MenuY = (int)ListY;
    }

    MenuOpen = 1;
    MenuHover = MenuItemAt(ExMX, ExMY);
    Flags |= DF_MENU;
}

static void
BeginCreate(int Kind)
{
    char Detail[96];
    int Code = EnsureWritable(Detail, (int)sizeof(Detail));

    if (Code != 0) {
        SetError(Code, Detail);
        return;
    }

    InputActive = 1;
    InputKind = Kind;
    InputLen = 0;
    InputBuf[0] = 0;
    InputNote[0] = 0;
    Message[0] = 0;
    Flags |= DF_HINT;
}

static void
CancelInput(void)
{
    InputActive = 0;
    InputNote[0] = 0;
    Flags |= DF_HINT;
}

static void
CommitCreate(void)
{
    FS_NODE Made;
    char Done[220];

    if (InputLen == 0) {
        UiStrCopy(InputNote, "name is empty", (int)sizeof(InputNote));
        Flags |= DF_HINT;
        return;
    }

    for (int i = 0; i < InputLen; i++) {
        if (InputBuf[i] == '/' || InputBuf[i] == '\\') {
            UiStrCopy(InputNote, "name cannot contain / or \\", (int)sizeof(InputNote));
            Flags |= DF_HINT;
            return;
        }
    }

    int Status = FsCreateIn(&DirNode, InputBuf, InputKind == 1, &Made);

    if (Status == FS_ERR_EXISTS || Status == FS_ERR_NAME) {
        UiStrCopy(InputNote, FsErrorText(Status), (int)sizeof(InputNote));
        ErrorLog("explorer", E_CREATE_FAILED, FsErrorText(Status));
        Flags |= DF_HINT;
        return;
    }

    char Created[FAT_NAME_MAX];
    UiStrCopy(Created, InputBuf, FAT_NAME_MAX);
    CancelInput();

    if (Status != FS_OK) {
        SetError(E_CREATE_FAILED, FsErrorText(Status));
        return;
    }

    LoadDir(Created);

    UiStrCopy(Done, InputKind == 1 ? "Folder created: " : "File created: ", (int)sizeof(Done));
    UiStrAppend(Done, Created, (int)sizeof(Done));
    SetMessage(Done, MSG_INFO);
}

#define OP_DEPTH 12
#define COPY_CHUNK 32768

static uint8_t CopyBuf[COPY_CHUNK];

typedef struct {
    int Want;
    int Seen;
    int Found;
    FAT_ENTRY Entry;
} NTH_CHILD;

static int
NthChildCb(const FAT_ENTRY *E, void *Ctx)
{
    NTH_CHILD *N = (NTH_CHILD *)Ctx;

    if (E->Name[0] == '.' && (E->Name[1] == 0 || (E->Name[1] == '.' && E->Name[2] == 0))) {
        return 0;
    }

    if (N->Seen == N->Want) {
        N->Entry = *E;
        N->Found = 1;
        return 1;
    }

    N->Seen++;
    return 0;
}

static void
ChildNode(const FS_NODE *Parent, const FAT_ENTRY *E, FS_NODE *Out)
{
    int Pos = 0;

    Out->Volume = Parent->Volume;
    Out->IsDir = (E->Attr & FAT_ATTR_DIRECTORY) != 0;
    Out->Entry = *E;

    for (int i = 0; Parent->Path[i] && Pos < FS_PATH_MAX - 2; i++) {
        Out->Path[Pos++] = Parent->Path[i];
    }

    if (Pos == 0 || Out->Path[Pos - 1] != '/') {
        Out->Path[Pos++] = '/';
    }

    for (int i = 0; E->Name[i] && Pos < FS_PATH_MAX - 1; i++) {
        Out->Path[Pos++] = E->Name[i];
    }

    Out->Path[Pos] = 0;
}

static int
RemoveTree(const FS_NODE *Node, int Depth)
{
    if (Node->IsDir) {
        if (Depth >= OP_DEPTH) {
            return FS_ERR_INVALID;
        }

        for (;;) {
            NTH_CHILD N;
            N.Want = 0;
            N.Seen = 0;
            N.Found = 0;

            int St = FsList(Node, NthChildCb, &N);

            if (St != FS_OK) {
                return St;
            }

            if (!N.Found) {
                break;
            }

            FS_NODE Child;
            ChildNode(Node, &N.Entry, &Child);

            St = RemoveTree(&Child, Depth + 1);

            if (St != FS_OK) {
                return St;
            }
        }
    }

    return FsRemove(Node);
}

static int
CopyNode(const FS_NODE *Src, const FS_NODE *DstDir, const char *Name, int Depth)
{
    FS_NODE Made;
    int St = FsCreateIn(DstDir, Name, Src->IsDir, &Made);

    if (St != FS_OK) {
        return St;
    }

    if (Src->IsDir) {
        if (Depth >= OP_DEPTH) {
            return FS_ERR_INVALID;
        }

        for (int K = 0;; K++) {
            NTH_CHILD N;
            N.Want = K;
            N.Seen = 0;
            N.Found = 0;

            St = FsList(Src, NthChildCb, &N);

            if (St != FS_OK) {
                return St;
            }

            if (!N.Found) {
                break;
            }

            FS_NODE Child;
            ChildNode(Src, &N.Entry, &Child);

            St = CopyNode(&Child, &Made, N.Entry.Name, Depth + 1);

            if (St != FS_OK) {
                return St;
            }
        }

        return FS_OK;
    }

    uint32_t Offset = 0;

    while (Offset < Src->Entry.Size) {
        uint32_t Want = Src->Entry.Size - Offset;

        if (Want > COPY_CHUNK) {
            Want = COPY_CHUNK;
        }

        uint32_t Got = FsRead(Src, Offset, CopyBuf, Want);

        if (Got == 0) {
            FsRemove(&Made);
            return FS_ERR_IO;
        }

        uint32_t Put = FsWrite(&Made, Offset, CopyBuf, Got);

        if (Put != Got) {
            int Err = FsLastWriteError();
            FsRemove(&Made);
            return Err == FS_OK ? FS_ERR_IO : Err;
        }

        Offset += Got;
    }

    return FS_OK;
}

static int
NameBad(const char *Name)
{
    for (int i = 0; Name[i]; i++) {
        if (Name[i] == '/' || Name[i] == '\\') {
            return 1;
        }
    }

    return 0;
}

static void
DoCopy(int Cut)
{
    const ENTRY *E = ItemEntry(Selected);

    if (!E) {
        return;
    }

    ClipActive = 1;
    ClipCut = Cut;
    BuildFull(ClipFull, E->Name);
    UiStrCopy(ClipName, E->Name, FAT_NAME_MAX);

    char Text[FAT_NAME_MAX + 40];
    UiStrCopy(Text, Cut ? "Cut: " : "Copied: ", (int)sizeof(Text));
    UiStrAppend(Text, E->Name, (int)sizeof(Text));
    UiStrAppend(Text, "  (open the destination and press Ctrl+V)", (int)sizeof(Text));
    SetMessage(Text, MSG_INFO);
}

static void
BeginConfirm(int Kind, const char *Name)
{
    ConfirmKind = Kind;
    UiStrCopy(ConfirmName, Name, FAT_NAME_MAX);
    Message[0] = 0;
    Flags |= DF_HINT;
}

static void
CancelConfirm(void)
{
    ConfirmKind = 0;
    Flags |= DF_HINT;
}

static void
BeginDelete(void)
{
    const ENTRY *E = ItemEntry(Selected);
    char Detail[96];

    if (!E) {
        return;
    }

    int Code = EnsureWritable(Detail, (int)sizeof(Detail));

    if (Code != 0) {
        SetError(Code, Detail);
        return;
    }

    BeginConfirm(1, E->Name);
}

static void
DoDelete(void)
{
    char Full[FULL_MAX];
    FS_NODE Node;
    char Name[FAT_NAME_MAX];

    UiStrCopy(Name, ConfirmName, FAT_NAME_MAX);
    BuildFull(Full, Name);

    int Status = FsResolve(Full, &Node);

    if (Status == FS_OK) {
        Status = RemoveTree(&Node, 0);
    }

    int Old = Selected;

    LoadDir(0);
    Select(Old);

    if (Status != FS_OK) {
        SetError(E_CREATE_FAILED, FsErrorText(Status));
        return;
    }

    char Done[FAT_NAME_MAX + 16];
    UiStrCopy(Done, "Deleted: ", (int)sizeof(Done));
    UiStrAppend(Done, Name, (int)sizeof(Done));
    SetMessage(Done, MSG_INFO);
}

static void
BeginRename(void)
{
    const ENTRY *E = ItemEntry(Selected);
    char Detail[96];

    if (!E) {
        return;
    }

    int Code = EnsureWritable(Detail, (int)sizeof(Detail));

    if (Code != 0) {
        SetError(Code, Detail);
        return;
    }

    InputActive = 1;
    InputKind = 2;
    UiStrCopy(InputBuf, E->Name, FAT_NAME_MAX);
    InputLen = UiStrLen(InputBuf);
    InputNote[0] = 0;
    UiStrCopy(ConfirmName, E->Name, FAT_NAME_MAX);
    Message[0] = 0;
    Flags |= DF_HINT;
}

static void
CommitRename(void)
{
    if (InputLen == 0) {
        UiStrCopy(InputNote, "name is empty", (int)sizeof(InputNote));
        Flags |= DF_HINT;
        return;
    }

    if (NameBad(InputBuf)) {
        UiStrCopy(InputNote, "name cannot contain / or \\", (int)sizeof(InputNote));
        Flags |= DF_HINT;
        return;
    }

    if (UiStrEqual(InputBuf, ConfirmName)) {
        CancelInput();
        return;
    }

    char Full[FULL_MAX];
    FS_NODE Node;
    FS_NODE Out;

    BuildFull(Full, ConfirmName);

    int Status = FsResolve(Full, &Node);

    if (Status == FS_OK) {
        Status = FsRename(&Node, &DirNode, InputBuf, &Out);
    }

    if (Status == FS_ERR_EXISTS || Status == FS_ERR_NAME) {
        UiStrCopy(InputNote, FsErrorText(Status), (int)sizeof(InputNote));
        Flags |= DF_HINT;
        return;
    }

    char Renamed[FAT_NAME_MAX];
    UiStrCopy(Renamed, InputBuf, FAT_NAME_MAX);
    CancelInput();

    if (Status != FS_OK) {
        SetError(E_CREATE_FAILED, FsErrorText(Status));
        return;
    }

    LoadDir(Renamed);

    char Done[FAT_NAME_MAX + 16];
    UiStrCopy(Done, "Renamed: ", (int)sizeof(Done));
    UiStrAppend(Done, Renamed, (int)sizeof(Done));
    SetMessage(Done, MSG_INFO);
}

static int
NoCaseEqual(const char *A, const char *B)
{
    int i = 0;

    while (A[i] && B[i]) {
        if (UiLower(A[i]) != UiLower(B[i])) {
            return 0;
        }
        i++;
    }

    return A[i] == B[i];
}

static int
PathStarts(const char *Text, const char *Prefix)
{
    int i = 0;

    while (Prefix[i]) {
        if (UiLower(Text[i]) != UiLower(Prefix[i])) {
            return 0;
        }
        i++;
    }

    return Text[i] == 0 || Text[i] == '/';
}

static void
DoPaste(int Overwrite)
{
    char Detail[96];
    char Full[FULL_MAX];
    char Target[FAT_NAME_MAX];
    FS_NODE Src;
    FS_NODE Exist;
    FS_NODE Made;

    if (!ClipActive) {
        SetMessage("Nothing to paste: copy or cut something first", MSG_WARN);
        return;
    }

    int Code = EnsureWritable(Detail, (int)sizeof(Detail));

    if (Code != 0) {
        SetError(Code, Detail);
        return;
    }

    int Status = FsResolve(ClipFull, &Src);

    if (Status != FS_OK) {
        ClipActive = 0;
        SetError(E_CREATE_FAILED, "the copied item no longer exists");
        return;
    }

    UiStrCopy(Target, ClipName, FAT_NAME_MAX);
    BuildFull(Full, Target);

    int SameSpot = NoCaseEqual(Full, ClipFull);

    if (Src.IsDir) {
        char DirFull[FULL_MAX];

        UiStrCopy(DirFull, FsVolumeName(Volume), FULL_MAX);
        UiStrAppend(DirFull, ":", FULL_MAX);
        UiStrAppend(DirFull, Dir, FULL_MAX);

        if (PathStarts(DirFull, ClipFull)) {
            SetError(E_CREATE_FAILED, "cannot put a folder into itself");
            return;
        }
    }

    if (SameSpot) {
        if (ClipCut) {
            SetMessage("Already in this folder", MSG_INFO);
            return;
        }

        UiStrCopy(Target, "Copy of ", FAT_NAME_MAX);
        UiStrAppend(Target, ClipName, FAT_NAME_MAX);
        BuildFull(Full, Target);
    }

    int Exists = FsResolve(Full, &Exist) == FS_OK;

    if (Exists) {
        if (Exist.IsDir || Src.IsDir || SameSpot) {
            SetError(E_CREATE_FAILED, "an item with this name already exists");
            return;
        }

        if (!Overwrite) {
            BeginConfirm(2, Target);
            return;
        }

        Status = FsRemove(&Exist);

        if (Status != FS_OK) {
            SetError(E_CREATE_FAILED, FsErrorText(Status));
            return;
        }
    }

    SetMessage("Working...", MSG_INFO);

    if (ClipCut && Src.Volume == DirNode.Volume) {
        Status = FsRename(&Src, &DirNode, Target, &Made);
    } else {
        Status = CopyNode(&Src, &DirNode, Target, 0);

        if (Status == FS_OK && ClipCut) {
            Status = RemoveTree(&Src, 0);
        }
    }

    if (Status == FS_OK && ClipCut) {
        ClipActive = 0;
    }

    LoadDir(Target);

    if (Status != FS_OK) {
        SetError(E_CREATE_FAILED, FsErrorText(Status));
        return;
    }

    char Done[FAT_NAME_MAX + 24];
    UiStrCopy(Done, ClipCut ? "Moved: " : "Pasted: ", (int)sizeof(Done));
    UiStrAppend(Done, Target, (int)sizeof(Done));
    SetMessage(Done, MSG_INFO);
}

static void
HandleConfirmKey(int Key)
{
    int Kind = ConfirmKind;

    CancelConfirm();

    if (Key != '\n' && Key != 'y' && Key != 'Y') {
        return;
    }

    if (Kind == 1) {
        DoDelete();
    } else if (Kind == 2) {
        DoPaste(1);
    }
}

static void
MenuAction(int Id)
{
    switch (Id) {
    case MI_NEWFILE:
        BeginCreate(0);
        break;
    case MI_NEWFOLDER:
        BeginCreate(1);
        break;
    case MI_PASTE:
        DoPaste(0);
        break;
    case MI_OPEN:
        Activate(Selected);
        break;
    case MI_EDIT:
        OpenEditor(ItemEntry(Selected));
        break;
    case MI_RENAME:
        BeginRename();
        break;
    case MI_DELETE:
        BeginDelete();
        break;
    case MI_COPY:
        DoCopy(0);
        break;
    default:
        DoCopy(1);
        break;
    }
}


static void
HandleInputKey(int Key)
{
    if (Key == 27) {
        CancelInput();
        return;
    }

    if (Key == '\n') {
        if (InputKind == 2) {
            CommitRename();
        } else {
            CommitCreate();
        }
        return;
    }

    if (Key == '\b') {
        if (InputLen > 0) {
            InputLen--;
            InputBuf[InputLen] = 0;
        }
        InputNote[0] = 0;
        Flags |= DF_HINT;
        return;
    }

    if (Key >= 32 && Key <= 126 && InputLen < FAT_NAME_MAX - 1) {
        InputBuf[InputLen++] = (char)Key;
        InputBuf[InputLen] = 0;
        InputNote[0] = 0;
        Flags |= DF_HINT;
    }
}

static int
Layout(void)
{
    SideTop = TITLE_H + PATH_H;
    ListY = SideTop + HEAD_H;
    ListH = ExH - NOW_H - HINT_H - ListY;
    Visible = (int)(ListH / ROW_H);
    return Visible >= 3;
}

static void
DrawIcon(int Kind, uint32_t X, uint32_t Y)
{
    Y += 3;

    if (Kind == KIND_DIR) {
        FillRect(X, Y + 1, 7, 3, COL_FOLDER);
        FillRect(X, Y + 3, 16, 11, COL_FOLDER);
        FillRect(X, Y + 5, 16, 1, COL_FOLDER_DK);
    } else if (Kind == KIND_WAV) {
        FillRect(X + 1, Y + 5, 4, 6, COL_ACCENT);
        FillRect(X + 5, Y + 3, 2, 10, COL_ACCENT);
        FillRect(X + 7, Y + 1, 2, 14, COL_ACCENT);
        FillRect(X + 11, Y + 4, 1, 8, COL_ACCENT);
        FillRect(X + 14, Y + 2, 1, 12, COL_ACCENT);
    } else {
        uint32_t Color = Kind == KIND_TEXT ? COL_TEXT : (Kind == KIND_PROG ? COL_ACCENT : (Kind == KIND_DRV ? COL_WARN : COL_FILE));
        FillRect(X + 2, Y + 1, 12, 14, Color);
        FillRect(X + 4, Y + 5, 8, 1, COL_BG);
        FillRect(X + 4, Y + 8, 8, 1, COL_BG);
        FillRect(X + 4, Y + 11, 6, 1, COL_BG);
    }
}

static int
IsPlayingEntry(const ENTRY *E)
{
    char Full[FULL_MAX];

    if (!PlayingShown || !PlayerActive() || !E || E->Kind != KIND_WAV) {
        return 0;
    }

    BuildFull(Full, E->Name);
    return UiStrEqual(Full, PlayingFull);
}

#define ANIM_ROWS 64
#define ANIM_SIDE 64
#define ANIM_RATE_NUM 3
#define ANIM_RATE_DEN 2
#define ROW_HOVER_INSET_X 4
#define SIDE_HOVER_INSET_X 6

static uint8_t RowAnim[ANIM_ROWS];
static uint8_t SideAnim[ANIM_SIDE];
static uint8_t RowHov[ANIM_ROWS];
static uint8_t SideHov[ANIM_SIDE];
static uint64_t RowChanged;
static uint64_t SideChanged;
static uint64_t AnimTick;
static int HoverRow;
static int HoverSide;

static uint32_t
Mix(uint32_t A, uint32_t B, int Level)
{
    uint32_t R = 0;

    for (int Shift = 0; Shift <= 16; Shift += 8) {
        int CA = (int)((A >> Shift) & 0xFF);
        int CB = (int)((B >> Shift) & 0xFF);
        int C = CA + (CB - CA) * Level / 255;
        R |= (uint32_t)C << Shift;
    }

    return R;
}

static void
DrawRow(int Index)
{
    if (Index < Scroll || Index >= Scroll + Visible || Index >= ItemCount()) {
        return;
    }

    uint32_t Y = ListY + (uint32_t)(Index - Scroll) * ROW_H;
    uint32_t Width = ExW - SIDE_W - SCROLL_W;
    uint32_t Bg = (Index & 1) ? COL_BG_ALT : COL_BG;
    const ENTRY *E = ItemEntry(Index);

    int Position = Index - Scroll;

    uint32_t Base = Bg;
    int PosIdx = Position < ANIM_ROWS ? Position : 0;

    Bg = Mix(Bg, COL_SELECT, RowAnim[PosIdx]);

    FillRect(SIDE_W, Y, Width, ROW_H, Bg);

    if (RowHov[PosIdx]) {
        uint32_t Fill = Mix(Base, COL_HOVER, RowHov[PosIdx]);
        uint32_t Edge = Mix(Base, COL_HOVER_EDGE, RowHov[PosIdx]);
        uint32_t HX = SIDE_W + ROW_HOVER_INSET_X;
        uint32_t HW = Width - 2 * ROW_HOVER_INSET_X;

        FillRect(HX, Y + 1, HW, ROW_H - 2, Edge);
        FillRect(HX + 1, Y + 2, HW - 2, ROW_H - 4, Fill);
    }

    int NameChars = (int)((ExW - SIDE_W - SCROLL_W - 40 - 230) / FONT_WIDTH);
    uint32_t NameX = SIDE_W + 40;
    uint32_t SizeX = ExW - SCROLL_W - 220;
    uint32_t TypeX = ExW - SCROLL_W - 110;

    if (!E) {
        FillRect(SIDE_W + 12, Y + 7, 16, 8, COL_FOLDER_DK);
        UiText(NameX, Y + 3, "..", COL_TEXT, NameChars);
        UiText(TypeX, Y + 3, "Up", COL_DIM, 12);
        return;
    }

    DrawIcon(E->Kind, SIDE_W + 12, Y);

    int Playing = IsPlayingEntry(E);

    if (Playing) {
        DrawChar(SIDE_W + 2, Y + 3, '>', COL_ACCENT);
    }

    uint32_t NameColor = Playing ? COL_ACCENT : (E->Hidden ? COL_DIM : COL_TEXT);

    UiText(NameX, Y + 3, E->Name, NameColor, NameChars);

    if (E->Kind != KIND_DIR) {
        char Size[24];
        UiFormatSize(E->Size, Size);
        uint32_t Len = (uint32_t)UiStrLen(Size);
        UiText(SizeX + (88 - Len * FONT_WIDTH), Y + 3, Size, COL_DIM, 11);
    }

    const char *Type = E->Kind == KIND_DIR ? "Folder" :
                       (E->Kind == KIND_WAV ? "WAV audio" : (E->Kind == KIND_TEXT ? "Text" : (E->Kind == KIND_PROG ? "Program" : (E->Kind == KIND_DRV ? "Driver" : "File"))));
    UiText(TypeX, Y + 3, Type, E->Kind == KIND_WAV ? COL_ACCENT : COL_DIM, 12);
}

static void
DrawScrollbar(void)
{
    uint32_t X = ExW - SCROLL_W;
    FillRect(X, ListY, SCROLL_W, ListH, COL_PANEL);

    int Count = ItemCount();

    if (Count <= Visible) {
        return;
    }

    uint32_t ThumbH = ListH * (uint32_t)Visible / (uint32_t)Count;

    if (ThumbH < 20) {
        ThumbH = 20;
    }

    uint32_t Range = ListH - ThumbH;
    uint32_t ThumbY = ListY + Range * (uint32_t)Scroll / (uint32_t)(Count - Visible);

    FillRect(X + 1, ThumbY, SCROLL_W - 2, ThumbH, COL_DIM);
}

static void
DrawList(void)
{
    uint32_t Width = ExW - SIDE_W - SCROLL_W;

    FillRect(SIDE_W, ListY, Width, ListH, COL_BG);

    if (OnlineVolumeCount() == 0) {
        UiText(SIDE_W + 24, ListY + 24, "No readable volumes found", COL_ERROR, 60);
    } else if (ItemCount() == 0) {
        UiText(SIDE_W + 24, ListY + 24, "This folder is empty", COL_DIM, 60);
    }

    for (int i = Scroll; i < Scroll + Visible && i < ItemCount(); i++) {
        DrawRow(i);
    }

    DrawScrollbar();
}

static void
DrawTitle(void)
{
    FillRect(0, 0, ExW, TITLE_H, COL_HEADER);
    UiText(12, 6, "Bloom Explorer", COL_ACCENT, 30);
    UiText(ExW - 8 * 16 - 12, 6, "Esc - exit", COL_DIM, 16);
}

static void
DrawPath(void)
{
    char Full[FULL_MAX];
    char Chips[64];

    FillRect(0, TITLE_H, ExW, PATH_H, COL_PANEL);
    FillRect(8, TITLE_H + 4, 56, 24, COL_BUTTON);
    UiText(8 + 16, TITLE_H + 8, "Up", AtRoot() ? COL_DIM : COL_TEXT, 4);

    Chips[0] = 0;
    UiStrAppend(Chips, "Sort: ", 64);
    UiStrAppend(Chips, SortMode == SORT_NAME ? "name" : (SortMode == SORT_SIZE ? "size" : "type"), 64);
    UiStrAppend(Chips, "   Hidden: ", 64);
    UiStrAppend(Chips, ShowHidden ? "on" : "off", 64);
    UiText(ExW - 8 * 28 - 12, TITLE_H + 8, Chips, COL_DIM, 28);

    UiStrCopy(Full, OnlineVolumeCount() ? FsVolumeName(Volume) : "-", FULL_MAX);
    UiStrAppend(Full, ":", FULL_MAX);
    UiStrAppend(Full, Dir, FULL_MAX);

    int Fit = (int)((ExW - 84 - 8 * 30) / FONT_WIDTH);
    int Len = UiStrLen(Full);

    if (Len > Fit) {
        UiText(76, TITLE_H + 8, "...", COL_DIM, 3);
        UiText(76 + 3 * FONT_WIDTH, TITLE_H + 8, &Full[Len - (Fit - 3)], COL_TEXT, Fit - 3);
    } else {
        UiText(76, TITLE_H + 8, Full, COL_TEXT, Fit);
    }
}

static void
DrawSidebar(int Only)
{
    uint32_t Height = ExH - NOW_H - HINT_H - SideTop;

    if (Only < 0) {
        FillRect(0, SideTop, SIDE_W, Height, COL_PANEL);
        UiText(12, SideTop + 5, "VOLUMES", COL_DIM, 20);
    }

    int Row = 0;

    for (int i = 0; i < FsVolumeCount(); i++) {
        if (!FsVolumeOnline(i)) {
            continue;
        }

        uint32_t Y = SideTop + SIDE_HEAD_H + (uint32_t)Row * SIDE_ROW_H;
        Row++;

        if (Y + SIDE_ROW_H > SideTop + Height) {
            break;
        }

        if (Only >= 0 && i != Only) {
            continue;
        }

        if (Only >= 0) {
            FillRect(0, Y, SIDE_W, SIDE_ROW_H, COL_PANEL);
        }

        if (i < ANIM_SIDE && SideAnim[i]) {
            FillRect(0, Y, SIDE_W, SIDE_ROW_H, Mix(COL_PANEL, COL_SELECT, SideAnim[i]));
        }

        if (i < ANIM_SIDE && SideHov[i]) {
            uint32_t Fill = Mix(COL_PANEL, COL_HOVER, SideHov[i]);
            uint32_t Edge = Mix(COL_PANEL, COL_HOVER_EDGE, SideHov[i]);
            uint32_t HW = SIDE_W - 2 * SIDE_HOVER_INSET_X;

            FillRect(SIDE_HOVER_INSET_X, Y + 2, HW, SIDE_ROW_H - 4, Edge);
            FillRect(SIDE_HOVER_INSET_X + 1, Y + 3, HW - 2, SIDE_ROW_H - 6, Fill);
        }

        if (i == Volume) {
            FillRect(0, Y, 4, SIDE_ROW_H, COL_ACCENT);
        }

        FillRect(14, Y + 7, 14, 10, i == Volume ? COL_ACCENT : COL_FILE);
        UiText(38, Y + 6, FsVolumeName(i), COL_TEXT, 16);

        if (FsVolumeWritable(i)) {
            UiText(SIDE_W - 30, Y + 6, "rw", COL_WARN, 3);
        }
    }
}

static void
DrawHeader(void)
{
    FillRect(SIDE_W, SideTop, ExW - SIDE_W, HEAD_H, COL_HEADER);
    UiText(SIDE_W + 40, SideTop + 3, "Name", COL_DIM, 10);
    UiText(ExW - SCROLL_W - 220 + 88 - 4 * FONT_WIDTH, SideTop + 3, "Size", COL_DIM, 10);
    UiText(ExW - SCROLL_W - 110, SideTop + 3, "Type", COL_DIM, 10);
}

#define NOW_BTN_H     22
#define NOW_STOP_W    64
#define NOW_PAUSE_W   72
#define NOW_VBTN_W    24
#define NOW_VTEXT_W   (5 * FONT_WIDTH)
#define NOW_AUTO_W    (9 * FONT_WIDTH)

static uint32_t
NowStopX(void)
{
    return ExW - 12 - NOW_STOP_W;
}

static uint32_t
NowPauseX(void)
{
    return NowStopX() - 8 - NOW_PAUSE_W;
}

static uint32_t
NowVolUpX(void)
{
    return NowPauseX() - 12 - NOW_VBTN_W;
}

static uint32_t
NowVolTextX(void)
{
    return NowVolUpX() - 4 - NOW_VTEXT_W;
}

static uint32_t
NowVolDownX(void)
{
    return NowVolTextX() - 4 - NOW_VBTN_W;
}

static uint32_t
NowAutoX(void)
{
    return NowVolDownX() - 12 - NOW_AUTO_W;
}

static uint32_t
NowY(void)
{
    return ExH - NOW_H - HINT_H;
}

static void
DrawNowButton(uint32_t X, uint32_t Y, uint32_t W, const char *Label, int Enabled)
{
    int Len = UiStrLen(Label);

    FillRect(X, Y + 3, W, NOW_BTN_H, Enabled ? COL_BUTTON : COL_TRACK);
    UiText(X + (W - (uint32_t)Len * FONT_WIDTH) / 2, Y + 6, Label, Enabled ? COL_TEXT : COL_DIM, Len + 1);
}

static void
DrawNow(void)
{
    uint32_t Y = NowY();
    int Active = PlayerActive();
    int Volume = PlayerVolume();
    int Muted = PlayerMuted();
    char VolText[8];

    FillRect(0, Y, ExW, NOW_H, COL_HEADER);

    if (Muted || Volume == 0) {
        UiStrCopy(VolText, "mute", 8);
    } else {
        UiUIntToText((uint64_t)Volume, VolText);
        UiStrAppend(VolText, "%", 8);
    }

    uint32_t BarX = 12 + 44 * FONT_WIDTH;
    uint32_t BarEnd = NowAutoX() - 12;

    if (!Active) {
        UiText(12, Y + 6, "Nothing playing", COL_DIM, 40);
    } else {
        const PLAYER_INFO *P = PlayerGetInfo();
        char Elapsed[24];
        char Total[24];
        char Line[64];
        uint32_t Seconds = PlayerElapsedSeconds();

        UiFormatTime(Seconds, Elapsed);
        UiFormatTime(P->TotalSeconds, Total);
        UiStrCopy(Line, Elapsed, 64);
        UiStrAppend(Line, " / ", 64);
        UiStrAppend(Line, Total, 64);

        UiText(12, Y + 6, PlayingName, COL_ACCENT, 24);
        UiText(12 + 26 * FONT_WIDTH, Y + 6, Line, COL_TEXT, 16);

        if (BarEnd > BarX + 24) {
            uint32_t BarW = BarEnd - BarX;

            FillRect(BarX, Y + 10, BarW, 8, COL_TRACK);

            if (P->TotalSeconds > 0) {
                FillRect(BarX, Y + 10, BarW * Seconds / P->TotalSeconds, 8, PlayerPaused() ? COL_WARN : COL_ACCENT);
            }
        }
    }

    UiText(NowAutoX(), Y + 6, Autoplay ? "Auto: on" : "Auto: off", COL_DIM, 10);
    DrawNowButton(NowVolDownX(), Y, NOW_VBTN_W, "-", 1);
    UiText(NowVolTextX() + (NOW_VTEXT_W - (uint32_t)UiStrLen(VolText) * FONT_WIDTH) / 2, Y + 6, VolText,
           (Muted || Volume == 0) ? COL_WARN : COL_TEXT, 6);
    DrawNowButton(NowVolUpX(), Y, NOW_VBTN_W, "+", 1);
    DrawNowButton(NowPauseX(), Y, NOW_PAUSE_W, PlayerPaused() ? "Play" : "Pause", Active);
    DrawNowButton(NowStopX(), Y, NOW_STOP_W, "Stop", Active);
}

static const char *
MenuLabel(int Id)
{
    switch (Id) {
    case MI_NEWFILE:
        return "New file";
    case MI_NEWFOLDER:
        return "New folder";
    case MI_PASTE:
        return "Paste";
    case MI_OPEN:
        return "Open";
    case MI_EDIT:
        return "Edit";
    case MI_RENAME:
        return "Rename";
    case MI_DELETE:
        return "Delete";
    case MI_COPY:
        return "Copy";
    default:
        return "Cut";
    }
}

static int
MenuNeedsWrite(int Id)
{
    return Id != MI_OPEN && Id != MI_COPY;
}

static void
DrawMenu(void)
{
    char Detail[96];
    int Blocked = CreateBlocked(Detail, (int)sizeof(Detail)) != 0;
    int AnyWrite = 0;

    FillRect((uint32_t)MenuX, (uint32_t)MenuY, MENU_W, (uint32_t)MenuHeight(), COL_ACCENT);
    FillRect((uint32_t)MenuX + 1, (uint32_t)MenuY + 1, MENU_W - 2, (uint32_t)MenuHeight() - 2, COL_PANEL);

    for (int i = 0; i < MenuCount; i++) {
        int Id = MenuIds[i];
        uint32_t Y = (uint32_t)MenuY + 2 + (uint32_t)i * MENU_ROW;
        int Dim = Blocked && MenuNeedsWrite(Id);

        AnyWrite |= MenuNeedsWrite(Id);

        if (i == MenuHover) {
            FillRect((uint32_t)MenuX + 2, Y, MENU_W - 4, MENU_ROW, COL_SELECT);
        }

        if (Id == MI_NEWFILE) {
            DrawIcon(KIND_TEXT, (uint32_t)MenuX + 12, Y + 1);
        } else if (Id == MI_NEWFOLDER) {
            DrawIcon(KIND_DIR, (uint32_t)MenuX + 12, Y + 1);
        } else {
            FillRect((uint32_t)MenuX + 15, Y + 10, 8, 8, Id == MI_DELETE ? COL_ERROR : COL_ACCENT);
        }

        UiText((uint32_t)MenuX + 40, Y + 6, MenuLabel(Id), Dim ? COL_DIM : COL_TEXT, 16);
    }

    if (Blocked && AnyWrite) {
        UiText((uint32_t)MenuX + MENU_W - 4 * FONT_WIDTH - 6, (uint32_t)MenuY + 8, "ro", COL_WARN, 3);
    }
}

static void
DrawInput(void)
{
    uint32_t Y = ExH - HINT_H;
    int Fit = (int)((ExW - 24) / FONT_WIDTH);
    const char *Label = InputKind == 2 ? "Rename: " : (InputKind == 1 ? "New folder: " : "New file: ");
    int LabelLen = UiStrLen(Label);
    int NoteLen = InputNote[0] ? UiStrLen(InputNote) + 3 : 0;

    if (NoteLen > Fit / 2) {
        NoteLen = Fit / 2;
    }

    int Left = Fit - NoteLen;
    int Avail = Left - LabelLen - 1;

    if (Avail < 4) {
        Avail = 4;
    }

    const char *Shown = InputBuf;

    if (InputLen > Avail) {
        Shown = &InputBuf[InputLen - Avail];
    }

    int ShownLen = UiStrLen(Shown);

    FillRect(0, Y, ExW, HINT_H, COL_PANEL);
    UiText(12, Y + 6, Label, COL_ACCENT, LabelLen + 1);
    UiText(12 + (uint32_t)LabelLen * FONT_WIDTH, Y + 6, Shown, COL_TEXT, ShownLen + 1);
    FillRect(12 + (uint32_t)(LabelLen + ShownLen) * FONT_WIDTH, Y + 5, FONT_WIDTH, 18, COL_ACCENT);

    if (NoteLen > 0) {
        UiText(12 + (uint32_t)Left * FONT_WIDTH, Y + 6, InputNote, COL_ERROR, NoteLen - 2);
    }
}

static void
DrawHint(void)
{
    uint32_t Y = ExH - HINT_H;
    int Fit = (int)((ExW - 24) / FONT_WIDTH);

    if (InputActive) {
        DrawInput();
        return;
    }

    FillRect(0, Y, ExW, HINT_H, COL_PANEL);

    if (ConfirmKind) {
        char Text[FAT_NAME_MAX + 96];

        if (ConfirmKind == 1) {
            UiStrCopy(Text, "Delete \"", (int)sizeof(Text));
            UiStrAppend(Text, ConfirmName, (int)sizeof(Text));
            UiStrAppend(Text, "\" and everything inside it?  Enter - yes, Esc - no", (int)sizeof(Text));
        } else {
            UiStrCopy(Text, "\"", (int)sizeof(Text));
            UiStrAppend(Text, ConfirmName, (int)sizeof(Text));
            UiStrAppend(Text, "\" already exists. Replace it?  Enter - yes, Esc - no", (int)sizeof(Text));
        }

        UiText(12, Y + 6, Text, COL_WARN, Fit);
        return;
    }

    if (Message[0]) {
        UiText(12, Y + 6, Message,
               MessageKind == MSG_ERROR ? COL_ERROR : (MessageKind == MSG_WARN ? COL_WARN : COL_ACCENT), Fit);
        return;
    }

    UiText(12, Y + 6,
           "Enter open  Bksp up  Tab drive  F2 file  F8 folder  ^E edit  F9 rename  Del delete  ^C copy  F10 cut  ^V paste  F3 sort  F6 hidden",
           COL_DIM, Fit);
}

#define TOAST_LINES 3
#define TOAST_TEXT 64
#define TOAST_MS 5000

static char ToastText[TOAST_LINES][TOAST_TEXT];
static int ToastCount;
static uint64_t ToastUntil;
static int ToastDirty;
static int ToastClear;
static uint32_t ToastClearTop;
static uint32_t ToastClearBottom;

static void
ToastAdd(const char *Text)
{
    if (ToastCount == TOAST_LINES) {
        for (int i = 1; i < TOAST_LINES; i++) {
            UiStrCopy(ToastText[i - 1], ToastText[i], TOAST_TEXT);
        }

        ToastCount--;
    }

    UiStrCopy(ToastText[ToastCount], Text, TOAST_TEXT);
    ToastCount++;
    ToastUntil = TickCount + TOAST_MS;
    ToastDirty = 1;
}

static void
ToastRect(uint32_t *X, uint32_t *Y, uint32_t *W, uint32_t *H)
{
    int Longest = 0;

    for (int i = 0; i < ToastCount; i++) {
        int Len = UiStrLen(ToastText[i]);

        if (Len > Longest) {
            Longest = Len;
        }
    }

    *W = (uint32_t)Longest * FONT_WIDTH + 36;
    *H = (uint32_t)ToastCount * 22 + 14;
    *X = ExW - *W - 14;
    *Y = NowY() - *H - 10;
}

static void
ToastExpire(void)
{
    uint32_t X;
    uint32_t Y;
    uint32_t W;
    uint32_t H;

    ToastRect(&X, &Y, &W, &H);

    ToastClearTop = Y;
    ToastClearBottom = Y + H;
    ToastClear = 1;
    ToastCount = 0;
}

static void
DrawToastBand(void)
{
    uint32_t Top = ToastClearTop < ListY ? ListY : ToastClearTop;
    uint32_t Bottom = ToastClearBottom > ListY + ListH ? ListY + ListH : ToastClearBottom;

    if (Bottom <= Top) {
        return;
    }

    uint32_t Width = ExW - SIDE_W - SCROLL_W;

    FillRect(SIDE_W, Top, Width, Bottom - Top, COL_BG);

    if (OnlineVolumeCount() == 0) {
        UiText(SIDE_W + 24, ListY + 24, "No readable volumes found", COL_ERROR, 60);
    } else if (ItemCount() == 0) {
        UiText(SIDE_W + 24, ListY + 24, "This folder is empty", COL_DIM, 60);
    }

    int First = (int)((Top - ListY) / ROW_H);
    int Last = (int)((Bottom - 1 - ListY) / ROW_H);

    for (int Position = First; Position <= Last && Position < Visible; Position++) {
        DrawRow(Scroll + Position);
    }
}

static void
DrawToast(void)
{
    uint32_t X;
    uint32_t Y;
    uint32_t W;
    uint32_t H;

    ToastRect(&X, &Y, &W, &H);

    FillRect(X, Y, W, H, COL_ACCENT);
    FillRect(X + 2, Y + 2, W - 4, H - 4, COL_PANEL);
    FillRect(X + 2, Y + 2, 5, H - 4, COL_ACCENT);

    for (int i = 0; i < ToastCount; i++) {
        UiText(X + 18, Y + 9 + (uint32_t)i * 22, ToastText[i], COL_TEXT, TOAST_TEXT);
    }
}

static void
SyncVolumes(void)
{
    Flags |= DF_SIDE;

    if (!FsVolumeOnline(Volume)) {
        int V = OnlineVolumeAt(0);

        if (V >= 0) {
            SwitchVolume(V);
        } else {
            LoadDir(0);
        }
    }
}

static int
AnimToward(uint8_t *Level, int Target, int Step)
{
    int Old = *Level;
    int New = Old;

    if (Target > Old) {
        New = Old + Step;
        if (New > Target) {
            New = Target;
        }
    } else if (Target < Old) {
        New = Old - Step;
        if (New < Target) {
            New = Target;
        }
    }

    *Level = (uint8_t)New;
    return New != Old;
}

static int
RowSelTarget(int Position)
{
    int Index = Scroll + Position;

    if (Position >= Visible || Index >= ItemCount()) {
        return 0;
    }

    return Index == Selected ? 255 : 0;
}

static int
RowHovTarget(int Position)
{
    int Index = Scroll + Position;

    if (Position >= Visible || Index >= ItemCount()) {
        return 0;
    }

    return (Index == HoverRow && Index != Selected) ? 255 : 0;
}

static int
SideSelTarget(int VolumeIndex)
{
    return VolumeIndex == Volume ? 255 : 0;
}

static int
SideHovTarget(int VolumeIndex)
{
    return (VolumeIndex == HoverSide && VolumeIndex != Volume) ? 255 : 0;
}

static void
AnimFindHover(void)
{
    HoverRow = -1;
    HoverSide = -1;

    if (MenuOpen || InputActive) {
        return;
    }

    if (UiInside(ExMX, ExMY, SIDE_W, ListY, ExW - SIDE_W - SCROLL_W, (uint32_t)Visible * ROW_H)) {
        int Index = Scroll + (ExMY - (int)ListY) / ROW_H;

        if (Index < ItemCount()) {
            HoverRow = Index;
        }
    }

    if (UiInside(ExMX, ExMY, 0, SideTop + SIDE_HEAD_H, SIDE_W, ExH - NOW_H - HINT_H - SideTop - SIDE_HEAD_H)) {
        HoverSide = OnlineVolumeAt((ExMY - (int)(SideTop + SIDE_HEAD_H)) / SIDE_ROW_H);
    }
}

static void
AnimSnap(void)
{
    AnimFindHover();

    for (int p = 0; p < ANIM_ROWS; p++) {
        RowAnim[p] = (uint8_t)RowSelTarget(p);
        RowHov[p] = (uint8_t)RowHovTarget(p);
    }

    for (int v = 0; v < ANIM_SIDE; v++) {
        SideAnim[v] = (uint8_t)SideSelTarget(v);
        SideHov[v] = (uint8_t)SideHovTarget(v);
    }

    RowChanged = 0;
    SideChanged = 0;
    AnimTick = TickCount;
}

static void
AnimUpdate(void)
{
    uint64_t Now = TickCount;
    uint64_t Elapsed = Now - AnimTick;

    if (Elapsed == 0) {
        return;
    }

    AnimTick = Now;

    if (Elapsed > 40) {
        Elapsed = 40;
    }

    int Step = ((int)Elapsed * ANIM_RATE_NUM + ANIM_RATE_DEN - 1) / ANIM_RATE_DEN;

    AnimFindHover();

    for (int p = 0; p < ANIM_ROWS && p < Visible; p++) {
        int Moved = AnimToward(&RowAnim[p], RowSelTarget(p), Step);

        Moved |= AnimToward(&RowHov[p], RowHovTarget(p), Step);

        if (Moved) {
            RowChanged |= (uint64_t)1 << p;
        }
    }

    for (int v = 0; v < ANIM_SIDE && v < FsVolumeCount(); v++) {
        int Moved = AnimToward(&SideAnim[v], SideSelTarget(v), Step);

        Moved |= AnimToward(&SideHov[v], SideHovTarget(v), Step);

        if (Moved) {
            SideChanged |= (uint64_t)1 << v;
        }
    }
}

static void
Present(void)
{
    GfxBegin();

    if (Flags & DF_LIST) {
        AnimSnap();
    } else {
        AnimUpdate();
    }

    if (Flags & DF_SIDE) {
        SideChanged = 0;
    }

    if (Flags || RowDirtyA >= 0 || RowDirtyB >= 0 || ToastDirty || ToastClear || RowChanged || SideChanged) {
        if (!ExWin && !GfxHasBack()) {
            UiCursorHide();
        }

        if (Flags & DF_PATH) {
            DrawTitle();
            DrawPath();
        }
        if (Flags & DF_SIDE) {
            DrawSidebar(-1);
            DrawHeader();
        }
        if (Flags & DF_LIST) {
            DrawList();
        } else {
            if (RowDirtyA >= 0) {
                DrawRow(RowDirtyA);
            }
            if (RowDirtyB >= 0) {
                DrawRow(RowDirtyB);
            }

            for (int p = 0; p < ANIM_ROWS && p < Visible; p++) {
                if (RowChanged & ((uint64_t)1 << p)) {
                    DrawRow(Scroll + p);
                }
            }
        }

        RowChanged = 0;

        if (SideChanged) {
            for (int v = 0; v < ANIM_SIDE && v < FsVolumeCount(); v++) {
                if (SideChanged & ((uint64_t)1 << v)) {
                    DrawSidebar(v);
                }
            }

            SideChanged = 0;
        }

        if (Flags & DF_NOW) {
            DrawNow();
        }
        if (Flags & DF_HINT) {
            DrawHint();
        }
        if (ToastClear) {
            DrawToastBand();
            ToastClear = 0;
        }
        if (MenuOpen) {
            DrawMenu();
        }
        if (ToastCount) {
            DrawToast();
        }

        Flags = 0;
        RowDirtyA = -1;
        RowDirtyB = -1;
        ToastDirty = 0;
    }

    if (!ExWin) {
        UiCursorPrepare();
    }

    GfxEnd();

    if (!ExWin) {
        UiCursorRedraw();
    }
}

static int
HandleKey(int Key)
{
    if (ConfirmKind) {
        HandleConfirmKey(Key);
        return 0;
    }

    if (InputActive) {
        HandleInputKey(Key);
        return 0;
    }

    if (MenuOpen) {
        CloseMenu();

        if (Key == 27) {
            return 0;
        }
    }

    switch (Key) {
    case 27:
        return 1;
    case KEY_UP:
        Select(Selected - 1);
        break;
    case KEY_DOWN:
        Select(Selected + 1);
        break;
    case KEY_PGUP:
        Select(Selected - Visible);
        break;
    case KEY_PGDN:
        Select(Selected + Visible);
        break;
    case KEY_HOME:
        Select(0);
        break;
    case KEY_END:
        Select(ItemCount() - 1);
        break;
    case '\n':
        Activate(Selected);
        break;
    case KEY_RIGHT:
        if (ItemEntry(Selected) && ItemEntry(Selected)->Kind == KIND_DIR) {
            Activate(Selected);
        }
        break;
    case '\b':
    case KEY_LEFT:
        GoUp();
        break;
    case '\t':
        if (OnlineVolumeCount() > 1) {
            SwitchVolume(NextOnlineVolume(Volume));
        }
        break;
    case ' ':
        if (PlayerActive()) {
            PlayerTogglePause();
            Flags |= DF_NOW;
        }
        break;
    case CTRL_X:
        if (PlayerActive()) {
            PlayerStop();
            Flags |= DF_NOW | DF_LIST;
        }
        break;
    case CTRL_S:
    case KEY_F3:
        CycleSort();
        break;
    case CTRL_A:
    case KEY_F6:
        ShowHidden = !ShowHidden;
        Flags |= DF_PATH;
        Refresh();
        break;
    case CTRL_R:
    case KEY_F5:
        Refresh();
        SetMessage("Refreshed", MSG_INFO);
        break;
    case CTRL_D:
    case KEY_F4:
        ShowInfo();
        break;
    case CTRL_P:
    case KEY_F7:
        Autoplay = !Autoplay;
        Flags |= DF_NOW;
        break;
    case CTRL_N:
    case KEY_F2:
        BeginCreate(0);
        break;
    case KEY_F8:
        BeginCreate(1);
        break;
    case KEY_F9:
        BeginRename();
        break;
    case KEY_F11:
    case CTRL_E:
        OpenEditor(ItemEntry(Selected));
        break;
    case KEY_DELETE:
        BeginDelete();
        break;
    case CTRL_C:
        DoCopy(0);
        break;
    case KEY_F10:
        DoCopy(1);
        break;
    case CTRL_V:
        DoPaste(0);
        break;
    default:
        if (Key > 32 && Key <= 126) {
            JumpToLetter((char)Key);
        }
        break;
    }

    return 0;
}

static void
HandleRightClick(void)
{
    if (ConfirmKind) {
        CancelConfirm();
        return;
    }

    if (InputActive) {
        return;
    }

    if (UiInside(ExMX, ExMY, SIDE_W, ListY, ExW - SIDE_W - SCROLL_W, ListH)) {
        int Index = Scroll + (ExMY - (int)ListY) / ROW_H;
        int OnItem = 0;

        if (ExMY < (int)(ListY + (uint32_t)Visible * ROW_H) && Index < ItemCount()) {
            Select(Index);
            OnItem = ItemEntry(Index) != 0;
        }

        OpenMenu(OnItem);
        return;
    }

    CloseMenu();
}

static void
HandleClick(void)
{
    uint64_t Now = TickCount;

    if (ConfirmKind) {
        CancelConfirm();
        return;
    }

    if (InputActive) {
        return;
    }

    if (MenuOpen) {
        int Item = MenuItemAt(ExMX, ExMY);

        CloseMenu();

        if (Item >= 0) {
            MenuAction(MenuIds[Item]);
        }
        return;
    }

    if (UiInside(ExMX, ExMY, SIDE_W, ListY, ExW - SIDE_W - SCROLL_W, (uint32_t)Visible * ROW_H)) {
        int Index = Scroll + (ExMY - (int)ListY) / ROW_H;

        if (Index < ItemCount()) {
            if (Index == Selected && LastClickItem == Index && Now - LastClickTick < 500) {
                LastClickItem = -1;
                Activate(Index);
            } else {
                Select(Index);
                LastClickItem = Index;
                LastClickTick = Now;
            }
        }
        return;
    }

    if (UiInside(ExMX, ExMY, ExW - SCROLL_W, ListY, SCROLL_W, ListH)) {
        int Count = ItemCount();

        if (Count > Visible) {
            if (ExMY < (int)(ListY + ListH / 2)) {
                Scroll -= Visible;
                Selected -= Visible;
            } else {
                Scroll += Visible;
                Selected += Visible;
            }
            if (Selected < 0) {
                Selected = 0;
            }
            if (Selected >= Count) {
                Selected = Count - 1;
            }
            ClampScroll();
            Flags |= DF_LIST;
        }
        return;
    }

    if (UiInside(ExMX, ExMY, 0, SideTop + SIDE_HEAD_H, SIDE_W, ExH - NOW_H - HINT_H - SideTop - SIDE_HEAD_H)) {
        SwitchVolume(OnlineVolumeAt((ExMY - (int)(SideTop + SIDE_HEAD_H)) / SIDE_ROW_H));
        return;
    }

    if (UiInside(ExMX, ExMY, 8, TITLE_H + 4, 56, 24)) {
        GoUp();
        return;
    }

    uint32_t NY = NowY();

    if (PlayerActive() && UiInside(ExMX, ExMY, NowStopX(), NY + 3, NOW_STOP_W, NOW_BTN_H)) {
        PlayerStop();
        Flags |= DF_NOW | DF_LIST;
        return;
    }

    if (PlayerActive() && UiInside(ExMX, ExMY, NowPauseX(), NY + 3, NOW_PAUSE_W, NOW_BTN_H)) {
        PlayerTogglePause();
        Flags |= DF_NOW;
        return;
    }

    if (UiInside(ExMX, ExMY, NowVolUpX(), NY + 3, NOW_VBTN_W, NOW_BTN_H)) {
        PlayerAdjustVolume(5);
        Flags |= DF_NOW;
        return;
    }

    if (UiInside(ExMX, ExMY, NowVolDownX(), NY + 3, NOW_VBTN_W, NOW_BTN_H)) {
        PlayerAdjustVolume(-5);
        Flags |= DF_NOW;
        return;
    }

    if (UiInside(ExMX, ExMY, NowVolTextX(), NY, NOW_VTEXT_W, NOW_H)) {
        PlayerToggleMute();
        Flags |= DF_NOW;
        return;
    }

    if (UiInside(ExMX, ExMY, NowAutoX(), NY, NOW_AUTO_W, NOW_H)) {
        Autoplay = !Autoplay;
        Flags |= DF_NOW;
    }
}

static void
ExplorerPrepare(void)
{
    Volume = 0;
    for (int i = 0; i < 64; i++) {
        AutoWritable[i] = 0;
    }
    Dir[0] = '/';
    Dir[1] = 0;
    Message[0] = 0;
    PlayingShown = 0;
    Selected = 0;
    Scroll = 0;
    RowDirtyA = -1;
    RowDirtyB = -1;
    LastClickItem = -1;
    MenuOpen = 0;
    MenuHover = -1;
    InputActive = 0;
    InputNote[0] = 0;
    ShownSecond = 0xFFFFFFFF;
    ShownStamp = PlayerStateStamp();
    ShownVolume = PlayerVolume();
    ShownMuted = PlayerMuted();
    SortMode = SORT_NAME;
    ShowHidden = 0;
    Autoplay = 1;
    Flags = 0;
    ToastCount = 0;
    ToastDirty = 0;

    if (FsHasCwd()) {
        for (int i = 0; i < FsVolumeCount(); i++) {
            if (UiStrEqual(FsVolumeName(i), FsCwdVolume())) {
                Volume = i;
                UiStrCopy(Dir, FsCwdPath(), FS_PATH_MAX);
                break;
            }
        }
    }

    if (!FsVolumeOnline(Volume)) {
        int First = OnlineVolumeAt(0);

        if (First >= 0) {
            Volume = First;
            Dir[0] = '/';
            Dir[1] = 0;
        }
    }

    GfxFillScreenDeferred(COL_BG);
    LoadDir(0);
    Present();
    PlayerTakeFinished();
}

static void
Housekeeping(void)
{
    if (PlayerTakeFinished()) {
        Flags |= DF_NOW | DF_LIST;

        if (PlayerReadFailed()) {
            SetError(E_AUDIO_READ, PlayingName);
        } else if (Autoplay) {
            AdvanceTrack();
        }
    }

    uint32_t Stamp = PlayerStateStamp();

    if (Stamp != ShownStamp) {
        ShownStamp = Stamp;
        Flags |= DF_NOW;

        int Volume = PlayerVolume();
        int Muted = PlayerMuted();

        if (Volume != ShownVolume || Muted != ShownMuted) {
            char Text[32];

            if (Muted || Volume == 0) {
                UiStrCopy(Text, "Volume: mute", 32);
            } else {
                UiStrCopy(Text, "Volume: ", 32);
                char Number[16];
                UiUIntToText((uint64_t)Volume, Number);
                UiStrAppend(Text, Number, 32);
                UiStrAppend(Text, "%", 32);
            }

            SetMessage(Text, MSG_INFO);
            ShownVolume = Volume;
            ShownMuted = Muted;
        }
    }

    if (PlayerActive()) {
        uint32_t Seconds = PlayerElapsedSeconds();
        if (Seconds != ShownSecond) {
            ShownSecond = Seconds;
            Flags |= DF_NOW;
        }
    } else {
        ShownSecond = 0xFFFFFFFF;
    }

    char HotText[HOTPLUG_TEXT];
    uint64_t HotTick;
    int HotSeen = 0;

    while (HotplugTake(HotText, HOTPLUG_TEXT, &HotTick)) {
        ToastAdd(HotText);
        HotSeen = 1;
    }

    if (HotSeen) {
        SyncVolumes();
    }

    if (ToastCount && TickCount >= ToastUntil) {
        ToastExpire();
    }

    if (Message[0] && TickCount >= MessageUntil) {
        Message[0] = 0;
        Flags |= DF_HINT;
    }
}

void
ExplorerRun(void)
{
    UiInit();

    ExWin = 0;
    ExW = UiW;
    ExH = UiH;

    if (ExW < 800 || ExH < 480 || !Layout()) {
        char Text[160];
        ErrorFormat(E_SCREEN_SMALL, "", Text, (int)sizeof(Text));
        ErrorLog("explorer", E_SCREEN_SMALL, "");
        ConsoleSetAttr(CONSOLE_ATTR_ERROR);
        ConsolePrint(Text);
        ConsolePutChar('\n');
        ConsoleSetAttr(CONSOLE_ATTR_NORMAL);
        return;
    }

    ExplorerPrepare();

    while (KeyboardGetKey() != 0) {
    }

    for (;;) {
        uint64_t IterStart = TickCount;
        int Key = KeyboardGetKey();

        if (Key != 0 && HandleKey(Key)) {
            break;
        }

        uint8_t Pressed;

        if (UiPollMouse(&Pressed)) {
            if (Pressed & 1) {
                HandleClick();
            } else if (Pressed & 2) {
                HandleRightClick();
            }

            if (MenuOpen) {
                int Hover = MenuItemAt(ExMX, ExMY);

                if (Hover != MenuHover) {
                    MenuHover = Hover;
                    Flags |= DF_MENU;
                }
            }
        }


        Housekeeping();

        uint32_t FlagsBefore = Flags;
        uint64_t FrameStart = TickCount;

        Present();

        uint64_t FrameEnd = TickCount;

        if (FrameEnd - IterStart >= 100) {
            KLog("EXPLORER: slow iteration ");
            KLogUInt(FrameEnd - IterStart);
            KLog(" ms, present ");
            KLogUInt(FrameEnd - FrameStart);
            KLog(" ms, flags ");
            KLogUInt(FlagsBefore);
            KLog("\n");
        }

        if (Key == 0) {
            TaskSleep(2);
        }
    }

    RestoreReadOnly();
    PlayerStop();
    UiCursorHide();
    UiCursorOff();
    ConsoleRefresh();
}

static void
UpdateMenuHover(void)
{
    if (MenuOpen) {
        int Hover = MenuItemAt(ExMX, ExMY);

        if (Hover != MenuHover) {
            MenuHover = Hover;
            Flags |= DF_MENU;
        }
    }
}

static void
ExplorerTask(void *Arg)
{
    (void)Arg;

    int MaxW;
    int MaxH;

    WmMaxClient(&MaxW, &MaxH);

    int CW = MaxW < 1100 ? MaxW : 1100;
    int CH = MaxH < 680 ? MaxH : 680;

    if (CW < 640) {
        WmPostMessage("Screen is too small for the explorer");
        ExplorerOpen = 0;
        return;
    }

    WINDOW *Win = WmCreate("Explorer", CW, CH);

    if (!Win) {
        ExplorerOpen = 0;
        return;
    }

    ExWin = Win;
    ExW = (uint32_t)CW;
    ExH = (uint32_t)CH;
    ExMX = -1;
    ExMY = -1;

    if (!Layout()) {
        WmDestroy(Win);
        ExWin = 0;
        ExplorerOpen = 0;
        return;
    }

    ExplorerPrepare();

    for (;;) {
        WM_EVENT Ev;
        int Done = 0;

        if (WmWait(Win, &Ev, 8)) {
            if (Ev.Type == WE_KEY) {
                Done = HandleKey(Ev.A);
            } else if (Ev.Type == WE_MOUSE_MOVE) {
                ExMX = Ev.A;
                ExMY = Ev.B;
                UpdateMenuHover();
            } else if (Ev.Type == WE_MOUSE_DOWN) {
                ExMX = Ev.A;
                ExMY = Ev.B;

                if (Ev.C & 1) {
                    HandleClick();
                } else if (Ev.C & 2) {
                    HandleRightClick();
                }

                UpdateMenuHover();
            } else if (Ev.Type == WE_CLOSE) {
                Done = 1;
            }
        }

        if (Done) {
            break;
        }

        Housekeeping();
        Present();
    }

    RestoreReadOnly();
    PlayerStop();
    WmDestroy(Win);
    ExWin = 0;
    ExplorerOpen = 0;
}

int
ExplorerSpawn(void)
{
    if (ExplorerOpen) {
        return -1;
    }

    ExplorerOpen = 1;

    if (WmSpawn("explorer", ExplorerTask, 0) != 0) {
        ExplorerOpen = 0;
        return -1;
    }

    return 0;
}
