import QtQuick 2.13
import QtQuick.Controls 2.13
import QtQuick.Window 2.13
import "../../_lib/ui"

Window {
    id: root
    visible: true
    width: 520
    height: 360
    title: "skeleton"

    property var model: radapter.model
    property var values: ({ name: "demo" })

    Pane {
        anchors.fill: parent
        anchors.margins: 10
        title: root.title

        Column {
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            Form {
                width: parent.width
                schema: formSchema
                values: root.values
                exclude: []
            }

            Button {
                text: "Apply"
                onClicked: root.model.send({ config: root.values })
            }

            Text {
                text: root.model.saved || ""
            }
        }
    }
}
