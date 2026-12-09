# 8. Storage and file systems

Data flows through four layers. From the bottom: a **disk driver** registers a block device ([Hardware drivers](07-hardware-drivers.md)), the **partition scanner** (`fs/part.c`) finds partitions on it, the **volume layer** (`fs/fs.c`) mounts partitions with the help of a loaded **file system driver** and offers paths and files to the rest of the system, and the shell, explorer, viewer, editor and player use the volume layer only.

```
 shell / explorer / viewer / editor / player
                  |
          fs/fs.c   (volumes, paths, protection)
                  |
   FS drivers (FAT32.BDR, EXFAT.BDR, NTFS.BDR)
                  |
          fs/part.c (GPT, MBR, EBR, FS detection)
                  |
        drivers/blockdev.c (block device registry)
                  |
   usbmsc.c, AHCI.BDR, NVME.BDR
```

## 8.1 Partitions

`fs/part.c` reads the first sectors of each block device and decides which scheme it uses:

- **GPT** when the protective MBR has a partition of type `0xEE`; entries are read from the table (up to 16384 entries are examined). Well-known type GUIDs (for example Microsoft reserved and Linux file system) are recognised.
- **MBR** otherwise, including extended partitions (types `0x05`, `0x0F`, `0x85`) whose chain of extended boot records is followed (at most 4096 links).
- **Raw** if neither is present, in which case the whole device is checked for a file system directly.

Any sector size from 512 to 4096 bytes works, because all offsets are computed from the size the device reports.

For every partition, the first sector is inspected to **detect the file system**: FAT32, FAT16, NTFS, exFAT, BitLocker, ext. Only FAT32, exFAT and NTFS can be opened (by loading the matching driver); the others are listed by `lsblk` and shown as not mounted. At most 256 partitions are scanned per session. A partition is named after its device with `p` and its number: `usb0p1`, `sata0p2`, `nvme0p3`.

## 8.2 Volumes and paths

Mounting creates a **volume** named like its partition (`usb0p1`). A path is `volume:/folder/file`:

- volume names, folder names and file names are matched **without regard to case**,
- `/` separates components; `.` and `..` are understood,
- a path may have at most 128 components and 512 characters,
- relative paths are resolved against the current folder (`cd`, `pwd`),
- names are limited to 255 characters; non-ASCII characters in existing names are shown as `?`.

`FsChdir`, `FsOpenDir`, `FsRead`, `FsWrite`, `FsCreate`, `FsRemove`, `FsRename`, `FsTruncate`, `FsTouch` and `FsSync` are the operations. All of them take the global storage lock, so tasks can use volumes at the same time. A file is identified by a `FAT_ENTRY` (name, attributes, size, first cluster, and the position of its directory record); this structure is shared by all three drivers even though only FAT32 uses clusters in the original sense. Sizes are 32-bit, so only the first 4 GiB of a larger file are readable.

## 8.3 File system drivers

A file system driver (a `.BDR` module) fills a `FS_DRIVER` table (`common/fs_driver.h`) and calls `FsRegisterDriver`. The table has:

| Group | Functions |
|-------|-----------|
| Mounting | `Mount(device, startLba)` returns a volume handle or 0 |
| Reading | `Root`, `List`, `Lookup`, `Read` |
| Writing (optional) | `CanWrite`, `Create`, `Remove`, `Rename`, `Write`, `Truncate`, `Touch`, `Sync`, `LastError` |

Up to 8 drivers can be registered. When a driver registers, every partition of its type that is already known is mounted at once, so the order in which disk drivers and file system drivers load does not matter. A driver without the write group (NTFS) makes its volumes read-only forever.

Shipped drivers:

| Driver | Reads | Writes | Notes |
|--------|-------|--------|-------|
| `FAT32.BDR` | yes | yes | long names, up to 65536 entries per folder when writing |
| `EXFAT.BDR` | yes | yes | files made by other systems without a cluster chain are extended in place when the next cluster is free, otherwise converted to a normal chain |
| `NTFS.BDR` | yes | no | compressed and EFS-encrypted files cannot be read; a heavily fragmented `$MFT` is not supported |

FAT12/16 and ext volumes are not supported.

## 8.4 Writing

### Rules

Writing is deliberately hard to do by accident:

1. **Every volume starts read-only.** `rw <volume>` or the explorer's write mode switches it on. `ro` switches it off again (or all volumes when no name is given), and flushes first.
2. **Only USB storage has a write path.** `BlockWrite` on any other device fails with "this device has no write driver", whatever the settings are.
3. **Protection.** The volume that holds `KERNEL.BIN` and `EFI/BOOT/BOOTX64.EFI` (the boot volume) and every volume on a non-USB disk refuse `rw` until `protect off` is typed. Protection comes back on at every boot.
4. **The file system must support it.** Otherwise the message is "writing to this filesystem is not supported yet".

The explorer switches a USB volume into write mode by itself when a file or folder is created there and back when the explorer is left (Ctrl+E switches it by hand).

### Order of updates

Each shell command is written to the drive immediately and followed by a cache flush; there is no write-back cache to lose. Updates are ordered so that a pulled drive can be repaired: the directory entry (name, size, first cluster) is always written last, after the file data and the allocation structures. FAT32 keeps both copies of the allocation table and the free-space counter in step; exFAT writes the allocation bitmap and the table before the directory entry that uses them. The worst outcomes of a cut in the middle of a command are lost clusters, differing table copies, a chain longer than the file size, a few orphaned directory records after a delete, or (for a rename) two entries for one file for a moment. `fsck.fat`, `fsck.exfat` or the Windows disk check repairs all of these without losing the file.

While a change is in progress the volume is marked "not cleanly unmounted"; `ro` or `sync` clears the mark. Always run one of them before unplugging.

### Limits when writing

FAT32 and exFAT, long names in ASCII, files up to 4 GiB minus one byte (larger files are not modified), 512 to 4096-byte sectors. exFAT volumes with two allocation tables (TexFAT) or without an allocation bitmap stay read-only. Names that already contain non-ASCII characters are kept untouched. Not available: NTFS, copying whole folders, changing attributes.

## 8.5 Error messages

The volume layer returns these codes, printed by the shell as text:

| Message | Meaning |
|---------|---------|
| no such volume or no volume selected | the volume name is wrong or `cd` has not selected one |
| no such file or directory, not a directory, is a directory | path problems |
| bad path, invalid file name | syntax problems |
| read error | the device failed |
| filesystem is not supported yet | no driver for this file system |
| volume is read-only, use: rw `<volume>` | write mode is off |
| volume is protected, use: protect off | boot or internal volume |
| this device has no write driver | internal SATA and NVMe disks |
| writing to this filesystem is not supported yet | NTFS and others |
| already exists, directory is not empty | name conflicts |
| no space left on volume | full |
| source and destination are on different volumes | `mv` across volumes (use `cp` then `rm`) |
| invalid operation | any other refused request |

## 8.6 Hot removal

When `usbwatch` sees a drive disappear, its volumes are marked removed and hidden from lists. Names are never reused, so a drive that is plugged in again gets a new number. The explorer drops a removed volume from its sidebar, and the console moves its current folder to the first remaining volume if needed. See [Hardware drivers](07-hardware-drivers.md), section Hotplug.

## 8.7 Tests

The FAT32 and exFAT code is tested on the host against real images, without booting the kernel. See [Testing and tools](12-testing-and-tools.md).
