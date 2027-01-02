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

    function name() { return nameField.text.trim() }
    function setName(name) { nameField.text = name }

    readonly property string nameError: {
        var _rev = context ? context.revision : 0
        return context ? context.nameError(nameField.text, registeredName)
                       : (nameField.text.trim().length ? "" : "Name is required")
    }
    readonly property bool nameOk: nameError.length === 0

    function register() {
        if (!context || loading) return
        var n = name()
        var ok = n.length > 0 && (!context.has(n) || n === registeredName)
        if (!ok) {
            if (registeredName.length) { context.remove(registeredName); registeredName = "" }
            return
        }
        if (registeredName.length && registeredName !== n) {
            radapter.note("configurator:renamed|" + registeredName + "|" + n)
            context.rename(registeredName, n)
        }
        context.put(n, cfg.type, values)
        registeredName = n
    }

    function select(name) {
        var o = context.get(name)
        loading = true
        registeredName = name
        setName(name)
        values = o.config
        cfg.type = o.type
        loading = false
        formLoader.reload()
        changed()
        radapter.note("configurator:selected|" + name + "|" + o.type)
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

    onTypeChanged: { if (loading) return; radapter.note("configurator:type_changed|" + cfg.type); values = {}; register(); formLoader.reload(); changed() }

    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        Label { text: "Name"; font.bold: true; Layout.preferredWidth: 150 }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 1
            TextField {
                id: nameField
                Layout.fillWidth: true
                placeholderText: "my_worker"
                onTextChanged: { cfg.register(); cfg.changed() }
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
            onChanged: cfg.changed()
        }
    }

    Component.onCompleted: formLoader.reload()
}
