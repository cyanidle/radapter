import QtQuick 2.7
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3
import "../../_lib/ui"

Item {
    id: page

    property var context: null
    property var schemas: ({})
    property var pickable: []
    property var formOverrides: ({})
    property var liveValues: ({})
    property var liveQuality: ({})
    property bool runnerLive: false
    property bool runReady: false
    property string lastJson: ""

    signal runRequested()

    function refreshPreview() {
        var _rev = page.context.revision
        page.lastJson = JSON.stringify({ objects: page.context.objects,
                                         pipes: page.context.pipes,
                                         visualization: page.context.visualization }, null, 2)
    }

    function uniqueName(type) {
        var base = type.charAt(0).toLowerCase() + type.slice(1)
        var i = 1, n
        do { n = base + i; i++ } while (page.context.has(n))
        return n
    }

    function addWorker(type) {
        if (!type.length) return
        var n = uniqueName(type)
        page.context.put(n, type, {})
        configurator.select(n)
        graph.selected = n
        radapter.note("worker:added|" + type + "|" + n)
    }

    Component.onCompleted: page.context.changed.connect(refreshPreview)

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Label { text: "Add worker"; font.bold: true }
            ComboBox {
                id: typeBox
                objectName: "typeBox"
                Layout.preferredWidth: 200
                model: page.pickable
            }
            Button {
                objectName: "addWorkerBtn"
                text: "＋ Add"
                enabled: typeBox.currentText.length > 0
                onClicked: page.addWorker(typeBox.currentText)
            }
            ToolSeparator {}
            Button {
                objectName: "runBtn"
                text: "▶ Run"
                enabled: page.runReady
                ToolTip.visible: hovered && !enabled
                                 && Object.keys(page.context.objects).length > 0
                ToolTip.text: "Some workers are missing required fields"
                onClicked: page.runRequested()
            }
            Item { Layout.fillWidth: true }
            Label {
                text: "Drag the ● on a worker onto another to connect"
                color: "#888"
                font.pixelSize: 11
            }
        }

        DockHost {
            id: cfgDock
            Layout.fillWidth: true
            Layout.fillHeight: true
            appWindow: Window.window
            centerContent: graph

            WorkerGraph {
                id: graph
                anchors.fill: parent ? parent : undefined
                context: page.context
                connectableTypes: page.pickable
                liveValues: page.liveValues
                runnerLive: page.runnerLive
                onNodeClicked: configurator.select(name)
                onNodeRemoved: if (configurator.registeredName === name) configurator.clear()
                onSelectionCleared: configurator.clear()
            }

            DockablePanel {
                id: configPanelDock
                side: "right"; homeSide: "right"; title: "Worker properties"

                ColumnLayout {
                    anchors.fill: parent ? parent : undefined
                    anchors.margins: 8
                    spacing: 6

                    Label {
                        Layout.leftMargin: 12; Layout.topMargin: 6
                        text: configurator.registeredName.length
                              ? ("Editing: " + configurator.registeredName)
                              : "Select or add a worker to edit"
                        font.bold: true
                    }

                    ScrollView {
                        id: scroll
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true

                        WorkerConfigurator {
                            id: configurator
                            width: scroll.availableWidth
                            schemas: page.schemas
                            context: page.context
                            customForms: page.formOverrides
                            onChanged: page.context.bump()
                        }
                    }
                }
            }

            DockablePanel {
                id: connPanelDock
                side: "right"; homeSide: "right"; title: "Connections"
                minimized: true

                Frame {
                    anchors.fill: parent ? parent : undefined
                    visible: configurator.registeredName.length > 0
                             && page.pickable.indexOf(configurator.type) !== -1
                    ConnectionsList {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        context: page.context
                        worker: configurator.registeredName
                    }
                }
            }

            DockablePanel {
                id: previewPanelDock
                side: "right"; homeSide: "right"; title: "Preview (objects + pipes)"
                minimized: true

                ScrollView {
                    anchors.fill: parent ? parent : undefined
                    anchors.margins: 6
                    clip: true
                    TextArea {
                        readOnly: true
                        wrapMode: TextEdit.NoWrap
                        text: page.lastJson
                        font.family: "monospace"
                    }
                }
            }

            DockablePanel {
                id: senderPanelDock
                side: "right"; homeSide: "right"; title: "Send to worker"
                visible: graph.selected !== "" && page.runnerLive
                minimized: true

                WorkerSender {
                    anchors.fill: parent ? parent : undefined
                    workerName: graph.selected
                    workerType: page.context.objects[graph.selected]
                                ? page.context.objects[graph.selected].type : ""
                    context: page.context
                    liveValues: page.liveValues
                    liveQuality: page.liveQuality
                    runnerLive: page.runnerLive
                }
            }
        }
    }
}
