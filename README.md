# Bloom-OS

![Bloom-OS logo](assets/icon.png)

A hobby operating system built entirely from scratch: custom UEFI bootloader, custom kernel, no existing bootloaders or kernels used as a base. Developed as an open, educational OSDev-style project.

## About

The goal is a real, working operating system built from the ground up:

- A custom UEFI bootloader (no Limine, no GRUB), written with gnu-efi
- A custom 64-bit kernel in C and x86_64 assembly
- Memory management, interrupts, drivers, file systems and a graphical interface
- Long-term goals: networking (wired and Wi-Fi)

## Status

Bloom-OS boots on real hardware (a Lenovo ThinkPad T580) and in QEMU, and runs a console shell and a windowed desktop. The working parts today:

- UEFI bootloader with boot logo; boot modules loaded from `BLOOM/MODULES.CFG`
- Preemptive multitasking on one CPU with a CFS-like scheduler and real-time priorities
- Physical memory manager, kernel heap with corruption checks, write-combining framebuffer
- Framebuffer text console, PS/2 keyboard and mouse, ACPI shutdown and reboot
- Storage: AHCI (SATA), NVMe and USB mass storage (xHCI), with USB hot plug
- GPT and MBR partitions; FAT32, exFAT and NTFS file systems (FAT32 and exFAT on USB drives can be written; NTFS is read-only)
- Intel HD Audio and a streaming WAV player
- Full-screen file explorer, text and hex viewer, text editor
- Windowed desktop with a translucent top bar; loadable drivers (`.BDR`) and programs (`.BAP`) that can open their own windows

Not done yet: writing to NTFS and internal disks, USB hubs, networking, user mode and multiple CPU cores, window resizing.

## Target hardware

- Development and testing in QEMU with OVMF UEFI firmware
- Real-hardware target: a Lenovo ThinkPad T580, booting through the UEFI Boot Menu (F12) from a dedicated microSD card in a USB adapter, alongside an existing Windows 11 installation. A USB flash drive works the same way
- Secure Boot must be turned off

## Quick start

```
make              # builds everything and assembles flash/
make run          # starts flash/ in QEMU (needs qemu and OVMF)
make zip-flash    # bloom-flash.zip, the contents of flash/
```

To boot real hardware, format a drive as FAT32, copy the contents of `flash/` to its root and boot from it. Details are in [Building and running](docs/02-building-and-running.md). Type `help` at the prompt for the commands, and `desktop` for the windowed interface.

## Documentation

Every part of the system has its own document in the [`docs/`](docs) folder.

| # | Document | What it covers |
|---|----------|----------------|
| 1 | [Overview and architecture](docs/01-overview-and-architecture.md) | components, start-up order, source tree, design decisions, what is missing |
| 2 | [Building and running](docs/02-building-and-running.md) | requirements, `make` targets, installing on a drive, QEMU, common problems |
| 3 | [Boot process](docs/03-boot-process.md) | bootloader stages, `BOOT_INFO`, `MODULES.CFG`, module table, interrupts and timer |
| 4 | [Memory management](docs/04-memory-management.md) | page allocator, kernel heap and its checks, framebuffer write combining |
| 5 | [Multitasking](docs/05-multitasking.md) | tasks, scheduler, nice and real-time priorities, mutexes, killing tasks |
| 6 | [Console and shell](docs/06-console-and-shell.md) | text console, line input, background jobs, every shell command, kernel log |
| 7 | [Hardware drivers](docs/07-hardware-drivers.md) | PCI, keyboard, mouse, RTC, power, xHCI, USB storage, hot plug, block layer, AHCI, NVMe, HDA |
| 8 | [Storage and file systems](docs/08-storage-and-file-systems.md) | partitions, volumes and paths, file system drivers, writing and protection, error messages |
| 9 | [Modules and programs](docs/09-modules-and-programs.md) | BLM format, writing and loading drivers and programs, `KERNEL_API` versions, window API |
| 10 | [Graphics and desktop](docs/10-graphics-and-desktop.md) | drawing, back buffer, surfaces, window manager, top bar, programs in windows |
| 11 | [Applications](docs/11-applications.md) | explorer, viewer, editor, audio player, keys and error codes |
| 12 | [Testing and tools](docs/12-testing-and-tools.md) | `mkblm.py`, `qemu_boot.py`, host tests, built-in diagnostics |

`modules/README.md` is the short reference for module authors, and `modules/MODULES.CFG` is the boot module list.

## Repository layout

```
bootloader/   UEFI bootloader (gnu-efi)
kernel/       memory, heap, scheduler, interrupts, shell, module loader
drivers/      drivers built into the kernel: xHCI, USB storage, hot plug, keyboard, mouse, PCI, RTC, power, block devices
fs/           volume layer and partition scanner
ui/           graphics, console, explorer, viewer, editor, player, window manager, programs in windows
common/       headers shared by bootloader, kernel and modules
modules/      loadable drivers and programs (sources), MODULES.CFG
tools/        mkblm.py, qemu_boot.py
tests/        host tests for the FAT32 and exFAT code and the graphics cursor code
docs/         documentation
assets/       logo and icons
Makefile      builds everything and assembles flash/
```

## Known limitations

- Only FAT32 and exFAT on USB drives can be written; NTFS and internal SATA and NVMe disks are read-only. FAT12/16 and ext partitions are recognised and listed by `lsblk` but not opened
- NTFS: compressed and encrypted (EFS) files cannot be read, and a heavily fragmented `$MFT` is not supported
- Files larger than 4 GB are readable only up to the first 4 GB
- USB hubs are not supported
- CPU exceptions have no handler: a fault in kernel code or a module resets the machine
- Paths are limited to 512 characters
- Text is ASCII only

## Development notes

Development of this project is done with the assistance of AI (Anthropic's Claude), used as a technical collaborator throughout the design and implementation process. All architectural decisions and final code are reviewed and directed by the author.

## License

This project is released under an open license permitting free use, modification, and redistribution. **Commercial sale is not permitted** (free distribution only). See [LICENSE](License) for full terms.

## Author

Savva Poliakov
