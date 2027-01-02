import QtQuick 2.7
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

ColumnLayout {
    id: qForm
    spacing: 4

    property string fkey
    property var fschema
    property var values: ({})
    property var schemas: ({})
    property var context: null
    signal changed()

    readonly property var queryTypes: ["holding", "coil", "di", "discrete_input", "input"]

    ListModel { id: rows }

    function rebuild() {
        var out = []
        for (var i = 0; i < rows.count; i++) {
            var r = rows.get(i)
            out.push({
                type: r.qtype,
                index: parseInt(r.addr, 10),
                count: parseInt(r.cnt, 10)
            })
        }
        qForm.values[qForm.fkey] = out
        qForm.changed()
    }

    RowLayout {
        Layout.fillWidth: true
        Label { text: "Type"; font.bold: true; Layout.preferredWidth: 130 }
        Label { text: "Index"; font.bold: true; Layout.preferredWidth: 90 }
        Label { text: "Count"; font.bold: true; Layout.fillWidth: true }
        Item { Layout.preferredWidth: 32 }
    }

    Repeater {
        model: rows
        delegate: RowLayout {
            Layout.fillWidth: true
            spacing: 4

            property int row: index
            property string qtypeRole: model.qtype
            ComboBox {
                Layout.preferredWidth: 130
                model: qForm.queryTypes
                currentIndex: qForm.queryTypes.indexOf(qtypeRole)
                onActivated: { rows.setProperty(row, "qtype", currentText); qForm.rebuild() }
            }
            TextField {
                Layout.preferredWidth: 90
                placeholderText: "0"
                inputMethodHints: Qt.ImhDigitsOnly
                text: model.addr
                onEditingFinished: { rows.setProperty(row, "addr", text); qForm.rebuild() }
            }
            TextField {
                Layout.fillWidth: true
                placeholderText: "1"
                inputMethodHints: Qt.ImhDigitsOnly
                text: model.cnt
                onEditingFinished: { rows.setProperty(row, "cnt", text); qForm.rebuild() }
            }

            Button { text: "✕"; implicitWidth: 32; onClicked: { var f = qForm; rows.remove(row); f.rebuild(); radapter.note("queries:row_removed") } }
        }
    }

    Button {
        text: "＋ Add query"
        onClicked: { rows.append({ qtype: "holding", addr: "0", cnt: "1" }); radapter.note("queries:row_added") }
    }
}
