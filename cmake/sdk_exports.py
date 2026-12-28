#!/usr/bin/env python3
"""Writes the version script that keeps the musl executable's dynamic symbols
to the SDK API: the symbols cmake/musl_sdk_sections.ld placed in the
.radapter_sdk.* sections of a first link, which carries a full symbol table.

    sdk_exports.py <first-link executable> <version script>

The final link — a static-pie one, the only kind that carries a dynamic
section — exports those names under that script (--export-dynamic), so
.dynsym holds exactly the SDK names; src/plugin/plugin_provider.cpp reads them
from there, and strip leaves them alone (it drops .symtab, never an allocated
section). The output is only rewritten when its content changes, so an
unchanged SDK surface does not relink the executable.
"""
import struct
import sys
from collections import namedtuple

SHT_SYMTAB = 2
STB_GLOBAL, STB_WEAK = 1, 2
STT_SECTION, STT_FILE, STT_TLS = 3, 4, 6
STV_DEFAULT = 0
Shdr = namedtuple("Shdr", "name type flags addr offset size link info align entsize")


def fail(message):
    sys.exit(f"sdk_exports: {message}")


def sdk_symbols(image):
    if image[:6] != b"\x7fELF\x02\x01":
        fail("the first link is not a little-endian ELF64 file")
    shoff, = struct.unpack_from("<Q", image, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", image, 0x3A)
    if shnum == 0 or shstrndx == 0xffff:
        fail("extended section numbering is not supported")
    sections = [Shdr(*struct.unpack_from("<IIQQQQIIQQ", image, shoff + i * shentsize)) for i in range(shnum)]
    names_section = sections[shstrndx]
    names = image[names_section.offset:names_section.offset + names_section.size]

    def section_name(shdr):
        return names[shdr.name:names.index(b"\0", shdr.name)]

    sdk = {i for i, shdr in enumerate(sections) if section_name(shdr).startswith(b".radapter_sdk")}
    if not sdk:
        fail("no .radapter_sdk.* sections; the first link needs cmake/musl_sdk_sections.ld (lld)")
    symtabs = [shdr for shdr in sections if shdr.type == SHT_SYMTAB]
    if len(symtabs) != 1:
        fail(f"expected one .symtab in the first link, found {len(symtabs)}")
    symtab = symtabs[0]
    strings = sections[symtab.link]
    strtab = image[strings.offset:strings.offset + strings.size]
    symbols = set()
    for pos in range(symtab.offset, symtab.offset + symtab.size, symtab.entsize):
        st_name, st_info, st_other, st_shndx, st_value, _ = struct.unpack_from("<IBBHQQ", image, pos)
        if (st_info >> 4 not in (STB_GLOBAL, STB_WEAK)
                or st_other & 3 != STV_DEFAULT
                or st_shndx not in sdk
                or (st_info & 0xF) in (STT_SECTION, STT_FILE, STT_TLS)
                or st_value == 0 or st_name == 0):
            continue
        raw = strtab[st_name:strtab.index(b"\0", st_name)]
        try:
            symbols.add(raw.decode("ascii"))
        except UnicodeDecodeError:
            fail(f"non-ASCII symbol name {raw!r} in the first link")
    if not symbols:
        fail("the .radapter_sdk.* sections define no global symbols")
    return sorted(symbols)


def read_script(path):
    try:
        with open(path, encoding="ascii") as existing:
            return existing.read()
    except FileNotFoundError:
        return None


def script_symbols(text):
    return {line.strip()[:-1] for line in text.splitlines()
            if line.startswith("    ") and line.strip().endswith(";")}


def main():
    if len(sys.argv) != 3:
        fail("usage: sdk_exports.py <first-link executable> <version script>")
    with open(sys.argv[1], "rb") as first_link:
        symbols = sdk_symbols(first_link.read())
    script = "{\n  global:\n" + "".join(f"    {symbol};\n" for symbol in symbols) + "  local: *;\n};\n"
    previous = read_script(sys.argv[2])
    if previous == script:
        return
    # A vanished export is how a folded (--icf=all) or gc-sectioned SDK entry point
    # shows up; an intentional API removal deletes the script to get past this.
    if previous is not None:
        gone = sorted(script_symbols(previous) - set(symbols))
        if gone:
            fail(f"{len(gone)} SDK symbol(s) disappeared from the first link, e.g. {gone[0]}; "
                 f"if the API really dropped them, remove {sys.argv[2]}")
    with open(sys.argv[2], "w", encoding="ascii") as output:
        output.write(script)
    print(f"sdk_exports: {len(symbols)} SDK symbols -> {sys.argv[2]}", file=sys.stderr)


if __name__ == "__main__":
    main()
