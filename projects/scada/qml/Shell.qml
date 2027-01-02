import QtQuick 2.7
import QtQuick.Controls 2.13
import QtQuick.Layouts 1.3
import QtQuick.Dialogs as Dialogs
import "../../_lib/ui"

ApplicationWindow {
    id: shell
    visible: true
    width: 960
    height: 900
    title: "Radapter Configurator" + (shell.projectName.length > 0 ? " — " + shell.projectName : "")

    WindowSettings { key: "main"; win: shell; defaultWidth: 960; defaultHeight: 900 }

    property var schemas: ({})
    property var pickable: []
    property var formOverrides: ({})
    property string runState: "—"
    property var liveValues: ({})
    property var liveQuality: ({})
    property bool runnerLive: false
    property string projectPath: ""

    readonly property string projectName:
        projectPath.length ? projectPath.replace(/^.*[\/\\]/, "").replace(/\.json$/, "") : ""
    readonly property string homeDir: (typeof home !== "undefined" && home) ? home : "/"

    function dirOf(p) { return p.replace(/[\/\\][^\/\\]*$/, "") }
    function urlToPath(u) { return decodeURIComponent(String(u).replace(/^file:\/\//, "")) }

    ConfigContext { id: sharedContext; schemas: shell.schemas }

    function projectConfig() {
        var pipes = sharedContext.pipes.map(function (p) {
            var out = {}
            for (var k in p) if (k !== "id") out[k] = p[k]
            return out
        })
        return { objects: sharedContext.objects, pipes: pipes,
                 visualization: sharedContext.visualization }
    }

    readonly property bool runReady:
        sharedContext.revision >= 0
        && sharedContext.schemas !== undefined
        && Object.keys(sharedContext.objects).length > 0
        && sharedContext.allComplete()

    function startRun() {
        radapter.note("runner:start_requested")
        radapter.model.send({ run: shell.projectConfig() })
    }

    Dialogs.FileDialog {
        id: openDialog
        title: "Open Project"
        nameFilters: ["JSON files (*.json)"]
        fileMode: Dialogs.FileDialog.OpenFile
        currentFolder: shell.homeDir
        onAccepted: radapter.model.send({ open_file: shell.urlToPath(selectedFile) })
    }

    Dialogs.FileDialog {
        id: saveDialog
        title: "Save Project As"
        nameFilters: ["JSON files (*.json)"]
        fileMode: Dialogs.FileDialog.SaveFile
        currentFolder: shell.homeDir
        onAccepted: {
            var path = shell.urlToPath(selectedFile)
            if (path.indexOf(".json") === -1) path = path + ".json"
            shell.projectPath = path
            radapter.model.send({ save_file: path, config: shell.projectConfig() })
        }
    }

    Dialogs.MessageDialog {
        id: messageDialog
        title: "Radapter Configurator"
        buttons: Dialogs.MessageDialog.Ok
    }

    function saveProject() {
        if (shell.projectPath.length > 0) {
            radapter.model.send({ save_file: shell.projectPath, config: shell.projectConfig() })
            radapter.note("app:save_requested|" + shell.projectPath)
        } else {
            saveProjectAs()
        }
    }

    function saveProjectAs() {
        radapter.note("app:save_as_dialog")
        saveDialog.folder = "file://" + (shell.projectPath.length ? shell.dirOf(shell.projectPath) : shell.homeDir)
        saveDialog.open()
    }

    function openProject() {
        radapter.note("app:open_dialog")
        openDialog.folder = "file://" + (shell.projectPath.length ? shell.dirOf(shell.projectPath) : shell.homeDir)
        openDialog.open()
    }

    function newProject() {
        sharedContext.load({ objects: {}, pipes: [], visualization: { root: { type: "Column", spacing: 8, children: [] } } })
        shell.projectPath = ""
        radapter.note("app:new_project")
    }

    function onMsg(msg) {
        if (msg.schemas !== undefined) shell.schemas = msg.schemas
        if (msg.pickable !== undefined) shell.pickable = msg.pickable
        if (msg.config !== undefined) sharedContext.load(msg.config)
        if (msg.hmi_json !== undefined) {
            var hmi = JSON.parse(msg.hmi_json)
            sharedContext.setVisualization(hmi.viz)
        }
        if (msg.run_state !== undefined) {
            shell.runState = String(msg.run_state)
            radapter.note("runner:state|" + shell.runState)
            if (shell.runState === "starting") {
                shell.liveValues = ({}); shell.liveQuality = ({}); shell.runnerLive = false
            } else if (shell.runState === "running") {
                shell.runnerLive = true
            } else if (shell.runState === "stopped" || shell.runState.indexOf("exited") === 0) {
                shell.runnerLive = false
            }
        }
        if (msg.log !== undefined) runnerPanel.append(msg.log)
        if (msg.tag !== undefined) {
            var ev = msg.tag
            var nv = {}, nq = {}
            for (var k in shell.liveValues) nv[k] = shell.liveValues[k]
            for (var k2 in shell.liveQuality) nq[k2] = shell.liveQuality[k2]
            nv[ev.name] = ev.value
            nq[ev.name] = ev.quality
            shell.liveValues = nv
            shell.liveQuality = nq
            shell.runnerLive = true
        }
        if (msg.save_ok !== undefined) {
            radapter.note("file:saved|" + msg.save_ok)
            messageDialog.text = "Saved to " + msg.save_ok
            messageDialog.open()
        }
        if (msg.save_err !== undefined) {
            radapter.note("file:save_error|" + msg.save_msg)
            messageDialog.text = "Failed to save: " + msg.save_msg
            messageDialog.open()
        }
        if (msg.open_ok !== undefined) {
            radapter.note("file:loaded|" + msg.open_ok)
            shell.projectPath = msg.open_ok
            messageDialog.text = "Opened " + msg.open_ok
            messageDialog.open()
        }
        if (msg.open_err !== undefined) {
            radapter.note("file:open_error|" + msg.open_msg)
            messageDialog.text = "Failed to open: " + msg.open_msg
            messageDialog.open()
        }
    }

    Component.onCompleted: {
        radapter.model.received.connect(onMsg)
        radapter.note("app:loaded")
        if (typeof custom_forms !== "undefined") shell.formOverrides = custom_forms
    }

    menuBar: MenuBar {
        topPadding: 0
        bottomPadding: 0
        Menu {
            title: "File"
            Action { text: "New"; shortcut: "Ctrl+N"; onTriggered: shell.newProject() }
            Action {
                text: "Open…"
                shortcut: "Ctrl+O"
                onTriggered: { radapter.note("menu:file_open"); shell.openProject() }
            }
            Action {
                text: "Save"
                shortcut: "Ctrl+S"
                onTriggered: { radapter.note("menu:file_save"); shell.saveProject() }
            }
            Action {
                text: "Save As…"
                shortcut: "Ctrl+Shift+S"
                onTriggered: { radapter.note("menu:file_save_as"); shell.saveProjectAs() }
            }
            MenuSeparator {}
            Action {
                text: "Exit"
                shortcut: "Alt+F4"
                onTriggered: { radapter.note("app:exit"); Qt.quit() }
            }
        }
        Menu {
            title: "Windows"
            Action { text: "Configurator"; onTriggered: tabs.selectPanel(configPanel) }
            Action { text: "Visualization"; onTriggered: tabs.selectPanel(vizPanel) }
            Action { text: "Runner"; onTriggered: tabs.selectPanel(runnerPanel) }
        }
        Menu {
            title: "Help"
            Action {
                text: "Project on GitHub…"
                onTriggered: Qt.openUrlExternally(
                    typeof github_url !== "undefined" ? github_url : "https://github.com/cyanidle/radapter")
            }
            MenuSeparator {}
            Action {
                text: "About"
                onTriggered: { radapter.note("dialog:opened|About"); aboutDialog.open() }
            }
        }
    }

    Dialog {
        id: aboutDialog
        title: "About Radapter Configurator"
        modal: true
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 440
        standardButtons: Dialog.Close

        readonly property string repoUrl:
            typeof github_url !== "undefined" ? github_url : "https://github.com/cyanidle/radapter"

        ColumnLayout {
            anchors.fill: parent
            spacing: 8
            Label { text: "Radapter Configurator"; font.bold: true; font.pixelSize: 16 }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: "Schema-driven configurator for the radapter industrial integration engine."
            }
            Label {
                text: "Built with Qt " + (typeof qt_version !== "undefined" ? qt_version : "5")
                color: "#666"
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.RichText
                text: '<a href="' + aboutDialog.repoUrl + '">' + aboutDialog.repoUrl + '</a>'
                onLinkActivated: Qt.openUrlExternally(link)
            }
        }
    }

    DetachableTabs {
        id: tabs
        anchors.fill: parent
        appWindow: shell

        TabPanel {
            id: configPanel
            title: "Configurator"

            Configurator {
                anchors.fill: parent
                context: sharedContext
                schemas: shell.schemas
                pickable: shell.pickable
                formOverrides: shell.formOverrides
                liveValues: shell.liveValues
                liveQuality: shell.liveQuality
                runnerLive: shell.runnerLive
                runReady: shell.runReady
                onRunRequested: { shell.startRun(); tabs.selectPanel(runnerPanel) }
            }
        }

        TabPanel {
            id: vizPanel
            title: "Visualization"
            property alias editor: hmiEditorLoader.item
            Loader {
                id: hmiEditorLoader
                anchors.fill: parent
                source: "../hmi/HmiEditor.qml"
                onLoaded: {
                    item.context = sharedContext
                    item.live = Qt.binding(function () { return shell.runnerLive })
                    item.liveValues = Qt.binding(function () {
                        return shell.runnerLive ? shell.liveValues : undefined })
                    item.liveQuality = Qt.binding(function () {
                        return shell.runnerLive ? shell.liveQuality : undefined })
                }
            }
        }

        TabPanel {
            id: runnerPanel
            title: "Runner"

            function append(entry) {
                logModel.append({ lvl: String(entry.level),
                                  body: String(entry.msg),
                                  cat: String(entry.category) })
                logList.positionViewAtEnd()
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Label { text: "State: " + shell.runState; font.bold: true }
                    Item { Layout.fillWidth: true }
                    Button {
                        text: "▶ Run"
                        enabled: shell.runReady
                        onClicked: { shell.startRun(); logModel.clear() }
                    }
                    Button { text: "Clear"; onClicked: logModel.clear() }
                    Button {
                        text: "■ Stop"
                        onClicked: {
                            radapter.note("runner:stop_requested")
                            radapter.model.send({ stop: true })
                            shell.runState = "stopped"
                            shell.runnerLive = false
                        }
                    }
                }

                ListView {
                    id: logList
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: ListModel { id: logModel }
                    onCountChanged: positionViewAtEnd()

                    delegate: Row {
                        width: logList.width
                        spacing: 8
                        Text {
                            text: model.cat
                            color: "#999"
                            font.family: "monospace"
                            font.pixelSize: 11
                            width: 160
                            elide: Text.ElideLeft
                        }
                        Text {
                            text: model.body
                            width: logList.width - 168
                            wrapMode: Text.Wrap
                            font.family: "monospace"
                            font.pixelSize: 11
                            color: model.lvl === "error" ? "#c62828"
                                 : model.lvl === "warn"  ? "#ef6c00"
                                 : model.lvl === "debug" ? "#9e9e9e" : "#222"
                        }
                    }
                }
            }
        }
    }
}
