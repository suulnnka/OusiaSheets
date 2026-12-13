# ousia_formula: JS hybrid formula engine (lexer, transpiler, DAG, QuickJS-ng sandbox).
# builtins.js is embedded as a generated include so that the sandbox needs no
# files on disk.
set(OUSIA_BUILTINS_JS "${CMAKE_CURRENT_SOURCE_DIR}/builtins/builtins.js")
set(OUSIA_BUILTINS_INC "${CMAKE_CURRENT_BINARY_DIR}/BuiltinsJs.inc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OUSIA_BUILTINS_JS}")
if(EXISTS "${OUSIA_BUILTINS_JS}")
    file(READ "${OUSIA_BUILTINS_JS}" OUSIA_BUILTINS_SOURCE)
else()
    set(OUSIA_BUILTINS_SOURCE "") # the tree stays buildable before the library exists
endif()
file(WRITE "${OUSIA_BUILTINS_INC}" "R\"OUSIA_JS(")
file(APPEND "${OUSIA_BUILTINS_INC}" "${OUSIA_BUILTINS_SOURCE}")
file(APPEND "${OUSIA_BUILTINS_INC}" ")OUSIA_JS\"")

add_library(ousia_formula STATIC
    FormulaEngine.cpp
    graph/DependencyGraph.cpp
    lexer/JsTokenizer.cpp
    runtime/FormulaRuntime.cpp
    transpiler/FormulaCompiler.cpp
    transpiler/FormulaIr.cpp)
add_library(ousia::formula ALIAS ousia_formula)

target_include_directories(ousia_formula PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(ousia_formula PUBLIC ousia::core ousia::quickjs ousia::build_options)
set_target_properties(ousia_formula PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
