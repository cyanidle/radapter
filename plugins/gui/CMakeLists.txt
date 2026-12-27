find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick Widgets)

create_radapter_plugin(radapter_gui
    FILES gui.cpp gui_tester.cpp qt_bridge.cpp gui_state.cpp plugin.cpp
)

target_link_libraries(radapter_gui PRIVATE
    Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Widgets)
