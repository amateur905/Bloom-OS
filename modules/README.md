# Boot modules

The bootloader reads `BLOOM/MODULES.CFG` from the drive it was started from, loads every listed file into memory and hands the kernel a table (name, address, size, CRC32, status). The kernel verifies the checksums and shows the result with the `modules` command.

`MODULES.CFG` format, one module per line:

```
required NAME.MOD
optional NAME.MOD
```

Blank lines and lines starting with `#` or `;` are ignored. Names are plain file names inside the `BLOOM` folder, up to 31 characters, at most 32 modules, config file up to 4096 bytes.

`make flash` from the repository root copies `MODULES.CFG`, every `*.MOD` file from this folder and the built `out/*.BDR` and `out/*.BAP` files into `flash/BLOOM/`.

`TEST.MOD` is a plain text file used to check the handoff. Files with `.BDR` and `.BAP` extensions are built from `drivers/` and `apps/` in this folder and are in the BLM format, see the main README.

Shipped modules: `FAT32.BDR`, `EXFAT.BDR` and `NTFS.BDR` are the file system drivers (NTFS is read-only). They register an `FS_DRIVER` table (`common/fs_driver.h`) with the kernel through `KERNEL_API.FsRegisterDriver` (API version 4); volumes of that type are mounted as soon as the driver registers, even if the disk was found earlier. Without a driver the partition stays visible in `lsblk` but is not mounted. `AHCI.BDR` is the SATA AHCI disk driver, `NVME.BDR` the NVMe disk driver, `HDA.BDR` the Intel HD Audio driver, `HELLO.BDR` and `HELLO.BAP` are samples for driver and program authors, `WINDEMO.BAP` is a sample program that opens a window.

## Running modules from a file

Modules do not have to be in `MODULES.CFG`. Any `.BAP` program or `.BDR` driver on any mounted volume can be started by path:

```
run usb0p1:/tools/hello.bap one two     # runs a program, prints its exit code
load usb0p1:/tools/ntfs.bdr             # loads a driver and keeps it resident
```

`run NAME` still looks in the boot list first and falls back to a file path. In the explorer, Enter or a double click on a `.BAP` file runs it on a full screen and waits for a key; on a `.BDR` file it asks for Y before loading. A driver whose name is already running is refused. Files up to 8 MB are accepted, the header and image checksums are checked before anything is loaded. Programs and drivers started this way use the same kernel API as boot modules.

## Windows for programs (API version 5)

`KERNEL_API` version 5 adds window functions at the end of the table, so older programs and drivers keep working. A program that uses them must be built with `--api 5` (`API_NAME = 5` in `modules/Makefile`). They only work while the desktop (`desktop` command) is running; without it `WinCreate` returns 0 and the program should print a message and return.

```
void     *WinCreate(const char *Title, int Width, int Height);   // client size, 0 on failure
void      WinDestroy(void *Win);
int       WinWait(void *Win, KAPI_EVENT *Event, uint32_t TimeoutMs);   // 1 if an event arrived, 0 on timeout (0 = wait forever)
void      WinSetTitle(void *Win, const char *Title);
uint32_t *WinPixels(void *Win, int *Width, int *Height);        // 0x00RRGGBB, row after row
void      WinPresent(void *Win, int X, int Y, int Width, int Height);   // tell the desktop which part changed
void      WinFillRect(void *Win, int X, int Y, int Width, int Height, uint32_t Color);
void      WinText(void *Win, int X, int Y, const char *Text, uint32_t Color);   // 8x16 font, no background
uint64_t  TickMs(void);
```

Events (`KAPI_EVENT`: `Type`, `A`, `B`, `C`): `KE_KEY` (A = key code), `KE_MOUSE_DOWN` and `KE_MOUSE_UP` (A, B = position inside the window, C = buttons), `KE_MOUSE_MOVE` (A, B = position, -1 when the pointer leaves), `KE_CLOSE` (the red button was pressed: destroy the window and return), `KE_FOCUS` (A = 1 gained, 0 lost). `WinFillRect` and `WinText` publish their changes by themselves; after writing pixels directly call `WinPresent`.

In the desktop every program runs in its own task. Windows a program leaves open are closed when it returns. Text written with `Print` goes to a terminal window that opens on the first output and stays open after the program ends so the output and the exit code can be read. If a program does not answer `KE_CLOSE`, a second press of the red button after more than a second ends it by force; memory it allocated is not returned in that case. Programs started from the console behave as before.
