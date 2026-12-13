# ousia_core: document model, stable ids, sparse cells, layout indexes.
# Pure C++20 without Qt or any third-party UI dependency.
add_library(ousia_core STATIC
    crypto/Sha256.cpp
    json/Json.cpp
    layout/Autofill.cpp
    layout/MergedRangeIndex.cpp
    layout/SmartGuideSolver.cpp
    layout/TableAxisMetrics.cpp
    model/CanvasObject.cpp
    model/Chart.cpp
    model/Document.cpp
    model/QueryTable.cpp
    model/Sheet.cpp
    model/Style.cpp
    model/Table.cpp
    types/CellFormat.cpp
    types/CellValue.cpp
    types/ErrorCode.cpp
    util/Clock.cpp
    util/ColumnLabel.cpp
    util/Text.cpp
    value/InputParser.cpp
    value/ValueFormatter.cpp)
add_library(ousia::core ALIAS ousia_core)

target_include_directories(ousia_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(ousia_core PUBLIC ousia::build_options)
set_target_properties(ousia_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    AUTOMOC OFF)
