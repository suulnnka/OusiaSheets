# ousia_app: document sessions, the command stack with its commands, and the
# recalculation coordinator between the kernel libraries and the UI
# (doc 02 sections 4 and 5).
find_package(Qt6 6.5 REQUIRED COMPONENTS Core)

add_library(ousia_app STATIC
    Command.h
    CommandStack.h
    CommandStack.cpp
    DocumentSession.h
    DocumentSession.cpp
    RecalcCoordinator.h
    RecalcCoordinator.cpp
    RowSort.h
    RowSort.cpp
    SqlQueryRunner.h
    SqlQueryRunner.cpp
    commands/Commands.h
    commands/CellCommands.cpp
    commands/StructureCommands.cpp
    commands/ObjectCommands.cpp
    commands/ObjectCopy.cpp
    commands/SheetCommands.cpp
    commands/DocumentCommands.cpp)
add_library(ousia::app ALIAS ousia_app)

target_include_directories(ousia_app PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(ousia_app PUBLIC
    ousia::core ousia::storage ousia::formula ousia::sql ousia::build_options Qt6::Core)
set_target_properties(ousia_app PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC ON)
