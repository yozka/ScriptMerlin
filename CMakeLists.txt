cmake_minimum_required(VERSION 3.20)

project(ScriptMerlin VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(SME_STANDART23 "Включить поддержку C++23" OFF)
if(SME_STANDART23)
    set(CMAKE_CXX_STANDARD 23)
    set(SME_CXX_STANDARD_FEATURE cxx_std_23)
else()
    set(CMAKE_CXX_STANDARD 20)
    set(SME_CXX_STANDARD_FEATURE cxx_std_20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SME_EXAMPLE "Пример использования" ON)
option(SME_TEST "Юнит-тесты" ON)
set(SME_ENABLE_ASSERTS "AUTO" CACHE STRING "Enable internal assertions (AUTO, ON, or OFF)")
set_property(CACHE SME_ENABLE_ASSERTS PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${SME_ENABLE_ASSERTS}" SME_ENABLE_ASSERTS)
if(NOT SME_ENABLE_ASSERTS MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "SME_ENABLE_ASSERTS must be AUTO, ON, or OFF")
endif()

# Пределы для скриптов. За пределом скрипт получает ошибку, а приложение продолжает работать.
# Больше 2147483647 нельзя: размеры и индексы в скрипте — int.
set(sme_limits)
macro(sme_limit name default description)
    # Предел, который другой проект задал через set() перед add_subdirectory, остаётся как есть.
    if(NOT DEFINED ${name} OR DEFINED CACHE{${name}})
        set(${name} ${default} CACHE STRING "${description}")
    endif()
    if(NOT "${${name}}" MATCHES "^[1-9][0-9]*$" OR "${${name}}" GREATER 2147483647)
        message(FATAL_ERROR "${name} must be an integer from 1 to 2147483647")
    endif()
    list(APPEND sme_limits ${name}=${${name}})
endmacro()

sme_limit(SME_MAX_CALL_DEPTH 64 "Maximum nested script call depth")
sme_limit(SME_MAX_RECURSION_DEPTH 256 "Maximum script recursion depth")
sme_limit(SME_MAX_STEPS 10000000 "Maximum loop iterations and function calls in one script run")
sme_limit(SME_MAX_NESTING_DEPTH 200 "Maximum nesting of brackets, blocks and operators in a script")
sme_limit(SME_MAX_INCLUDE_DEPTH 64 "Maximum nesting of included files")
sme_limit(SME_MAX_TABLE_SIZE 1048576 "Maximum number of elements in a script table")
sme_limit(SME_MAX_STRING_SIZE 16777216 "Maximum script string size in bytes")
sme_limit(SME_MAX_MACRO_SIZE 1048576 "Maximum text in bytes that macros may add to one script")

set(mln_headers
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme_engine.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme_error.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme_filesystem.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme_object.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme_logging.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/sme_value.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/smelib_default.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/smelib_gs.h
    ${CMAKE_CURRENT_SOURCE_DIR}/include/sme/smelib_math.h
)

set(mln_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_engine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_error.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_value.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_lexer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_parser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_preprocess.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_compiler.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_machine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_state.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_limits.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_number.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_source_map.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/smelib_filesystem.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/smelib_default.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/smelib_gs.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/smelib_math.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_ast.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_compiler.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_lexer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_limits.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_number.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_source_map.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_machine.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_parser.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_preprocess.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_state.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/smelib_filesystem.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sme_assert.h
)

add_library(ScriptMerlin ${mln_sources} ${mln_headers})
add_library(ScriptMerlin::ScriptMerlin ALIAS ScriptMerlin)

target_include_directories(ScriptMerlin
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(ScriptMerlin PUBLIC ${SME_CXX_STANDARD_FEATURE})
target_compile_definitions(ScriptMerlin PRIVATE ${sme_limits})
if(SME_ENABLE_ASSERTS STREQUAL "ON")
    target_compile_definitions(ScriptMerlin PRIVATE SME_ENABLE_ASSERTS=1)
elseif(SME_ENABLE_ASSERTS STREQUAL "OFF")
    target_compile_definitions(ScriptMerlin PRIVATE SME_ENABLE_ASSERTS=0)
else()
    target_compile_definitions(ScriptMerlin PRIVATE
        $<$<CONFIG:Debug>:SME_ENABLE_ASSERTS=1>
        $<$<NOT:$<CONFIG:Debug>>:SME_ENABLE_ASSERTS=0>
    )
endif()
set_target_properties(ScriptMerlin PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME ScriptMerlin
)

if(MSVC)
    target_compile_options(ScriptMerlin PRIVATE /W4)
else()
    target_compile_options(ScriptMerlin PRIVATE -Wall -Wextra -Wpedantic)
endif()

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${mln_sources} ${mln_headers})

install(TARGETS ScriptMerlin
    EXPORT ScriptMerlinTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(EXPORT ScriptMerlinTargets
    FILE ScriptMerlinTargets.cmake
    NAMESPACE ScriptMerlin::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ScriptMerlin
)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/config/ScriptMerlinConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ScriptMerlinConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ScriptMerlin
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ScriptMerlinConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/ScriptMerlinConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/ScriptMerlinConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ScriptMerlin
)

if(SME_EXAMPLE)
    add_subdirectory(console)
endif()

if(SME_TEST)
    enable_testing()
    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    add_subdirectory(tests)
endif()
