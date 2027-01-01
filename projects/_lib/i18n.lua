local unpack = table.unpack or unpack

local I18n = {}
I18n.__index = I18n

function I18n:init(opts)
    self.strings = opts.strings or {}
    self.fallback = opts.fallback or "en"
    self.current = opts.lang or self.fallback
end

function I18n:set(lang)
    if self.strings[lang] == nil then
        error("i18n: unknown language '" .. tostring(lang) .. "'")
    end
    self.current = lang
    return lang
end

function I18n:lang()
    return self.current
end

function I18n:text(key)
    local table_ = self.strings[self.current] or {}
    if table_[key] ~= nil then return table_[key] end
    local fallback = self.strings[self.fallback] or {}
    if fallback[key] ~= nil then return fallback[key] end
    return key
end

function I18n:fmt(key, args)
    local text = self:text(key)
    if args == nil then return text end
    if type(args) ~= "table" then args = { args } end
    local ok, out = pcall(string.format, text, unpack(args))
    if ok then return out end
    return text
end

I18n.__call = function(self, key, args)
    return self:fmt(key, args)
end

local function new(opts)
    local self = setmetatable({}, I18n)
    self:init(opts or {})
    return self
end

return setmetatable({ new = new, I18n = I18n }, { __call = function(_, opts) return new(opts) end })
