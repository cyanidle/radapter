#include "plugin_provider.hpp"

#ifdef RADAPTER_PLUGINS_WITH_SOLO

#include "dlfcn.h"
#include "radapter/logs.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <unistd.h>
#include <vector>

namespace {

int isMainObject(struct dl_phdr_info* info, size_t, void* data) {
    if (!info->dlpi_name || info->dlpi_name[0] == '\0') {
        *static_cast<uintptr_t*>(data) = info->dlpi_addr;
        return 1;
    }
    return 0;
}

uintptr_t mainLoadBase() {
    uintptr_t base = 0;
    dl_iterate_phdr(isMainObject, &base);
    return base;
}

}

namespace radapter {

void RegisterExeSymbols()
{
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    int fd = open("/proc/self/exe", O_RDONLY);
    if (fd < 0) {
        Raise("RADAPTER_PLUGINS_WITH_SOLO: could not open /proc/self/exe: {}",
            std::strerror(errno));
    }
    Elf64_Ehdr ehdr{};
    if (read(fd, &ehdr, sizeof(ehdr)) != ssize_t(sizeof(ehdr))
        || std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0
        || ehdr.e_ident[EI_CLASS] != ELFCLASS64) {
        close(fd);
        Raise("RADAPTER_PLUGINS_WITH_SOLO: /proc/self/exe is not an ELF64 executable");
    }
    std::vector<Elf64_Shdr> sections(ehdr.e_shnum);
    if (lseek(fd, off_t(ehdr.e_shoff), SEEK_SET) < 0
        || read(fd, sections.data(), size_t(ehdr.e_shnum) * sizeof(Elf64_Shdr))
            != ssize_t(size_t(ehdr.e_shnum) * sizeof(Elf64_Shdr))) {
        close(fd);
        Raise("RADAPTER_PLUGINS_WITH_SOLO: could not read the section headers of /proc/self/exe");
    }
    uintptr_t base = ehdr.e_type == ET_DYN ? mainLoadBase() : uintptr_t(0);
    bool foundSymtab = false;
    for (auto const& shdr: sections) {
        if (shdr.sh_type != SHT_SYMTAB || shdr.sh_link >= ehdr.e_shnum) {
            continue;
        }
        foundSymtab = true;
        auto const& strtab = sections[shdr.sh_link];
        std::vector<char> strings(strtab.sh_size);
        std::vector<Elf64_Sym> syms(shdr.sh_size / sizeof(Elf64_Sym));
        if (lseek(fd, off_t(strtab.sh_offset), SEEK_SET) < 0
            || read(fd, strings.data(), strings.size()) != ssize_t(strings.size())) {
            close(fd);
            Raise("RADAPTER_PLUGINS_WITH_SOLO: could not read the symbol string table");
        }
        if (lseek(fd, off_t(shdr.sh_offset), SEEK_SET) < 0
            || read(fd, syms.data(), syms.size() * sizeof(Elf64_Sym))
                != ssize_t(syms.size() * sizeof(Elf64_Sym))) {
            close(fd);
            Raise("RADAPTER_PLUGINS_WITH_SOLO: could not read the symbol table");
        }
        for (auto const& sym: syms) {
            auto bind = ELF64_ST_BIND(sym.st_info);
            auto type = ELF64_ST_TYPE(sym.st_info);
            if ((bind != STB_GLOBAL && bind != STB_WEAK)
                || sym.st_shndx == SHN_UNDEF || sym.st_value == 0 || sym.st_name == 0
                || type == STT_TLS || type == STT_SECTION || type == STT_FILE) {
                continue;
            }
            if (sym.st_name >= strings.size()) {
                continue;
            }
            auto* name = strings.data() + sym.st_name;
            if (!name[0]) {
                continue;
            }
            stub_dlregister("radapter-sdk", name, reinterpret_cast<void*>(base + sym.st_value));
        }
    }
    close(fd);
    if (!foundSymtab) {
        Raise("RADAPTER_PLUGINS_WITH_SOLO: the executable has no static symbol table; "
            "it must not be stripped (the solo loader resolves plugin symbols from it)");
    }
}

}

#endif
