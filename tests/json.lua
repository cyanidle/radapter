-- json_encode / json_decode edge cases: empty object keys, binary payloads,
-- large integers, deep nesting, non-finite numbers, escapes.

assert(json_encode({ ["x"] = 1 }) == '{"x":1}')
assert(json_encode({ [2] = 10 }) == '{"2":10}', "numeric key keeps its value")
assert(json_encode({ [0] = 5 }) == '{"0":5}', "zero key keeps its value")
assert(json_encode({ [1.5] = "x" }) == '{"1.5":"x"}', "float key keeps its value")
local clash = json_encode({ ["2"] = 1, [2] = 2 })
assert(clash == '{"2":1}' or clash == '{"2":2}', "clashing keys collapse: " .. clash)
assert(json_encode({ [""] = 1 }) == '{"":1}', "empty key must survive: " .. json_encode({ [""] = 1 }))

assert(json_encode({ b = bytes("hi") }) == '{"b":"hi"}', "utf8 bytes are a string")
assert(json_encode({ b = bytes("\x01") }) == '{"b":"\\u0001"}', "control bytes are escaped")
assert(json_encode({ b = bytes("\xff") }) == '{"b":"\239\191\189"}', "invalid utf8 is replaced")

assert(json_encode({ x = 1 / 0 }) == '{"x":null}', "infinity becomes null")
assert(json_encode({ x = 0 / 0 }) == '{"x":null}', "nan becomes null")
assert(json_encode({ s = string.char(1, 8, 9, 10, 12, 13, 34, 92) })
    == '{"s":"\\u0001\\b\\t\\n\\f\\r\\"\\\\"}', "string escapes")

if math.maxinteger then
    assert(json_encode({ x = math.maxinteger }) == '{"x":9223372036854775807}', "max integer is exact")
    assert(json_encode({ x = math.mininteger }) == '{"x":-9223372036854775808}', "min integer is exact")
end
assert(json_encode({ x = 9007199254740992 }) == '{"x":9007199254740992}', "big number")

local deep = string.rep("[", 500) .. "1" .. string.rep("]", 500)
local decoded = json_decode(deep)
assert(decoded ~= nil, "deep json_decode")

local nested = 1
for _ = 1, 1100 do
    nested = { nested }
end
local ok, err = pcall(json_encode, nested)
assert(not ok and tostring(err):find("too deep"), "over-deep table must fail cleanly: " .. tostring(err))

assert(json_encode(json_decode('{"a":[1,2,{"b":true}]}')) == '{"a":[1,2,{"b":true}]}')
assert(json_encode({ 1, 2, 3 }) == '[1,2,3]')
assert(json_encode({}) == '{}')

print("json test OK")
shutdown()
