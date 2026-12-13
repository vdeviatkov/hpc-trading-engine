cmake_minimum_required(VERSION 3.28)

project(
    hpc_trading_engine
    VERSION 0.1.0
    DESCRIPTION "High-performance multi-asset algorithmic trading engine"
    LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(HTE_BUILD_TESTS "Build unit tests" ${PROJECT_IS_TOP_LEVEL})
option(HTE_BUILD_BENCHMARKS "Build microbenchmarks" ${PROJECT_IS_TOP_LEVEL})
option(HTE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(HTE_NATIVE_ARCH "Optimize for the build machine's CPU (-march/-mcpu=native)" OFF)
option(HTE_FETCH_DEPENDENCIES
       "Download missing third-party dependencies with FetchContent" ON)
set(HTE_SANITIZE "" CACHE STRING
    "Comma-separated sanitizers, e.g. 'address,undefined' or 'thread'")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++20 modules are used; skip clang-scan-deps dependency scanning.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CompilerOptions)
include(Sanitizers)   # must run before any target is created
include(Dependencies)

# ---------------------------------------------------------------------------
# Core library
# ---------------------------------------------------------------------------
add_library(hte_core
    src/core/clock.cpp
    src/core/decimal.cpp
    src/market/instrument.cpp
    src/market/instrument_registry.cpp
    src/matching/pooled_matching_engine.cpp
    src/matching/reference_matching_engine.cpp
    src/orderbook/l2_book.cpp)
add_library(hte::core ALIAS hte_core)

target_include_directories(hte_core
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(hte_core PUBLIC cxx_std_23)
hte_configure_target(hte_core)

# ---------------------------------------------------------------------------
# Tests and benchmarks
# ---------------------------------------------------------------------------
if(HTE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(HTE_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
