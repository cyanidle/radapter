#ifndef RADAPTER_COMMON_HPP
#define RADAPTER_COMMON_HPP

#include <QtGlobal>
#include <filesystem>
#include <map>
#include <vector>
#include <optional>
#include "radapter_info.hpp"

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
