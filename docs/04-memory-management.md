# 4. Memory management

Bloom-OS has three layers of memory handling: the **physical memory manager** (page bitmap), the **kernel heap** (`kmalloc` and friends) built on top of it, and a small piece of **page table code** that makes the framebuffer write-combining. There is no virtual memory management: the kernel uses the firmware's page tables, which map physical memory one to one, so a pointer is a physical address.

## 4.1 Physical memory manager (`kernel/pmm.c`)

### Building the map

`InitPmm` receives the UEFI memory map from `BOOT_INFO` and works in 4096-byte pages:

1. It scans all descriptors of "backed RAM" types (loader code and data, boot services code and data, runtime services code and data, conventional memory, ACPI reclaim and ACPI NVS, persistent memory) and takes the highest end address. That, divided by 4096, is `TotalPages`.
2. It needs one bit per page. It picks the first `EfiConventionalMemory` region large enough and places the bitmap at the start of it.
3. It sets every bit (all pages "used"), then clears the bits of all `EfiConventionalMemory` regions. Only conventional memory is ever handed out; loader data, ACPI tables, MMIO and runtime services stay reserved.
4. It marks the pages that hold the bitmap itself as used and reserves the first 256 pages (the low 1 MiB) so nothing is ever allocated from legacy memory.

The kernel image at `0x100000`, the module files and the UEFI memory map are `EfiLoaderData` and therefore never freed.

### Allocation

All functions are protected by disabling interrupts for the duration of the call (`IrqSave` and `IrqRestore`), so they are safe from tasks and from interrupt handlers.

| Function | Behaviour |
|----------|-----------|
| `AllocPage()` | First free page from the bottom of memory. Returns 0 when none is left. |
| `AllocPageBelow4G()` | First free page below 4 GiB, for devices that only handle 32-bit DMA addresses (the audio buffers use it). |
| `AllocPages(n)` | First run of `n` contiguous free pages. |
| `FreePage(p)`, `FreePageRun(p, n)` | Clear the bits. Freeing a page that is already free is ignored. |
| `GetFreePageCount()`, `GetTotalPageCount()` | Statistics shown by `mem` and the System window. |

The search is linear from page 0, so allocation time grows with the amount of memory in use. Contiguous allocations can fail from fragmentation even if enough pages are free in total.

Pages are not zeroed. Callers that need zeroed memory clear it themselves (for example the module loader).

## 4.2 Kernel heap (`kernel/heap.c`)

The heap provides `kmalloc`, `kzalloc`, `krealloc` and `kfree`. Modules reach it through `KERNEL_API.Alloc`, `AllocZero` and `Free`.

### Structure

- Memory comes in **arenas** taken from the page allocator. The first arena is 16 pages (64 KiB); a bigger request makes a bigger arena. Arenas form a linked list; the first 32 bytes of each hold the arena header.
- Inside an arena, memory is a chain of **blocks**. Each block has a 32-byte header (`Size`, `PrevSize`, `Magic` `0xB10CB10C`, `State`, `Requested`). `PrevSize` allows merging with the previous neighbour in constant time, and a block of state `END` with size 0 closes the arena.
- Free blocks are linked into one free list through their payload.
- The minimum block size is 64 bytes, payloads are 16-byte aligned, and each allocation is rounded up to a multiple of 16 after adding the canary.

### Allocation and release

- **Search:** best fit over the free list (an exact fit ends the search at once).
- **Splitting:** if the remainder of the chosen block would be at least 64 bytes it becomes a new free block.
- **Growing:** when nothing fits, a new arena of at least 64 KiB is requested from the page allocator. If that fails and the request needed less, it retries with the exact size.
- **Release:** a freed block is merged with a free next and previous neighbour. If the merged block spans a whole arena and either another arena exists or this one is bigger than the minimum 64 KiB, the arena's pages are returned to the page allocator. This is why memory does not stay locked after one large allocation.

### Error detection

Every allocation is followed by an 8-byte canary of the value `0xC5`. On `kfree` the heap checks:

| Check | Message in the log (`dmesg HEAP`) |
|-------|-----------------------------------|
| pointer not 16-byte aligned | `kfree of misaligned pointer` |
| pointer not inside any arena | `kfree of pointer outside the heap` |
| bad magic or block not in use | `double free detected` or `kfree of a block with a damaged header` |
| canary overwritten | `buffer overflow detected after a block of N bytes` |

Each detected problem increments the corruption counter shown in the last line of `mem`. A bad free is ignored (the block is not freed); a canary failure is reported but the block is freed normally.

### Interrupt safety

Each operation runs with interrupts disabled (`IrqSave`), so the heap can be used from tasks and interrupt handlers. Because an allocation may walk the free list and grow an arena, large allocations should not be made inside interrupt handlers.

### Tools

- `mem` prints pages free and total, memory in megabytes, arena size, used bytes and blocks, free bytes and blocks, largest free block, peak use, allocation and free counts, failures and corruptions.
- `heaptest [rounds]` runs a randomised stress test (default 20000 rounds) of allocate, reallocate and free with data verification.
- `heapcheck` walks every block of every arena and checks headers, canaries and the free list.

### Limits

There is no per-task accounting: memory a task allocated is not returned when the task is killed. This matters for programs that are force-closed in the desktop (see [Graphics and desktop](10-graphics-and-desktop.md)).

## 4.3 Framebuffer write combining (`kernel/fbwc.c`)

On some machines writing pixels to the framebuffer is slow because the firmware maps it as uncached. `FbEnableWriteCombining(base, size)` tries to switch the framebuffer mapping to write-combining memory type, which lets the CPU merge consecutive writes into bursts.

How it works, in order:

1. Checks the CPU has PAT (CPUID leaf 1, EDX bit 16). Without it, it logs `GFX: write combining unavailable` and stops.
2. Rounds the framebuffer range out to 2 MiB chunks. More than 64 chunks (128 MiB) is refused.
3. For each chunk finds the page directory entry through CR3. If the mapping uses 1 GiB pages it is split into 2 MiB pages using one of four preallocated tables. Every entry must be a present 2 MiB page, otherwise the function logs `framebuffer mapping not suitable for write combining` and stops.
4. Measures the time (in TSC cycles) to write 65536 pixels, rewrites PAT entry 4 to the write-combining type, and sets the PAT bit (bit 12) in each page directory entry and clears the PWT and PCD bits. CR0.WP is cleared for the duration so the page tables can be changed, then restored.
5. Flushes caches with `wbinvd` and the TLB and measures again.
6. **If the second measurement is not faster, everything is reverted** (original entries, original PAT) and the log says `write combining gave no speedup, reverted`.

The two measured cycle counts are logged as `GFX: framebuffer write test before N cycles, after M cycles`, so `dmesg GFX` shows whether the optimisation took effect on a given machine.

## 4.4 Back buffer and surfaces

Graphics code draws into a system-memory **back buffer** and copies only changed areas to the framebuffer. The window manager adds one more pixel buffer per window (a **surface**). Both come from the page allocator. They are described in [Graphics and desktop](10-graphics-and-desktop.md).

## 4.5 Other memory users

| User | Memory |
|------|--------|
| Task stacks | 16 pages (64 KiB) each, 4 pages for the idle task, from the page allocator. A canary at the lowest address is checked on every task switch. |
| Loaded modules | Whole pages sized by the BLM header's `MemSize`; programs free them when they return, drivers keep theirs until the system stops. |
| Audio buffers | Pages below 4 GiB. |
| xHCI | Command and event rings, device contexts, scratchpad buffers and a 16-page bounce buffer. |
| Editor and viewer | Heap buffers sized from the file (see [Applications](11-applications.md)). |
