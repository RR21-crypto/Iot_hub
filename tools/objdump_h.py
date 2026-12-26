"""Stand-in for `xtensa-esp32s3-elf-objdump -h <library.a>` (section headers only).

ESP-IDF's linker script generator (ldgen) runs objdump -h on every library. When Windows
Smart App Control blocks the toolchain's objdump.exe, point the build at this script instead:

    idf.py -DCMAKE_OBJDUMP=<project>/tools/objdump_h.bat reconfigure

Only the output that ldgen parses is reproduced: archive line, object names, section names.
Pure standard library, so it runs with any Python 3.
"""
import os
import struct
import sys

# ELF section types GNU objdump does not list as sections
SKIP_TYPES = {2, 3, 4, 9, 17}       # SYMTAB, STRTAB, RELA, REL, GROUP


def elf_sections(data):
    if data[:4] != b"\x7fELF" or data[4] != 1:      # 32-bit ELF only (Xtensa / RISC-V ESP chips)
        return []
    endian = "<" if data[5] == 1 else ">"
    shoff = struct.unpack_from(endian + "I", data, 0x20)[0]
    shentsize, shnum, shstrndx = struct.unpack_from(endian + "HHH", data, 0x2E)
    if shoff == 0 or shnum == 0:
        return []
    headers = [struct.unpack_from(endian + "10I", data, shoff + i * shentsize) for i in range(shnum)]
    strtab_off = headers[shstrndx][4]

    def name_of(off):
        start = strtab_off + off
        return data[start:data.index(b"\0", start)].decode("utf-8", "replace")

    out = []
    for h in headers[1:]:
        name, stype, flags, addr, offset, size, link, info, align, entsize = h
        sname = name_of(name)
        if stype in SKIP_TYPES or not sname.startswith("."):
            continue
        out.append((sname, size, addr, offset, align))
    return out


def archive_members(data):
    pos, longnames = 8, b""
    while pos + 60 <= len(data):
        hdr = data[pos:pos + 60]
        name = hdr[:16].decode("ascii", "replace").rstrip()
        size = int(hdr[48:58].decode().strip())
        body = data[pos + 60:pos + 60 + size]
        pos += 60 + size + (size & 1)
        if name == "//":
            longnames = body
            continue
        if name in ("/", "/SYM64/"):
            continue
        if name.startswith("/") and name[1:].isdigit():
            off = int(name[1:])
            name = longnames[off:longnames.index(b"\n", off)].decode("utf-8", "replace")
        yield name.rstrip("/"), body


def dump_object(name, data, write):
    write(f"\n{name}:     file format elf32-xtensa-le\n\nSections:\n")
    write("Idx Name          Size      VMA       LMA       File off  Algn\n")
    for i, (sname, size, addr, offset, align) in enumerate(elf_sections(data)):
        p2 = max(align, 1).bit_length() - 1
        write(f"{i:3d} {sname:<13} {size:08x}  {addr:08x}  {addr:08x}  {offset:08x}  2**{p2}\n")
        write("                  CONTENTS, ALLOC, LOAD\n")


def main(argv):
    files = [a for a in argv if not a.startswith("-")]
    out = sys.stdout.write
    for path in files:
        with open(path, "rb") as f:
            data = f.read()
        if data.startswith(b"!<arch>\n"):
            out(f"In archive {path}:\n")
            for name, body in archive_members(data):
                if body.startswith(b"\x7fELF"):
                    dump_object(name, body, out)
        else:
            dump_object(os.path.basename(path), data, out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
