# ousia_ui: the Qt 6 Widgets application. Several small static libraries, one
# per area of the user interface, behind the ousia::ui target; the executable
# links them all. Keeping them apart also keeps their generated meta-object
# code apart, so a test of one area links only that area.
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Svg PrintSupport)

function(ousia_ui_library name)
    add_library(${name} STATIC ${ARGN})
    string(REPLACE "ousia_" "ousia::" alias ${name})
    add_library(${alias} ALIAS ${name})
    target_include_directories(${name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_target_properties(${name} PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC ON)
endfunction()

# The shared look and the selection model.
ousia_ui_library(ousia_ui_theme
    Theme.h
    Theme.cpp
    Selection.h
    resources/ui_icons.qrc)
set_target_properties(ousia_ui_theme PROPERTIES AUTORCC ON)
target_link_libraries(ousia_ui_theme PUBLIC ousia::build_options Qt6::Widgets)

# The table item: geometry, hit testing and painting of tables and query tables.
ousia_ui_library(ousia_ui_table
    TableGraphicsItem.h
    TableGraphicsItem.cpp)
target_link_libraries(ousia_ui_table PUBLIC ousia_ui_theme ousia::core)

# Charts, text boxes, shapes and pictures, with the vector chart painter.
ousia_ui_library(ousia_ui_objects
    CanvasObjectItem.h
    CanvasObjectItem.cpp
    ObjectItems.h
    ChartItem.cpp
    TextBoxItem.cpp
    ShapeItem.cpp
    ImageItem.cpp
    ChartRenderer.h
    ChartRenderer.cpp)
target_link_libraries(ousia_ui_objects PUBLIC ousia_ui_table ousia::core)

# The areas below are folder-shaped: every source in the folder belongs to the
# library, so a file can be added without touching this list.
file(GLOB_RECURSE OUSIA_CANVAS_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/canvas/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/canvas/*.cpp")
ousia_ui_library(ousia_ui_canvas ${OUSIA_CANVAS_SOURCES})
target_link_libraries(ousia_ui_canvas PUBLIC ousia_ui_objects ousia::app Qt6::Widgets)

# The right-hand inspector and the tool pages (script library, SQL workbench).
file(GLOB_RECURSE OUSIA_PANEL_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/inspector/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/inspector/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/panels/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/panels/*.cpp")
ousia_ui_library(ousia_ui_panels ${OUSIA_PANEL_SOURCES})
target_link_libraries(ousia_ui_panels PUBLIC ousia_ui_theme ousia::app Qt6::Widgets)

# Copy and paste, and files other than the native format.
file(GLOB_RECURSE OUSIA_SERVICE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/services/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/services/*.cpp")
ousia_ui_library(ousia_ui_services ${OUSIA_SERVICE_SOURCES})
target_link_libraries(ousia_ui_services PUBLIC ousia_ui_objects ousia::app ousia::io Qt6::Widgets Qt6::Svg Qt6::PrintSupport)

# The window itself.
ousia_ui_library(ousia_ui_window
    MainWindow.h
    MainWindow.cpp)
target_link_libraries(ousia_ui_window PUBLIC ousia_ui_canvas ousia_ui_panels ousia_ui_services Qt6::Widgets)

add_library(ousia_ui INTERFACE)
add_library(ousia::ui ALIAS ousia_ui)
target_link_libraries(ousia_ui INTERFACE
    ousia_ui_theme ousia_ui_table ousia_ui_objects ousia_ui_canvas ousia_ui_panels ousia_ui_services
    ousia_ui_window ousia::app ousia::io Qt6::Widgets Qt6::Svg Qt6::PrintSupport)

add_executable(ousia main.cpp)
# WIN32_EXECUTABLE keeps a console window from opening behind the GUI on Windows.
set_target_properties(ousia PROPERTIES AUTOMOC ON WIN32_EXECUTABLE TRUE)
target_link_libraries(ousia PRIVATE ousia::ui)
