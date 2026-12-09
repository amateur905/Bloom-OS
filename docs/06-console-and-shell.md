# 6. Console and shell

The console is the text interface the system boots into. It consists of the **console** (`ui/console.c`, a character grid drawn on the framebuffer) and the **shell** (`kernel/shell.c`, the command interpreter that runs in the boot task named `shell`).

## 6.1 The console

### Grid and drawing

- The grid is as large as the screen allows: `(width - 16) / 8` columns by `(height - 16) / 16` rows (8 pixel margin on every side, an 8x16 bitmap font), capped at 256 columns and 128 rows. On a 1280x800 screen that is 158 columns by 49 rows.
- Four **attributes** select the colour of text: normal (light grey), accent (white, used for the prompt and command names in `help`), error (red) and dim (dark grey, used for notices). The background is black.
- Text is written into the grid first; `ConsoleFlush` then redraws only the rows that changed, plus the cursor row, inside one `GfxBegin`/`GfxEnd` pair so the screen is updated once.
- The console understands `\n`, `\r` and `\b`. When the cursor passes the last row the whole grid scrolls up by one row. There is no scroll-back buffer: text that has scrolled off is gone (use `dmesg` to read system messages again).
- All console functions take a mutex, so several tasks may print at the same time; `ConsoleLock` and `ConsoleUnlock` let a task print a multi-part line without interleaving.
- `ConsoleSuspend(1)` stops drawing (used while the desktop owns the screen) and `ConsoleSuspend(0)` redraws everything.

### Output from modules

`KERNEL_API.Print` and its siblings write to the console once it is up. Before that, and in the desktop, the text goes to the kernel log or to the program's terminal window instead.

## 6.2 The shell

### Input

The prompt shows `bloom` and, when a folder has been selected, the volume and path: `bloom usb0p1:/music> `. The shell reads keys from the keyboard driver and supports:

| Key | Action |
|-----|--------|
| printable characters | appended to the line (at most 255 characters) |
| Backspace | deletes the last character |
| Up, Down | step through the history of the last 16 distinct commands |
| Enter | runs the line |

There is no cursor movement inside the line (Left, Right, Home, End and Delete are ignored) and no tab completion.

### Parsing

The line is split at spaces into at most 16 arguments. A double-quoted argument may contain spaces. A final argument `&` runs the command in the background (see below). The first word selects a command from the table; an unknown word prints `Unknown command: NAME`.

Paths have the form `volume:/folder/file`, for example `usb0p1:/docs/a.txt` or `sata0p2:/`. Names are matched without regard to case. Relative paths are resolved against the current folder set by `cd`. A path may be at most 512 characters.

### Idle work

While no key is pressed the shell wakes every 4 ms to: report that background playback finished (`[play] finished`), print USB plug and unplug messages from the hotplug task, show notices from finished background jobs, and flush the console. Notices appear above the prompt, in dim text, without disturbing the line being typed.

### Background jobs

`cp`, `sum`, `spin` and `sleep` accept a trailing `&`. The shell then starts a task for the command (nice 5), prints `[N] pid P` and returns to the prompt at once. When the job ends a notice `[N] ...` with the result appears. At most 8 jobs can exist at the same time. Other commands cannot be backgrounded.

## 6.3 Command reference

`help` prints every command with a one-line description. The full list follows, grouped by purpose.

### General

| Command | Description |
|---------|-------------|
| `help` | List commands. |
| `clear` | Clear the screen. |
| `echo [text]` | Print the arguments. |
| `mem` | Page and heap statistics (see [Memory management](04-memory-management.md)). |
| `heaptest [rounds]` | Randomised heap stress test, default 20000 rounds. |
| `heapcheck` | Verify all heap structures. |
| `dmesg [-n lines] [-c] [text ...]` | Print the kernel log. Up to 8 words may be given; a line is shown only if it contains all of them (case-insensitive, anywhere in the line). `-n` keeps only the last N lines of the result, `-c` clears the log afterwards. Example: `dmesg usb retry`. |
| `reboot`, `shutdown` | Restart or power off (see [Hardware drivers](07-hardware-drivers.md)). |

### Modules

| Command | Description |
|---------|-------------|
| `modules [name]` | List the boot modules with address, size, CRC32, kind and state. With a name it shows details and the first 64 bytes. |
| `run <program or path> [args]` | Run a `.BAP` program. A name is looked up in the boot list first (by file name or by the name in the BLM header); anything that looks like a path, or a name not found, is loaded from the file system. Prints `exit code N` when the program returns. |
| `load <path>` | Load a `.BDR` driver from a file and keep it resident. A driver whose name is already running is refused. |

### Hardware and devices

| Command | Description |
|---------|-------------|
| `lspci` | List all PCI functions found on all buses. |
| `disks` | List registered block devices. |
| `lsblk` | List disks and partitions with file system type and mount state. |
| `usb`, `usb list` | Scan the USB ports and mount new flash drives; `usb list` shows ports, speeds, vendor and product ids and disk names. |
| `hda` | Print the state of the audio controller. |
| `keytest` | Print raw keyboard scancodes until Esc is pressed. |

### Files

| Command | Description |
|---------|-------------|
| `ls`, `cd`, `pwd` | Browse. `cd` with no argument prints the current folder, like `pwd`; `cd usb0p1:/` selects a volume root. |
| `cat <file>` | Print a text file. |
| `hexdump <file> [offset] [length]` | Hex view. |
| `sum <file>` | CRC32 of a file. Works on read-only volumes; accepts `&`. |
| `mkdir`, `touch` | Create a folder; create an empty file or update the modified time. |
| `write <file> <text>`, `append <file> <text>` | Put text into a file, creating it when needed. Quotes are optional; `\n` and `\t` are expanded; a newline is added at the end. |
| `cp <src> <dst>` | Copy one file, overwriting an existing destination. The destination may be a folder (`cp sata0p1:/a.bin usb0p1:/`). Accepts `&`. |
| `mv <src> <dst>` | Move or rename inside one volume. |
| `rm`, `rmdir` | Delete a file or an empty folder. |
| `rw [volume]`, `ro [volume]` | Allow or forbid writing. Without a name `rw` lists every volume with its mode and `ro` locks all of them. |
| `protect [on|off]` | Show or change the protection of boot and internal volumes. |
| `sync` | Flush all writable volumes to the devices. |

Writing is described in [Storage and file systems](08-storage-and-file-systems.md).

### Audio

| Command | Description |
|---------|-------------|
| `play <file.wav>` | Play a WAV file in the background. Playback runs in the `audio` task while the shell stays usable. |
| `stop`, `pause`, `resume` | Control background playback. |
| `vol [0-100|+N|-N]` | Show or set the volume. |
| `mute` | Toggle mute. |
| `beep` | Play a test tone. |

### Tasks

| Command | Description |
|---------|-------------|
| `ps` | List tasks (see [Multitasking](05-multitasking.md)). |
| `kill <pid>` | Kill a task. |
| `nice <pid> <-20..19>` | Change the priority of a normal task. |
| `rt <pid> <0..99>` | Give a task real-time priority; 0 returns it to normal. |
| `spin [seconds] [nice]` | CPU load test; accepts `&`. |
| `sleep <seconds>` | Wait; accepts `&`. |

### Graphics

| Command | Description |
|---------|-------------|
| `explorer` | Full-screen file explorer ([Applications](11-applications.md)). |
| `desktop [file]` | Windowed desktop ([Graphics and desktop](10-graphics-and-desktop.md)); a file name opens it in an editor window. |

## 6.4 Kernel log (`dmesg`)

`KLog`, `KLogUInt` and `KLogHex` write into a 16 KiB buffer (`kernel/klog.c`). When it fills up, the older half is discarded at a line boundary. Subsystems prefix their lines (`PMM:`, `HEAP:`, `GFX:`, `XHCI:`, `USB:`, `Modload:`, `SCHED:`, `ACPI:` and so on), which is why searches like `dmesg xhci` work well. The explorer and viewer also write their error codes there (see [Applications](11-applications.md)).
