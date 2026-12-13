# ousia_storage: .ousia persistence on top of the embedded SQLite.
add_library(ousia_storage STATIC
    DocumentRepository.cpp
    MediaStore.cpp
    SchemaMigrator.cpp
    SqliteConnection.cpp)
add_library(ousia::storage ALIAS ousia_storage)

target_include_directories(ousia_storage PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(ousia_storage PUBLIC ousia::core ousia::sqlite ousia::build_options)
set_target_properties(ousia_storage PROPERTIES POSITION_INDEPENDENT_CODE ON)
