# 7. Hardware drivers

This document covers every hardware driver: the ones built into the kernel (`drivers/`) and the ones loaded as modules (`modules/drivers/`). File systems are in [Storage and file systems](08-storage-and-file-systems.md); the interface for writing a new driver is in [Modules and programs](09-modules-and-programs.md).

| Driver | Where | Hardware |
|--------|-------|----------|
| PIT, PIC | `kernel/idt.c` | system timer (1000 Hz), interrupt controller |
| PCI | `drivers/pci.c` | configuration space access, device list |
| Keyboard | `drivers/keyboard.c` | PS/2 keyboard (also the laptop's built-in one) |
| Mouse | `drivers/mouse.c` | PS/2 mouse or touchpad |
| RTC | `drivers/rtc.c` | CMOS real-time clock |
| Power | `drivers/power.c` | ACPI shutdown and reboot |
| xHCI | `drivers/xhci.c` | USB 3 host controller |
| USB storage | `drivers/usbmsc.c` | flash drives and card readers |
| Hotplug | `drivers/hotplug.c` | USB plug and unplug watcher |
| Block devices | `drivers/blockdev.c` | registry that every disk driver feeds |
| AHCI | `AHCI.BDR` | SATA disks |
| NVMe | `NVME.BDR` | NVMe disks |
| HDA | `HDA.BDR` | Intel High Definition Audio |

## 7.1 PCI

`drivers/pci.c` uses configuration mechanism 1 (ports `0xCF8` and `0xCFC`). `lspci` walks all buses, devices and functions and prints vendor and device ids, class codes and the programming interface. The same data is available to modules through `PciFindByClass(class, subclass, progif, skip, &info)`, which returns the n-th matching function (`progif` of -1 matches any). A module can read and write configuration registers and call `PciEnable`, which turns on memory space, I/O space and bus mastering and returns the command register. Base address registers are returned in `PCI_DEVICE_INFO` already decoded.

## 7.2 Keyboard

The PS/2 controller is used in scancode set 1. The IRQ 1 handler decodes make and break codes, tracks Shift, Ctrl, Alt and the lock keys, understands the `0xE0` prefix for extended keys and turns the result into key codes: ASCII characters, Enter, Backspace, Tab, Esc, arrows, Home, End, PgUp, PgDn, Insert, Delete and F1 to F12. With Ctrl held, the letters A to Z give the control codes 1 to 26, which the explorer, viewer and editor use as shortcuts (Ctrl+S is 19). Keys that produce no character, such as the media keys, are delivered as separate key codes so applications can act on them: volume up and down, mute and play/pause where the laptop sends them as standard scancodes. Ctrl+Up and Ctrl+Down also change the volume.

Keys wait in a 256-entry ring buffer until a task reads them with `GetKey` (blocking) or `PollKey` (non-blocking). Because Lenovo laptops send different codes depending on Fn Lock, `keytest` prints the raw scancodes of whatever key is pressed. Brightness keys are not handled: `keytest` shows whether the laptop sends a scancode for them at all.

## 7.3 Mouse

The PS/2 mouse is initialised on IRQ 12 with standard 3-byte packets. The driver accumulates movement and button state; the cursor itself is drawn by the graphics layer (see [Graphics and desktop](10-graphics-and-desktop.md)). Only the three buttons and relative movement are supported; the wheel is not enabled.

## 7.4 Real-time clock

`rtc.c` reads the CMOS clock and returns the date and time in an `RTC_TIME` structure (year, month, day, hour, minute, second). Both BCD and binary formats and 12 and 24-hour modes are handled, and the read is repeated until two consecutive readings agree so a tick in the middle cannot give a wrong time. The clock shows UTC or local time exactly as the firmware stored it; there are no time zones. File systems use it for the modified time of files they create (`RtcNow` in the module API).

## 7.5 Power: shutdown and reboot

`PowerInit` finds the ACPI tables through the RSDP from `BOOT_INFO` (RSDT or XSDT, then the FADT) and searches the DSDT (and, if it is not there, the SSDTs) for the `\_S5` sleep object, which gives the sleep type values for power-off.

**Shutdown.** The driver enables ACPI mode through the SMI command port if the firmware has not already, prints the values it will use for diagnostics, waits four seconds so the text can be read, and then writes the sleep type and the sleep-enable bit to PM1a (and PM1b if present) control registers. If the machine does not power off the command returns with a message.

**Reboot** tries, in order:

1. the reset register from the FADT (if the firmware reports one),
2. port `0xCF9` (reset control),
3. the keyboard controller (command `0xFE` to port `0x64`),
4. a deliberate triple fault (load an empty IDT and raise an interrupt).

The `shutdown` and `reboot` commands call these. On the ThinkPad T580 both work on real hardware.

## 7.6 xHCI (USB 3 host controller)

`xhci.c` finds the controller by PCI class `0x0C`, subclass `0x03`, programming interface `0x30`, maps its registers, resets it and sets up the command ring, event ring, device context array and scratchpad buffers. It handles the root ports only:

- **No USB hubs.** Devices must be plugged straight into a port of the computer.
- Ports are reset and enumerated one by one; the driver addresses the device, reads descriptors, selects the configuration and configures bulk endpoints.
- Every command and transfer is wrapped in an internal lock, so USB operations from several tasks (a hotplug scan and the audio task, for example) never interleave, and a wait for a device answer gives up the CPU after the first moments instead of spinning.
- Transfers larger than the controller allows in one go are split; data goes through a 16-page bounce buffer so it does not matter where the caller's memory is.
- Timeouts everywhere: a stuck device produces an error in the log (`dmesg XHCI`) rather than a hang.

A device that is not ready yet (port still resetting, disk spinning up) is retried up to 5 times with growing pauses. `usb` prints `found on attempt N` when it needed more than one try, and `dmesg USB` shows each retry.

## 7.7 USB mass storage

`usbmsc.c` implements the Bulk-Only Transport. For each storage device it sends SCSI commands wrapped in a command block wrapper: INQUIRY, READ CAPACITY (10 and 16), READ (10), WRITE (10) and SYNCHRONIZE CACHE (10). Card readers with several slots appear as several logical units, each registered as its own block device (`usb0`, `usb1`, and so on). The sector size reported by the device (512 up to 4096 bytes) is used as is. UAS (USB Attached SCSI) is not supported; drives fall back to Bulk-Only.

USB storage is the only storage that has a **write path**: after registering a device the driver attaches write and sync functions to it (`BlockSetWriter`). Each write is followed by a cache flush at the volume level.

Current limits: at most 64 block devices per session.

## 7.8 Hotplug

`hotplug.c` runs the task `usbwatch` (nice 5). Every 0.4 seconds it reads the port status of the xHCI root ports. When a port changes state it waits another 0.3 seconds to make sure the state is stable, then scans and mounts the new drive or removes the old one. A drive that fails to enumerate is retried automatically up to 3 times with growing pauses.

What the user sees:

- At the console prompt a line such as `USB usb1 connected: 64 MB, usb1p1` or `USB usb1 removed` appears above the prompt (when a command is running the line waits until it finishes).
- In the explorer the same text appears for 5 seconds in a small window at the bottom right, and the volume list updates.
- If the current console folder was on a removed drive, the console moves to the root of the first volume that is still present and says so in a second line.
- Removed volumes are hidden rather than renumbered, so the names of other drives never change while the system runs.

`usb` remains available as a manual scan. Always run `ro` or `sync` before unplugging a drive that was opened with `rw`.

## 7.9 The block device layer

`blockdev.c` is the contract between disk drivers and everything above them. A driver registers a device with a read function:

- `BlockRegisterEx(name, read, context, sectorSize, sectorCount, maxCount)` registers under a fixed name,
- `BlockRegisterNext(prefix, ...)` picks the next free number (`usb0`, `usb1`, ...),
- `BlockRegister(name, read)` is the old form that assumes 512-byte sectors,
- `BlockSetWriter(index, write, sync)` adds write support,
- `BlockRemove(index)` removes the device.

`maxCount` tells the layer how many sectors the driver can transfer in one request; larger requests are split. The upper layers call `BlockRead`, `BlockWrite` and `BlockSync` with sector numbers and never need to know which driver is behind a device. The device table has room for 64 entries.

## 7.10 AHCI and NVMe (modules)

Both modules find their controller on PCI, initialise it, register exactly **one read-only device** and return `BLM_INIT_NO_DEVICE` if there is nothing to drive.

- `AHCI.BDR` registers `sata0`: the first SATA port that has a device attached. It reads with the ATA command READ DMA EXT using a single PRD entry and polls for completion.
- `NVME.BDR` registers `nvme0`: namespace 1 of the first NVMe controller, with one admin and one I/O queue pair. It reads through a bounce page.

Both register their device with 512-byte sectors and no write function, so internal disks cannot be written; `rw` on them fails and `protect off` does not change that. Without these modules the system boots with USB drives only.

## 7.11 Intel HD Audio (module)

`HDA.BDR` finds the controller (PCI class `0x04`, subclass `0x03`), resets it, discovers the codec and its output path, and registers an `AUDIO_OPS` table with the kernel's audio layer. The kernel player works only through that table (open stream, write samples, volume, mute, close), so another sound driver can replace it. Buffers are allocated below 4 GiB. Volume is applied in the codec when the output has an adjustable amplifier and by scaling the samples otherwise. The `hda` command prints the driver state and `vol` reports which method is used. If no sound driver is loaded the player says so and everything else works.

The `audio` task that feeds the controller runs at real-time priority 20 so playback stays smooth while other tasks use the CPU.
