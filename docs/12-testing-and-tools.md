# 12. Testing and tools

## 12.1 Tools (`tools/`)

| Tool | Purpose |
|------|---------|
| `mkblm.py` | Packs a linked ELF module into a BLM file (`--kind driver|program`, `--name`, `--info`, `--api`). Rejects unsupported relocations and explains how to fix the build. See [Modules and programs](09-modules-and-programs.md). |
| `qemu_boot.py` | Boots an image in QEMU without a window and takes screenshots. |

### qemu_boot.py

After `make`, run for example:

```
python3 tools/qemu_boot.py normal
```

It boots an image with the chosen scenario in QEMU, types `modules` at the console and saves screenshots to `/tmp`. The scenarios exercise the bootloader's module handling:

| Scenario | What it checks |
|----------|----------------|
| `normal` | all listed modules present |
| `required_missing` | a missing `required` module is reported but the system still boots |
| `no_cfg` | no `MODULES.CFG` in `BLOOM` |
| `no_dir` | no `BLOOM` folder at all |

## 12.2 Host tests (`tests/`)

The file system code is compiled for the host and run against real disk images, so it can be tested without booting the kernel.

| Test | Needs | What it does |
|------|-------|--------------|
| `python3 tests/fat32/run2.py` | `dosfstools`, `mtools`, `gdisk` | links `modules/drivers/fat32/fat32.c` against a file-backed image, applies random create, write, truncate, rename, move and delete operations, compares with an in-memory model, then checks the image with `fsck.fat` and `mtools` |
| `python3 tests/exfat/run.py` | `exfatprogs` | the same idea for exFAT |
| `python3 tests/exfat/run2.py` | `exfat-fuse`, loop devices | adds an independent reader |
| `python3 tests/exfat/fault.py` | as above | cuts the power after N block writes and checks that the image can still be repaired |
| `tests/gfx/host_test.c` | gcc | tests the graphics cursor and rectangle code on the host |

Build line for the FAT32 host test, run from the repository root:

```
gcc -O1 -g -fsanitize=address,undefined -Imodules/drivers/fat32 -Idrivers -Ikernel -Icommon tests/fat32/host_test.c modules/drivers/fat32/fat32.c -o host_test
ASAN_OPTIONS=detect_leaks=0 KEEP=1 python3 tests/fat32/run2.py
```

## 12.3 Built-in diagnostics

| Command | What it checks |
|---------|----------------|
| `heaptest`, `heapcheck` | kernel heap ([Memory management](04-memory-management.md)) |
| `spin`, `ps` | scheduler fairness ([Multitasking](05-multitasking.md)) |
| `dmesg` | everything logged by the kernel |
| `lspci`, `lsblk`, `usb list`, `modules`, `hda`, `keytest` | hardware and modules |
