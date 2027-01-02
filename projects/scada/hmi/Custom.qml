import QtQuick 2.7

Item {
    id: custom
    property var spec: ({})
    property var value: undefined
    property string quality: "good"

    implicitWidth: loader.item ? loader.item.implicitWidth : 120
    implicitHeight: loader.item ? loader.item.implicitHeight : 60

    function resolve(src) {
        if (!src) return ""
        return src.indexOf("://") >= 0 ? src : Qt.resolvedUrl(src)
    }

    Loader {
        id: loader
        anchors.fill: parent
        source: custom.resolve(custom.spec.source)
        onLoaded: {
            if (!item) return
            if ("spec" in item)    item.spec = Qt.binding(function () { return custom.spec })
            if ("value" in item)   item.value = Qt.binding(function () { return custom.value })
            if ("quality" in item) item.quality = Qt.binding(function () { return custom.quality })
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: !loader.item
        color: "#fff8e1"
        border.color: "#ffca28"
        radius: 3
        Text {
            anchors.centerIn: parent
            text: custom.spec.source ? "missing:\n" + custom.spec.source : "Custom\n(set source)"
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: 11
            color: "#8d6e63"
        }
    }
}
