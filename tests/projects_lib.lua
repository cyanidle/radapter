package.path = SCRIPT_DIR .. "/../projects/?.lua;" .. package.path

local class = require "_lib.class"
local throttle = require "_lib.throttle"
local watch = require "_lib.watch"
local diff = require "_lib.diff"
local i18n = require "_lib.i18n"

local Animal = class()
function Animal:init(name) self.name = name end
function Animal:speak() return self.name .. "!" end
local Dog = class(Animal)
function Dog:speak() return self.name .. " woof" end
local Puppy = class(Dog)
function Puppy:init(name, age)
    Dog.init(self, name)
    self.age = age
end

local a = Animal.new("cat")
local d = Dog.new("rex")
local p = Puppy.new("bit", 1)
assert(a:speak() == "cat!", a:speak())
assert(d:speak() == "rex woof", d:speak())
assert(p:speak() == "bit woof", p:speak())
assert(p.age == 1 and p.name == "bit")
assert(d:is(Animal) and not a:is(Dog), "is() walks the chain")
assert(getmetatable(Dog.new("y")) == Dog and getmetatable(Puppy.new("z", 2)) == Puppy, "new builds its own class")

local calls = {}
local thr = throttle.new(function(v) calls[#calls + 1] = v end, 60)
thr:call(1)
thr:call(2)
thr:call(3)
assert(#calls == 1 and calls[1] == 1, "the leading call runs at once")
sleep(120)
assert(#calls == 2 and calls[2] == 3, "the trailing call coalesces to the last value: " .. #calls)

local seen = {}
local deb = throttle.debounce(function(v) seen[#seen + 1] = v end, 40)
deb:call("a")
deb:call("b")
assert(#seen == 0, "debounce waits for quiet")
sleep(120)
assert(#seen == 1 and seen[1] == "b", "debounce fires once with the last value")
deb:call("c")
deb:stop()
sleep(120)
assert(#seen == 1, "stop drops the pending call")

local value = watch(1)
local log_ = {}
local stop = value:subscribe(function(v, old)
    log_[#log_ + 1] = tostring(old) .. "->" .. tostring(v)
end)
value:set(1)
value:set(2)
value:set(2)
value:set(3)
value:set(3)
assert(value:get() == 3)
assert(table.concat(log_, ",") == "nil->1,1->2,2->3", table.concat(log_, ","))
local doubled = value:derive(function(v) return v * 2 end)
assert(doubled:get() == 6)
value:set(4)
assert(doubled:get() == 8, "a derived watch follows")
stop()
value:set(5)
assert(#log_ == 4, "unsubscribe stops notifications")

local before = { a = 1, b = { c = 2, d = 3 }, gone = true }
local after_ = { a = 1, b = { c = 5, d = 3 }, added = { x = 1 } }
local d1 = diff.diff(before, after_)
assert(d1, "a change has a patch")
local applied = diff.patch(before, d1)
assert(diff.equal(applied, after_), "the patch reproduces the new value")
assert(before.b.c == 2, "patch leaves the old value alone")
assert(diff.diff(after_, after_) == nil, "equal values have no patch")
assert(diff.diff(1, 2).replace == 2)
assert(diff.equal(diff.patch({ a = 1, b = 2 }, diff.diff({ a = 1, b = 2 }, { a = 1 })), { a = 1 }),
    "a deleted key is gone")
assert(diff.equal(diff.copy(before), before) and diff.copy(before) ~= before, "copy is deep")

local tr = i18n {
    lang = "ru",
    strings = {
        ru = { hello = "привет %s", only_ru = "только" },
        en = { hello = "hello %s", only_en = "only" },
    },
}
assert(tr("hello", { "мир" }) == "привет мир")
assert(tr:fmt("only_en") == "only", "a missing key falls back to the fallback language")
assert(tr:fmt("missing") == "missing", "an unknown key stays the key")
tr:set("en")
assert(tr:fmt("hello", { "world" }) == "hello world")
local ok = pcall(function() tr:set("de") end)
assert(not ok, "an unknown language raises")

print("projects_lib: ok")
shutdown()
