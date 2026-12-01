cmake_minimum_required(VERSION 3.21)

project(dag_task_executor
    VERSION 0.1.0
    DESCRIPTION "Concurrent DAG task execution engine"
    LANGUAGES CXX
)

# ---------------------------------------------------------------------------
# Language standard and toolchain requirements
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 11)
    message(FATAL_ERROR
        "GCC 11 or newer is required (found ${CMAKE_CXX_COMPILER_VERSION}).")
endif()

# Single-config generators (Makefiles, Ninja) default to an empty build type.
get_property(_is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT _is_multi_config AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra)
endif()

option(DAG_BUILD_TESTS "Build the test executables" ON)
option(DAG_BUILD_BENCHMARKS "Build the benchmark executables" ON)
option(DAG_BUILD_EXAMPLES "Build the demo executables" ON)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# Core library: dag_executor
#
# Every .cpp under src/ is compiled exactly once, into this library.
# Tests, benchmarks and demos only link against it.
# While src/ contains no .cpp files the library is header-only (INTERFACE).
# ---------------------------------------------------------------------------
file(GLOB_RECURSE DAG_SOURCES CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/*.cpp")

if(DAG_SOURCES)
    add_library(dag_executor STATIC ${DAG_SOURCES})
    set(_dag_scope PUBLIC)
    target_include_directories(dag_executor PRIVATE "${PROJECT_SOURCE_DIR}/src")
else()
    add_library(dag_executor INTERFACE)
    set(_dag_scope INTERFACE)
endif()

add_library(dag::executor ALIAS dag_executor)

target_include_directories(dag_executor ${_dag_scope} "${PROJECT_SOURCE_DIR}/include")
target_compile_features(dag_executor ${_dag_scope} cxx_std_17)
target_link_libraries(dag_executor ${_dag_scope} Threads::Threads)

# ---------------------------------------------------------------------------
# Optional executables
# ---------------------------------------------------------------------------
if(DAG_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(DAG_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()

if(DAG_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

list(LENGTH DAG_SOURCES _dag_source_count)
message(STATUS "dag_task_executor: build type = ${CMAKE_BUILD_TYPE}, "
               "${_dag_source_count} library source file(s) in src/")
