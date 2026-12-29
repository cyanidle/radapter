import QtQuick

Window {
    visible: true
    width: 120
    height: 80
    title: "inline window"

    Item {
        objectName: "inline_item"
        property int answer: 42
    }
}
