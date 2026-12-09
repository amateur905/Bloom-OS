# 11. Applications

The system ships four built-in applications: the **file explorer**, the **viewer**, the **text editor** and the **audio player**. They run full screen from the shell and in windows on the desktop (see [Graphics and desktop](10-graphics-and-desktop.md)). This document lists their keys and error codes.

## 11.1 File explorer

Started with `explorer` (full screen) or from the desktop. It needs a screen of at least 800 by 480 (error E131 otherwise).

It has a volume sidebar, a list of the current folder, an information line and a playback bar at the bottom.

### Keyboard

| Key | Action |
|-----|--------|
| Arrows, PgUp, PgDn, Home, End | select |
| Enter | open a folder; play a WAV file; open any other file in the viewer; run a `.BAP`; ask before loading a `.BDR` |
| Backspace | go up one folder |
| Tab | switch volume |
| Space | pause or resume playback |
| a letter or digit | jump to the next entry starting with it |
| Esc | leave the explorer |
| Ctrl+S | cycle sorting: name, size, type |
| Ctrl+A | show or hide hidden files |
| Ctrl+R | refresh |
| Ctrl+D | show file details |
| Ctrl+N | new file or folder (also on right click); needs a writable volume |
| Ctrl+E | switch a USB volume to write mode |
| Ctrl+P | toggle autoplay of the next WAV in the folder |
| Ctrl+X | stop playback |
| Ctrl+Up, Ctrl+Down | volume |

The same commands are on the function keys for the Fn Lock mode where the keys send plain F1 to F12: F2 new file, F8 new folder, F3 sort, F4 details, F5 refresh, F6 hidden files, F7 autoplay. In the other Fn Lock mode the media keys work everywhere (explorer, viewer, shell): volume up and down, mute, and play/pause.

### Mouse

A click selects, a double click opens or plays. The playback bar at the bottom has Pause/Play, Stop and volume `-` and `+` buttons; a click on the volume number toggles mute (the volume line turns yellow while muted).

### Creating files and folders

On a volume in write mode, a right click or Ctrl+N opens a small dialog for a new file or folder; names up to 255 characters are accepted. The explorer switches a USB volume to write mode by itself when you create something and puts it back to read-only when you leave.

### Large folders

A folder with more than 1024 entries shows the first 1024 and a warning (E103).

### Status line and notices

Errors and warnings appear in the bottom line (red for errors, yellow for warnings) and are written to the kernel log: `dmesg explorer` and `dmesg viewer` show what went wrong. USB plug and unplug notices appear for 5 seconds in a small window at the bottom right.

## 11.2 Viewer

Opened by Enter on a file in the explorer, or in a desktop window.

| Key | Action |
|-----|--------|
| Arrows, PgUp, PgDn, Home, End | scroll |
| `/` | search |
| N | next match |
| H | switch between text and hex view |
| Esc or Backspace | back |

Files larger than 256 KB show their first 256 KB (warning E112). Binary files open in hex view (E113). Text is ASCII only; other bytes are drawn as `?`.

## 11.3 Text editor

Opened from the desktop (`desktop file`, the Open or run dialog, or by opening a file from the explorer). Several editors can be open at once.

- The whole file is loaded into memory with at least 64 KiB of free room for editing. A file that contains NUL bytes is refused as binary.
- Line endings are detected (LF or CRLF) and kept when saving.
- Editing keys: arrows, Home, End, PgUp, PgDn, Delete, Backspace, Enter. Tabs are shown 4 columns wide. A line-number gutter is shown on the left.
- **Ctrl+S** saves. The volume must be writable (`rw`, or Ctrl+E in the explorer for a USB volume); otherwise the message says so and nothing is changed.
- **Esc** or the red close button closes the window. With unsaved changes a prompt asks: **Y** saves and closes, **N** discards, **Esc** cancels.
- Text is ASCII only.

## 11.4 Audio player

The kernel player (`kernel/audio.c`, `ui/player.c`, `ui/wav.c`) streams WAV files from disk through the audio driver. It is used by `play`, `beep`, and the explorer.

- **Format:** WAV with PCM samples of 8, 16, 24 or 32 bits, 1 to 8 channels (extra channels are dropped, mono is duplicated), sample rates from 8 kHz to 192 kHz. MP3 and other compressed formats are not decoded; convert tracks to WAV first.
- **Streaming:** the real-time `audio` task (priority 20) reads the next block of the file while the previous one plays, so a track of any length plays without loading it into memory, and from any volume.
- **Control:** `play`, `stop`, `pause`, `resume`, `vol`, `mute` in the shell; Space, Ctrl+P, Ctrl+X, the media keys and the buttons in the explorer.
- **Volume:** applied in the codec if it has an adjustable output amplifier, otherwise by scaling samples. `vol` says which.
- Playback continues while you browse and view files and stops when the explorer is left. A background track started with `play` continues in the console and prints `[play] finished` when done.
- Without a sound driver (`HDA.BDR`) the player reports it and everything else works.

## 11.5 Error codes

| Code | Meaning |
|------|---------|
| E100 | no readable volumes found |
| E102 | cannot read folder |
| E103 | folder is large, first 1024 entries shown (warning) |
| E104 | name is too long to open |
| E105 | path is too long |
| E110 | cannot open file |
| E111 | read error while loading file |
| E112 | file is large, only the first 256 KB shown (warning) |
| E113 | binary file, opened in hex view (warning) |
| E114 | file is empty (warning) |
| E115 | too many lines, view truncated (warning) |
| E116 | internal viewer range error |
| E120 | sample rate not supported by the HDA driver |
| E121 | unsupported WAV format |
| E122 | HDA audio stream not available |
| E123 | not enough low memory for audio buffers |
| E124 | read error during playback |
| E125 | not a RIFF/WAVE file |
| E130 | internal selection error, auto-corrected |
| E131 | screen is too small, at least 800x480 needed |
| E140 | text not found (warning) |
| E141 | cannot read file details |
