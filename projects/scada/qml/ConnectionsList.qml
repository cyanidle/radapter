import QtQuick 2.7
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

ColumnLayout {
    id: panel
    spacing: 4

    property var context: null
    property string worker: ""

    readonly property var rows: {
        var rev = context ? context.revision : 0
        if (rev < 0) return []
        var out = []
        var ps = context ? context.pipes : []
        for (var i = 0; i < ps.length; i++)
            if (ps[i].from === worker || ps[i].to === worker) out.push(ps[i])
        return out
    }

    readonly property var kinds: {
        var labels = ({ pipe: "plain", wrap: "wrap", unwrap: "unwrap", on: "on" })
        var ks = context ? context.pipeKinds : ["pipe", "wrap", "unwrap", "on"]
        var out = []
        for (var i = 0; i < ks.length; i++) out.push({ kind: ks[i], label: labels[ks[i]] })
        return out
    }

    Label {
        text: "Connections (" + panel.rows.length + ")"
        font.bold: true
    }

    Repeater {
        model: panel.rows
        delegate: RowLayout {
            Layout.fillWidth: true
            spacing: 4
            property var p: modelData
            property bool outgoing: p.from === panel.worker

            Label {
                text: (outgoing ? "→ " : "← ") + (outgoing ? p.to : p.from)
                Layout.fillWidth: true
                elide: Text.ElideRight
                font.pixelSize: 12
            }
            ComboBox {
                id: kindBox
                Layout.preferredWidth: 86
                model: panel.kinds
                textRole: "label"
                Component.onCompleted: currentIndex = panel.context.dirIndex(panel.context.pipeDir(p))
                onActivated: {
                    var d = panel.kinds[currentIndex]
                    if (d.kind === "pipe") {
                        panel.context.setPipeDirective(p.id, "pipe", "")
                        radapter.note("pipe:changed|" + p.from + "|" + p.to + "|pipe")
                    } else if (keyField.text.trim().length > 0) {
                        panel.context.setPipeDirective(p.id, d.kind, keyField.text)
                        radapter.note("pipe:changed|" + p.from + "|" + p.to + "|" + d.kind + ":" + keyField.text)
                    }
                }
            }
            TextField {
                id: keyField
                Layout.preferredWidth: 90
                visible: kindBox.currentIndex > 0
                placeholderText: kindBox.currentIndex === 3 ? "field" : "key"
                Component.onCompleted: text = panel.context.pipeKey(p)
                onEditingFinished: {
                    var d = panel.kinds[kindBox.currentIndex]
                    if (d.kind !== "pipe") {
                        panel.context.setPipeDirective(p.id, d.kind, text)
                        radapter.note("pipe:changed|" + p.from + "|" + p.to + "|" + d.kind + ":" + text)
                    }
                }
            }
            Button {
                text: "✕"
                implicitWidth: 22
                implicitHeight: 22
                padding: 0
                onClicked: {
                    radapter.note("pipe:removed|" + p.from + "|" + p.to)
                    panel.context.removePipe(p.id)
                }
            }
        }
    }

    Label {
        visible: panel.rows.length === 0
        text: "No pipes yet — use Connect on the canvas"
        color: "#999"
        font.pixelSize: 12
        wrapMode: Text.WordWrap
        Layout.fillWidth: true
    }
}
