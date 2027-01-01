local function class(base)
    local cls = {}
    cls.__index = cls
    if type(base) == "table" then
        cls.super = base
        setmetatable(cls, { __index = base })
    end
    cls.new = function(...)
        local self = setmetatable({}, cls)
        if self.init then self:init(...) end
        return self
    end
    cls.is = function(self, other)
        local mt = getmetatable(self)
        while mt do
            if mt == other then return true end
            mt = mt.super
        end
        return false
    end
    return cls
end

return class
