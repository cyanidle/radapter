local class = require "_lib.class"

local Counter = class()

function Counter:init(opts)
    self.value = opts.initial or 0
    self.step = opts.step or 1
end

function Counter:add(n)
    self.value = self.value + n * self.step
    return self.value
end

function Counter:get()
    return self.value
end

function Counter:to_table()
    return { value = self.value, step = self.step }
end

return Counter
