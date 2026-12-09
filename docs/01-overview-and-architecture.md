# 1. Overview and architecture

This document gives the big picture of Bloom-OS: what the system consists of, in which order it starts, how the source tree is organised and which design decisions shape the rest of the code. Every other document in this folder goes deeper into one part.

## 1.1 What Bloom-OS is

Bloom-OS is a hobby operating system written from scratch for x86-64 machines that boot through UEFI. Nothing in it is based on an existing bootloader or kernel: the bootloader is written with gnu-efi, the kernel is written in C and NASM assembly, and every driver (keyboard, mouse, xHCI, USB storage, AHCI, NVMe, Intel HD Audio, file systems) is original code.

Current state in one paragraph: the system boots on a real Lenovo ThinkPad T580 and in QEMU, starts a preemptive multitasking kernel on one CPU, mounts FAT32, exFAT and NTFS volumes, can read and (on USB drives, for FAT32 and exFAT) write files, plays WAV audio, runs a text console, a full-screen file explorer, and a windowed desktop with a translucent top bar. Loadable drivers and programs use their own file format (BLM) and a small kernel API.

## 1.2 Component map

```
 +--------------------------------------------------------------+
 |  UEFI firmware                                               |
 +-------------------------------+------------------------------+
                                 | loads BOOTX64.EFI
 +-------------------------------v------------------------------+
 |  bootloader/   reads KERNEL.BIN to 0x100000, loads boot      |
 |                modules, gets framebuffer + memory map + ACPI |
 +-------------------------------+------------------------------+
                                 | BOOT_INFO
 +-------------------------------v------------------------------+
 |  kernel/        PMM, heap, IDT/PIC/PIT, scheduler, shell,    |
 |                 module loader                                |
 |  drivers/       keyboard, mouse, PCI, RTC, ACPI power, xHCI, |
 |                 USB mass storage, hotplug, block registry    |
 |  fs/            volume layer + partition scanner             |
 |  ui/            gfx, console, explorer, viewer, editor,      |
 |                 player, window manager, apps, program host   |
 +-------------------------------+------------------------------+
                                 | KERNEL_API (common/kernel_api.h)
 +-------------------------------v------------------------------+
 |  modules/       FAT32.BDR EXFAT.BDR NTFS.BDR AHCI.BDR        |
 |                 NVME.BDR HDA.BDR + sample .BDR / .BAP        |
 +--------------------------------------------------------------+
```

The kernel image is one flat binary built from the four source folders `kernel/`, `drivers/`, `fs/` and `ui/` (see [Building and running](02-building-and-running.md)). Things that are optional hardware or file system support are moved out into modules so that they can be replaced without rebuilding the kernel.

## 1.3 Start-up order

The bootloader runs first and is described in [Boot process](03-boot-process.md). The kernel entry `kmain` in `kernel/kernel.c` then performs these steps in this exact order:

| Step | What happens |
|------|--------------|
| 1 | `GfxInit` stores the framebuffer address, size and stride from `BOOT_INFO`. |
| 2 | `FbEnableWriteCombining` tries to make the framebuffer write-combining (see [Memory management](04-memory-management.md)). |
| 3 | `InitIdt`: remaps the PIC, forces PIC mode, disables the local APIC, sets the PIT to 1000 Hz and loads the IDT. |
| 4 | `InitKeyboard` and `InitMouse` (PS/2) register their interrupt handlers. |
| 5 | `EnableInterrupts` (`sti`). |
| 6 | `InitPmm`: builds the physical page bitmap from the UEFI memory map. |
| 7 | `SchedInit`: creates the idle task and turns the boot thread into the task named `shell`. |
| 8 | `HeapInit` and `GfxBackInit` (the back buffer). |
| 9 | `ModulesInit` takes over the module table from the bootloader and `ModLoadInit` validates every BLM file. |
| 10 | `PowerInit` parses the ACPI tables for shutdown and reboot. |
| 11 | Splash screen with logo and a few status numbers; `ModLoadDrivers` starts every valid driver module in the order of `MODULES.CFG`. |
| 12 | `FsInit` scans partitions on the block devices registered so far and mounts the ones a loaded file system driver understands. |
| 13 | `PlayerServiceStart` starts the real-time audio task, a start-up chime is played on the PC speaker, and the text "Welcome to Bloom-OS" is typed out. |
| 14 | After a 3 second pause: `ConsoleInit`, `ModLoadConsoleUp`, `HotplugInit` (USB watcher task) and `ShellRun`. |

During steps 2 to 10 the whole screen is briefly filled with solid colours (red, orange, yellow, green, blue). They are crude progress markers: if the machine hangs, the last colour shows how far it got.

Two consequences of the order are worth knowing. Interrupts are on before the page allocator exists, so the timer ticks very early but nothing is scheduled until step 7. And file systems only exist after the drivers have started, so a missing `FAT32.BDR` means no volume is ever mounted (the partitions still show in `lsblk`).

## 1.4 Source tree

| Folder | Contents |
|--------|----------|
| `bootloader/` | UEFI application: `main.c` (stages, framebuffer, memory map, ExitBootServices), `modules.c` (reads `MODULES.CFG` and the module files), `ring.h` and `logo.h` (boot animation). |
| `kernel/` | `kernel.c` (`kmain`), `pmm.c`, `heap.c`, `fbwc.c`, `idt.c` with `irq_stubs.asm`, `sched.c` with `switch.asm`, `shell.c`, `modules.c` and `modload.c`, `klog.c`, `errors.c`, `audio.c`. |
| `drivers/` | Drivers that stay in the kernel: `keyboard.c`, `mouse.c`, `pci.c`, `rtc.c`, `power.c`, `xhci.c`, `usbmsc.c`, `hotplug.c`, `blockdev.c`. |
| `fs/` | `part.c` (GPT, MBR and extended partitions, file system detection) and `fs.c` (volumes, paths, protection, the file-system driver table). |
| `ui/` | `gfx.c` (drawing, back buffer, surfaces), `console.c`, `ui.c` (shared widgets and colours), `explorer.c`, `viewer.c`, `editor.c`, `player.c`, `wav.c`, `wm.c` (window manager), `apps.c` (open dialog and system monitor windows), `program.c` (running programs inside windows), `launch.c` (running programs full screen). |
| `common/` | Headers shared by bootloader, kernel and modules (`boot_info.h`, `module_table.h`, `blm.h`, `kernel_api.h`, `fs_driver.h`, `fs_types.h`, `block_ops.h`, `audio_ops.h`, `pci_info.h`, `rtc_time.h`). |
| `modules/` | Sources of loadable drivers (`drivers/<name>/`) and programs (`apps/<name>/`), `MODULES.CFG`, the linker script `blm.ld`, helper headers in `include/`. |
| `tools/` | `mkblm.py` (turns an ELF into a BLM file) and `qemu_boot.py` (boot test in QEMU). |
| `tests/` | Host-side tests for FAT32, exFAT and the graphics cursor code. |
| `assets/` | Logo and icon images used in the README and the boot screen. |

## 1.5 Design decisions

- **One address space, kernel mode only.** The kernel keeps the page tables, the GDT and the first stack that UEFI left behind. It does not define a GDT or a TSS and only reads `CS` to build interrupt gates. There are no user-mode processes. A "program" is a relocated code image that runs as a kernel task.
- **Kernel threads on one CPU.** Everything that happens concurrently (shell, file copy, music, USB watching, every window) is a kernel task scheduled by the timer interrupt. See [Multitasking](05-multitasking.md).
- **Interrupts: legacy PIC only.** The local APIC is switched off and the 8259 PICs are remapped to vectors 32 to 47. Only these 16 IRQ vectors have handlers; CPU exceptions have no handler (see [Boot process](03-boot-process.md), section on interrupts).
- **Pluggable subsystems.** Disks, file systems and audio are interfaces (`BLOCK_*` registry, `FS_DRIVER`, `AUDIO_OPS`) that modules fill in. The kernel code that uses them never knows which driver is behind the interface.
- **Everything locked.** Block devices, volumes, the console, the kernel log and the player are protected by mutexes so several tasks can use them at once.
- **Conservative writing.** Volumes are read-only until the user asks for write mode, the boot volume and internal disks are protected, and the write code orders its disk updates so that a pulled drive is repairable (see [Storage and file systems](08-storage-and-file-systems.md)).
- **Names.** Source code uses PascalCase for functions and variables and keeps all text in ASCII.

## 1.6 What is not there

No user mode, no separate address spaces, no system calls, no multi-core support, no networking, no USB hubs, no writing to NTFS or to internal SATA and NVMe disks, no MP3 or other compressed audio, no window resizing, no non-ASCII text. These are listed again, with their exact limits, in the document of the subsystem they belong to.
