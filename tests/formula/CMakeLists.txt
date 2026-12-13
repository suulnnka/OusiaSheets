ousia_add_test(ousia_tests_formula
    SOURCES
        CompilerTests.cpp
        EngineTests.cpp
    LIBS ousia::formula)

# The built-in library is plain JavaScript: its own suite runs under Node when
# one is installed.
find_program(OUSIA_NODE_EXECUTABLE NAMES node)
if(OUSIA_NODE_EXECUTABLE)
    add_test(NAME ousia_tests_builtins_js
        COMMAND "${OUSIA_NODE_EXECUTABLE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/builtins.test.mjs"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
endif()
