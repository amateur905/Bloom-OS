#include <stdint.h>
#include "editor.h"
#include "ui.h"
#include "errors.h"
#include "fs.h"
#include "keyboard.h"
#include "idt.h"
#include "pmm.h"
#include "sched.h"
#include "heap.h"
#include "wm.h"

#define FULL_MAX       (FS_PATH_MAX + FAT_NAME_MAX + 40)
#define IO_CHUNK       32768
#define MIN_HEADROOM   65536
#define TITLE_H        28
#define HINT_H         28
#define VROW           18
#define SCROLL_W       10
#define GUTTER_W       60
#define TEXT_X         68
#define TAB_WIDTH      4

#define ED_TITLE   0x01
#define ED_CONTENT 0x02
#define ED_HINT    0x04
#define ED_ALL     0x07

typedef struct {
    uint8_t *Text;
    uint32_t Len;
    uint32_t Cap;
    uint32_t *LineStart;
    uint32_t LineCap;
    int LineCount;
    uint32_t CurPos;
    int WantCol;
    int Top;
    int Left;
    int Rows;
    int Cols;
    int Dirty;
    int Crlf;
    int ClosePrompt;
    uint32_t Flags;
    char FullPath[FULL_MAX];
    char Title[FAT_NAME_MAX];
    char Detail[160];
    char Message[200];
    int MessageKind;
    uint64_t MessageUntil;
    uint32_t W;
    uint32_t H;
    int MX;
    int MY;
    WINDOW *Win;
} ED_STATE;

static ED_STATE LegacyState;

static ED_STATE *
St(void)
{
    ED_STATE *S = (ED_STATE *)TaskLocalGet(1);

    return S ? S : &LegacyState;
}

#define Text (St()->Text)
#define Len (St()->Len)
#define Cap (St()->Cap)
#define LineStart (St()->LineStart)
#define LineCap (St()->LineCap)
#define LineCount (St()->LineCount)
#define CurPos (St()->CurPos)
#define WantCol (St()->WantCol)
#define Top (St()->Top)
#define Left (St()->Left)
#define Rows (St()->Rows)
#define Cols (St()->Cols)
#define Dirty (St()->Dirty)
#define Crlf (St()->Crlf)
#define ClosePrompt (St()->ClosePrompt)
#define Flags (St()->Flags)
#define FullPath (St()->FullPath)
#define Title (St()->Title)
#define Detail (St()->Detail)
#define Message (St()->Message)
#define MessageKind (St()->MessageKind)
#define MessageUntil (St()->MessageUntil)
#define EdW (St()->W)
#define EdH (St()->H)
#define EdMX (St()->MX)
#define EdMY (St()->MY)

const char *
EditorDetail(void)
{
    return Detail;
}

static void
Say(int Kind, const char *Info)
{
    UiStrCopy(Message, Info, (int)sizeof(Message));
    MessageKind = Kind;
    MessageUntil = TickCount + 5000;
    Flags |= ED_HINT;
}

static void *
BufAlloc(uint64_t Bytes)
{
    uint64_t Pages = (Bytes + 4095) / 4096;

    if (Pages == 0 || Pages > 0xFFFFFFFFULL) {
        return 0;
    }

    return AllocPages((uint32_t)Pages);
}

static void
BufFree(void *Ptr, uint64_t Bytes)
{
    if (Ptr) {
        FreePageRun(Ptr, (uint32_t)((Bytes + 4095) / 4096));
    }
}

static void
MoveBytes(uint8_t *Dst, const uint8_t *Src, uint64_t Count)
{
    if (Count == 0 || Dst == Src) {
        return;
    }

    if (Dst < Src) {
        __asm__ __volatile__("cld; rep movsb" : "+D"(Dst), "+S"(Src), "+c"(Count) : : "memory");
    } else {
        Dst += Count - 1;
        Src += Count - 1;
        __asm__ __volatile__("std; rep movsb; cld" : "+D"(Dst), "+S"(Src), "+c"(Count) : : "memory");
    }
}

static int
EnsureTextCap(uint64_t Need)
{
    if (Need <= Cap) {
        return 1;
    }

    uint64_t NewCap = (uint64_t)Cap + (uint64_t)Cap / 2;

    if (NewCap < Need + MIN_HEADROOM) {
        NewCap = Need + MIN_HEADROOM;
    }

    uint8_t *Fresh = BufAlloc(NewCap);

    if (!Fresh) {
        return 0;
    }

    MoveBytes(Fresh, Text, Len);
    BufFree(Text, Cap);
    Text = Fresh;
    Cap = (uint32_t)(((NewCap + 4095) / 4096) * 4096);
    return 1;
}

static int
EnsureLineCap(uint64_t Need)
{
    if (Need <= LineCap) {
        return 1;
    }

    uint64_t NewCap = (uint64_t)LineCap + (uint64_t)LineCap / 2;

    if (NewCap < Need + 4096) {
        NewCap = Need + 4096;
    }

    uint32_t *Fresh = BufAlloc(NewCap * 4);

    if (!Fresh) {
        return 0;
    }

    for (int i = 0; i < LineCount; i++) {
        Fresh[i] = LineStart[i];
    }

    BufFree(LineStart, (uint64_t)LineCap * 4);
    LineStart = Fresh;
    LineCap = (uint32_t)NewCap;
    return 1;
}

static void
FreeBuffers(void)
{
    BufFree(Text, Cap);
    BufFree(LineStart, (uint64_t)LineCap * 4);
    Text = 0;
    LineStart = 0;
    Cap = 0;
    LineCap = 0;
}

static int
BuildAllLines(void)
{
    uint64_t Count = 1;

    for (uint32_t i = 0; i < Len; i++) {
        if (Text[i] == '\n') {
            Count++;
        }
    }

    if (!EnsureLineCap(Count + 1)) {
        return 0;
    }

    LineCount = 1;
    LineStart[0] = 0;

    for (uint32_t i = 0; i < Len; i++) {
        if (Text[i] == '\n') {
            LineStart[LineCount++] = i + 1;
        }
    }

    return 1;
}

static uint32_t
LineEnd(int L)
{
    uint32_t End = (L + 1 < LineCount) ? LineStart[L + 1] - 1 : Len;

    if (L + 1 < LineCount && End > LineStart[L] && Text[End - 1] == '\r') {
        End--;
    }

    return End;
}

static int
LineOf(uint32_t Pos)
{
    int Lo = 0;
    int Hi = LineCount - 1;

    while (Lo < Hi) {
        int Mid = (Lo + Hi + 1) / 2;

        if (LineStart[Mid] <= Pos) {
            Lo = Mid;
        } else {
            Hi = Mid - 1;
        }
    }

    return Lo;
}

static int
IsCont(uint8_t c)
{
    return (c & 0xC0) == 0x80;
}

static uint32_t
NextChar(uint32_t Pos)
{
    Pos++;

    while (Pos < Len && IsCont(Text[Pos])) {
        Pos++;
    }

    return Pos;
}

static uint32_t
PrevChar(uint32_t Pos)
{
    if (Pos == 0) {
        return 0;
    }

    Pos--;

    while (Pos > 0 && IsCont(Text[Pos])) {
        Pos--;
    }

    return Pos;
}

static int
ColumnAt(int L, uint32_t Pos)
{
    int Col = 0;
    uint32_t P = LineStart[L];

    while (P < Pos && P < Len) {
        if (Text[P] == '\t') {
            Col += TAB_WIDTH - (Col % TAB_WIDTH);
        } else {
            Col++;
        }

        P = NextChar(P);
    }

    return Col;
}

static uint32_t
PosAtColumn(int L, int Want)
{
    int Col = 0;
    uint32_t P = LineStart[L];
    uint32_t End = LineEnd(L);

    while (P < End) {
        int Width = 1;

        if (Text[P] == '\t') {
            Width = TAB_WIDTH - (Col % TAB_WIDTH);
        }

        if (Col + Width > Want) {
            if (Want - Col > Width / 2 && Width > 1) {
                P = NextChar(P);
            }
            break;
        }

        Col += Width;
        P = NextChar(P);
    }

    return P;
}

static void
EnsureVisible(void)
{
    int L = LineOf(CurPos);
    int Col = ColumnAt(L, CurPos);

    if (L < Top) {
        Top = L;
    }

    if (L >= Top + Rows) {
        Top = L - Rows + 1;
    }

    if (Top < 0) {
        Top = 0;
    }

    if (Col < Left) {
        Left = Col;
    }

    if (Col >= Left + Cols) {
        Left = Col - Cols + 1;
    }

    if (Left < 0) {
        Left = 0;
    }
}

static void
Changed(void)
{
    EnsureVisible();
    Flags |= ED_CONTENT | ED_TITLE;
}

static void
SetCursor(uint32_t Pos, int KeepWant)
{
    CurPos = Pos;

    if (!KeepWant) {
        WantCol = ColumnAt(LineOf(CurPos), CurPos);
    }

    Changed();
}

static int
InsertBytes(const uint8_t *Data, uint32_t Count)
{
    int NewLines = 0;

    for (uint32_t i = 0; i < Count; i++) {
        if (Data[i] == '\n') {
            NewLines++;
        }
    }

    if (!EnsureTextCap((uint64_t)Len + Count) || !EnsureLineCap((uint64_t)LineCount + (uint64_t)NewLines + 1)) {
        Say(1, "not enough memory to insert text");
        return 0;
    }

    int L = LineOf(CurPos);

    MoveBytes(Text + CurPos + Count, Text + CurPos, Len - CurPos);

    for (uint32_t i = 0; i < Count; i++) {
        Text[CurPos + i] = Data[i];
    }

    int Tail = LineCount - L - 1;

    for (int i = Tail - 1; i >= 0; i--) {
        LineStart[L + 1 + NewLines + i] = LineStart[L + 1 + i] + Count;
    }

    int K = L + 1;

    for (uint32_t i = 0; i < Count; i++) {
        if (Data[i] == '\n') {
            LineStart[K++] = CurPos + i + 1;
        }
    }

    LineCount += NewLines;
    Len += Count;
    CurPos += Count;
    Dirty = 1;
    SetCursor(CurPos, 0);
    return 1;
}

static void
DeleteRange(uint32_t From, uint32_t To)
{
    if (To <= From || To > Len) {
        return;
    }

    uint32_t Count = To - From;
    int LFrom = LineOf(From);
    int LTo = LineOf(To);
    int Removed = LTo - LFrom;

    MoveBytes(Text + From, Text + To, Len - To);

    for (int i = LTo + 1; i < LineCount; i++) {
        LineStart[i - Removed] = LineStart[i] - Count;
    }

    LineCount -= Removed;
    Len -= Count;
    CurPos = From;
    Dirty = 1;
    SetCursor(CurPos, 0);
}

static void
KeyBackspace(void)
{
    if (CurPos == 0) {
        return;
    }

    uint32_t From = PrevChar(CurPos);

    if (Text[CurPos - 1] == '\n' && CurPos >= 2 && Text[CurPos - 2] == '\r') {
        From = CurPos - 2;
    }

    DeleteRange(From, CurPos);
}

static void
KeyDelete(void)
{
    if (CurPos >= Len) {
        return;
    }

    uint32_t To = NextChar(CurPos);

    if (Text[CurPos] == '\r' && CurPos + 1 < Len && Text[CurPos + 1] == '\n') {
        To = CurPos + 2;
    }

    DeleteRange(CurPos, To);
}

static void
KeyEnter(void)
{
    static const uint8_t Lf[1] = {'\n'};
    static const uint8_t CrLf[2] = {'\r', '\n'};

    if (Crlf) {
        InsertBytes(CrLf, 2);
    } else {
        InsertBytes(Lf, 1);
    }
}

static void
KeyLeft(void)
{
    int L = LineOf(CurPos);

    if (CurPos > LineStart[L]) {
        SetCursor(PrevChar(CurPos), 0);
    } else if (L > 0) {
        SetCursor(LineEnd(L - 1), 0);
    }
}

static void
KeyRight(void)
{
    int L = LineOf(CurPos);

    if (CurPos < LineEnd(L)) {
        SetCursor(NextChar(CurPos), 0);
    } else if (L + 1 < LineCount) {
        SetCursor(LineStart[L + 1], 0);
    }
}

static void
MoveLines(int Delta)
{
    int L = LineOf(CurPos);
    int Target = L + Delta;

    if (Target < 0) {
        Target = 0;
    }

    if (Target >= LineCount) {
        Target = LineCount - 1;
    }

    if (Target == L) {
        if (Delta < 0) {
            SetCursor(LineStart[0], 0);
        } else {
            SetCursor(LineEnd(LineCount - 1), 0);
        }
        return;
    }

    SetCursor(PosAtColumn(Target, WantCol), 1);
}

static int
SaveFile(void)
{
    FS_NODE Node;
    int Status = FsResolve(FullPath, &Node);

    if (Status != FS_OK) {
        Say(1, FsErrorText(Status));
        return 0;
    }

    uint32_t Off = 0;

    while (Off < Len) {
        uint32_t Chunk = Len - Off;

        if (Chunk > IO_CHUNK) {
            Chunk = IO_CHUNK;
        }

        uint32_t Put = FsWrite(&Node, Off, Text + Off, Chunk);

        if (Put != Chunk) {
            int Err = FsLastWriteError();
            Say(1, FsErrorText(Err == FS_OK ? FS_ERR_IO : Err));
            return 0;
        }

        Off += Chunk;
    }

    Status = FsTruncate(&Node, Len);

    if (Status != FS_OK) {
        Say(1, FsErrorText(Status));
        return 0;
    }

    Dirty = 0;

    char Info[48];
    char Num[24];
    UiStrCopy(Info, "Saved ", (int)sizeof(Info));
    UiUIntToText(Len, Num);
    UiStrAppend(Info, Num, (int)sizeof(Info));
    UiStrAppend(Info, " bytes", (int)sizeof(Info));
    Say(0, Info);
    Flags |= ED_TITLE;
    return 1;
}

static int
LoadFile(const char *Path)
{
    FS_NODE Node;
    int Status = FsResolve(Path, &Node);

    Detail[0] = 0;
    Len = 0;

    if (Status != FS_OK) {
        UiStrCopy(Detail, FsErrorText(Status), (int)sizeof(Detail));
        return E_FILE_OPEN;
    }

    if (Node.IsDir) {
        UiStrCopy(Detail, "is a folder", (int)sizeof(Detail));
        return E_FILE_OPEN;
    }

    uint32_t Want = Node.Entry.Size;
    uint64_t Wanted = (uint64_t)Want + (uint64_t)Want / 4 + MIN_HEADROOM;

    Text = BufAlloc(Wanted);

    if (!Text) {
        UiStrCopy(Detail, "not enough memory to open this file", (int)sizeof(Detail));
        return E_FILE_OPEN;
    }

    Cap = (uint32_t)(((Wanted + 4095) / 4096) * 4096);

    while (Len < Want) {
        uint32_t Chunk = Want - Len;

        if (Chunk > IO_CHUNK) {
            Chunk = IO_CHUNK;
        }

        uint32_t Got = FsRead(&Node, Len, Text + Len, Chunk);

        if (Got == 0 || Got > Chunk) {
            UiStrCopy(Detail, "the file could not be read completely", (int)sizeof(Detail));
            return E_FILE_READ;
        }

        Len += Got;
    }

    for (uint32_t i = 0; i < Len; i++) {
        if (Text[i] == 0) {
            UiStrCopy(Detail, "binary file, use the viewer instead", (int)sizeof(Detail));
            return E_FILE_OPEN;
        }
    }

    Crlf = 0;

    for (uint32_t i = 0; i < Len; i++) {
        if (Text[i] == '\n') {
            Crlf = i > 0 && Text[i - 1] == '\r';
            break;
        }
    }

    if (!BuildAllLines()) {
        UiStrCopy(Detail, "not enough memory to index this file", (int)sizeof(Detail));
        return E_FILE_OPEN;
    }

    return 0;
}

static void
DrawScrollbar(void)
{
    uint32_t Height = EdH - TITLE_H - HINT_H;
    uint32_t X = EdW - SCROLL_W;

    FillRect(X, TITLE_H, SCROLL_W, Height, COL_TRACK);

    if (LineCount <= Rows) {
        return;
    }

    uint32_t Thumb = Height * (uint32_t)Rows / (uint32_t)LineCount;

    if (Thumb < 20) {
        Thumb = 20;
    }

    uint32_t Span = Height - Thumb;
    int Range = LineCount - Rows;
    uint32_t Y = TITLE_H + (Range > 0 ? Span * (uint32_t)Top / (uint32_t)Range : 0);

    FillRect(X, Y, SCROLL_W, Thumb, COL_FILE);
}

static void
DrawLine(int L, uint32_t Y, int Current)
{
    char Num[24];
    uint32_t Width = EdW - SCROLL_W;

    if (Current) {
        FillRect(GUTTER_W, Y - 2, Width - GUTTER_W, VROW, COL_BG_ALT);
    }

    UiUIntToText((uint64_t)(L + 1), Num);
    UiText(GUTTER_W - 8 - (uint32_t)UiStrLen(Num) * FONT_WIDTH, Y, Num, Current ? COL_ACCENT : COL_DIM, 8);

    int Col = 0;
    uint32_t P = LineStart[L];
    uint32_t End = LineEnd(L);

    while (P < End) {
        uint8_t c = Text[P];
        int W = 1;
        char Glyph = (char)c;
        uint32_t Next = NextChar(P);

        if (c == '\t') {
            W = TAB_WIDTH - (Col % TAB_WIDTH);
            Glyph = ' ';
        } else if (c < 32 || c >= 127) {
            Glyph = '?';
        }

        if (Col + W > Left && Col < Left + Cols && Glyph != ' ') {
            DrawChar(TEXT_X + (uint32_t)(Col - Left) * FONT_WIDTH, Y, Glyph, Glyph == '?' ? COL_DIM : COL_TEXT);
        }

        Col += W;
        P = Next;

        if (Col >= Left + Cols) {
            break;
        }
    }
}

static void
DrawContent(void)
{
    uint32_t Height = EdH - TITLE_H - HINT_H;
    uint32_t Width = EdW - SCROLL_W;
    int CurLine = LineOf(CurPos);

    FillRect(0, TITLE_H, Width, Height, COL_BG);
    FillRect(0, TITLE_H, GUTTER_W, Height, COL_PANEL);

    for (int r = 0; r < Rows; r++) {
        int L = Top + r;

        if (L >= LineCount) {
            break;
        }

        DrawLine(L, TITLE_H + 6 + (uint32_t)r * VROW, L == CurLine);
    }

    int Col = ColumnAt(CurLine, CurPos) - Left;
    int Row = CurLine - Top;

    if (Row >= 0 && Row < Rows && Col >= 0 && Col <= Cols) {
        FillRect(TEXT_X + (uint32_t)Col * FONT_WIDTH, TITLE_H + 4 + (uint32_t)Row * VROW, 2, VROW - 2, COL_ACCENT);
    }

    DrawScrollbar();
}

static void
DrawTitle(void)
{
    char Info[96];
    char Num[24];
    int L = LineOf(CurPos);

    FillRect(0, 0, EdW, TITLE_H, COL_HEADER);
    FillRect(8, 2, 56, 24, COL_BUTTON);
    UiText(8 + 12, 6, St()->Win ? "Close" : "Back", COL_TEXT, 6);

    char Name[FAT_NAME_MAX + 4];
    UiStrCopy(Name, Title, (int)sizeof(Name));

    if (Dirty) {
        UiStrAppend(Name, " *", (int)sizeof(Name));
    }

    UiText(76, 6, Name, Dirty ? COL_WARN : COL_ACCENT, (int)((EdW - 76 - 420) / FONT_WIDTH));

    Info[0] = 0;
    UiStrAppend(Info, "Ln ", (int)sizeof(Info));
    UiUIntToText((uint64_t)(L + 1), Num);
    UiStrAppend(Info, Num, (int)sizeof(Info));
    UiStrAppend(Info, ", Col ", (int)sizeof(Info));
    UiUIntToText((uint64_t)(ColumnAt(L, CurPos) + 1), Num);
    UiStrAppend(Info, Num, (int)sizeof(Info));
    UiStrAppend(Info, "   ", (int)sizeof(Info));
    UiFormatSize(Len, Num);
    UiStrAppend(Info, Num, (int)sizeof(Info));
    UiStrAppend(Info, Crlf ? "   CRLF" : "   LF", (int)sizeof(Info));
    UiText(EdW - 410, 6, Info, COL_DIM, 38);

    FillRect(EdW - 130, 2, 120, 24, Dirty ? COL_SELECT : COL_BUTTON);
    UiText(EdW - 130 + 36, 6, "Save", COL_TEXT, 6);
}

static void
DrawHint(void)
{
    uint32_t Y = EdH - HINT_H;
    int Fit = (int)((EdW - 24) / FONT_WIDTH);

    FillRect(0, Y, EdW, HINT_H, COL_PANEL);

    if (ClosePrompt) {
        UiText(12, Y + 6, "Unsaved changes.  Y - save and close,  N - discard and close,  Esc - keep editing", COL_WARN, Fit);
        return;
    }

    if (Message[0]) {
        UiText(12, Y + 6, Message, MessageKind == 1 ? COL_ERROR : COL_ACCENT, Fit);
        return;
    }

    UiText(12, Y + 6, "Ctrl+S save   Esc close   Arrows/Home/End/PgUp/PgDn move   Tab inserts 4 spaces", COL_DIM, Fit);
}

static void
Present(void)
{
    if (St()->Win) {
        if (Flags) {
            GfxBegin();

            if (Flags & ED_CONTENT) {
                DrawContent();
            }
            if (Flags & ED_TITLE) {
                DrawTitle();
            }
            if (Flags & ED_HINT) {
                DrawHint();
            }

            Flags = 0;
            GfxEnd();
        }

        return;
    }

    GfxBegin();

    if (Flags) {
        if (!GfxHasBack()) {
            UiCursorHide();
        }

        if (Flags & ED_CONTENT) {
            DrawContent();
        }
        if (Flags & ED_TITLE) {
            DrawTitle();
        }
        if (Flags & ED_HINT) {
            DrawHint();
        }

        Flags = 0;
    }

    UiCursorPrepare();
    GfxEnd();
    UiCursorRedraw();
}

static int
RequestClose(void)
{
    if (!Dirty) {
        return 1;
    }

    ClosePrompt = 1;
    Message[0] = 0;
    Flags |= ED_HINT;
    return 0;
}

static int
HandleKey(int Key)
{
    if (ClosePrompt) {
        if (Key == 'y' || Key == 'Y') {
            ClosePrompt = 0;

            if (SaveFile()) {
                return 1;
            }

            Flags |= ED_HINT;
            return 0;
        }

        if (Key == 'n' || Key == 'N') {
            return 1;
        }

        if (Key == 27) {
            ClosePrompt = 0;
            Flags |= ED_HINT;
        }

        return 0;
    }

    switch (Key) {
    case 27:
        return RequestClose();
    case 0x13:
        SaveFile();
        break;
    case '\n':
        KeyEnter();
        break;
    case '\b':
        KeyBackspace();
        break;
    case '\t': {
        static const uint8_t Spaces[TAB_WIDTH] = {' ', ' ', ' ', ' '};
        int Col = ColumnAt(LineOf(CurPos), CurPos);
        InsertBytes(Spaces, (uint32_t)(TAB_WIDTH - (Col % TAB_WIDTH)));
        break;
    }
    case KEY_DELETE:
        KeyDelete();
        break;
    case KEY_LEFT:
        KeyLeft();
        break;
    case KEY_RIGHT:
        KeyRight();
        break;
    case KEY_UP:
        MoveLines(-1);
        break;
    case KEY_DOWN:
        MoveLines(1);
        break;
    case KEY_PGUP:
        MoveLines(-(Rows - 1));
        break;
    case KEY_PGDN:
        MoveLines(Rows - 1);
        break;
    case KEY_HOME:
        SetCursor(LineStart[LineOf(CurPos)], 0);
        break;
    case KEY_END:
        SetCursor(LineEnd(LineOf(CurPos)), 0);
        break;
    default:
        if (Key >= 32 && Key <= 126) {
            uint8_t Ch = (uint8_t)Key;
            InsertBytes(&Ch, 1);
        }
        break;
    }

    if (Message[0] && Key != 0 && Key != 0x13) {
        Message[0] = 0;
        Flags |= ED_HINT;
    }

    return 0;
}

static int
HandleClick(void)
{
    if (ClosePrompt) {
        ClosePrompt = 0;
        Flags |= ED_HINT;
        return 0;
    }

    if (UiInside(EdMX, EdMY, 8, 2, 56, 24)) {
        return RequestClose();
    }

    if (UiInside(EdMX, EdMY, EdW - 130, 2, 120, 24)) {
        SaveFile();
        return 0;
    }

    if (UiInside(EdMX, EdMY, GUTTER_W, TITLE_H, EdW - GUTTER_W - SCROLL_W, EdH - TITLE_H - HINT_H)) {
        int L = Top + (EdMY - (int)TITLE_H - 4) / VROW;
        int Col = Left + (EdMX - (int)TEXT_X + FONT_WIDTH / 2) / FONT_WIDTH;

        if (L < 0) {
            L = 0;
        }

        if (L >= LineCount) {
            L = LineCount - 1;
        }

        if (Col < 0) {
            Col = 0;
        }

        SetCursor(PosAtColumn(L, Col), 0);
        return 0;
    }

    if (UiInside(EdMX, EdMY, EdW - SCROLL_W, TITLE_H, SCROLL_W, EdH - TITLE_H - HINT_H)) {
        int Mid = (int)(TITLE_H + (EdH - TITLE_H - HINT_H) / 2);
        MoveLines(EdMY < Mid ? -(Rows - 1) : Rows - 1);
    }

    return 0;
}

int
EditorRun(const char *Path, const char *Name)
{
    int Status = LoadFile(Path);

    if (Status != 0) {
        FreeBuffers();
        ErrorLog("editor", Status, Detail);
        return Status;
    }

    UiStrCopy(FullPath, Path, FULL_MAX);
    UiStrCopy(Title, Name, (int)sizeof(Title));

    St()->Win = 0;
    EdW = UiW;
    EdH = UiH;

    Rows = (int)((EdH - TITLE_H - HINT_H - 8) / VROW);
    Cols = (int)((EdW - TEXT_X - 16 - SCROLL_W) / FONT_WIDTH);

    if (Rows < 4 || Cols < 20) {
        UiStrCopy(Detail, "editor area is too small", (int)sizeof(Detail));
        FreeBuffers();
        ErrorLog("editor", E_VIEW_RANGE, Detail);
        return E_VIEW_RANGE;
    }

    CurPos = 0;
    WantCol = 0;
    Top = 0;
    Left = 0;
    Dirty = 0;
    ClosePrompt = 0;
    Message[0] = 0;
    MessageUntil = 0;

    GfxFillScreenDeferred(COL_BG);
    Flags = ED_ALL;

    while (KeyboardGetKey() != 0) {
    }

    for (;;) {
        int Key = KeyboardGetKey();

        if (Key != 0 && HandleKey(Key)) {
            break;
        }

        uint8_t Pressed;

        if (UiPollMouse(&Pressed) && (Pressed & 1)) {
            EdMX = UiMouseX;
            EdMY = UiMouseY;

            if (HandleClick()) {
                break;
            }
        }

        if (Message[0] && TickCount >= MessageUntil) {
            Message[0] = 0;
            Flags |= ED_HINT;
        }

        Present();

        if (Key == 0) {
            TaskSleep(2);
        }
    }

    UiCursorHide();
    UiCursorOff();
    FreeBuffers();
    return 0;
}

typedef struct {
    char Path[FULL_MAX];
    char Name[FAT_NAME_MAX];
} ED_LAUNCH;

static const char *
PathBase(const char *Path)
{
    const char *Last = Path;

    for (const char *p = Path; *p; p++) {
        if (*p == '/' || *p == ':') {
            Last = p + 1;
        }
    }

    return Last;
}

static void
WindowTitle(WINDOW *Win)
{
    char Name[FAT_NAME_MAX + 4];

    UiStrCopy(Name, Title, (int)sizeof(Name));

    if (Dirty) {
        UiStrAppend(Name, " *", (int)sizeof(Name));
    }

    WmSetTitle(Win, Name);
}

static void
ShowOpenError(const char *Name, int Status, const char *Info)
{
    char Reason[160];

    ErrorFormat(Status, Info, Reason, (int)sizeof(Reason));

    WINDOW *Win = WmCreate("Editor", 520, 120);

    if (!Win) {
        return;
    }

    GfxBegin();
    FillRect(0, 0, 520, 120, COL_BG);
    UiText(20, 18, "Cannot open this file", COL_ERROR, 60);
    UiText(20, 44, Name, COL_TEXT, 60);
    UiText(20, 72, Reason, COL_DIM, 60);
    GfxEnd();

    for (;;) {
        WM_EVENT Ev;

        if (!WmWait(Win, &Ev, 0)) {
            continue;
        }

        if (Ev.Type == WE_CLOSE || (Ev.Type == WE_KEY && (Ev.A == 27 || Ev.A == '\n'))) {
            break;
        }
    }

    WmDestroy(Win);
}

static void
EditorTask(void *Arg)
{
    ED_LAUNCH *Launch = (ED_LAUNCH *)Arg;
    ED_STATE *S = (ED_STATE *)kzalloc(sizeof(ED_STATE));

    if (!S) {
        kfree(Launch);
        return;
    }

    TaskLocalSet(1, S);

    int Status = LoadFile(Launch->Path);

    if (Status != 0) {
        ErrorLog("editor", Status, Detail);
        ShowOpenError(Launch->Name, Status, Detail);
        FreeBuffers();
        TaskLocalSet(1, 0);
        kfree(S);
        kfree(Launch);
        return;
    }

    UiStrCopy(FullPath, Launch->Path, FULL_MAX);
    UiStrCopy(Title, Launch->Name, (int)sizeof(Title));

    int MaxW;
    int MaxH;

    WmMaxClient(&MaxW, &MaxH);

    int CW = MaxW < 920 ? MaxW : 920;
    int CH = MaxH < 620 ? MaxH : 620;

    WINDOW *Win = WmCreate(Launch->Name, CW, CH);

    if (!Win) {
        FreeBuffers();
        TaskLocalSet(1, 0);
        kfree(S);
        kfree(Launch);
        return;
    }

    St()->Win = Win;
    EdW = (uint32_t)CW;
    EdH = (uint32_t)CH;

    Rows = (int)((EdH - TITLE_H - HINT_H - 8) / VROW);
    Cols = (int)((EdW - TEXT_X - 16 - SCROLL_W) / FONT_WIDTH);

    CurPos = 0;
    WantCol = 0;
    Top = 0;
    Left = 0;
    Dirty = 0;
    ClosePrompt = 0;
    Message[0] = 0;
    MessageUntil = 0;
    Flags = ED_ALL;

    int ShownDirty = 0;

    for (;;) {
        Present();

        WM_EVENT Ev;
        int Got = WmWait(Win, &Ev, Message[0] ? 200 : 0);
        int Done = 0;

        if (Got) {
            if (Ev.Type == WE_KEY) {
                Done = HandleKey(Ev.A);
            } else if (Ev.Type == WE_MOUSE_DOWN && (Ev.C & 1)) {
                EdMX = Ev.A;
                EdMY = Ev.B;
                Done = HandleClick();
            } else if (Ev.Type == WE_CLOSE) {
                Done = RequestClose();
            }
        }

        if (Done) {
            break;
        }

        if (Message[0] && TickCount >= MessageUntil) {
            Message[0] = 0;
            Flags |= ED_HINT;
        }

        if (Dirty != ShownDirty) {
            ShownDirty = Dirty;
            Flags |= ED_TITLE;
            WindowTitle(Win);
        }
    }

    FreeBuffers();
    WmDestroy(Win);
    TaskLocalSet(1, 0);
    kfree(S);
    kfree(Launch);
}

int
EditorSpawn(const char *Path, const char *Name)
{
    ED_LAUNCH *Launch = (ED_LAUNCH *)kzalloc(sizeof(ED_LAUNCH));

    if (!Launch) {
        return -1;
    }

    UiStrCopy(Launch->Path, Path, FULL_MAX);
    UiStrCopy(Launch->Name, (Name && Name[0]) ? Name : PathBase(Path), FAT_NAME_MAX);

    if (WmSpawn("editor", EditorTask, Launch) != 0) {
        kfree(Launch);
        return -1;
    }

    return 0;
}
