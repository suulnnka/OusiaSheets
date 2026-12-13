# ousia_io: CSV/TSV/JSON import and export.
add_library(ousia_io STATIC
    CsvCodec.cpp
    JsonCodec.cpp
    TableImport.cpp)
add_library(ousia::io ALIAS ousia_io)

target_include_directories(ousia_io PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(ousia_io PUBLIC ousia::core ousia::build_options)
set_target_properties(ousia_io PROPERTIES POSITION_INDEPENDENT_CODE ON)
