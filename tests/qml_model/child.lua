local view = QML { url = "Model.qml" }

local snapshots = {}
pipe(view, function(msg)
    if msg.snapshot ~= nil then snapshots[msg.snapshot.n] = msg.snapshot end
end)

after(15000, function()
    log.error("qml_model: the window never reported")
    os.exit(1)
end)

local function snapshot(n, push)
    if push ~= nil then push() end
    sleep(60)
    view:event { snapshot = n }
    for _ = 1, 100 do
        if snapshots[n] ~= nil then return snapshots[n] end
        sleep(20)
    end
    error("no snapshot " .. n)
end

local function rows(list)
    return function() view { params = list } end
end

view { status = "ready", only_state = "s1" }
sleep(60)
view:event { kind = "ping" }
sleep(60)
view { status = "second" }
sleep(60)
view:reset { status = "reset" }

local s1 = snapshot(1, rows { { key = "a", value = 1 }, { key = "b", value = 2 } })
local s2 = snapshot(2, rows { { key = "a", value = 10 }, { key = "b", value = 2 } })
local s3 = snapshot(3, rows { { key = "a", value = 10 }, { key = "b", value = 2 }, { key = "c", value = 3 } })
local s4 = snapshot(4, rows { { key = "a", value = 10 }, { key = "c", value = 30 } })
local s5 = snapshot(5, rows { { key = "c", value = 30 }, { key = "a", value = 10 } })

assert(s1.status == "reset", "reset applied the state: " .. tostring(s1.status))
assert(s1.default == "idle", "defaults set the key before any state: " .. tostring(s1.default))
assert(s1.bound_at_defaults == "idle",
    "a binding that read the key first sees the default: " .. tostring(s1.bound_at_defaults))
assert(s1.bound == "reset", "the binding keeps following the state: " .. tostring(s1.bound))
assert(s1.extra == "keep", "the default is back after a reset: " .. tostring(s1.extra))
assert(s1.nested == false, "the nested default is back after a reset: " .. tostring(s1.nested))
assert(s1.only_state == "gone", "reset dropped the keys the state has no more: " .. tostring(s1.only_state))
assert(s1.events == 2, "every event arrived: " .. tostring(s1.events))
assert(s1.kind == "ping", "the event payload arrived: " .. tostring(s1.kind))

local function order_text(s) return table.concat(s.order, ",") end

assert(order_text(s1) == "a,b", "rows in push order: " .. order_text(s1))
assert(s1.created == 2 and s1.destroyed == 0,
    "a first push creates both delegates: " .. s1.created .. "/" .. s1.destroyed)
assert(s1.values.a == 1 and s1.values.b == 2, "row values arrive")

assert(order_text(s2) == "a,b", "order unchanged: " .. order_text(s2))
assert(s2.created == 2 and s2.destroyed == 0,
    "a value change keeps the delegates: " .. s2.created .. "/" .. s2.destroyed)
assert(s2.values.a == 10, "the delegate sees the new value: " .. tostring(s2.values.a))

assert(order_text(s3) == "a,b,c", "a new key is appended: " .. order_text(s3))
assert(s3.created == 3 and s3.destroyed == 0,
    "only the new row is built: " .. s3.created .. "/" .. s3.destroyed)
assert(s3.values.c == 3, "the new row has its value")

assert(order_text(s4) == "a,c", "a removed key is gone: " .. order_text(s4))
assert(s4.created == 3 and s4.destroyed == 1,
    "only the removed row is dropped: " .. s4.created .. "/" .. s4.destroyed)
assert(s4.values.c == 30, "the surviving rows are updated")

assert(order_text(s5) == "c,a", "a reorder is applied: " .. order_text(s5))
assert(s5.created == 5 and s5.destroyed == 3,
    "a reorder resets the model: " .. s5.created .. "/" .. s5.destroyed)

local s6 = snapshot(6, rows { { key = "a", value = 1 }, { key = "a", value = 2 } })
assert(order_text(s6) == "a", "a duplicate key keeps one row: " .. order_text(s6))
assert(s6.values.a == 2, "the last duplicate wins: " .. tostring(s6.values.a))
assert(s6.created == 5 and s6.destroyed == 4,
    "a duplicate rebuilds nothing: " .. s6.created .. "/" .. s6.destroyed)

local s7 = snapshot(7, function() view { nums = { 1, 2 } } end)
assert(#s7.indexed == 2 and s7.indexed[1] == 1 and s7.indexed[2] == 2, "indexed rows arrive")
assert(s7.indexed_created == 2 and s7.indexed_destroyed == 0, "indexed rows are built")

local s8 = snapshot(8, function() view { nums = { 10, 2 } } end)
assert(s8.indexed[1] == 10, "the indexed row sees the new value: " .. tostring(s8.indexed[1]))
assert(s8.indexed_created == 2 and s8.indexed_destroyed == 0,
    "an indexed value change keeps the delegates: " .. s8.indexed_created .. "/" .. s8.indexed_destroyed)

local s9 = snapshot(9, function() view { nums = { 10, 2, 3 } } end)
assert(#s9.indexed == 3 and s9.indexed_created == 3 and s9.indexed_destroyed == 0,
    "an indexed append builds one delegate: " .. s9.indexed_created .. "/" .. s9.indexed_destroyed)

local s10 = snapshot(10, function() view { nums = { 10, 2 } } end)
assert(#s10.indexed == 2 and s10.indexed_created == 3 and s10.indexed_destroyed == 1,
    "an indexed removal drops one delegate: " .. s10.indexed_created .. "/" .. s10.indexed_destroyed)

local s11 = snapshot(11, function() view { params = { { key = "a", value = 2 }, { key = "m", value = 9 } } } end)
assert(order_text(s11) == "a,m", "an appended key lands last: " .. order_text(s11))
assert(s11.created == 6 and s11.destroyed == 4,
    "an append builds one delegate: " .. s11.created .. "/" .. s11.destroyed)

local s12 = snapshot(12, function()
    view { params = { { key = "a", value = 2 }, { key = "x", value = 7 }, { key = "m", value = 9 } } }
end)
assert(order_text(s12) == "a,x,m", "a key inserted in the middle keeps the order: " .. order_text(s12))
assert(s12.created == 7 and s12.destroyed == 4,
    "a middle insert builds one delegate: " .. s12.created .. "/" .. s12.destroyed)
assert(s12.values.x == 7, "the inserted row has its value: " .. tostring(s12.values.x))

local s13 = snapshot(13, function() view { params = { { key = "a", value = 2 }, { key = "m", value = 9 } } } end)
assert(order_text(s13) == "a,m", "a middle removal keeps the order: " .. order_text(s13))
assert(s13.created == 7 and s13.destroyed == 5,
    "a middle removal drops one delegate: " .. s13.created .. "/" .. s13.destroyed)

local s14 = snapshot(14, function() view { params = {} } end)
assert(order_text(s14) == "", "an empty list clears the rows: " .. order_text(s14))
assert(s14.created == 7 and s14.destroyed == 7,
    "an empty list drops every delegate: " .. s14.created .. "/" .. s14.destroyed)

local s15 = snapshot(15, function() view { wheels = { left = { speed = 1 }, right = { speed = 2 } } } end)
assert(table.concat(s15.wheels_order, ",") == "left,right", "map keys become rows: " .. table.concat(s15.wheels_order, ","))
assert(s15.wheels_created == 2 and s15.wheels_destroyed == 0,
    "map rows are built: " .. s15.wheels_created .. "/" .. s15.wheels_destroyed)
assert(s15.wheels.left == 1 and s15.wheels.right == 2, "map row fields arrive")

local s16 = snapshot(16, function() view { wheels = { left = { speed = 5 }, right = { speed = 2 } } } end)
assert(s16.wheels_created == 2 and s16.wheels_destroyed == 0,
    "a map row change keeps the delegates: " .. s16.wheels_created .. "/" .. s16.wheels_destroyed)
assert(s16.wheels.left == 5, "the map row sees the new value: " .. tostring(s16.wheels.left))

local s17 = snapshot(17, function() view { wheels = { right = { speed = 2 } } } end)
assert(table.concat(s17.wheels_order, ",") == "right", "a dropped map key leaves: " .. table.concat(s17.wheels_order, ","))
assert(s17.wheels_created == 2 and s17.wheels_destroyed == 1,
    "a dropped map key drops one delegate: " .. s17.wheels_created .. "/" .. s17.wheels_destroyed)

local function keySet(list)
    local copy = {}
    for i, k in ipairs(list) do copy[i] = k end
    table.sort(copy)
    return table.concat(copy, ",")
end

snapshot(18, function() view { boxes = { q = { on = true }, w = { on = false } } } end)
snapshot(19)

local s20 = snapshot(20)
assert(keySet(s20.boxes) == "q,w",
    "rows() over an already pushed map sees its keys: " .. keySet(s20.boxes))
assert(s20.boxes_created == 2, "rows() over a pushed map builds the delegates: " .. s20.boxes_created)

local s21 = snapshot(21, function() view { boxes = { w = { on = true } } } end)
assert(keySet(s21.boxes) == "w", "the converted rows follow the next push: " .. keySet(s21.boxes))
assert(s21.boxes_created == 2, "the converted rows keep their delegates: " .. s21.boxes_created)

local s22 = snapshot(22, function()
    view { params = { { key = "a", value = 2 }, { key = "m", value = 9 }, { key = "x", value = 7, extra = 5 } } }
end)
assert(order_text(s22) == "a,m,x", "a row with a new field still lands: " .. order_text(s22))
assert(s22.created == 10 and s22.destroyed == 7,
    "the rows are built once: " .. s22.created .. "/" .. s22.destroyed)
assert(s22.extras.x == nil, "a field past the first push never reaches a delegate: " .. tostring(s22.extras.x))

print("CHILD OK")
shutdown()
