if (NOT RADAPTER_GUI)
    if ("gui" IN_LIST RADAPTER_STATIC_PLUGINS)
        message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS: 'gui' is selected but the GUI build is off "
            "(RADAPTER_GUI=OFF)")
    endif()
    return()
endif()

string(TOUPPER "${RADAPTER_GUI}" _gui_setting)
if (_gui_setting STREQUAL "AUTO" AND NOT CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    message(WARNING "RADAPTER_GUI=AUTO is resolved inside radapter and does not propagate "
        "to the embedding project; pass ON or OFF explicitly if it inspects the value.")
endif()

# The first complete Qt wins: Qt6 before Qt5. The plugin is named after the
# Qt it was built against — radapter_qt6 or radapter_qt5 — and they share the
# category `gui`, so both can sit in the plugin directories together.
set(_gui_components Gui Qml Quick Widgets)
set(_gui_qt "")
set(_gui_report "")
foreach(_qt IN ITEMS 6 5)
    if (_gui_qt)
        break()
    endif()
    find_package(Qt${_qt} QUIET COMPONENTS ${_gui_components})
    set(_missing)
    foreach(_component IN LISTS _gui_components)
        if (NOT TARGET Qt${_qt}::${_component})
            list(APPEND _missing ${_component})
        endif()
    endforeach()
    if (_missing)
        string(REPLACE ";" " " _missing "${_missing}")
        list(APPEND _gui_report "Qt${_qt}: missing ${_missing}")
    else()
        list(APPEND _gui_report "Qt${_qt}: found")
        set(_gui_qt ${_qt})
    endif()
endforeach()
string(REPLACE ";" ", " _gui_report "${_gui_report}")

if (_gui_setting STREQUAL "AUTO")
    if (_gui_qt)
        set(RADAPTER_GUI ON)
    else()
        set(RADAPTER_GUI OFF)
    endif()
elseif (RADAPTER_GUI)
    if (NOT _gui_qt)
        message(FATAL_ERROR "RADAPTER_GUI=${_gui_setting} requires the Qt GUI "
            "development packages, but neither was complete (${_gui_report}). "
            "Install qt6-base-dev and qt6-declarative-dev (or qtbase5-dev and "
            "qtdeclarative5-dev), or use RADAPTER_GUI=AUTO/OFF.")
    endif()
    set(RADAPTER_GUI ON)
else()
    set(RADAPTER_GUI OFF)
endif()

if (NOT RADAPTER_GUI)
    message(STATUS "radapter: RADAPTER_GUI=${_gui_setting} -> headless build (${_gui_report})")
    if ("gui" IN_LIST RADAPTER_STATIC_PLUGINS)
        message(FATAL_ERROR "RADAPTER_STATIC_PLUGINS: 'gui' is selected but the GUI build is off "
            "(RADAPTER_GUI=${_gui_setting}: ${_gui_report})")
    endif()
    return()
endif()

set(RADAPTER_GUI_BOOL 1 PARENT_SCOPE)
message(STATUS "radapter: RADAPTER_GUI=${_gui_setting} -> GUI build (radapter_qt${_gui_qt}; ${_gui_report})")

set(_gui_static OFF)
if ("gui" IN_LIST RADAPTER_STATIC_PLUGINS)
    set(_gui_static ON)
elseif (RADAPTER_STATIC)
    if (RADAPTER_STATIC_PLUGINS STREQUAL "${_static_plugins_default}")
        if (RADAPTER_STATIC_PLUGINS)
            set(_static_plugins_with_gui "${RADAPTER_STATIC_PLUGINS};gui")
        else()
            set(_static_plugins_with_gui "gui")
        endif()
        set(RADAPTER_STATIC_PLUGINS "${_static_plugins_with_gui}" CACHE STRING
            "Plugins compiled into the executable (not RADAPTER_MUSL): semicolon list of pq, gui, ros, test" FORCE)
        set(RADAPTER_STATIC_PLUGINS "${_static_plugins_with_gui}" PARENT_SCOPE)
        set(_gui_static ON)
    else()
        message(FATAL_ERROR "RADAPTER_GUI=ON in a static build needs the gui plugin compiled in: "
            "add gui to RADAPTER_STATIC_PLUGINS (a static SDK cannot load a runtime GUI plugin)")
    endif()
endif()

set(_target radapter_qt${_gui_qt})
set(CMAKE_AUTOMOC ON)
set(_gui_sources gui.cpp gui_tester.cpp qt_bridge.cpp gui_state.cpp bridge.cpp plugin.cpp)
if (_gui_static)
    create_radapter_plugin(${_target} FILES ${_gui_sources} STATIC)
    set(RADAPTER_STATIC_PLUGIN_TARGETS "${RADAPTER_STATIC_PLUGIN_TARGETS};${_target}" PARENT_SCOPE)
else()
    create_radapter_plugin(${_target} FILES ${_gui_sources})
endif()
target_compile_definitions(${_target} PRIVATE RADAPTER_GUI_PLUGIN_NAME="${_target}")
target_link_libraries(${_target} PRIVATE
    Qt${_gui_qt}::Core Qt${_gui_qt}::Gui Qt${_gui_qt}::Qml Qt${_gui_qt}::Quick Qt${_gui_qt}::Widgets)

# a relocated Qt keeps its QML modules in <prefix>/qml next to bin/, while the
# build tree's executable directory is elsewhere: the tests need the import path
set(_qt_prefix "")
if (DEFINED qt_PACKAGE_FOLDER_RELEASE)
    set(_qt_prefix "${qt_PACKAGE_FOLDER_RELEASE}")
else()
    get_target_property(_qt_core_loc Qt${_gui_qt}::Core IMPORTED_LOCATION)
    if (NOT _qt_core_loc)
        get_target_property(_qt_core_loc Qt${_gui_qt}::Core IMPORTED_LOCATION_RELEASE)
    endif()
    if (_qt_core_loc AND NOT _qt_core_loc MATCHES "-NOTFOUND$")
        get_filename_component(_qt_prefix "${_qt_core_loc}" DIRECTORY)
        get_filename_component(_qt_prefix "${_qt_prefix}" DIRECTORY)
    endif()
endif()
set(_qt_qml_dir "")
if (_qt_prefix AND EXISTS "${_qt_prefix}/qml")
    set(_qt_qml_dir "${_qt_prefix}/qml")
endif()
set(RADAPTER_QT_QML_IMPORT_DIR "${_qt_qml_dir}" PARENT_SCOPE)
message(STATUS "radapter: Qt QML import dir: ${_qt_qml_dir}")

if (WIN32 AND NOT _gui_static AND NOT RADAPTER_SDK_ONLY)
    install(TARGETS ${_target} RUNTIME DESTINATION bin/plugins COMPONENT radapter_gui)
    if (_qt_prefix)
        set(_qt_deploy_dir "${CMAKE_BINARY_DIR}/_deploy/radapter_gui")
        add_custom_command(
            OUTPUT "${_qt_deploy_dir}/bin/qt.conf"
            COMMAND ${CMAKE_COMMAND}
                -DQT_PREFIX=${_qt_prefix}
                -DOUT_DIR=${_qt_deploy_dir}
                -P ${PROJECT_SOURCE_DIR}/cmake/deploy_qt.cmake
            DEPENDS ${_target} ${PROJECT_SOURCE_DIR}/cmake/deploy_qt.cmake
            COMMENT "Deploying the Qt runtime for ${_target}"
            VERBATIM)
        add_custom_target(radapter_gui_deploy ALL DEPENDS "${_qt_deploy_dir}/bin/qt.conf")
        install(DIRECTORY "${_qt_deploy_dir}/" DESTINATION . COMPONENT radapter_gui)
    else()
        message(WARNING "radapter: Qt prefix unknown, the GUI plugin is installed without its Qt runtime")
    endif()
endif()

if (UNIX AND NOT RADAPTER_SDK_ONLY)
    set(_tests ${PROJECT_SOURCE_DIR}/tests)
    add_test(NAME qml_relative_gui
        COMMAND radapter --gui ${_tests}/qml_relative/worker.lua)
    set_tests_properties(qml_relative_gui PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME qml_functions_gui
        COMMAND radapter --gui ${_tests}/qml_functions/worker.lua)
    set_tests_properties(qml_functions_gui PROPERTIES TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME gui_tester
        COMMAND radapter --gui --tags ${_tests}/gui_tester/worker.lua)
    set_tests_properties(gui_tester PROPERTIES TIMEOUT 60
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_test(NAME gui_item_root
        COMMAND radapter --gui ${_tests}/gui_tester/item_root.lua)
    add_test(NAME gui_shutdown
        COMMAND radapter --gui ${_tests}/gui_tester/shutdown.lua)
    add_test(NAME gui_qt_quit
        COMMAND radapter --gui ${_tests}/gui_tester/qt_quit.lua)
    set_tests_properties(gui_item_root gui_shutdown gui_qt_quit PROPERTIES TIMEOUT 30
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if (NOT _gui_static AND NOT APPLE)
        add_library(radapter_zz_dep SHARED ${_tests}/plugins/zz_dep.cpp)
        create_radapter_plugin(radapter_zz_bad FILES ${_tests}/plugins/bad_gui_plugin.cpp)
        target_link_libraries(radapter_zz_bad PRIVATE radapter_zz_dep)
        set_target_properties(radapter_zz_bad radapter_zz_dep PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/tests)
        add_test(NAME gui_first_fitting
            COMMAND ${CMAKE_COMMAND}
                -DRADAPTER=$<TARGET_FILE:radapter>
                -DSDK=$<TARGET_FILE:radapter-sdk>
                -DBAD_PLUGIN=$<TARGET_FILE:radapter_zz_bad>
                -DEXE_NAME=$<TARGET_FILE_NAME:radapter>
                -DPREFIX=${CMAKE_SHARED_LIBRARY_PREFIX}
                -DSUFFIX=${CMAKE_SHARED_LIBRARY_SUFFIX}
                -DGUI_PLUGIN=${_target}
                -DTEST_DIR=${CMAKE_BINARY_DIR}/gui-first-fitting-test
                -P ${_tests}/gui_first_fitting.cmake)
        set_tests_properties(gui_first_fitting PROPERTIES TIMEOUT 60)
    endif()
endif()
