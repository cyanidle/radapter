/*
 * Augments the default linker script (lld, -Wl,-T) of the musl executable.
 * The static libraries that carry the plugin SDK API get their own output
 * sections. A first link of the executable keeps them next to a full symbol
 * table, and cmake/sdk_exports.py reads the symbols by section index to write
 * the version script under which the final, static-pie link exports them:
 * the dynamic symbol table then holds the SDK API and nothing else, which is
 * what src/plugin/plugin_provider.cpp registers for solo (and strip keeps
 * .dynsym). Every other input — libc, libstdc++, the engine's private static
 * dependencies — keeps the default placement.
 *
 * lld matches an input file pattern against "archive(member)"; GNU ld matches
 * the member name only, so this script requires lld (the musl links force it).
 */
SECTIONS {
  .radapter_sdk.text : {
    *libradapter-sdk.a*(.text .text.*)
    *libfmt.a*(.text .text.*)
    *librpcxx-future.a*(.text .text.*)
    *librpcxx-json.a*(.text .text.*)
    *libuv.a*(.text .text.*)
    *libluajit.a*(.text .text.*)
  }
}
INSERT BEFORE .text;

SECTIONS {
  .radapter_sdk.rodata : {
    *libradapter-sdk.a*(.rodata .rodata.* .gcc_except_table .gcc_except_table.*)
    *libfmt.a*(.rodata .rodata.* .gcc_except_table .gcc_except_table.*)
    *librpcxx-future.a*(.rodata .rodata.* .gcc_except_table .gcc_except_table.*)
    *librpcxx-json.a*(.rodata .rodata.* .gcc_except_table .gcc_except_table.*)
    *libuv.a*(.rodata .rodata.* .gcc_except_table .gcc_except_table.*)
    *libluajit.a*(.rodata .rodata.* .gcc_except_table .gcc_except_table.*)
  }
}
INSERT BEFORE .rodata;

SECTIONS {
  /* lld refuses an INSERT inside its RELRO group (".got is not contiguous with
     other relro sections"), so the SDK's .data.rel.ro (vtables, typeinfo) lands
     here, writable after startup like .data: a hardening gap, not a bug. */
  .radapter_sdk.data : {
    *libradapter-sdk.a*(.data .data.* .data.rel.ro .data.rel.ro.*)
    *libfmt.a*(.data .data.* .data.rel.ro .data.rel.ro.*)
    *librpcxx-future.a*(.data .data.* .data.rel.ro .data.rel.ro.*)
    *librpcxx-json.a*(.data .data.* .data.rel.ro .data.rel.ro.*)
    *libuv.a*(.data .data.* .data.rel.ro .data.rel.ro.*)
    *libluajit.a*(.data .data.* .data.rel.ro .data.rel.ro.*)
  }
}
INSERT BEFORE .data;

SECTIONS {
  .radapter_sdk.bss : {
    *libradapter-sdk.a*(.bss .bss.* COMMON)
    *libfmt.a*(.bss .bss.* COMMON)
    *librpcxx-future.a*(.bss .bss.* COMMON)
    *librpcxx-json.a*(.bss .bss.* COMMON)
    *libuv.a*(.bss .bss.* COMMON)
    *libluajit.a*(.bss .bss.* COMMON)
  }
}
INSERT BEFORE .bss;
