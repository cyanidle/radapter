// Build-time resource bundler: packs the given files into one zstd-compressed
// container and emits the platform stub that links it into the library —
// `.S` with `.incbin` on Unix, an RCDATA resource script on Windows.
//
//   radapter-embed <asm|rc> <out-stub> <out-blob> <name=path>...

#include "../../src/embedded_format.hpp"
#include <zstd.h>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fmt = radapter::embed_format;

namespace {

struct Input {
    std::string name;
    std::string path;
};

struct Rec {
    uint32_t nameOff;
    uint32_t nameLen;
    uint32_t dataOff;
    uint32_t compSize;
    uint32_t rawSize;
};

std::string readFile(std::string const& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::cerr << "radapter-embed: cannot read '" << path << "'\n";
        std::exit(1);
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(std::string const& path, std::string const& data)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(data.data(), std::streamsize(data.size())) || !out.flush()) {
        std::cerr << "radapter-embed: cannot write '" << path << "'\n";
        std::exit(1);
    }
}

void putU32(std::string& out, uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(char((v >> (8 * i)) & 0xFF));
    }
}

std::string escapePath(std::string path)
{
    for (auto& c: path) {
        if (c == '\\') {
            c = '/';
        }
    }
    return path;
}

}

int main(int argc, char** argv)
{
    if (argc < 4) {
        std::cerr << "usage: radapter-embed <asm|rc> <out-stub> <out-blob> <name=path>...\n";
        return 1;
    }
    std::string format = argv[1];
    std::string stubPath = argv[2];
    std::string blobPath = argv[3];
    std::vector<Input> inputs;
    for (int i = 4; i < argc; ++i) {
        std::string arg = argv[i];
        auto eq = arg.find('=');
        if (eq == std::string::npos || eq == 0) {
            std::cerr << "radapter-embed: expected name=path, got '" << arg << "'\n";
            return 1;
        }
        inputs.push_back({arg.substr(0, eq), arg.substr(eq + 1)});
    }

    std::string names;
    std::string data;
    std::vector<Rec> recs;
    for (auto const& in: inputs) {
        auto raw = readFile(in.path);
        std::string comp(ZSTD_compressBound(raw.size()), '\0');
        auto size = ZSTD_compress(comp.data(), comp.size(), raw.data(), raw.size(), 19);
        if (ZSTD_isError(size)) {
            std::cerr << "radapter-embed: cannot compress '" << in.path << "': "
                      << ZSTD_getErrorName(size) << "\n";
            return 1;
        }
        comp.resize(size);
        while (data.size() % 8) {
            data.push_back('\0');
        }
        recs.push_back(Rec{
            uint32_t(names.size()), uint32_t(in.name.size()),
            uint32_t(data.size()), uint32_t(comp.size()), uint32_t(raw.size())});
        names += in.name;
        data += comp;
    }

    uint32_t namesOff = uint32_t(fmt::HeaderSize + recs.size() * fmt::EntrySize);
    uint32_t dataBase = namesOff + uint32_t(names.size());
    while (dataBase % 8) {
        ++dataBase;
    }
    std::string blob;
    putU32(blob, fmt::Magic);
    putU32(blob, fmt::Version);
    putU32(blob, uint32_t(recs.size()));
    putU32(blob, 0);
    for (auto const& r: recs) {
        putU32(blob, r.nameOff);
        putU32(blob, r.nameLen);
        putU32(blob, r.dataOff + dataBase);
        putU32(blob, r.compSize);
        putU32(blob, r.rawSize);
    }
    blob += names;
    while (blob.size() < dataBase) {
        blob.push_back('\0');
    }
    blob += data;
    writeFile(blobPath, blob);

    auto absBlob = escapePath(std::filesystem::absolute(blobPath).lexically_normal().string());
    if (format == "asm") {
        std::string s;
        s += "#if defined(__APPLE__)\n";
        s += "    .section __DATA,__const\n";
        s += "    .globl _radapter_embed_begin\n";
        s += "    .globl _radapter_embed_end\n";
        s += "_radapter_embed_begin:\n";
        s += "    .incbin \"" + absBlob + "\"\n";
        s += "_radapter_embed_end:\n";
        s += "#else\n";
        s += "    .section .rodata\n";
        s += "    .globl radapter_embed_begin\n";
        s += "    .hidden radapter_embed_begin\n";
        s += "    .globl radapter_embed_end\n";
        s += "    .hidden radapter_embed_end\n";
        s += "radapter_embed_begin:\n";
        s += "    .incbin \"" + absBlob + "\"\n";
        s += "radapter_embed_end:\n";
        s += "    .section .note.GNU-stack,\"\",@progbits\n";
        s += "#endif\n";
        writeFile(stubPath, s);
    } else if (format == "rc") {
        writeFile(stubPath, "RADAPTER_EMBED RCDATA \"" + absBlob + "\"\n");
    } else {
        std::cerr << "radapter-embed: unknown format '" << format << "'\n";
        return 1;
    }
    return 0;
}
