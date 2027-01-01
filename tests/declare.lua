local declare = require "declare"

local destroyed = {}

local function fake_worker(cfg)
    local inbox = {}
    local w = create_worker(function(self, msg, sender)
        inbox[#inbox + 1] = msg
        notify_all(self, msg, sender)
    end)
    w.name = cfg.name
    w.cfg = cfg
    w.inbox = inbox
    w.shutdown = function(self)
        destroyed[#destroyed + 1] = self.cfg.name or "inline"
        return promise(function(done) done(true) end)
    end
    return w
end

_G.FakeMaster = fake_worker
_G.FakeSlave = fake_worker

local function problems_of(config)
    return declare.check(config)
end

local function expect_problem(config, pattern)
    local problems = problems_of(config)
    for _, p in ipairs(problems) do
        if p:find(pattern, 1, true) then return p end
    end
    error(("expected a problem containing '%s', got: %s")
        :format(pattern, table.concat(problems, " | ")))
end

assert(#problems_of({ objects = {}, pipes = {} }) == 0, "an empty config is buildable")
assert(#problems_of({
    objects = {
        master = { type = "FakeMaster", config = { port = 1 } },
        slave = { type = "FakeSlave", config = { master = { ref = "master" }, list = { { ref = "master" } } } },
    },
    pipes = {
        { from = "master", to = "slave" },
        { from = "master", to = "slave", wrap = "w" },
        { from = "master", to = "slave", on = "f" },
    },
}) == 0, "a valid config has no problems")

assert(problems_of("nope")[1] == "config: table expected", "a non-table config is reported")
expect_problem({ objects = { a = { type = "NoSuchFactory" } } }, "objects.a: unknown type 'NoSuchFactory'")
expect_problem({ objects = { a = { config = {} } } }, "objects.a.type: string expected")
expect_problem({ objects = { a = "boom" } }, "objects.a: table expected")
expect_problem({ objects = { a = { type = "FakeMaster", config = { d = { ref = "ghost" } } } } },
    "objects.a.config.d: unknown reference 'ghost'")
expect_problem({ objects = { a = { type = "FakeMaster", config = { list = { { ref = "ghost" } } } } } },
    "objects.a.config.list[1]: unknown reference 'ghost'")
expect_problem({
    objects = { a = { type = "FakeMaster" } },
    pipes = { { from = "a", to = "ghost" } },
}, "pipes[1]: unknown target 'ghost'")
expect_problem({
    objects = { a = { type = "FakeMaster" } },
    pipes = { { from = "ghost", to = "a" } },
}, "pipes[1]: unknown source 'ghost'")
expect_problem({
    objects = { a = { type = "FakeMaster" }, b = { type = "FakeMaster" } },
    pipes = { { from = "a", to = "b", wrap = "w", on = "f" } },
}, "pipes[1]: only one of wrap, unwrap, on")
expect_problem({
    objects = { a = { type = "FakeMaster" }, b = { type = "FakeMaster" } },
    pipes = { { from = "a", to = "b", bogus = 1 } },
}, "pipes[1].bogus: unknown key")
expect_problem({
    objects = { a = { type = "FakeMaster" }, b = { type = "FakeMaster" } },
    pipes = { { from = "a", to = "b", wrap = "" } },
}, "pipes[1].wrap: non-empty string expected")

local cyclic = {
    objects = {
        a = { type = "FakeMaster", config = { next = { ref = "b" } } },
        b = { type = "FakeMaster", config = { next = { ref = "a" } } },
    },
}
local cycle_problem = expect_problem(cyclic, "dependency cycle")
assert(cycle_problem:find("a -> b -> a", 1, true) or cycle_problem:find("b -> a -> b", 1, true),
    "the cycle names its chain: " .. cycle_problem)

local ok, err = pcall(declare.build, cyclic)
assert(not ok and tostring(err):find("dependency cycle", 1, true), "build refuses a cyclic config: " .. tostring(err))

local config = {
    objects = {
        master = { type = "FakeMaster", config = { port = 1, child = { type = "FakeSlave", config = { n = 2 } } } },
        slave = { type = "FakeSlave", config = { master = { ref = "master" }, list = { { ref = "master" } } } },
    },
    pipes = {
        { from = "master", to = "slave" },
        { from = "master", to = "slave", wrap = "field" },
        { from = "master", to = "slave", on = "field" },
    },
    visualization = { root = { type = "Column", children = {} } },
}

destroyed = {}
local built, ctl = declare.build(config)
assert(built.master ~= nil and built.slave ~= nil, "every object is built")
assert(built.master.name == "master", "the name defaults to the object key")
assert(built.master.cfg.port == 1, "config values reach the factory")
assert(built.slave.cfg.master == built.master, "a ref resolves to the built object")
assert(built.slave.cfg.list[1] == built.master, "a ref inside a list resolves too")
assert(built.master.cfg.child.cfg.n == 2, "an inline object spec is built")

built.master { value = 5 }
assert(#built.slave.inbox == 2, "plain and wrap pipes delivered: " .. #built.slave.inbox)
assert(built.slave.inbox[1].value == 5, "the plain pipe passes the message as is")
assert(built.slave.inbox[2].field.value == 5, "wrap nests the message under its key")

built.master { field = 7 }
assert(#built.slave.inbox == 5, "every pipe delivered: " .. #built.slave.inbox)
assert(built.slave.inbox[5] == 7, "the on pipe unwraps the field")

ctl.stop():await()
assert(destroyed[1] == "slave" and destroyed[2] == "master",
    "workers are destroyed in reverse build order: " .. table.concat(destroyed, ","))
assert(destroyed[3] == "inline", "an inline object is stopped too: " .. table.concat(destroyed, ","))
built.master { value = 9 }
assert(#built.slave.inbox == 5, "stop cancels the pipes")

destroyed = {}
local partial_config = {
    objects = {
        a = { type = "FakeMaster" },
        b = { type = "FakeSlave", config = { m = { ref = "a" } } },
        c = { type = "FakeMaster" },
    },
    pipes = { { from = "a", to = "b" }, { from = "a", to = "c" } },
}
local partial, partial_ctl = declare.build(partial_config, { only = { "b" } })
assert(partial.b ~= nil and partial.a ~= nil, "only builds the named object and its dependencies")
assert(partial.c == nil, "only skips unrelated objects")
partial.a { x = 1 }
assert(#partial.b.inbox == 1, "pipes between built objects are wired")
partial_ctl.stop():await()

local ok_unknown = pcall(declare.build, partial_config, { only = { "ghost" } })
assert(not ok_unknown, "only rejects an unknown object")

local no_pipes, no_pipes_ctl = declare.build(partial_config, { pipes = false })
no_pipes.a { x = 1 }
assert(#no_pipes.b.inbox == 0, "pipes = false leaves the objects unwired")
no_pipes_ctl.stop():await()

destroyed = {}
local path = os.tmpname()
declare.save { path = path, config = config }
local loaded = declare.load { path = path }
os.remove(path)
assert(loaded.objects.master.type == "FakeMaster", "save/load keeps the object type")
assert(loaded.objects.master.config.port == 1, "save/load keeps the config values")
assert(#loaded.pipes == 3, "save/load keeps the pipes")
assert(loaded.pipes[2].wrap == "field", "save/load keeps a pipe directive")
assert(loaded.visualization.root.type == "Column", "save/load keeps extra top-level keys")

local PORT = 16381
local mock = SCRIPT_DIR .. "/mocks/redis_server.py"
local server = Process { program = "python3", arguments = { mock, tostring(PORT) } }
local ready = match_msg(server, function(m)
    return m.stdout and m.stdout:find("READY", 1, true)
end):await()
assert(ready, "the mock redis server did not start")

declare.save { key = "declare:cfg", host = "127.0.0.1", port = PORT, config = config }
local from_redis = declare.load { key = "declare:cfg", host = "127.0.0.1", port = PORT }
assert(from_redis.objects.slave.type == "FakeSlave", "redis keeps the objects")
assert(#from_redis.pipes == 3, "redis keeps the pipes")
assert(from_redis.pipes[3].on == "field", "redis keeps a pipe directive")
assert(from_redis.visualization.root.type == "Column", "redis keeps the @-prefixed top-level keys")

declare.save { key = "declare:cfg", host = "127.0.0.1", port = PORT, config = { objects = { solo = { type = "FakeMaster" } } } }
local replaced = declare.load { key = "declare:cfg", host = "127.0.0.1", port = PORT }
assert(replaced.objects.solo ~= nil, "a second save replaces the hash")
assert(replaced.objects.slave == nil, "a replaced hash keeps no stale objects")

local probe_config = {
    objects = { probe = { type = "RedisCache", config = { host = "127.0.0.1", port = PORT } } },
}
local probe, probe_ctl = declare.build(probe_config)
assert(probe.probe ~= nil, "a real worker is built under its object name")
probe_ctl.stop():await()
local probe_again, probe_ctl_again = declare.build(probe_config)
assert(probe_again.probe ~= nil, "the worker name is free again once stop() resolved")
probe_ctl_again.stop():await()

server:destroy()
print("declare: ok")
shutdown()
