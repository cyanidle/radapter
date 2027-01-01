local unpack = table.unpack or unpack

local Throttle = {}
Throttle.__index = Throttle

function Throttle:init(fn, ms)
    self.fn = fn
    self.ms = ms
    self.timer = nil
    self.pending = nil
end

function Throttle:call(...)
    if self.timer then
        self.pending = { n = select("#", ...), ... }
        return
    end
    self.fn(...)
    self.timer = after(self.ms, function()
        self.timer = nil
        local pending = self.pending
        self.pending = nil
        if pending then
            self:call(unpack(pending, 1, pending.n))
        end
    end)
end

function Throttle:stop()
    if self.timer then
        self.timer:Stop()
        self.timer = nil
    end
    self.pending = nil
end

local Debounce = {}
Debounce.__index = Debounce

function Debounce:init(fn, ms)
    self.fn = fn
    self.ms = ms
    self.timer = nil
end

function Debounce:call(...)
    local args = { n = select("#", ...), ... }
    if self.timer then self.timer:Stop() end
    self.timer = after(self.ms, function()
        self.timer = nil
        self.fn(unpack(args, 1, args.n))
    end)
end

function Debounce:stop()
    if self.timer then
        self.timer:Stop()
        self.timer = nil
    end
end

return {
    new = function(fn, ms) return setmetatable({ fn = fn, ms = ms, timer = nil, pending = nil }, Throttle) end,
    debounce = function(fn, ms) return setmetatable({ fn = fn, ms = ms, timer = nil }, Debounce) end,
    Throttle = Throttle,
    Debounce = Debounce,
}
