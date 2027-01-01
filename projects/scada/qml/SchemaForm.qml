import QtQuick 2.13
import "../../_lib/ui"

Form {
    id: form

    property var builtinForms: ({
        "ModbusMaster.registers": Qt.resolvedUrl("RegistersForm.qml"),
        "ModbusSlave.registers": Qt.resolvedUrl("RegistersForm.qml"),
        "ModbusMaster.queries": Qt.resolvedUrl("QueriesForm.qml")
    })
    property var overrides: ({})

    customForms: {
        var out = {}
        for (var k in builtinForms) out[k] = builtinForms[k]
        for (var o in overrides) out[o] = overrides[o]
        return out
    }

    refEditor: refEditorComponent

    Component {
        id: refEditorComponent
        RefEditor {}
    }
}
