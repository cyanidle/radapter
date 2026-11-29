-- CLI args contract: ctest runs this with
--   radapter tests/cli_args.lua alpha beta=2 wheel=fr ws://127.0.0.1:9 x=a=b =odd 1=2
-- (the trailing argv come from the CMake test entry). The engine must have
-- reshaped the global `args` before this chunk ran: key=value tokens become
-- args.<key>, every other token stays positional.

assert(args[1] == "alpha", "args[1] = " .. tostring(args[1]))
assert(args[2] == "ws://127.0.0.1:9", "args[2] = " .. tostring(args[2]))
assert(args[3] == "=odd", "a token with an invalid key prefix stays positional: " .. tostring(args[3]))
assert(#args == 3, "#args = " .. tostring(#args))
assert(args.beta == "2", "args.beta = " .. tostring(args.beta))
assert(args.wheel == "fr", "args.wheel = " .. tostring(args.wheel))
assert(args.x == "a=b", "only the first '=' splits: " .. tostring(args.x))
assert(args["1"] == "2", "a numeric key stays a string key, not an index: " .. tostring(args["1"]))

-- get_arg: named and positional reads, explicit fallbacks, required failures
assert(get_arg("wheel") == "fr", "get_arg by name")
assert(get_arg(2) == "ws://127.0.0.1:9", "get_arg by position")
assert(get_arg("missing", "fallback") == "fallback", "get_arg fallback")
assert(get_arg(9, "fallback") == "fallback", "get_arg positional fallback")
assert(get_arg("missing", nil) == nil, "an explicit nil fallback is a default")
local ok, err = pcall(get_arg, "missing")
assert(not ok and tostring(err):find("missing CLI argument 'missing'", 1, true),
    "get_arg without a fallback fails: " .. tostring(err))
assert(not pcall(get_arg, 9), "a missing positional without a fallback fails")

-- the reshape helper is not part of the API
assert(rawget(_G, "split_args") == nil, "split_args must not be reachable from scripts")

-- check_args rejects undeclared named keys
assert(pcall(check_args, { beta = "", wheel = "", x = "", ["1"] = "" }),
    "check_args accepts the declared keys")
local ok2, err2 = pcall(check_args, {})
assert(not ok2 and tostring(err2):find("unknown argument", 1, true),
    "check_args rejects an undeclared key: " .. tostring(err2))

print("cli_args: ok")
shutdown()
