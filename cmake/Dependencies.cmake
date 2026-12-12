# Third-party dependency resolution.
#
# Resolution order for every dependency:
#   1. find_package(... CONFIG): satisfied by Conan 2 (CMakeDeps), a system
#      package manager, or CMAKE_PREFIX_PATH.
#   2. FetchContent from a pinned, hash-verified release archive, if
#      HTE_FETCH_DEPENDENCIES is ON.
#
# Versions here must match conanfile.py.

include(FetchContent)

set(HTE_GTEST_VERSION 1.17.0)
set(HTE_BENCHMARK_VERSION 1.9.4)

function(hte_require_fetch name)
    if(NOT HTE_FETCH_DEPENDENCIES)
        message(FATAL_ERROR
            "${name} not found and HTE_FETCH_DEPENDENCIES is OFF. "
            "Install it (e.g. via Conan: see README) or enable fetching.")
    endif()
    message(STATUS "HTE: ${name} not found; fetching pinned release")
endfunction()

if(HTE_BUILD_TESTS)
    find_package(GTest ${HTE_GTEST_VERSION} CONFIG QUIET)
    if(NOT GTest_FOUND)
        hte_require_fetch(GoogleTest)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(BUILD_GMOCK ON CACHE BOOL "" FORCE)
        FetchContent_Declare(googletest
            URL https://github.com/google/googletest/archive/refs/tags/v${HTE_GTEST_VERSION}.tar.gz
            URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SYSTEM)
        FetchContent_MakeAvailable(googletest)
    endif()
endif()

if(HTE_BUILD_BENCHMARKS)
    find_package(benchmark ${HTE_BENCHMARK_VERSION} CONFIG QUIET)
    if(NOT benchmark_FOUND)
        hte_require_fetch(GoogleBenchmark)
        set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
        set(BENCHMARK_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(benchmark
            URL https://github.com/google/benchmark/archive/refs/tags/v${HTE_BENCHMARK_VERSION}.tar.gz
            URL_HASH SHA256=b334658edd35efcf06a99d9be21e4e93e092bd5f95074c1673d5c8705d95c104
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SYSTEM)
        FetchContent_MakeAvailable(benchmark)
    endif()
endif()
