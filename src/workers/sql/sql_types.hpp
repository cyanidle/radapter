#pragma once
#include "radapter/radapter.hpp"

namespace radapter::sql {

struct SqlConfig : WorkerConfig {
    string type;
    string db;
    optional<string> user;
    optional<string> pass;
    optional<uint16_t> port;
};

/// A SQL parameter or result cell as plain data, safe to move across threads.
struct SqlValue {
    enum class Kind { Null, Int, Double, Bool, Text, Blob };
    Kind kind = Kind::Null;
    int64_t i = 0;
    double d = 0;
    string s;
};

using Rows = vector<vector<SqlValue>>;

}
