#pragma once
#include <cstdint>
#include <cstddef>

// Shared between the build-time `radapter-embed` tool and the runtime reader.
// Layout (little-endian):
//   u32 magic, u32 version, u32 count, u32 reserved
//   count * { u32 name_off, u32 name_len, u32 data_off, u32 comp_size, u32 raw_size }
//   names blob
//   padding to 8 bytes
//   data blob (zstd frames, each entry's data_off points into it, absolute)
namespace radapter::embed_format {

constexpr uint32_t Magic = 0x52455042u;
constexpr uint32_t Version = 1;
constexpr size_t HeaderSize = 16;
constexpr size_t EntrySize = 20;

}
