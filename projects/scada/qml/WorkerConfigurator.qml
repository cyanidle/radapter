import QtQuick 2.7
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

ColumnLayout {
    id: cfg
    spacing: 8

    property var schemas: ({})
    property string type: ""
    property var context: null
    property var customForms: ({})

    property var values: ({})
    property string registeredName: ""
    property bool loading: false

    signal changed()

    Timer {
        id: sync
        interval: 150
        onTriggered: cfg.flush()
    }

    function name() { return nameField.text.trim() }
    function setName(name) { nameField.text = name }

    readonly property string nameError:
        context ? context.nameError(nameField.text, registeredName)
                : (nameField.text.trim().length ? "" : "Name is required")
    readonly property bool nameOk: nameError.length === 0

    function select(name, type) {
        var o = context.get(name)
        loading = true
        registeredName = name
        setName(name)
        cfg.type = o ? o.type : (type || "")
        values = o ? JSON.parse(JSON.stringify(o.config || {})) : ({})
        loading = false
        formLoader.reload()
        changed()
        radapter.note("configurator:selected|" + name + "|" + cfg.type)
    }

    function clear() {
        loading = true
        registeredName = ""
        setName("")
        values = {}
        cfg.type = ""
        loading = false
        formLoader.reload()
        changed()
        radapter.note("configurator:cleared")
    }

    function touch() { if (!loading) sync.restart() }

    function flush() {
        if (!context || loading) return
        var n = name()
        if (n.length === 0 || (context.has(n) && n !== registeredName)) {
            if (registeredName.length) { context.remove(registeredName); registeredName = "" }
            return
        }
        if (registeredName.length && registeredName !== n) {
            radapter.note("configurator:renamed|" + registeredName + "|" + n)
            context.rename(registeredName, n)
        }
        registeredName = n
        context.put(n, cfg.type, values)
    }

    onTypeChanged: {
        if (loading) return
        radapter.note("configurator:type_changed|" + cfg.type)
        values = {}
        formLoader.reload()
        changed()
        touch()
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Label { text: "Name"; font.bold: true; Layout.preferredWidth: 150 }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 1
            TextField {
                id: nameField
                objectName: "nameField"
                Layout.fillWidth: true
                placeholderText: "my_worker"
                onTextChanged: { cfg.touch(); cfg.changed() }
            }
            Label {
                text: cfg.nameError
                visible: cfg.nameError.length > 0
                color: "#b00"
                font.pixelSize: 11
            }
        }
    }

    Rectangle { Layout.fillWidth: true; height: 1; color: "#bbb" }

    Loader {
        id: formLoader
        Layout.fillWidth: true
        Layout.fillHeight: true
        function reload() { sourceComponent = null; sourceComponent = formComp }
    }

    Component {
        id: formComp
        SchemaForm {
            schema: cfg.schemas[cfg.type] || ({})
            values: cfg.values
            schemas: cfg.schemas
            context: cfg.context
            overrides: cfg.customForms
            path: cfg.type + "."
            onChanged: { cfg.changed(); cfg.touch() }
        }
    }

    Component.onCompleted: formLoader.reload()
}
