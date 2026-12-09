# 9. Modules and programs

Loadable code uses its own file format, **BLM**. A file with the extension `.BDR` is a **driver**; a file with the extension `.BAP` is a **program**. Both are position-independent images that the kernel relocates into memory and starts through the `KERNEL_API` table. The boot-time part (how the files reach memory) is in [Boot process](03-boot-process.md).

## 9.1 The BLM file format

`common/blm.h` defines the 128-byte header:

| Field | Meaning |
|-------|---------|
| `Magic` | `0x314D4C42` ("BLM1" in memory) |
| `FormatVersion` | 1 |
| `Kind` | 1 = driver, 2 = program |
| `ApiVersion` | the `KERNEL_API` version the module was built for |
| `HeaderSize` | 128 |
| `ImageOffset`, `ImageSize` | where the image starts in the file and how long it is |
| `MemSize` | memory needed at run time (image plus zero-filled bss) |
| `EntryOffset` | offset of `module_init` or `program_main` inside the image |
| `RelocOffset`, `RelocCount` | table of relocations |
| `ImageCrc`, `HeaderCrc` | CRC32 of the image and of the header |
| `Name` (32 bytes), `Info` (48 bytes) | short name and one-line description |

After the header come the image bytes, padding to a 4-byte boundary and the **relocation table**: a list of 32-bit offsets, each pointing to a 64-bit slot in the image that holds an address relative to the start of the image. At load time the kernel adds the load address to every such slot.

## 9.2 How a module is built

Modules are normal C programs compiled as position-independent code and linked at address 0 with `modules/blm.ld` (sections `.text`, `.rodata`, `.data`, `.bss`; `.eh_frame`, comments and notes are dropped). The linker keeps relocations (`--emit-relocs`) and `tools/mkblm.py` turns the ELF into a BLM file:

```
mkblm.py module.elf OUT.BAP --kind program --name HELLO --info "Sample program" --api 1
```

`mkblm.py` refuses anything it cannot relocate and tells why: only relative relocations are accepted, so the module must be built with `-fPIC -fvisibility=hidden -fno-plt` (the `modules/Makefile` does this), and no relocation may point into bss or outside the image.

Rules for module code:

- no C library, no kernel symbols: the only way to call the kernel is through the `KERNEL_API` pointer;
- keep the pointer in a global that is declared `__attribute__((visibility("hidden")))` (the helper header `modules/include/kenv.h` already declares it as `K` and wraps the common calls: `KLog`, `Sleep`, `AllocPage` and so on);
- no SSE or floating point (the kernel does not save that state on task switches);
- everything runs in kernel mode with no isolation, so a bug in a module can crash the system.

## 9.3 Adding a module

1. Create `modules/drivers/<name>/` or `modules/apps/<name>/` with one or more `.c` and `.h` files. The folder name in upper case becomes the module name.
2. Add `API_<NAME> = <version>` and `INFO_<NAME> = <description>` to `modules/Makefile` (the API default is 1).
3. Run `make`; the result appears in `modules/out/` and is copied to `flash/BLOOM/`.
4. For a driver or program that should be loaded at boot, add a line `optional NAME.BDR` to `modules/MODULES.CFG`. Programs and drivers that are not in the list can still be started from any volume by path.

## 9.4 Loading

`ModLoadInit` validates every boot module that starts with the BLM magic; a file that does not is plain data (for example `TEST.MOD`). A module is accepted only if:

- the header and image CRC32 values match,
- `Kind` is 1 or 2, `HeaderSize` is 128 and the offsets and sizes lie inside the file,
- the entry point is inside the image and every relocation points to a full 8-byte slot inside the image,
- `ApiVersion` is not larger than the kernel's (currently 5).

To run, the loader allocates whole pages for `MemSize`, clears them, copies the image, applies the relocations and builds the API table. The table's `Version` field is the kernel's version and `Size` is the size of the table, so a module can check `Api->Size < sizeof(KERNEL_API)` before using functions added later.

### Drivers

A driver exports `int module_init(const KERNEL_API *Api)`. The kernel starts all valid drivers from the boot list in the order of `MODULES.CFG` after the splash screen. The return value decides what happens:

| Value | Name | Result |
|-------|------|--------|
| 0 | `BLM_INIT_OK` | the driver stays resident |
| 1 | `BLM_INIT_NO_DEVICE` | no matching hardware; unloaded, reason shown by `modules` |
| 2 | `BLM_INIT_FAILED` | failure; unloaded |
| 3 | `BLM_INIT_API_TOO_OLD` | the driver needs a newer API; unloaded |
| 4 | `BLM_INIT_BUSY` | the hardware is already in use |

`module_init` runs in the boot thread; it may not wait forever, and it registers what it provides (a block device, an `AUDIO_OPS` table or an `FS_DRIVER`) before returning. A driver whose name is already running cannot be loaded a second time. Drivers are never unloaded while the system runs.

Because file system drivers mount known partitions as soon as they register, **the order in `MODULES.CFG` rarely matters**; the shipped `MODULES.CFG` lists the file systems first (`FAT32`, `EXFAT`, `NTFS`) and the disk and sound drivers after them (`AHCI`, `NVME`, `HDA`).

### A minimal driver

```c
#include "kernel_api.h"

int
module_init(const KERNEL_API *Api)
{
    PCI_DEVICE_INFO Dev;

    if (!Api->PciFindByClass(0x04, 0x03, -1, 0, &Dev)) {
        return BLM_INIT_NO_DEVICE;
    }

    return Api->RegisterAudio(&Ops);
}
```

This is the shape of every driver: find the hardware through the API, set it up, register what it provides, and return a `BLM_INIT_*` code. Build it with `API_<NAME> = 2` because `PciFindByClass` and `RegisterAudio` are version 2 functions.

### Programs

A program exports `int program_main(const KERNEL_API *Api, int Argc, char **Argv)`. It runs as a task (in the console, the shell waits for it; in the desktop, it gets its own task). Its return value is printed as `exit code N`; its memory is freed when it returns.

### From a file instead of the boot list

Any `.BAP` or `.BDR` on a mounted volume can be started by path:

```
run usb0p1:/tools/hello.bap one two
load usb0p1:/tools/ntfs.bdr
```

`run NAME` still looks in the boot list first (file name or the name in the BLM header) and then treats the argument as a path. Files up to 8 MB are accepted and the checksums are verified before anything is loaded. In the explorer, Enter on a `.BAP` runs it full screen and waits for a key, and on a `.BDR` asks for Y before loading it.

## 9.5 The KERNEL_API table

`common/kernel_api.h` declares the table. New entries are only ever appended, so an old module built against version N works with every later kernel. A module declares the highest version it uses (`--api N`), and the kernel refuses a module that asks for more than it has.

| Version | Added (in order of appearance) | First used by |
|---------|--------------------------------|---------------|
| 1 | `Log`, `Print`, `PrintChar`, `PrintUInt`, `PrintHex`, `Alloc`, `AllocZero`, `Free`, `SleepMs`, `Crc32` | `HELLO` |
| 2 | `LogUInt`, `LogHex`, `AllocPageBelow4G`, `AllocPages`, `FreePage`, `PciFindByClass`, `PciRead32`, `PciWrite32`, `PciEnable`, `RegisterAudio` | `HDA` |
| 3 | `AllocPage`, `BlockRegister`, `BlockRegisterEx`, `BlockRegisterNext`, `BlockRemove`, `BlockSetWriter` | `AHCI`, `NVME` |
| 4 | `BlockRead`, `BlockWrite`, `BlockSync`, `RtcNow`, `FsRegisterDriver` | `FAT32`, `EXFAT`, `NTFS` |
| 5 | `WinCreate`, `WinDestroy`, `WinWait`, `WinSetTitle`, `WinPixels`, `WinPresent`, `WinFillRect`, `WinText`, `TickMs` | `WINDEMO` |

Functions appear in the structure in the order of this table. The version column follows the versions declared by the shipped modules (`API_<NAME>` in `modules/Makefile`) and the order of the functions in `common/kernel_api.h`.

Interfaces that modules fill in:

| Header | Interface | Used by |
|--------|-----------|---------|
| `common/block_ops.h` | block read, write and sync function types | disk drivers |
| `common/fs_driver.h`, `fs_types.h` | `FS_DRIVER` and `FAT_ENTRY` | file system drivers |
| `common/audio_ops.h` | `AUDIO_OPS` | sound drivers |
| `common/pci_info.h` | `PCI_DEVICE_INFO` | all PCI drivers |
| `common/rtc_time.h` | `RTC_TIME` | file systems |

A new kernel subsystem that drivers can plug into means a new `*_ops.h` in `common/` and a `Register...` function appended to the table.

## 9.6 Programs with windows (API 5)

Programs that need a window use the functions added in version 5. They work only while the desktop (`desktop` command) is running; without it `WinCreate` returns 0 and the program should print a message and return.

```
void     *WinCreate(const char *Title, int Width, int Height);
void      WinDestroy(void *Win);
int       WinWait(void *Win, KAPI_EVENT *Event, uint32_t TimeoutMs);
void      WinSetTitle(void *Win, const char *Title);
uint32_t *WinPixels(void *Win, int *Width, int *Height);
void      WinPresent(void *Win, int X, int Y, int Width, int Height);
void      WinFillRect(void *Win, int X, int Y, int Width, int Height, uint32_t Color);
void      WinText(void *Win, int X, int Y, const char *Text, uint32_t Color);
uint64_t  TickMs(void);
```

- `WinCreate` takes the size of the client area and returns an opaque handle, or 0.
- `WinWait` returns 1 when an event arrived and 0 on timeout; a timeout of 0 waits forever.
- `WinPixels` gives direct access to the window's pixels (`0x00RRGGBB`, row after row); after writing pixels yourself call `WinPresent` for the changed rectangle. `WinFillRect` and `WinText` (8x16 font, no background) publish their changes by themselves.

Events arrive in a `KAPI_EVENT` (`Type`, `A`, `B`, `C`):

| Type | Meaning |
|------|---------|
| `KE_KEY` | `A` = key code (the same codes as the keyboard driver) |
| `KE_MOUSE_DOWN`, `KE_MOUSE_UP` | `A`, `B` = position inside the window, `C` = buttons |
| `KE_MOUSE_MOVE` | `A`, `B` = position; `-1, -1` when the pointer leaves |
| `KE_CLOSE` | the red button was pressed: destroy the window and return |
| `KE_FOCUS` | `A` = 1 when the window gained focus, 0 when it lost it |

How a program lives in the desktop: it runs in its own task; windows it leaves open are closed when it returns; text written with `Print` goes to a terminal window that opens on the first output and stays open after the program ended, so output and exit code can be read. A program that ignores `KE_CLOSE` can be ended by pressing the red button a second time after more than a second; the program is then killed and **the memory it allocated is not returned**. Arguments: a program started from the desktop gets only its own name as `Argv[0]`.

`WINDEMO.BAP` is a complete sample (window, drawing, key and mouse events, frame counter). `HELLO.BDR` and `HELLO.BAP` are minimal samples for a driver and a program.

## 9.7 Shipped modules

| File | Kind | API | Purpose |
|------|------|-----|---------|
| `FAT32.BDR`, `EXFAT.BDR` | driver | 4 | file systems, read and write |
| `NTFS.BDR` | driver | 4 | file system, read only |
| `AHCI.BDR` | driver | 3 | SATA disk `sata0` |
| `NVME.BDR` | driver | 3 | NVMe disk `nvme0` |
| `HDA.BDR` | driver | 2 | Intel HD Audio |
| `HELLO.BDR`, `HELLO.BAP` | driver, program | 1 | samples |
| `WINDEMO.BAP` | program | 5 | window sample |
