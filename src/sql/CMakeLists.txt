# ousia_sql: isolated read-only SQL query runtime over in-memory grids.
add_library(ousia_sql STATIC
    OusiaVTabModule.cpp
    ReadOnlyAuthorizer.cpp
    SqlQueryEngine.cpp)
add_library(ousia::sql ALIAS ousia_sql)

target_include_directories(ousia_sql PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(ousia_sql PUBLIC ousia::core ousia::sqlite ousia::build_options)
set_target_properties(ousia_sql PROPERTIES POSITION_INDEPENDENT_CODE ON)
