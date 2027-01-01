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
    property int createdWheels: 0
    property int destroyedWheels: 0
    property int createdBoxes: 0
    property var boxesModel: null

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
        for (var i = 0; i < rowsRepeater.count; i++) out.push(rowsRepeater.itemAt(i).rowKey)
        return out
    }

    function rowValues() {
        var out = {}
        for (var i = 0; i < rowsRepeater.count; i++) {
            var item = rowsRepeater.itemAt(i)
            out[item.rowKey] = item.rowValue
        }
        return out
    }

    function rowExtras() {
        var out = {}
        for (var i = 0; i < rowsRepeater.count; i++) {
            var item = rowsRepeater.itemAt(i)
            if (item.rowExtra !== undefined) out[item.rowKey] = item.rowExtra
        }
        return out
    }

    function indexedValues() {
        var out = []
        for (var i = 0; i < numsRepeater.count; i++) out.push(numsRepeater.itemAt(i).rowValue)
        return out
    }

    function wheelOrder() {
        var out = []
        for (var i = 0; i < wheelsRepeater.count; i++) out.push(wheelsRepeater.itemAt(i).rowKey)
        return out
    }

    function wheelValues() {
        var out = {}
        for (var i = 0; i < wheelsRepeater.count; i++) {
            var item = wheelsRepeater.itemAt(i)
            out[item.rowKey] = item.rowSpeed
        }
        return out
    }

    function boxKeys() {
        var out = []
        for (var i = 0; i < boxesRepeater.count; i++) out.push(boxesRepeater.itemAt(i).rowKey)
        return out
    }

    function onEvent(payload) {
        root.events += 1
        if (payload.kind) root.lastKind = payload.kind
        if (payload.snapshot === 19) root.boxesModel = radapter.model.rows("boxes")
        if (payload.snapshot !== undefined) {
            radapter.model.send({ snapshot: {
                n: payload.snapshot,
                order: root.rowOrder(),
                values: root.rowValues(),
                extras: root.rowExtras(),
                indexed: root.indexedValues(),
                indexed_created: root.createdIndexed,
                indexed_destroyed: root.destroyedIndexed,
                created: root.created,
                destroyed: root.destroyed,
                wheels_order: root.wheelOrder(),
                wheels: root.wheelValues(),
                wheels_created: root.createdWheels,
                wheels_destroyed: root.destroyedWheels,
                boxes: root.boxKeys(),
                boxes_created: root.createdBoxes,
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
            id: rowsRepeater
            model: radapter.model.rows("params", "key")

            delegate: Item {
                width: 10
                height: 10

                property string rowKey: model.key
                property var rowValue: model.value
                property var rowExtra: model.extra

                Component.onCompleted: root.created += 1

                Component.onDestruction: root.destroyed += 1
            }
        }
    }

    Column {
        id: numsColumn

        Repeater {
            id: numsRepeater
            model: radapter.model.rows("nums")

            delegate: Item {
                property var rowValue: model.value

                Component.onCompleted: root.createdIndexed += 1

                Component.onDestruction: root.destroyedIndexed += 1
            }
        }
    }

    Column {
        id: wheelsColumn

        Repeater {
            id: wheelsRepeater
            model: radapter.model.rows("wheels")

            delegate: Item {
                property string rowKey: model.key
                property var rowSpeed: model.speed

                Component.onCompleted: root.createdWheels += 1

                Component.onDestruction: root.destroyedWheels += 1
            }
        }
    }

    Column {
        id: boxesColumn

        Repeater {
            id: boxesRepeater
            model: root.boxesModel

            delegate: Item {
                property string rowKey: model.key

                Component.onCompleted: root.createdBoxes += 1
            }
        }
    }
}
