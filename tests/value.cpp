// Value slice test: the Lua-backed message value - typed access, containers,
// bytes userdata and the fail-fast mismatch errors.

#include "radapter/value.hpp"
#include "radapter/utils.hpp"
#include <cstdio>
#include <stdexcept>

extern "C" {
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
}

using namespace radapter;

static int failures = 0;

static void check(bool ok, char const* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

template<typename F>
static void raises(F&& f, char const* what) {
    try {
        f();
        std::fprintf(stderr, "FAIL (no raise): %s\n", what);
        ++failures;
    } catch (std::exception const&) {
    }
}

static void runLua(lua_State* L, char const* code) {
    if (luaL_dostring(L, code) != LUA_OK) {
        std::fprintf(stderr, "FAIL (lua): %s\n  in: %s\n", lua_tostring(L, -1), code);
        lua_pop(L, 1);
        ++failures;
    }
}

int main() {
    auto* L = luaL_newstate();
    luaL_openlibs(L);

    {
        auto i = Value::From(L, 42);
        check(i.GetType() == Value::Type::Number, "int type");
        check(i.get<int>() == 42, "int value");
        check(i.get<double>() == 42.0, "int as double");
        check(i.get<int64_t>() == 42, "int64 value");
        check(i.get<uint8_t>() == 42, "int as uint8");
        raises([&]{ Value::From(L, 300).get<uint8_t>(); }, "int out of uint8 range");
        raises([&]{ Value::From(L, -1).get<uint8_t>(); }, "negative as unsigned");
        raises([&]{ Value::From(L, 300).get<int8_t>(); }, "int out of int8 range");
        raises([&]{ i.get<string>(); }, "int as string");
        raises([&]{ i.get<bool>(); }, "int as bool");
        raises([&]{ i.Get("x"); }, "Get on a number");
        raises([&]{ i.Size(); }, "Size on a number");
    }
    {
        auto d = Value::From(L, 3.5);
        check(d.get<double>() == 3.5, "double value");
        raises([&]{ d.get<int>(); }, "non-integral as int");
        raises([&]{ Value::From(L, string_view("1.5")).get<double>(); }, "numeric string as double");
    }
    {
        auto b = Value::From(L, true);
        check(b.IsBool() && b.get<bool>(), "bool value");
        check(Value::From(L, false).get<bool>() == false, "false value");
    }
    {
        auto s = Value::From(L, string_view("héllo"));
        check(s.IsString() && s.get<string_view>() == "héllo", "utf8 string");
        check(s.get<string>() == "héllo", "utf8 string copy");
        raises([&]{ s.get<int>(); }, "string as int");
        raises([&]{ s.get<bool>(); }, "string as bool");
    }
    {
        auto nil = Value::From(L, nullptr);
        check(nil.IsNil(), "nil value");
        check(Value{}.IsNil(), "empty value is nil");
        raises([&]{ Value{}.get<int>(); }, "get on an empty value");
    }

    {
        Bytes bin{{1, 2, 3}};
        auto v = Value::From(L, bin);
        check(v.IsBytes() && v.GetType() == Value::Type::Bytes, "bytes type");
        check(v.get<Bytes>() == bin, "bytes roundtrip");
        raises([&]{ v.get<vector<uint8_t>>(); }, "bytes as a number list");
        raises([&]{ v.get<string_view>(); }, "bytes as string");
        raises([&]{ v.get<int>(); }, "bytes as int");

        v.Push(L);
        lua_setglobal(L, "b");
        runLua(L, "assert(#b == 3)");
        runLua(L, "assert(b:size() == 3)");
        runLua(L, "assert(b:hex() == '010203')");
        runLua(L, "assert(b:str() == '\\1\\2\\3')");
        runLua(L, "assert(b:byte(2) == 2 and b[3] == 3)");
        runLua(L, "assert(b:sub(2, 3):hex() == '0203')");
        runLua(L, "assert((b .. 'x'):hex() == '01020378')");
        runLua(L, "assert((b .. b):hex() == '010203010203')");
        runLua(L, "assert(tostring(b) == 'bytes[3]: 01 02 03')");
        runLua(L, "assert(not pcall(function() b[1] = 1 end))");
    }

    {
        auto list = Value::From(L, vector<int>{1, 2, 3});
        check(list.IsTable() && list.IsList() && !list.IsMap(), "list type");
        check(list.Size() == 3, "list size");
        check(list.At(2).get<int>() == 2, "list item");
        check(list.At(9).IsNil(), "missing list item");
        check((list.get<vector<int>>() == vector<int>{1, 2, 3}), "list as vector");
        check((list.get<vector<uint8_t>>() == vector<uint8_t>{1, 2, 3}), "list as bytes vector");
        auto items = list.Items();
        check(items.size() == 3 && items[0].get<int>() == 1 && items[2].get<int>() == 3, "items");
        raises([&]{ list.get<map<string, int>>(); }, "list as map");
        raises([&]{ list.get<vector<string>>(); }, "list of wrong type");
        check(list.Get("x").IsNil(), "Get on a list");
        check(Value::From(L, vector<int>{}).get<vector<int>>().empty(), "empty list roundtrip");
        check(Value::From(L, map<string, int>{}).get<map<string, int>>().empty(), "empty map roundtrip");
        check(Value::From(L, map<string, int>{}).get<vector<int>>().empty(), "empty table as a list");
    }

    {
        map<string, int> src{{"b", 2}, {"a", 1}};
        auto m = Value::From(L, src);
        check(m.IsTable() && m.IsMap() && !m.IsList(), "map type");
        check(m.Has("a") && !m.Has("zz"), "map has");
        check(m.Get("b").get<int>() == 2, "map get");
        check(m.Get("zz").IsNil(), "missing map key");
        auto fields = m.Fields();
        check(fields.size() == 2 && fields[0].first == "a" && fields[1].first == "b", "fields sorted");
        check((m.get<map<string, int>>() == src), "map as map");
        raises([&]{ m.get<int>(); }, "map as int");

        auto built = Value::From(L, map<string, int>{});
        built.Set("x", Value::From(L, 7));
        built.Set("y", Value::From(L, string_view("s")));
        check(built.Get("x").get<int>() == 7, "Set a number");
        check(built.Get("y").get<string_view>() == "s", "Set a string");

        auto app = Value::From(L, vector<int>{});
        app.Append(Value::From(L, 10));
        app.Append(Value::From(L, 20));
        check(app.Size() == 2 && app.At(2).get<int>() == 20, "Append");
        raises([&]{ app.get<map<string, int>>(); }, "vector as map");

        map<string, Value> nested;
        nested["list"] = Value::From(L, vector<int>{4, 5});
        nested["name"] = Value::From(L, string_view("n"));
        auto tree = Value::From(L, nested);
        check(tree.Get("list").At(2).get<int>() == 5, "nested list");
        check(tree.Get("name").get<string_view>() == "n", "nested string");
    }

    {
        auto v = Value::From(L, 5);
        auto copy = v;
        check(copy == v && copy.get<int>() == 5, "copy is the same ref");
        auto moved = std::move(copy);
        check(moved.get<int>() == 5, "move keeps the value");
    }

    {
        auto* L2 = luaL_newstate();
        {
            auto other = Value::From(L2, 1);
            raises([&]{ other.Set("x", Value::From(L2, 2)); }, "Set on a number");
            auto table = Value::From(L2, map<string, int>{});
            auto foreign = Value::From(L, vector<int>{1});
            raises([&]{ table.Set("x", foreign); }, "Set across states");
            auto app = Value::From(L2, vector<int>{});
            raises([&]{ app.Append(foreign); }, "Append across states");
            raises([&]{ Value::From(L2, foreign); }, "push a value from another state");
        }
        lua_close(L2);
    }

    {
        // assigning an invalid Value must drop the old reference once, not
        // leave it dangling for the destructor to unref a second time
        auto table = Value::From(L, map<string, int>{{"k", 1}});
        auto* held = new Value(table);
        Value invalid;
        *held = invalid;
        check(!bool(*held), "assigned invalid Value reads as empty");
        auto first = Value::From(L, 42);
        delete held;
        auto second = Value::From(L, 7);
        check(first.get<int>() == 42, "assigning an invalid Value does not free another slot");
        check(second.get<int>() == 7, "new Value after the stale reference is intact");
        check(table.Get("k").get<int>() == 1, "source table untouched");
    }

    {
        auto args = BuildCliArgs(L, {"alpha", "beta=2", "ws://127.0.0.1:9", "x=a=b", "=odd", "1=2", "a-b=", "_k=1"});
        check(args.At(1).get<string>() == "alpha", "cli positional 1");
        check(args.At(2).get<string>() == "ws://127.0.0.1:9", "cli positional with ://");
        check(args.At(3).get<string>() == "=odd", "cli empty key stays positional");
        check(args.Size() == 3, "cli positional count");
        check(args.Get("beta").get<string>() == "2", "cli named value");
        check(args.Get("x").get<string>() == "a=b", "cli splits at first =");
        check(args.Get("1").get<string>() == "2", "cli numeric key stays a string key");
        check(args.Get("a-b").get<string>() == "", "cli dashed key with empty value");
        check(args.Get("_k").get<string>() == "1", "cli underscore key");
        auto a = RandomUuid();
        auto b = RandomUuid();
        check(a.size() == 36 && a != b, "random uuid");
    }

    lua_close(L);
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
