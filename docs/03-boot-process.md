# 3. Boot process

This document follows the machine from power-on to the first line of the kernel: the UEFI bootloader, the data it hands over (`BOOT_INFO` and the module table), the boot module configuration, and how the kernel sets up interrupts.

## 3.1 Overview

1. The firmware starts `EFI/BOOT/BOOTX64.EFI` from the boot drive.
2. The bootloader runs four stages with a progress ring on screen, loads the boot modules, collects system information and calls `ExitBootServices`.
3. It jumps to the kernel entry at `0x100000` with a pointer to a `BOOT_INFO` structure.
4. The kernel runs `kmain` (see [Overview](01-overview-and-architecture.md), section 1.3).

## 3.2 Bootloader stages

The bootloader (`bootloader/main.c`) locates the Graphics Output Protocol, clears the screen to black, draws the logo and a ring of four segments. Each segment is one stage. A stage that succeeds turns its segment violet; a stage that fails turns it red, the stage name and the EFI status are printed, and the machine halts.

| Stage | Name printed | What it does |
|-------|--------------|--------------|
| 0 | Locate loaded image info | Gets the `EFI_LOADED_IMAGE` protocol of the bootloader itself. |
| 1 | Open root directory | Opens the root of the drive the bootloader was started from. |
| 2 | Open kernel file | Opens `KERNEL.BIN` in that root. |
| 3 | Load kernel at fixed address | Allocates pages at exactly `0x100000` (`AllocateAddress`, type `EfiLoaderData`) and reads the whole file there. |

After each stage the bootloader waits 300 ms so the ring animation is visible.

Because the kernel is linked for `0x100000` and the bootloader requests exactly that address, a firmware that has memory in use there will fail stage 3. The kernel is a flat binary with no header: the first byte is the entry point (`_start`, which calls `kmain` with the `BOOT_INFO` pointer already in `rdi` from the call made by the bootloader).

## 3.3 Information passed to the kernel

`common/boot_info.h` defines:

```c
typedef struct {
    uint64_t FrameBufferBase;
    uint64_t FrameBufferSize;
    uint64_t Width;
    uint64_t Height;
    uint64_t PixelsPerScanLine;
    uint64_t MemoryMapBase;
    uint64_t MemoryMapSize;
    uint64_t MemoryMapDescriptorSize;
    uint32_t MemoryMapDescriptorVersion;
    uint64_t AcpiRsdp;
    uint64_t ModuleTable;
} BOOT_INFO;
```

- **Framebuffer.** Address, size, resolution and stride of the GOP framebuffer in the mode the firmware chose. The kernel treats pixels as 32-bit values written as `0x00RRGGBB`.
- **ACPI.** The bootloader searches the UEFI configuration tables for the ACPI 2.0 GUID first and falls back to the ACPI 1.0 GUID. If neither exists `AcpiRsdp` is 0 and shutdown and reboot will use fallback methods.
- **Memory map.** Fetched right before leaving boot services. The bootloader tries up to five times because the map key can change between `GetMemoryMap` and `ExitBootServices` (it allocates pool memory in between and adds room for 8 more descriptors). If all attempts fail it prints the status and halts.
- **Module table.** The address of a `MODULE_TABLE` built by `LoadModules` (next section).

The memory that holds the memory map, the module table, the module files and the kernel itself was allocated as `EfiLoaderData`. The kernel's page allocator only treats `EfiConventionalMemory` as free, so all of this stays untouched for the lifetime of the system.

## 3.4 Boot modules

Before the final stage the bootloader runs `LoadModules` (`bootloader/modules.c`). It opens the folder `BLOOM` and the file `BLOOM/MODULES.CFG` on the boot drive.

### Configuration format

```
# comment
; also a comment
required FAT32.BDR
optional EXFAT.BDR   # trailing comments are allowed
```

- One module per line: the word `required` or `optional` (case-insensitive), then a file name inside `BLOOM`.
- Blank lines and lines starting with `#` or `;` are ignored. Anything after the file name other than a comment makes the line a syntax error.
- The file may be at most 4096 bytes and list at most 32 modules (`MODULE_MAX_COUNT`).
- Names are at most 31 characters, ASCII 33 to 126, and may not contain `\ / : * ? " < > |` or be `.` or `..`. There are no subfolders.

### Loading

For every listed file the bootloader allocates whole pages with `AllocateAnyPages`, reads the file in 1 MiB chunks, zeroes the rest of the last page and records the base address, size and a CRC32 (polynomial `0xEDB88320`, the usual zlib CRC). A single file may be at most 256 MiB.

### The module table

`common/module_table.h` defines the table that is passed to the kernel: a header (`Magic` `0x4D444C42` which reads "BLDM" in memory, `Version` 1, `Count`, `EntrySize`, `ConfigStatus`, `TotalBytes`) followed by up to 32 `MODULE_ENTRY` records (`Name`, `Base`, `Size`, `Crc32`, `Flags`, `Status`).

Per-module `Status` values: `OK`, `NOT_FOUND`, `READ_ERROR`, `NO_MEMORY`, `EMPTY`, `TOO_BIG`, `BAD_NAME`. The table-wide `ConfigStatus` is one of `OK`, `NO_DIR` (no `BLOOM` folder), `NO_FILE` (no `MODULES.CFG`), `READ_ERROR`, `TOO_BIG` (config over 4096 bytes, ignored), `TOO_MANY`, `SYNTAX`. Only the first config problem is recorded.

A missing `optional` module is only reported; a missing `required` one is reported loudly in the firmware text console. In both cases the system still boots to the console. The bootloader prints one line per module and a summary line (`Modules: N listed, K KB loaded`); if there were any problems it then pauses for 2 seconds so the messages can be read.

### What the kernel does with it

`ModulesInit` (`kernel/modules.c`) validates the table header (magic, version, entry size, count), copies the entries and recomputes the CRC32 of every loaded module, comparing it with the value from the bootloader. A module whose address range is invalid or whose checksum differs is reported as `bad address` or `bad checksum` and is not usable; it is never started. The log line `Modules: N of M usable, required problems K` summarises the result, and the `modules` command shows the per-module state. `ModLoadInit` then looks at every usable module: if it starts with the BLM magic it is validated as a driver or program, otherwise it is plain data (for example `TEST.MOD`). Details of the BLM format are in [Modules and programs](09-modules-and-programs.md).

## 3.5 Kernel start-up details

### The stack and the GDT

The bootloader calls the kernel as an ordinary function, so the kernel starts on the stack, GDT and page tables set up by the firmware. These are never replaced.

### Interrupts

`InitIdt` (`kernel/idt.c`) does the following:

1. Fills all 256 IDT gates with empty (not present) entries.
2. Installs interrupt gates (type `0x8E`, the current `CS`) for vectors 32 to 47, which point at the assembly stubs `Irq0Stub` to `Irq15Stub` in `irq_stubs.asm`.
3. Disables the local APIC through bit 11 of `IA32_APIC_BASE` (MSR `0x1B`) and writes the IMCR (ports `0x22`/`0x23`) to force PIC mode.
4. Remaps the two 8259 PICs so IRQ 0 to 7 become vectors 32 to 39 and IRQ 8 to 15 become 40 to 47, and masks everything.
5. Programs the PIT (channel 0) to 1000 Hz and unmasks IRQ 0.
6. Loads the IDT.

Each stub saves all general-purpose registers, calls `IrqDispatchC(irq)` and returns with `iretq`. `IrqDispatchC` increments the interrupt depth counter, bumps the tick counter on IRQ 0, calls the registered handler (`RegisterIrqHandler`), sends the end-of-interrupt to the PIC(s) and, for IRQ 0, runs the scheduler tick before the scheduler's interrupt tail may switch tasks.

Important limitation: **vectors 0 to 31 (CPU exceptions) have no handler.** A page fault, a general protection fault or a divide error therefore cascades into a double fault and then a triple fault, which resets the machine. There is no panic screen. This is also why a faulty module (which runs in kernel mode) can take the whole system down.

### The timer

`TickCount` is a 64-bit counter incremented 1000 times per second; one tick is one millisecond. It drives `Sleep`, scheduling time slices, the clock in the desktop and timeouts everywhere.

### Early log

`KLog` appends to a 16 KiB ring in memory (when full, the older half is dropped at a line boundary). It works from the first instruction of `kmain` and is what the `dmesg` command prints. See [Console and shell](06-console-and-shell.md).
