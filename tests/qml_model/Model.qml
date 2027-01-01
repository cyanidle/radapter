import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    id: root
    visible: true
    width: 240
    height: 160

    property string boundStatus: radapter.model.status || "unset"
    property string defaultStatus: ""
    property string boundAtDefaults: ""
    property string lastKind: ""
    property int events: 0
    property int received: 0

    property int created: 0
    property int destroyed: 0
    property int createdIndexed: 0
    property int destroyedIndexed: 0

    Component.onCompleted: {
        radapter.model.defaults({ status: "idle", extra: "keep", regs: { enable: false } })
        root.defaultStatus = radapter.model.status
        root.boundAtDefaults = root.boundStatus
        radapter.model.event.connect(root.onEvent)
        radapter.model.received.connect(root.onReceived)
    }

    function onReceived() {
        root.received += 1
    }

    function rowOrder() {
        var out = []
        for (var i = 0; i < rowsColumn.children.length; i++) out.push(rowsColumn.children[i].rowKey)
        return out
    }

    function rowValues() {
        var out = {}
        for (var i = 0; i < rowsColumn.children.length; i++) {
            var child = rowsColumn.children[i]
            out[child.rowKey] = child.rowValue
        }
        return out
    }

    function indexedValues() {
        var out = []
        for (var i = 0; i < numsColumn.children.length; i++) out.push(numsColumn.children[i].rowValue)
        return out
    }

    function onEvent(payload) {
        root.events += 1
        if (payload.kind) root.lastKind = payload.kind
        if (payload.snapshot !== undefined) {
            radapter.model.send({ snapshot: {
                n: payload.snapshot,
                order: root.rowOrder(),
                values: root.rowValues(),
                indexed: root.indexedValues(),
                indexed_created: root.createdIndexed,
                indexed_destroyed: root.destroyedIndexed,
                created: root.created,
                destroyed: root.destroyed,
                status: radapter.model.status,
                extra: radapter.model.extra,
                nested: radapter.model.regs.enable,
                only_state: radapter.model.only_state === undefined ? "gone" : radapter.model.only_state,
                default: root.defaultStatus,
                bound: root.boundStatus,
                bound_at_defaults: root.boundAtDefaults,
                events: root.events,
                kind: root.lastKind,
                received: root.received,
            } })
        }
    }

    Column {
        id: rowsColumn

        Repeater {
            model: radapter.model.rows("params", "key")

            delegate: Item {
                id: rowItem
                width: 10
                height: 10

                property string rowKey: model.key
                property var rowValue: model.value

                Component.onCompleted: root.created += 1

                Component.onDestruction: root.destroyed += 1
            }
        }
    }

    Column {
        id: numsColumn

        Repeater {
            model: radapter.model.rows("nums")

            delegate: Item {
                property var rowValue: model.value

                Component.onCompleted: root.createdIndexed += 1

                Component.onDestruction: root.destroyedIndexed += 1
            }
        }
    }
}
