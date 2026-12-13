# Third-party dependency acquisition for OusiaSheets.
#
# Every dependency is pinned to an exact release and SHA-256 checksum. On first
# configure the archive is downloaded and unpacked into third_party/<name>
# (git-ignored); later configures reuse it. Set OUSIA_<NAME>_SOURCE_DIR to use
# an existing copy instead (offline builds, distro packages, custom patches).

include_guard(GLOBAL)

set(OUSIA_THIRD_PARTY_DIR "${PROJECT_SOURCE_DIR}/third_party"
    CACHE PATH "Directory that caches downloaded third-party sources")

# Downloads <url>, verifies <sha256> and unpacks it into third_party/<name>.
# The source directory (the archive's single top-level folder) is exported as
# <out_var>. A process-scoped file lock serialises concurrent configures.
function(_ousia_fetch_archive out_var name url sha256 marker)
    string(TOUPPER "${name}" name_upper)
    if(OUSIA_${name_upper}_SOURCE_DIR)
        if(NOT EXISTS "${OUSIA_${name_upper}_SOURCE_DIR}/${marker}")
            message(FATAL_ERROR "OUSIA_${name_upper}_SOURCE_DIR='${OUSIA_${name_upper}_SOURCE_DIR}' does not contain ${marker}")
        endif()
        set(${out_var} "${OUSIA_${name_upper}_SOURCE_DIR}" PARENT_SCOPE)
        return()
    endif()

    set(dest "${OUSIA_THIRD_PARTY_DIR}/${name}")
    set(stamp "${dest}/.sha256")
    file(LOCK "${OUSIA_THIRD_PARTY_DIR}/${name}.lock" GUARD FUNCTION)

    if(EXISTS "${stamp}")
        file(READ "${stamp}" cached)
        string(STRIP "${cached}" cached)
        if(cached STREQUAL sha256)
            file(GLOB children LIST_DIRECTORIES true "${dest}/[^.]*")
            list(LENGTH children count)
            if(count EQUAL 1 AND EXISTS "${children}/${marker}")
                set(${out_var} "${children}" PARENT_SCOPE)
                return()
            endif()
        endif()
        message(STATUS "third_party/${name}: cache is stale or damaged, fetching again")
        file(REMOVE_RECURSE "${dest}")
    endif()

    string(RANDOM LENGTH 12 rnd)
    set(archive "${OUSIA_THIRD_PARTY_DIR}/${name}-${rnd}.download")
    message(STATUS "third_party/${name}: downloading ${url}")
    file(DOWNLOAD "${url}" "${archive}"
        EXPECTED_HASH SHA256=${sha256}
        TLS_VERIFY ON
        STATUS status
        LOG log)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        file(REMOVE "${archive}")
        message(FATAL_ERROR "Failed to download ${name} from ${url}:\n${log}\n"
            "Download it manually and pass -DOUSIA_${name_upper}_SOURCE_DIR=<dir>.")
    endif()

    file(MAKE_DIRECTORY "${dest}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${dest}")
    file(REMOVE "${archive}")

    file(GLOB children LIST_DIRECTORIES true "${dest}/[^.]*")
    list(LENGTH children count)
    if(NOT count EQUAL 1 OR NOT EXISTS "${children}/${marker}")
        message(FATAL_ERROR "Unexpected archive layout for ${name}: ${children}")
    endif()
    file(WRITE "${stamp}" "${sha256}\n")
    set(${out_var} "${children}" PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------------------
# SQLite (official amalgamation, embedded to guarantee identical flags on all platforms)
# ---------------------------------------------------------------------------------------
_ousia_fetch_archive(OUSIA_SQLITE_DIR sqlite
    "https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip"
    "c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782"
    "sqlite3.h")

add_library(ousia_sqlite STATIC "${OUSIA_SQLITE_DIR}/sqlite3.c")
add_library(ousia::sqlite ALIAS ousia_sqlite)
target_include_directories(ousia_sqlite PUBLIC "${OUSIA_SQLITE_DIR}")
target_compile_definitions(ousia_sqlite PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_ENABLE_FTS5
    SQLITE_ENABLE_MATH_FUNCTIONS
    SQLITE_ENABLE_JSON1
    SQLITE_ENABLE_API_ARMOR
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_OMIT_LOAD_EXTENSION     # the .ousia file format never needs extension loading
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_SHARED_CACHE
    SQLITE_DQS=0)
# Upstream code: compile it quietly and fast.
if(NOT MSVC)
    target_compile_options(ousia_sqlite PRIVATE -w)
endif()
set_target_properties(ousia_sqlite PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------------------
# QuickJS-ng (ES2023+ sandbox runtime for the JS formula engine)
# ---------------------------------------------------------------------------------------
find_package(Threads REQUIRED)

_ousia_fetch_archive(OUSIA_QUICKJS_DIR quickjs
    "https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz"
    "28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd"
    "quickjs.h")

# Only the embeddable library is built; the upstream CMakeLists would also
# compile the qjs CLI, qjsc and test runners unconditionally.
add_library(ousia_quickjs STATIC
    "${OUSIA_QUICKJS_DIR}/quickjs.c"
    "${OUSIA_QUICKJS_DIR}/dtoa.c"
    "${OUSIA_QUICKJS_DIR}/libregexp.c"
    "${OUSIA_QUICKJS_DIR}/libunicode.c")
add_library(ousia::quickjs ALIAS ousia_quickjs)
target_include_directories(ousia_quickjs PUBLIC "${OUSIA_QUICKJS_DIR}")
target_compile_definitions(ousia_quickjs PRIVATE _GNU_SOURCE)
if(NOT MSVC)
    target_compile_options(ousia_quickjs PRIVATE -w)
endif()
if(NOT WIN32)
    target_link_libraries(ousia_quickjs PUBLIC m)
endif()
target_link_libraries(ousia_quickjs PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
set_target_properties(ousia_quickjs PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------------------
# Catch2 v3 (tests only)
# ---------------------------------------------------------------------------------------
function(ousia_require_catch2)
    if(TARGET Catch2::Catch2WithMain)
        return()
    endif()
    _ousia_fetch_archive(OUSIA_CATCH2_DIR catch2
        "https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz"
        "d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d"
        "CMakeLists.txt")
    set(CATCH_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(CATCH_BUILD_EXTRA_TESTS OFF CACHE BOOL "" FORCE)
    set(CATCH_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_HELPERS OFF CACHE BOOL "" FORCE)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    add_subdirectory("${OUSIA_CATCH2_DIR}" "${CMAKE_BINARY_DIR}/third_party/catch2" EXCLUDE_FROM_ALL)
endfunction()
