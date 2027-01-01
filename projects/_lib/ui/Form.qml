import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3

ColumnLayout {
    id: form

    property var schema: ({})
    property var values: ({})
    property var schemas: ({})
    property var context: null
    property var exclude: ["name", "category"]
    property var customForms: ({})
    property var refEditor: undefined
    property string path: ""
    property bool flat: false

    readonly property var primitives: ["string", "bool", "int", "uint", "ushort",
        "ulong", "uchar", "qlonglong", "float32", "uuid", "function"]

    signal changed()

    spacing: 6

    function note(message) {
        if (typeof radapter !== "undefined" && radapter.note) radapter.note(message)
    }

    function isObj(fs) { return fs !== null && typeof fs === "object" && !Array.isArray(fs) }
    function isOptional(fs) { return isObj(fs) && fs["[optional]"] !== undefined }
    function unwrapOpt(fs) { return isOptional(fs) ? fs["[optional]"] : fs }
    function isMap(fs) { return isObj(fs) && fs["<key>"] !== undefined }
    function isVector(fs) { return Array.isArray(fs) && fs.length === 1 && isObj(fs[0]) }
    function isEnum(fs) { return Array.isArray(fs) && !isVector(fs) }
    function leafBase(fs) { return String(fs).split(" ")[0] }
    function leafAnno(fs) {
        var m = String(fs).match(/\[(\w+)\]/)
        return m ? m[1] : ""
    }
    function isOpaque(fs) { return typeof fs === "string" && primitives.indexOf(leafBase(fs)) < 0 }
    function isRequired(fs) {
        if (typeof fs === "string") return leafAnno(fs) === "" && leafBase(fs) !== "function"
        if (fs === null || typeof fs !== "object") return false
        return fs["[optional]"] === undefined && fs["[has_default]"] === undefined
    }
    function isDefault(fs) { return isObj(fs) && fs["[has_default]"] !== undefined }
    function unwrapDefault(fs) { return isDefault(fs) ? fs["[has_default]"] : fs }
    function defaultVal(fs) { return isDefault(fs) ? fs["default"] : undefined }
    function defaultStr(v) {
        if (v === undefined || v === null) return ""
        if (typeof v === "object") return JSON.stringify(v)
        return String(v)
    }
    function kindOf(fs) {
        if (isEnum(fs)) return "enum"
        if (leafBase(fs) === "bool") return "bool"
        return leafBase(fs)
    }
    function sortedKeys() {
        var ks = []
        for (var k in schema) {
            if (exclude.indexOf(k) >= 0) continue
            if (typeof schema[k] === "function") continue
            if (leafBase(unwrapOpt(schema[k])) === "function") continue
            ks.push(k)
        }
        ks.sort(function (a, b) {
            var ra = isRequired(schema[a]) ? 0 : 1
            var rb = isRequired(schema[b]) ? 0 : 1
            if (ra !== rb) return ra - rb
            return a < b ? -1 : (a > b ? 1 : 0)
        })
        return ks
    }
    readonly property var fieldKeys: schema ? sortedKeys() : []
    onFieldKeysChanged: console.log("FIELDS", path, JSON.stringify(fieldKeys), Object.keys(schema || {}).join("|"))

    function isLeaf(key, fs) {
        if (customFormFor(key) !== undefined) return false
        if (isMap(fs) || isVector(fs) || isObj(fs) || isOpaque(fs)) return false
        return true
    }

    function customFormFor(key) {
        var p = path + key
        return customForms[p]
    }

    function setVal(key, v) {
        values[key] = v
        changed()
        note("form:field_set|" + path + key)
    }
    function clearVal(key) {
        delete values[key]
        changed()
        note("form:field_cleared|" + path + key)
    }
    function ensureObj(key) {
        if (!isObj(values[key])) values[key] = {}
        return values[key]
    }
    function hintFor(fs) {
        var wrapped = unwrapOpt(fs)
        if (isOptional(fs)) return "(optional)"
        if (isDefault(wrapped)) {
            var d = defaultVal(wrapped)
            return d !== undefined ? ("default: " + defaultStr(d)) : "(has default)"
        }
        return isRequired(fs) ? "required" : ""
    }

    Repeater {
        model: form.fieldKeys
        delegate: ColumnLayout {
            Layout.fillWidth: true
            Layout.topMargin: index > 0 ? 6 : 0
            spacing: 4
            property string fkey: modelData
            property var raw: form.schema[fkey]
            property bool foptional: form.isOptional(raw)
            property bool fhasdefault: form.isDefault(form.unwrapOpt(raw))
            property var fdefault: form.defaultVal(form.unwrapOpt(raw))
            property var fschema: form.unwrapDefault(form.unwrapOpt(raw))
            property bool leaf: form.isLeaf(fkey, fschema)

            Rectangle {
                visible: index > 0
                Layout.fillWidth: true
                Layout.bottomMargin: 4
                implicitHeight: 1
                color: "#e0e0e0"
            }

            RowLayout {
                visible: !leaf
                Layout.fillWidth: true
                spacing: 6
                Label {
                    text: fkey
                    font.bold: true
                    Layout.preferredWidth: 150
                    elide: Text.ElideRight
                }
                Label {
                    visible: text.length > 0
                    text: form.hintFor(raw)
                    color: form.isRequired(raw) ? "#b00" : "#888"
                    font.pixelSize: 11
                }
            }

            Loader {
                Layout.fillWidth: true
                sourceComponent: form.chooserFor(fkey, fschema)
                onLoaded: {
                    item.fkey = fkey
                    item.fschema = fschema
                    if (item.foptional !== undefined) item.foptional = foptional
                    if (item.fhasdefault !== undefined) item.fhasdefault = fhasdefault
                    if (item.fdefault !== undefined) item.fdefault = fdefault
                }
            }
        }
    }

    function chooserFor(key, fs) {
        if (customFormFor(key) !== undefined) return customComp
        if (isMap(fs)) return mapComp
        if (isVector(fs)) return listComp
        if (isObj(fs)) return objectComp
        if (isOpaque(fs)) return refComp
        return fieldComp
    }

    Component {
        id: fieldComp
        Field {
            property string fkey
            property var fschema
            property bool foptional: false
            property bool fhasdefault: false
            property var fdefault: undefined
            Layout.fillWidth: true
            name: fkey
            schema: fschema
            value: form.values[fkey]
            optional: foptional
            hasDefault: fhasdefault
            defaultValue: fdefault
            required: form.isRequired(form.schema[fkey])
            options: form.isEnum(fschema) ? fschema : null
            kind: form.kindOf(fschema)
            hint: form.hintFor(form.schema[fkey])
            onEdited: form.setVal(fkey, newValue)
            onCleared: form.clearVal(fkey)
        }
    }

    Component {
        id: subFormComp
        Loader {
            property var nSchema
            property var nValues
            property string nPath: ""
            source: Qt.resolvedUrl("Form.qml")
            onLoaded: {
                item.schema = nSchema
                item.values = nValues
                item.schemas = form.schemas
                item.context = form.context
                item.exclude = []
                item.customForms = form.customForms
                item.refEditor = form.refEditor
                item.path = nPath
                item.changed.connect(form.changed)
            }
        }
    }

    Component {
        id: customComp
        Loader {
            property string fkey
            property var fschema
            Layout.fillWidth: true
            source: fkey && form.customFormFor(fkey) !== undefined ? form.customFormFor(fkey) : ""
            onLoaded: {
                item.fkey = fkey
                item.fschema = fschema
                item.values = form.values
                item.schemas = form.schemas
                item.context = form.context
                if (item.changed) item.changed.connect(form.changed)
            }
        }
    }

    Component {
        id: objectComp
        Frame {
            property string fkey
            property var fschema
            Layout.fillWidth: true
            padding: 6
            Loader {
                anchors.left: parent.left
                anchors.right: parent.right
                active: fkey.length > 0
                sourceComponent: subFormComp
                onLoaded: {
                    item.nSchema = fschema
                    item.nValues = form.ensureObj(fkey)
                    item.nPath = form.path + fkey + "."
                }
            }
        }
    }

    Component {
        id: refComp
        Loader {
            property string fkey
            property var fschema
            Layout.fillWidth: true
            sourceComponent: form.refEditor !== undefined ? form.refEditor : defaultRef
            onLoaded: {
                item.name = fkey
                item.schema = fschema
                item.value = form.values[fkey]
                item.context = form.context
                item.schemas = form.schemas
                item.edited.connect(function(v) { form.setVal(fkey, v) })
                item.cleared.connect(function() { form.clearVal(fkey) })
            }
        }
    }

    Component {
        id: defaultRef
        TextField {
            property string name
            property var schema
            property var value
            property var context
            property var schemas
            signal edited(var newValue)
            signal cleared()
            Layout.fillWidth: true
            placeholderText: name
            text: value && value.ref !== undefined ? String(value.ref) : ""
            onEditingFinished: {
                var t = text.trim()
                if (!t.length) cleared()
                else edited({ ref: t })
            }
        }
    }

    Component {
        id: mapComp
        ColumnLayout {
            id: mapEd
            property string fkey
            property var fschema
            property var elemSchema: fschema["<key>"]
            property var rows: []
            Layout.fillWidth: true
            spacing: 4

            function map() { return form.ensureObj(fkey) }
            function uniqueName() {
                var m = map(), i = 1, n
                do { n = "item" + i; i++ } while (m[n] !== undefined)
                return n
            }
            function addRow() {
                var n = uniqueName()
                map()[n] = {}
                rows = rows.concat([{ k: n }])
                form.changed()
                form.note("form:map_row_added|" + form.path + fkey)
            }
            function rename(i, nk) {
                nk = (nk || "").trim()
                var m = map(), ok = rows[i].k
                if (!nk.length || nk === ok || m[nk] !== undefined) return
                m[nk] = m[ok]
                delete m[ok]
                var r = rows.slice()
                r[i] = { k: nk }
                rows = r
                form.changed()
            }
            function removeRow(i) {
                delete map()[rows[i].k]
                rows = rows.filter(function (_, j) { return j !== i })
                form.changed()
                form.note("form:map_row_removed|" + form.path + fkey)
            }

            Repeater {
                model: mapEd.rows.length
                delegate: Frame {
                    Layout.fillWidth: true
                    padding: 6
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        RowLayout {
                            Layout.fillWidth: true
                            TextField {
                                Layout.fillWidth: true
                                text: mapEd.rows[index].k
                                onEditingFinished: mapEd.rename(index, text)
                            }
                            Button { text: "✕"; implicitWidth: 32; onClicked: mapEd.removeRow(index) }
                        }
                        Loader {
                            Layout.fillWidth: true
                            sourceComponent: subFormComp
                            onLoaded: {
                                item.nSchema = mapEd.elemSchema
                                item.nValues = mapEd.map()[mapEd.rows[index].k]
                                item.nPath = form.path + mapEd.fkey + "."
                            }
                        }
                    }
                }
            }
            Button { text: "＋ Add"; onClicked: mapEd.addRow() }
        }
    }

    Component {
        id: listComp
        ColumnLayout {
            id: listEd
            property string fkey
            property var fschema
            property var elemSchema: fschema[0]
            property int count: 0
            Layout.fillWidth: true
            spacing: 4

            function arr() {
                if (!Array.isArray(form.values[fkey])) form.values[fkey] = []
                return form.values[fkey]
            }
            function addRow() {
                arr().push({})
                count = arr().length
                form.changed()
                form.note("form:list_row_added|" + form.path + fkey)
            }
            function removeRow(i) {
                arr().splice(i, 1)
                count = arr().length
                form.changed()
                form.note("form:list_row_removed|" + form.path + fkey)
            }

            Repeater {
                model: listEd.count
                delegate: Frame {
                    Layout.fillWidth: true
                    padding: 6
                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        RowLayout {
                            Layout.fillWidth: true
                            Label { text: "#" + (index + 1); Layout.fillWidth: true }
                            Button { text: "✕"; implicitWidth: 32; onClicked: listEd.removeRow(index) }
                        }
                        Loader {
                            Layout.fillWidth: true
                            sourceComponent: subFormComp
                            onLoaded: {
                                item.nSchema = listEd.elemSchema
                                item.nValues = listEd.arr()[index]
                                item.nPath = form.path + listEd.fkey + "."
                            }
                        }
                    }
                }
            }
            Button { text: "＋ Add"; onClicked: listEd.addRow() }
        }
    }
}
