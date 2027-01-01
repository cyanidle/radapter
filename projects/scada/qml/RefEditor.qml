import QtQuick 2.13

RefField {
    id: editor

    property string name: ""
    property var schema: null
    property var value: undefined
    property var context: null
    property var schemas: ({})
    property var holder: ({ v: undefined })

    signal edited(var newValue)
    signal cleared()

    className: editor.schema ? String(editor.schema) : ""
    values: holder
    valueKey: "v"

    onValueChanged: holder.v = value
    onChanged: {
        if (holder.v === undefined) editor.cleared()
        else editor.edited(holder.v)
    }
    Component.onCompleted: holder.v = value
}
