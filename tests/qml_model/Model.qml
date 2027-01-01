import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    id: root
    visible: true
    width: 200
    height: 100

    property string defaultStatus: ""
    property string lastKind: ""
    property int events: 0
    property int received: 0

    Component.onCompleted: {
        radapter.model.defaults({ status: "idle", extra: "keep" })
        root.defaultStatus = radapter.model.status
        radapter.model.event.connect(root.onEvent)
        radapter.model.received.connect(root.onReceived)
    }

    function onReceived() {
        root.received += 1
    }

    function onEvent(payload) {
        root.events += 1
        if (payload.kind) root.lastKind = payload.kind
        if (payload.want_report) {
            radapter.model.send({ report: {
                default: root.defaultStatus,
                status: radapter.model.status,
                extra: radapter.model.extra === undefined ? "gone" : radapter.model.extra,
                events: root.events,
                kind: root.lastKind,
                received: root.received,
            } })
        }
    }
}
