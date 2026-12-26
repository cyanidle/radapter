#pragma once
#include "radapter/common.hpp"
#include "radapter/value.hpp"

namespace radapter {

/// A `key=value` token (key `[A-Za-z0-9_-]+`, split at the first `=`) becomes
/// `args[key]`; every other token stays positional in token order.
Value RADAPTER_API BuildCliArgs(lua_State* L, vector<string> const& tokens);

string RADAPTER_API RandomUuid();

}
