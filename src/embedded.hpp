#pragma once
#include "radapter/common.hpp"

namespace radapter::embedded {

/// Raw (decompressed) bytes of an embedded resource, by its bundle name.
/// The returned view stays valid for the life of the process.
string_view Find(string_view name);

/// Bundle resource names (for diagnostics).
vector<string> Names();

}
