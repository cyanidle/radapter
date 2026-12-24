#ifndef RADAPTER_JSON_HPP
#define RADAPTER_JSON_HPP

#include "radapter/value.hpp"
#include "json_view/json_view.hpp"
#include "json_view/parse.hpp"
#include "json_view/dump.hpp"

namespace radapter {

/// JSON text of a Value. Bytes become strings (invalid UTF-8 replaced), non-data
/// leaves (functions, userdata) become null, non-finite numbers become null.
/// JSON null parses to nil, so an encoded null key disappears from a table.
string RADAPTER_API JsonOf(Value const& v, bool pretty = false);
jv::JsonView RADAPTER_API ToJson(Value const& v, jv::Arena& alloc);
/// Build a Lua value from a json view: objects become maps, arrays lists,
/// binaries the `bytes` userdata.
Value RADAPTER_API FromJson(lua_State* L, jv::JsonView const& json);
Value RADAPTER_API ParseJson(lua_State* L, string_view text);

}

namespace jv {
template<>
struct Convert<radapter::Value> {
    static JsonView DoIntoJson(radapter::Value const& v, Arena& alloc) {
        return radapter::ToJson(v, alloc);
    }
};
}

#endif //RADAPTER_JSON_HPP
