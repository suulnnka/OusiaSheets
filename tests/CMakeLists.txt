# Catch2 v3 unit tests for the headless core libraries and Qt Test suites for
# the UI. Every test binary is registered with CTest.

ousia_require_catch2()

# ousia_add_test(<name> SOURCES a.cpp b.cpp LIBS ousia::core ...)
function(ousia_add_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
    add_executable(${name} ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE ousia::build_options Catch2::Catch2WithMain ${ARG_LIBS})
    target_include_directories(${name} PRIVATE "${CMAKE_SOURCE_DIR}/tests")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_subdirectory(core)
add_subdirectory(storage)
add_subdirectory(sql)
add_subdirectory(io)
add_subdirectory(formula)
add_subdirectory(cli)
add_subdirectory(app)
if(OUSIA_BUILD_UI)
    add_subdirectory(ui)
endif()
