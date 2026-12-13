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
set(HTE_SIMDJSON_VERSION 5.1.1)
set(HTE_BOOST_VERSION 1.92.0)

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

# simdjson: venue JSON parsing (always required).
find_package(simdjson ${HTE_SIMDJSON_VERSION} CONFIG QUIET)
if(NOT simdjson_FOUND)
    hte_require_fetch(simdjson)
    set(SIMDJSON_DEVELOPER_MODE OFF CACHE BOOL "" FORCE)
    set(SIMDJSON_BUILD_STATIC_LIB ON CACHE BOOL "" FORCE)
    FetchContent_Declare(simdjson
        URL https://github.com/simdjson/simdjson/archive/refs/tags/v${HTE_SIMDJSON_VERSION}.tar.gz
        URL_HASH SHA256=d669fa399613c20bbf7705f057a72984331b223cd5e8d20666ef063dbf97f3e6
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM)
    FetchContent_MakeAvailable(simdjson)
endif()

# Boost.Beast/Asio + OpenSSL: live venue connectivity (optional).
# Exposed as the interface target hte_net_deps.
if(HTE_BUILD_NETWORK)
    if(APPLE AND NOT OPENSSL_ROOT_DIR AND EXISTS "/opt/homebrew/opt/openssl@3")
        set(OPENSSL_ROOT_DIR "/opt/homebrew/opt/openssl@3")
    endif()
    find_package(OpenSSL 3.0 REQUIRED)

    add_library(hte_net_deps INTERFACE)
    find_package(Boost 1.83 CONFIG QUIET)
    if(Boost_FOUND)
        target_link_libraries(hte_net_deps INTERFACE Boost::headers)
    else()
        hte_require_fetch(Boost)
        # Official CMake-enabled release; only Asio, Beast and their
        # dependencies are configured (all header-only).
        set(BOOST_INCLUDE_LIBRARIES asio beast CACHE STRING "" FORCE)
        set(BOOST_ENABLE_CMAKE ON CACHE BOOL "" FORCE)
        FetchContent_Declare(Boost
            URL https://github.com/boostorg/boost/releases/download/boost-${HTE_BOOST_VERSION}/boost-${HTE_BOOST_VERSION}-cmake.tar.xz
            URL_HASH SHA256=9bed76128d4e46755dbe818487788c6fceb6f72b378f4daa49b7e1e600d9088d
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            EXCLUDE_FROM_ALL
            SYSTEM)
        FetchContent_MakeAvailable(Boost)
        target_link_libraries(hte_net_deps INTERFACE Boost::asio Boost::beast)
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(hte_net_deps INTERFACE OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
    target_compile_definitions(hte_net_deps INTERFACE BOOST_ASIO_NO_DEPRECATED)
endif()
