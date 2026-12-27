#include "plugin_provider.hpp"

#ifdef RADAPTER_MUSL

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
    // musl's static dl_iterate_phdr names the program "/proc/self/exe"; a
    // dynamically linked one leaves the name empty.
    if (!info->dlpi_name || !info->dlpi_name[0]
        || std::strcmp(info->dlpi_name, "/proc/self/exe") == 0) {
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

// The executable answers for the libradapter-sdk.so soname as a solo static
// provider. Its dynamic symbol table is the SDK API and nothing else: the
// executable is static-pie, and its final link exports the symbols of the
// .radapter_sdk.* sections under the version script generated from the first
// link (CMakeLists.txt, RADAPTER_MUSL). .dynsym is an allocated section, so
// strip leaves it in place. libc is served by solo's musl and glibc
// providers, and every plugin brings the C++ runtime of its own ABI.
void RegisterExeSymbols()
{
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    int fd = open("/proc/self/exe", O_RDONLY);
    if (fd < 0) {
        Raise("RADAPTER_MUSL: could not open /proc/self/exe: {}",
            std::strerror(errno));
    }
    auto fail = [&](char const* what) {
        close(fd);
        Raise("RADAPTER_MUSL: {}", what);
    };
    auto readAt = [&](off_t offset, void* data, size_t size) {
        return lseek(fd, offset, SEEK_SET) >= 0 && read(fd, data, size) == ssize_t(size);
    };
    Elf64_Ehdr ehdr{};
    if (!readAt(off_t(0), &ehdr, sizeof(ehdr))
        || std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0
        || ehdr.e_ident[EI_CLASS] != ELFCLASS64) {
        fail("/proc/self/exe is not an ELF64 executable");
    }
    std::vector<Elf64_Shdr> sections(ehdr.e_shnum);
    if (!readAt(off_t(ehdr.e_shoff), sections.data(), size_t(ehdr.e_shnum) * sizeof(Elf64_Shdr))) {
        fail("could not read the section headers of /proc/self/exe");
    }
    uintptr_t base = ehdr.e_type == ET_DYN ? mainLoadBase() : uintptr_t(0);
    size_t registered = 0;
    for (auto const& shdr: sections) {
        if (shdr.sh_type != SHT_DYNSYM || shdr.sh_link >= sections.size()) {
            continue;
        }
        auto const& strtab = sections[shdr.sh_link];
        std::vector<char> strings(strtab.sh_size);
        std::vector<Elf64_Sym> syms(shdr.sh_size / sizeof(Elf64_Sym));
        if (!readAt(off_t(strtab.sh_offset), strings.data(), strings.size())
            || !readAt(off_t(shdr.sh_offset), syms.data(), syms.size() * sizeof(Elf64_Sym))) {
            fail("could not read the dynamic symbol table of /proc/self/exe");
        }
        for (auto const& sym: syms) {
            auto bind = ELF64_ST_BIND(sym.st_info);
            auto type = ELF64_ST_TYPE(sym.st_info);
            if ((bind != STB_GLOBAL && bind != STB_WEAK)
                || sym.st_shndx == SHN_UNDEF || type == STT_TLS) {
                continue;
            }
            if (sym.st_name >= strings.size()) {
                fail("a dynamic symbol name lies outside the string table");
            }
            auto* name = strings.data() + sym.st_name;
            if (!name[0]) {
                continue;
            }
            stub_dlregister("radapter-sdk", name, reinterpret_cast<void*>(base + sym.st_value));
            ++registered;
        }
    }
    close(fd);
    if (registered == 0) {
        Raise("RADAPTER_MUSL: the executable exports no SDK symbols; a solo plugin binds the "
            "SDK API through its .dynsym, so link it static-pie with --export-dynamic and the "
            "version script the first link generates (CMakeLists.txt, RADAPTER_MUSL)");
    }
}

}

#endif
