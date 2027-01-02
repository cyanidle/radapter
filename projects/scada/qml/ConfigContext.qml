import QtQuick 2.7

QtObject {
    id: ctx

    property var objects: ({})

    property var schemas: ({})

    property var pipes: []

    property var visualization: ({ root: { type: "Column", spacing: 8, children: [] } })

    property int revision: 0
    signal changed()

    function bump()        { revision += 1; changed() }
    function has(name)     { return objects[name] !== undefined }
    function get(name)     { return objects[name] }

    function nameAvailable(name, owned) {
        return name.length > 0 && (!has(name) || name === owned)
    }

    function nameError(name, owned) {
        var n = (name || "").trim()
        if (!n.length) return "Name is required"
        if (has(n) && n !== owned) return "Name already in use"
        return ""
    }

    function put(name, type, config) { objects[name] = { type: type, config: config }; bump() }

    function load(config) {
        var newObjects = ({})
        if (config.objects !== undefined)
            for (var name in config.objects) {
                var e = config.objects[name]
                newObjects[name] = { type: e.type, config: e.config !== undefined ? e.config : ({}) }
            }
        var newPipes = []
        if (config.pipes !== undefined)
            for (var i = 0; i < config.pipes.length; i++) {
                var src = config.pipes[i]
                var p = { id: nextPipeId(), from: src.from, to: src.to }
                for (var k in src) if (k !== "from" && k !== "to") p[k] = src[k]
                newPipes.push(p)
            }
        objects = newObjects
        pipes = newPipes
        if (config.visualization !== undefined && config.visualization.root !== undefined)
            visualization = config.visualization
        bump()
    }

    function setVisualization(viz) { visualization = viz; bump() }
    function remove(name) {
        if (!has(name)) return
        delete objects[name]
        pipes = pipes.filter(function (p) { return p.from !== name && p.to !== name })
        bump()
    }

    function rename(oldName, newName) {
        if (!has(oldName) || oldName === newName) return
        objects[newName] = objects[oldName]
        delete objects[oldName]
        pipes = pipes.map(function (p) {
            var next = { id: p.id, from: p.from === oldName ? newName : p.from,
                         to: p.to === oldName ? newName : p.to }
            for (var k in p) if (k !== "from" && k !== "to") next[k] = p[k]
            return next
        })
        bump()
    }

    function ofTypes(types) {
        var out = []
        for (var k in objects) if (types.indexOf(objects[k].type) >= 0) out.push(k)
        return out
    }

    function registerFieldNames(name) {
        var o = objects[name], out = []
        if (!o || (o.type !== "ModbusMaster" && o.type !== "ModbusSlave")) return out
        var regs = (o.config || ({})).registers || ({})
        for (var group in regs) {
            var g = regs[group]
            if (g && typeof g === "object")
                for (var field in g) out.push(field)
        }
        return out
    }

    function candidateTags() {
        var out = []
        for (var name in objects) {
            var fs = registerFieldNames(name)
            for (var i = 0; i < fs.length; i++) out.push(name + ":" + fs[i])
        }
        out.sort()
        return out
    }

    function requiredKeys(type) {
        var s = schemas[type], out = []
        if (s === undefined) return out
        for (var k in s) {
            if (k === "name" || k === "category") continue
            var fs = s[k]

            if (typeof fs === "string" && fs.indexOf("[") < 0 && fs.split(" ")[0] !== "function")
                out.push(k)

            else if (fs !== null && typeof fs === "object"
                     && fs["[optional]"] === undefined && fs["[has_default]"] === undefined)
                out.push(k)
        }
        return out
    }

    function missingRequired(name) {
        var o = objects[name]
        if (o === undefined) return []
        var req = requiredKeys(o.type), miss = []
        for (var i = 0; i < req.length; i++) {
            var v = o.config[req[i]]
            if (v === undefined || v === "") miss.push(req[i])
            else if (v !== null && typeof v === "object" && Object.keys(v).length === 0) miss.push(req[i])
        }
        return miss
    }
    function isComplete(name) { return missingRequired(name).length === 0 }
    function allComplete() {
        for (var k in objects) if (!isComplete(k)) return false
        return true
    }

    readonly property var pipeKinds: ["pipe", "wrap", "unwrap", "on"]
    property int pipeSeq: 0
    function nextPipeId() { pipeSeq += 1; return "p" + pipeSeq }
    function dirIndex(dir) { var i = pipeKinds.indexOf(dir); return i < 0 ? 0 : i }
    function pipeDir(p) {
        if (p.wrap !== undefined)   return "wrap"
        if (p.unwrap !== undefined) return "unwrap"
        if (p.on !== undefined)     return "on"
        return ""
    }
    function pipeKey(p) { var f = pipeDir(p); return f === "" ? "" : p[f] }
    function samePipe(a, b) {
        return a.from === b.from && a.to === b.to
            && pipeDir(a) === pipeDir(b) && pipeKey(a) === pipeKey(b)
    }
    function hasPipe(p) {
        for (var i = 0; i < pipes.length; i++)
            if (samePipe(pipes[i], p)) return true
        return false
    }
    function pipeOf(id) {
        for (var i = 0; i < pipes.length; i++) if (pipes[i].id === id) return pipes[i]
        return null
    }
    function addPipe(from, to, directive) {
        if (from === to) return false
        var p = { id: nextPipeId(), from: from, to: to }
        if (directive !== undefined && directive.kind !== undefined && directive.kind !== "pipe") {
            var key = directive.key === undefined ? "" : String(directive.key).trim()
            if (key.length === 0) return false
            p[directive.kind] = key
        }
        if (hasPipe(p)) return false
        pipes = pipes.concat([p])
        bump()
        return true
    }
    function removePipe(id) {
        pipes = pipes.filter(function (p) { return p.id !== id })
        bump()
    }
    function setPipeDirective(id, kind, key) {
        var i = -1
        for (var j = 0; j < pipes.length; j++) if (pipes[j].id === id) i = j
        if (i < 0) return false
        var old = pipes[i]
        var np = { id: old.id, from: old.from, to: old.to }
        if (kind && kind !== "pipe") {
            var k = key === undefined ? "" : String(key).trim()
            if (k.length === 0) return false
            np[kind] = k
        }
        var copy = pipes.slice()
        copy[i] = np
        pipes = copy
        bump()
        return true
    }

    function connectionCount(name) {
        var c = 0
        for (var i = 0; i < pipes.length; i++)
            if (pipes[i].from === name || pipes[i].to === name) c++
        return c
    }
}
