ousia_add_test(ousia_tests_storage
    SOURCES
        DocumentRepositoryTests.cpp
        MediaStoreTests.cpp
        SchemaMigratorTests.cpp
        SqliteConnectionTests.cpp
    LIBS ousia::storage)
