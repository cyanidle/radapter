# Stages the Qt runtime for the GUI plugin: Qt DLLs in bin/, the QML modules
# in qml/, the Qt plugins in plugins/ and a qt.conf so Qt resolves all of it
# relative to the installed tree instead of its build prefix.
#
#   cmake -DQT_PREFIX=<Qt install root> -DOUT_DIR=<staging dir> -P deploy_qt.cmake

if (NOT DEFINED QT_PREFIX OR NOT EXISTS "${QT_PREFIX}")
    message(FATAL_ERROR "deploy_qt: QT_PREFIX='${QT_PREFIX}' is not a Qt install tree")
endif()
if (NOT DEFINED OUT_DIR)
    message(FATAL_ERROR "deploy_qt: OUT_DIR is not set")
endif()

file(GLOB _qt_dlls "${QT_PREFIX}/bin/Qt6*.dll")
if (NOT _qt_dlls)
    message(FATAL_ERROR "deploy_qt: no Qt6 DLLs under ${QT_PREFIX}/bin")
endif()

file(REMOVE_RECURSE "${OUT_DIR}")
file(MAKE_DIRECTORY "${OUT_DIR}/bin")
file(COPY ${_qt_dlls} DESTINATION "${OUT_DIR}/bin")
foreach(_dll libEGL.dll libGLESv2.dll d3dcompiler_47.dll opengl32sw.dll)
    if (EXISTS "${QT_PREFIX}/bin/${_dll}")
        file(COPY "${QT_PREFIX}/bin/${_dll}" DESTINATION "${OUT_DIR}/bin")
    endif()
endforeach()
# The runtime modules a radapter UI needs — the set a Linux distribution's
# qml6-module-* runtime packages carry; the SDK's test and tooling modules and
# the qml tooling plugins stay out.
set(_qml_modules QtQuick QtQml QtCharts QtCore QtNetwork Qt/labs)
foreach(_module IN LISTS _qml_modules)
    if (EXISTS "${QT_PREFIX}/qml/${_module}")
        get_filename_component(_parent "${_module}" DIRECTORY)
        file(COPY "${QT_PREFIX}/qml/${_module}" DESTINATION "${OUT_DIR}/qml/${_parent}")
    endif()
endforeach()
set(_qt_plugins platforms styles imageformats tls networkinformation generic)
foreach(_plugin IN LISTS _qt_plugins)
    if (EXISTS "${QT_PREFIX}/plugins/${_plugin}")
        file(COPY "${QT_PREFIX}/plugins/${_plugin}" DESTINATION "${OUT_DIR}/plugins")
    endif()
endforeach()

file(WRITE "${OUT_DIR}/bin/qt.conf" "[Paths]
Prefix=..
Binaries=bin
Libraries=bin
Plugins=plugins
QmlImports=qml
")
