import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3

RowLayout {
    id: field

    property string name: ""
    property var schema: null
    property var value: undefined
    property bool optional: false
    property bool hasDefault: false
    property var defaultValue: undefined
    property bool required: false
    property var options: null
    property string kind: "text"
    property string hint: ""

    readonly property bool isBool: kind === "bool"
    readonly property bool isEnum: kind === "enum"
    readonly property bool numeric: ["int", "uint", "ushort", "ulong", "uchar", "qlonglong", "float32"].indexOf(kind) >= 0

    signal edited(var newValue)
    signal cleared()

    spacing: 6

    Label {
        text: field.name
        font.bold: true
        Layout.preferredWidth: 150
        elide: Text.ElideRight
    }

    Label {
        visible: text.length > 0
        text: field.hint
        color: field.required ? "#b00" : "#888"
        font.pixelSize: 11
    }

    ComboBox {
        id: enumBox
        visible: field.isEnum
        Layout.fillWidth: true
        model: field.options ? (field.optional ? ["(none)"].concat(field.options) : field.options) : []
        currentIndex: {
            if (!field.options) return 0
            if (field.value !== undefined) {
                var i = field.options.indexOf(field.value)
                return field.optional ? i + 1 : i
            }
            if (field.hasDefault && field.defaultValue !== undefined) {
                var di = field.options.indexOf(String(field.defaultValue))
                if (di >= 0) return field.optional ? di + 1 : di
            }
            return 0
        }
        onActivated: {
            if (field.optional && currentIndex === 0) field.cleared()
            else field.edited(currentText)
        }
    }

    CheckBox {
        visible: field.isBool
        checked: field.value === true
        onToggled: field.edited(checked)
    }

    TextField {
        id: editor
        objectName: "field_" + field.name
        visible: !field.isBool && !field.isEnum
        Layout.fillWidth: true
        placeholderText: field.hasDefault ? String(field.defaultValue) : field.kind
        inputMethodHints: field.numeric ? Qt.ImhFormattedNumbersOnly : Qt.ImhNone
        text: field.value !== undefined ? String(field.value) : ""
        onEditingFinished: {
            var t = text.trim()
            if (!t.length) {
                field.cleared()
                return
            }
            if (field.numeric) {
                var n = field.kind === "float32" ? Number(t) : parseInt(t, 10)
                if (!isNaN(n)) field.edited(n)
            } else {
                field.edited(t)
            }
        }
    }
}
