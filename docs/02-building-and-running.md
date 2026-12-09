# 2. Building and running

## 2.1 Requirements

| Tool | Used for |
|------|----------|
| `gcc`, `ld`, `objcopy`, `make` | bootloader, kernel and modules |
| `nasm` | kernel assembly (`start.asm`, `irq_stubs.asm`, `switch.asm`) |
| gnu-efi (headers in `/usr/include/efi`, `crt0-efi-x86_64.o` and `elf_x86_64_efi.lds` in `/usr/lib`) | the UEFI bootloader |
| `python3` | `tools/mkblm.py`, tests and the QEMU boot script |
| `zip` | `make zip-flash` and `make zip-github` |
| `qemu-system-x86_64` and OVMF | `make run` and `tools/qemu_boot.py` |

The paths to the gnu-efi files are set at the top of `bootloader/Makefile` (`EFIINC`, `EFILIB`). The OVMF paths used by `make run` are the variables `OVMF_CODE` and `OVMF_VARS` in the top-level `Makefile` and default to `/usr/share/OVMF/OVMF_CODE_4M.fd` and `/usr/share/OVMF/OVMF_VARS_4M.fd`.

## 2.2 Top-level targets

Run these in the repository root.

| Target | Result |
|--------|--------|
| `make` (same as `make flash`) | Builds the bootloader, kernel and modules, then assembles the `flash/` folder. |
| `make zip-flash` | `bloom-flash.zip`: the contents of `flash/` (`EFI`, `KERNEL.BIN`, `BLOOM`). |
| `make zip-github` | Runs `clean`, then `bloom-github.zip`: the source tree without build files. |
| `make run` | Builds, copies the OVMF variable store to `/tmp/bloom_vars.fd` and starts QEMU (`-machine q35 -m 512`) with `flash/` as a virtual FAT drive. |
| `make clean` | Removes object files, `flash/` and `bloom-flash.zip`. |

The sub-projects can also be built on their own with `make` inside `bootloader/`, `kernel/` or `modules/`.

## 2.3 What each part produces

**Bootloader.** `bootloader/main.o` and `modules.o` are linked with `-shared -Bsymbolic` against gnu-efi's linker script into `main.so`; `objcopy` turns the relevant sections into the PE/EFI application `main.efi`. Flags include `-fno-stack-protector -fpic -fshort-wchar -mno-red-zone`.

**Kernel.** `kernel/Makefile` compiles every `*.c` in `kernel/`, `drivers/`, `fs/` and `ui/` and every `*.asm` in `kernel/`, so a new source file only has to be dropped into the right folder. Flags: `-ffreestanding -fno-stack-protector -fno-pic -mno-red-zone -m64` plus `-mno-mmx -mno-sse -mno-sse2` (the kernel never touches SSE state, so a task switch does not save it). `idt.o` is built with `-mgeneral-regs-only`. No optimisation level is set, so the kernel is compiled with gcc's default (`-O0`). The link script `linker.ld` places the image at `0x100000` and the result is converted with `objcopy -O binary` into the flat file `kernel.bin`. The first bytes of the image are `_start`, which calls `kmain`.

**Modules.** `modules/Makefile` finds every folder in `modules/drivers/` and `modules/apps/`, compiles all `.c` files in it as position-independent code (`-fPIC -fvisibility=hidden -fno-plt -Os`, no SSE), links them at address 0 with `blm.ld` and `--emit-relocs`, and runs `tools/mkblm.py` to produce `out/<NAME>.BDR` or `out/<NAME>.BAP`. The module name is the folder name in upper case. Each module's required kernel API version and description come from the `API_<NAME>` and `INFO_<NAME>` lines at the bottom of `modules/Makefile`. See [Modules and programs](09-modules-and-programs.md).

**flash/.** The `flash` target creates:

```
flash/EFI/BOOT/BOOTX64.EFI     from bootloader/main.efi
flash/KERNEL.BIN               from kernel/kernel.bin
flash/BLOOM/MODULES.CFG        from modules/MODULES.CFG
flash/BLOOM/*.MOD              from modules/*.MOD
flash/BLOOM/*.BDR, *.BAP       from modules/out/
```

## 2.4 Installing on a drive

Format a USB stick or microSD card as FAT32 and copy the contents of `flash/` (or unpack `bloom-flash.zip`) to its root. Boot the machine from it through the firmware boot menu (F12 on the ThinkPad T580). Secure Boot must be off because the bootloader is not signed.

The `BLOOM` folder is optional. Without it the system boots to the console and reports that no modules were loaded; in that state no file system driver exists, so nothing can be mounted.

## 2.5 Running in QEMU

`make run` does it for you. The manual form is:

```
qemu-system-x86_64 -machine q35 -m 512 \
  -drive if=pflash,format=raw,readonly=on,file=OVMF_CODE.fd \
  -drive if=pflash,format=raw,file=OVMF_VARS.fd \
  -drive format=raw,file=fat:rw:flash
```

To test USB storage, add a virtual xHCI controller and a drive:

```
  -device qemu-xhci,id=xhci \
  -drive if=none,id=u0,format=raw,file=disk.img \
  -device usb-storage,bus=xhci.0,drive=u0
```

`tools/qemu_boot.py` automates boot checks without a window; see [Testing and tools](12-testing-and-tools.md).

## 2.6 Common problems

| Symptom | Cause |
|---------|-------|
| `make` fails in `bootloader/` with missing `efi.h` or `crt0-efi-x86_64.o` | gnu-efi is not installed or lives in a different path; edit `EFIINC` and `EFILIB`. |
| The machine shows the firmware menu again after selecting the drive | Secure Boot is on, or the drive is not FAT32, or `EFI/BOOT/BOOTX64.EFI` is missing. |
| The boot ring turns red at one stage | The stage name is printed in the firmware text console, for example `Open kernel file` when `KERNEL.BIN` is missing from the drive root. |
| Console works but `lsblk` shows partitions as not mounted | `FAT32.BDR` (or the matching file system driver) was not loaded; check `modules` and `dmesg Modload`. |
