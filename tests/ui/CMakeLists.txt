# Widget tests run on the offscreen platform; each one creates its own
# QApplication before the first widget.
function(ousia_add_ui_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
    add_executable(${name} ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE ousia::build_options Catch2::Catch2WithMain ${ARG_LIBS})
    target_include_directories(${name} PRIVATE "${CMAKE_SOURCE_DIR}/tests")
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(OUSIA_ENABLE_SANITIZERS)
        # Qt's font caches are not reclaimed before LeakSanitizer runs; see the file.
        set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT
            "LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan-suppressions.txt")
    endif()
endfunction()

ousia_add_ui_test(ousia_tests_tableitem
    SOURCES
        TableItemTests.cpp
    LIBS ousia::ui_table)

ousia_add_ui_test(ousia_tests_objectitem
    SOURCES
        ObjectItemTests.cpp
    LIBS ousia::ui_objects)

ousia_add_ui_test(ousia_tests_canvas
    SOURCES
        CanvasTests.cpp
    LIBS ousia::ui_canvas Qt6::Test)

ousia_add_ui_test(ousia_tests_editors
    SOURCES
        EditorTests.cpp
    LIBS ousia::ui_canvas Qt6::Test)

ousia_add_ui_test(ousia_tests_panels
    SOURCES
        PanelTests.cpp
    LIBS ousia::ui_panels Qt6::Test)

ousia_add_ui_test(ousia_tests_services
    SOURCES
        ServiceTests.cpp
    LIBS ousia::ui_services Qt6::Test)

ousia_add_ui_test(ousia_tests_window
    SOURCES
        WindowTests.cpp
    LIBS ousia::ui Qt6::Test)
