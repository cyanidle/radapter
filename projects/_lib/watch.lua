local Watch = {}
Watch.__index = Watch

function Watch:init(value)
    self._value = value
    self._subs = {}
end

function Watch:get()
    return self._value
end

function Watch:set(value)
    if value == self._value then return end
    local old = self._value
    self._value = value
    local subs = self._subs
    for i = 1, #subs do
        subs[i](value, old)
    end
end

function Watch:subscribe(fn)
    self._subs[#self._subs + 1] = fn
    local alive = true
    fn(self._value, nil)
    local subs = self._subs
    return function()
        if not alive then return end
        alive = false
        for i = 1, #subs do
            if subs[i] == fn then
                table.remove(subs, i)
                return
            end
        end
    end
end

function Watch:derive(fn)
    local out = setmetatable({ _value = fn(self._value), _subs = {} }, Watch)
    self:subscribe(function(value)
        out:set(fn(value))
    end)
    return out
end

local function watch(value)
    return setmetatable({ _value = value, _subs = {} }, Watch)
end

return setmetatable({ new = watch, Watch = Watch }, { __call = function(_, value) return watch(value) end })
