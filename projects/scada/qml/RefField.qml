import QtQuick 2.7
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

RowLayout {
    id: ref
    spacing: 6

    property string className
    property var values: ({})
    property string valueKey
    property var schemas: ({})
    property var context: null

    signal changed()

    readonly property var allowedMap: ({
        "radapter::modbus::MasterDevice": ["TcpModbusDevice", "RtuModbusDevice"],
        "radapter::modbus::SlaveDevice":  ["TcpModbusServer", "RtuModbusServer"]
    })
    function allowedTypes() { return allowedMap[className] || Object.keys(schemas) }
    function candidates() { return context ? context.ofTypes(allowedTypes()) : [] }

    function modelList() { return ((context ? context.revision : 0) >= 0 ? candidates() : []).concat(["＋ New…"]) }

    function currentRefIndex() {
        var cur = ref.values[ref.valueKey]
        if (cur === undefined || cur.ref === undefined) return -1
        return ref.candidates().indexOf(cur.ref)
    }

    ComboBox {
        id: combo
        Layout.fillWidth: true
        model: ref.modelList()
        onActivated: {
            var cands = ref.candidates()
            if (index < cands.length) {
                ref.values[ref.valueKey] = { ref: cands[index] }
                ref.changed()
                radapter.note("ref:selected|" + ref.className + "|" + cands[index])
            }
            else newDialog.open()
        }
    }

    Binding {
        target: combo
        property: "currentIndex"
        value: (ref.context ? ref.context.revision : 0) >= 0 ? ref.currentRefIndex() : -1
    }

    Dialog {
        id: newDialog
        title: "New " + ref.className.split("::").pop()
        modal: true
        standardButtons: Dialog.Ok | Dialog.Cancel
        width: 440
        x: (ApplicationWindow.window ? ApplicationWindow.window.width - width : 0) / 2
        y: 40
        property var devValues: ({})
        readonly property string nameError: {
            var _rev = ref.context ? ref.context.revision : 0
            return ref.context ? ref.context.nameError(nameField.text, "")
                               : (nameField.text.trim().length ? "" : "Name is required")
        }

        function syncOk() { var b = standardButton(Dialog.Ok); if (b) b.enabled = (nameError.length === 0) }

        onOpened: { devValues = {}; nameField.text = ""; typeBox.currentIndex = 0; subLoader.reload(); syncOk() }
        onAccepted: {
            var nm = nameField.text.trim()
            ref.context.put(nm, typeBox.currentText, devValues)
            ref.values[ref.valueKey] = { ref: nm }
            combo.currentIndex = ref.candidates().indexOf(nm)
            ref.changed()
            radapter.note("ref:device_created|" + ref.className + "|" + typeBox.currentText + "|" + nm)
        }
        Component.onCompleted: syncOk()
        onNameErrorChanged: syncOk()

        ColumnLayout {
            anchors.fill: parent
            spacing: 6
            GridLayout {
                columns: 2
                Layout.fillWidth: true
                columnSpacing: 8
                Label { text: "Name" }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1
                    TextField { id: nameField; Layout.fillWidth: true; placeholderText: "plc1" }
                    Label {
                        text: newDialog.nameError
                        visible: newDialog.nameError.length > 0
                        color: "#b00"
                        font.pixelSize: 11
                    }
                }
                Label { text: "Type" }
                ComboBox {
                    id: typeBox
                    Layout.fillWidth: true
                    model: ref.allowedTypes()
                    onActivated: subLoader.reload()
                }
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 280
                clip: true

                Loader {
                    id: subLoader
                    width: parent.width
                    function reload() {
                        newDialog.devValues = {}
                        source = ""
                        source = Qt.resolvedUrl("SchemaForm.qml")
                    }
                    onLoaded: {
                        item.schema = ref.schemas[typeBox.currentText] || ({})
                        item.values = newDialog.devValues
                        item.schemas = ref.schemas
                        item.context = ref.context
                    }
                }
            }
        }
    }
}
