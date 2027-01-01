local view = QML { url = "Model.qml" }

local report = nil
pipe(view, function(msg)
    if msg.report ~= nil then report = msg.report end
end)

after(10000, function()
    log.error("qml_model: the window never reported")
    os.exit(1)
end)

view { status = "ready" }
sleep(60)
view:event { kind = "ping" }
sleep(60)
view { status = "second" }
sleep(60)
view:reset { status = "reset" }
sleep(60)
view:event { want_report = true }

for _ = 1, 50 do
    if report ~= nil then break end
    sleep(20)
end

assert(report, "the window did not report")
assert(report.default == "idle", "defaults set the key before any state: " .. tostring(report.default))
assert(report.status == "reset", "reset applied the state: " .. tostring(report.status))
assert(report.extra == "gone", "reset dropped the keys the state has no more: " .. tostring(report.extra))
assert(report.events == 2, "events arrived on the event signal: " .. tostring(report.events))
assert(report.kind == "ping", "the event payload arrived: " .. tostring(report.kind))
assert(report.received == 3, "state messages fired received, events did not: " .. tostring(report.received))
print("CHILD OK")
shutdown()
