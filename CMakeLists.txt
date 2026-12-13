cmake_minimum_required(VERSION 3.24)

project(OusiaSheets
    VERSION 0.1.0
    DESCRIPTION "Apple Numbers style free-canvas spreadsheet with a SQLite document format, a JS hybrid formula engine and a read-only SQL query engine"
    LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

option(OUSIA_BUILD_UI "Build the Qt 6 desktop application (ousia_ui)" ON)
option(OUSIA_BUILD_CLI "Build the headless ousia-cli tool" ON)
option(OUSIA_BUILD_TESTS "Build Catch2 and Qt Test suites" ON)
option(OUSIA_ENABLE_SANITIZERS "Instrument with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(OUSIA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors in OusiaSheets code" OFF)

include(cmake/ThirdParty.cmake)

# Shared compile settings for every first-party target.
add_library(ousia_build_options INTERFACE)
add_library(ousia::build_options ALIAS ousia_build_options)
if(MSVC)
    target_compile_options(ousia_build_options INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus)
    if(OUSIA_WARNINGS_AS_ERRORS)
        target_compile_options(ousia_build_options INTERFACE /WX)
    endif()
else()
    target_compile_options(ousia_build_options INTERFACE -Wall -Wextra)
    if(OUSIA_WARNINGS_AS_ERRORS)
        target_compile_options(ousia_build_options INTERFACE -Werror)
    endif()
endif()
target_compile_definitions(ousia_build_options INTERFACE
    $<$<PLATFORM_ID:Windows>:_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN>)

if(OUSIA_ENABLE_SANITIZERS)
    if(MSVC)
        message(FATAL_ERROR "OUSIA_ENABLE_SANITIZERS requires Clang or GCC")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=address,undefined)
endif()

add_subdirectory(src/core)
add_subdirectory(src/storage)
add_subdirectory(src/formula)
add_subdirectory(src/sql)
add_subdirectory(src/io)
add_subdirectory(src/app)

if(OUSIA_BUILD_UI)
    set(CMAKE_AUTOMOC ON)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Svg PrintSupport)
    add_subdirectory(src/ui)
endif()

if(OUSIA_BUILD_CLI)
    add_subdirectory(src/cli)
endif()

if(OUSIA_BUILD_TESTS)
    enable_testing()
    find_package(Qt6 6.5 COMPONENTS Test)
    add_subdirectory(tests)
endif()

message(STATUS "OusiaSheets ${PROJECT_VERSION}: UI=${OUSIA_BUILD_UI} CLI=${OUSIA_BUILD_CLI} tests=${OUSIA_BUILD_TESTS}")
