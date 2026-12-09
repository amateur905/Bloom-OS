import argparse
import struct
import sys
import zlib

MAGIC = 0x314D4C42
FORMAT_VERSION = 1
HEADER_SIZE = 128
KINDS = {"driver": 1, "program": 2}
SHF_ALLOC = 2
SHT_RELA = 4
PT_LOAD = 1
R_NONE = 0
R_64 = 1
PC_RELATIVE = {2: "PC32", 4: "PLT32", 24: "PC64"}


def fail(text):
    sys.exit("mkblm: " + text)


def read_elf(path):
    data = open(path, "rb").read()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        fail("not a little-endian ELF64 file")
    entry = struct.unpack_from("<Q", data, 24)[0]
    phoff, shoff = struct.unpack_from("<QQ", data, 32)
    phentsize, phnum, shentsize, shnum = struct.unpack_from("<HHHH", data, 54)
    segments = []
    for i in range(phnum):
        p_type, _, p_offset, p_vaddr, _, p_filesz, p_memsz, _ = struct.unpack_from(
            "<IIQQQQQQ", data, phoff + i * phentsize)
        if p_type == PT_LOAD:
            segments.append((p_offset, p_vaddr, p_filesz, p_memsz))
    sections = []
    for i in range(shnum):
        base = shoff + i * shentsize
        sh_type, sh_flags = struct.unpack_from("<IQ", data, base + 4)
        sh_offset, sh_size, _, sh_info, _, sh_entsize = struct.unpack_from("<QQIIQQ", data, base + 24)
        sections.append((sh_type, sh_flags, sh_offset, sh_size, sh_info, sh_entsize))
    return data, entry, segments, sections


def collect_relocs(data, sections, filesz):
    slots = []
    for sh_type, _, off, size, info, entsize in sections:
        if sh_type != SHT_RELA:
            continue
        if not (sections[info][1] & SHF_ALLOC):
            continue
        for pos in range(off, off + size, entsize or 24):
            r_offset, r_info, _ = struct.unpack_from("<QQq", data, pos)
            r_type = r_info & 0xFFFFFFFF
            if r_type == R_NONE or r_type in PC_RELATIVE:
                continue
            if r_type != R_64:
                fail("unsupported relocation type %d at offset 0x%x, build the module with -fPIC -fvisibility=hidden -fno-plt" % (r_type, r_offset))
            if r_offset + 8 > filesz:
                fail("relocation at 0x%x points into bss or past the image" % r_offset)
            slots.append(r_offset)
    return sorted(set(slots))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("output")
    ap.add_argument("--kind", choices=KINDS, required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--info", default="")
    ap.add_argument("--api", type=int, default=1)
    args = ap.parse_args()

    data, entry, segments, sections = read_elf(args.elf)
    if len(segments) != 1:
        fail("expected exactly one loadable segment, got %d" % len(segments))
    offset, vaddr, filesz, memsz = segments[0]
    if vaddr != 0:
        fail("module must be linked at address 0")
    if entry >= filesz:
        fail("entry point 0x%x is outside the image" % entry)
    if len(args.name) > 31:
        fail("name is longer than 31 characters")
    if len(args.info) > 47:
        fail("info is longer than 47 characters")

    image = data[offset:offset + filesz]
    relocs = collect_relocs(data, sections, filesz)
    reloc_offset = HEADER_SIZE + len(image)
    reloc_offset = (reloc_offset + 3) & ~3
    padding = b"\x00" * (reloc_offset - HEADER_SIZE - len(image))
    table = b"".join(struct.pack("<I", r) for r in relocs)
    mem_size = (memsz + 15) & ~15

    def header(header_crc):
        return struct.pack(
            "<IHHIIIIIIIIII32s48s",
            MAGIC, FORMAT_VERSION, KINDS[args.kind], args.api, HEADER_SIZE, HEADER_SIZE,
            len(image), mem_size, entry, reloc_offset, len(relocs),
            zlib.crc32(image) & 0xFFFFFFFF, header_crc,
            args.name.encode(), args.info.encode())

    crc = zlib.crc32(header(0)) & 0xFFFFFFFF
    out = header(crc) + image + padding + table
    open(args.output, "wb").write(out)
    print("%s: %s '%s', image %d bytes, memory %d bytes, %d relocations, entry 0x%x" % (
        args.output, args.kind, args.name, len(image), mem_size, len(relocs), entry))


main()
