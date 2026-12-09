# 10. Graphics and desktop

All graphics go to the linear framebuffer that UEFI's Graphics Output Protocol provided. There is no GPU driver; the kernel draws with the CPU. The code is in `ui/gfx.c` (drawing), `ui/wm.c` (window manager and compositor), `ui/apps.c` (small desktop apps) and `ui/program.c` (programs in windows).

## 10.1 Pixels and drawing

A pixel is a 32-bit value `0x00RRGGBB`. The font is a built-in 8x16 bitmap font (ASCII only; other characters are drawn as `?`).

The basic functions are `PutPixel`, `FillRect`, `DrawChar`, `DrawCell` (a character with foreground and background), `DrawString` and `DrawUInt64`; `UiText` (text with a size limit) is built on them. `ui/ui.c` adds shared colours (`COL_TEXT`, `COL_DIM`, `COL_ACCENT`, ...) and small widgets used by the explorer, viewer and editor.

### Back buffer

When memory allows, `GfxBackInit` allocates a back buffer the size of the screen in system memory. Code draws into it and `GfxEnd` copies only the rectangle that changed to the framebuffer. This avoids flicker and is much faster, because reading and writing video memory is slow. Drawing code brackets one frame with `GfxBegin` and `GfxEnd`; nested pairs are counted, and the copy happens when the outermost `GfxEnd` runs. If the back buffer cannot be allocated, drawing goes straight to the framebuffer. The desktop needs the back buffer and a screen of at least 640 by 400.

### Cursor

The mouse pointer is drawn by software (`GfxCursorSet`) on top of the finished picture when the rows it covers are copied to the framebuffer, so moving it does not redraw windows.

### Write combining

See [Memory management](04-memory-management.md), section 4.3. It makes the copy to the framebuffer faster on machines where the firmware maps video memory as uncached.

## 10.2 Surfaces

A **surface** is a pixel buffer with a width and height that drawing functions can target instead of the screen. `GfxBegin` makes the calling task's surface (task-local slot 0, see [Multitasking](05-multitasking.md)) the target; if the task has none, drawing goes to the back buffer. This is why the explorer, viewer and editor run unchanged both full screen and in a window: the code calls the same drawing functions and does not know where the pixels end up.

## 10.3 The window manager

`desktop [file]` starts the window manager (`ui/wm.c`). It takes over the screen, the keyboard and the mouse, and suspends the text console until it quits.

### Structure

- **Compositor task.** One task owns the screen. It draws the wallpaper, then every window's surface in stacking order (the focused window on top), then the top bar, then the cursor. It handles all keyboard and mouse input and decides which window gets each event.
- **One task per window.** Every window has its own surface and its own task. The task draws into its surface and waits for events from a per-window queue.
- At most **16 windows** can exist at once.

### Events

The compositor sends these to the focused window (or the window under the pointer for mouse events): key presses, mouse down, mouse up, mouse move (with position `-1, -1` when the pointer leaves, so hover effects can be removed), focus change and close. They are the same events programs receive as `KAPI_EVENT` (see [Modules and programs](09-modules-and-programs.md)).

### Top bar

A strip along the top of the screen drawn as frosted glass: the area behind it is blurred and tinted. It contains:

- the **Bloom** menu with the items **Explorer**, **Open or run...**, **System monitor** and **Quit desktop** (Quit refuses while windows are open and says "Close all windows first" in the bar),
- one **button per window** to bring it to the front,
- the **clock**, read from the RTC.

### Windows

- Dragged by the title bar; clicking a window brings it to the front and focuses it.
- Closed by the **red circle**, which sends a close event so the program can ask first (the editor asks about unsaved changes). For programs that do not respond, see the force-close rule in [Modules and programs](09-modules-and-programs.md), section 9.6.
- New windows are placed with a cascade so they do not cover each other exactly.
- There is no resizing and no minimising.

### Desktop icons and keyboard

The desktop shows icons for the explorer, the open-file dialog and the system window; a double click starts them. **Esc** closes the desktop when no window is open.

### What runs in windows

| Application | Instances | Notes |
|-------------|-----------|-------|
| Explorer | one | opens files in new windows; needs a screen of at least 800x480 |
| Viewer | several | text and hex viewer |
| Editor | several | text editor; saving needs a writable volume |
| Open or run | one dialog at a time | type a path; `.BAP` and `.BDR` are started, other files open in the editor |
| System monitor | one | uptime, tasks, memory, windows, screen size |
| Terminal | one per started program | text output of `.BAP` programs |
| Programs | any | from `.BAP` files using the window API |

Opening a file in the explorer opens it in a new window. Saving follows the usual rules: the volume must be writable (`rw`, or Ctrl+E in the explorer for USB volumes).

## 10.4 Programs in windows

`ui/program.c` starts a `.BAP` program from the desktop in its own task, gives it a terminal window for `Print` output, implements the window functions of API version 5 on top of the window manager, and cleans up when the program ends: windows it left open are closed and its module memory is freed. The terminal is 80 columns by 25 rows and stays open after the program returns, showing its exit code. Force-closing a program that does not respond ends its task but cannot return memory it allocated itself.

A driver started from the desktop (`.BDR`) is loaded like `load` does and its messages also go to a terminal window.

## 10.5 The full-screen path

Without the desktop, programs started from the shell (`run`) and from the explorer (`launch`) take the screen over and wait for a key afterwards. The console, explorer and viewer work exactly as before in this mode; the windowed versions are the same code on a surface.

## 10.6 Limits

No GPU acceleration, no resizing, no minimising, no window icons, ASCII text only, 16 windows maximum, no clipboard, and no multi-monitor support.
