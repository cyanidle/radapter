import QtQuick 2.7

QtObject {
    id: ctx

    readonly property var objects: byName(radapter.model.object_list || [])
    readonly property var pipes: radapter.model.config_pipes || []
    readonly property var missing: byName(radapter.model.missing_list || [])
    readonly property var fields: byName(radapter.model.field_list || [])
    readonly property var tagOptions: radapter.model.tag_options || []
    readonly property bool runReady: radapter.model.run_ready === true

    function byName(list) {
        var out = {}
        for (var i = 0; i < list.length; i++) out[list[i].name] = list[i]
        return out
    }

    readonly property var pipeKinds: ["pipe", "wrap", "unwrap", "on"]

    function cmd(o) { radapter.model.send({ cfg: o }) }

    function has(name) { return objects[name] !== undefined }
    function get(name) { return objects[name] }

    function put(name, type, config) { cmd({ op: "obj_put", name: name, type: type, config: config }) }
    function remove(name) { cmd({ op: "obj_remove", name: name }) }
    function rename(from, to) { cmd({ op: "obj_rename", from: from, to: to }) }

    function nameError(name, owned) {
        var n = (name || "").trim()
        if (!n.length) return "Name is required"
        if (has(n) && n !== owned) return "Name already in use"
        return ""
    }

    function ofTypes(types) {
        var out = []
        for (var k in objects) if (types.indexOf(objects[k].type) >= 0) out.push(k)
        return out
    }

    function missingRequired(name) { return (missing[name] && missing[name].fields) || [] }
    function registerFieldNames(name) { return (fields[name] && fields[name].fields) || [] }
    function candidateTags() { return tagOptions }

    function directive(p) {
        if (p.wrap !== undefined) return "wrap"
        if (p.unwrap !== undefined) return "unwrap"
        if (p.on !== undefined) return "on"
        return ""
    }
    function dirIndex(dir) { var i = pipeKinds.indexOf(dir); return i < 0 ? 0 : i }
    function pipeDir(p) { return directive(p) }
    function pipeKey(p) { var d = directive(p); return d === "" ? "" : p[d] }

    function addPipe(from, to, kind, key) {
        cmd({ op: "pipe_add", from: from, to: to, kind: kind, key: key })
    }
    function removePipe(id) { cmd({ op: "pipe_remove", id: id }) }
    function setPipeDirective(id, kind, key) { cmd({ op: "pipe_dir", id: id, kind: kind, key: key }) }

    function connectionCount(name) {
        var c = 0
        for (var i = 0; i < pipes.length; i++)
            if (pipes[i].from === name || pipes[i].to === name) c++
        return c
    }
}
