import QtQuick 2.15
import QtQuick.Window 2.15

Window {
    visible: true
    width: 200
    height: 100
    title: "second window"

    Item {
        objectName: "second_item"
        property int value: 7
    }
}
