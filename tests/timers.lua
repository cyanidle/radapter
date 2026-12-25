-- each() repeats until Stop(), after() fires once, and timers created during
-- shutdown never run.

local ticks = 0
local repeating
repeating = each(20, function ()
    ticks = ticks + 1
    if ticks == 3 then
        repeating:Stop()
        repeating = nil
    end
end)

local zero_ticks = 0
local zero
zero = each(0, function ()
    zero_ticks = zero_ticks + 1
    if zero_ticks == 3 then
        zero:Stop()
    end
end)

local once = 0
after(10, function ()
    once = once + 1
end)

on_shutdown(function ()
    after(0, function ()
        log.error("timer created during shutdown fired")
        os.exit(2)
    end)
end)

after(150, function ()
    if ticks ~= 3 then
        log.error("each(): expected 3 ticks, got {}", ticks)
        os.exit(1)
    end
    if zero_ticks ~= 3 then
        log.error("each(0): expected 3 ticks, got {}", zero_ticks)
        os.exit(1)
    end
    if once ~= 1 then
        log.error("after(): expected 1 call, got {}", once)
        os.exit(1)
    end
    shutdown(200)
end)
