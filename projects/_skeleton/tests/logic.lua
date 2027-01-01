package.path = SCRIPT_DIR .. "/../../?.lua;" .. package.path

local counter = require "_skeleton.model.counter"

local c = counter.new { step = 2 }
assert(c:add(3) == 6)
assert(c:get() == 6)
assert(c:to_table().value == 6)
print("skeleton logic: ok")
