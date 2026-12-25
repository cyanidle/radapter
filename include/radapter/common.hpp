#ifndef RADAPTER_COMMON_HPP
#define RADAPTER_COMMON_HPP

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "radapter_info.hpp"
#include "radapter/export.hpp"

namespace radapter {

namespace fs = std::filesystem;

using std::optional;
using std::string_view;
using std::string;
using std::vector;
using std::map;

extern const bool RADAPTER_API HostLittle;

}

#endif //RADAPTER_COMMON_HPP
