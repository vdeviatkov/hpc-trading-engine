cmake_minimum_required(VERSION 3.28)

project(
    hpc_trading_engine
    VERSION 0.1.0
    DESCRIPTION "High-performance multi-asset algorithmic trading engine"
    LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(HTE_BUILD_PYTHON "Build the offline Python research package" OFF)
option(HTE_BUILD_TESTS "Build unit tests" ${PROJECT_IS_TOP_LEVEL})
option(HTE_BUILD_BENCHMARKS "Build microbenchmarks" ${PROJECT_IS_TOP_LEVEL})
option(HTE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(HTE_NATIVE_ARCH "Optimize for the build machine's CPU (-march/-mcpu=native)" OFF)
option(HTE_BUILD_NETWORK
       "Build live venue connectivity and apps (requires Boost.Beast and OpenSSL)" ON)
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
    src/backtest/backtest.cpp
    src/backtest/report.cpp
    src/backtest/recording.cpp
    src/core/clock.cpp
    src/core/decimal.cpp
    src/core/thread.cpp
    src/core/time.cpp
    src/data/crc32c.cpp
    src/data/event_codec.cpp
    src/data/event_log.cpp
    src/data/log_event_source.cpp
    src/data/mapped_file.cpp
    src/events/determinism_probe.cpp
    src/events/event_loop.cpp
    src/events/timer_queue.cpp
    src/market/instrument.cpp
    src/market/instrument_registry.cpp
    src/matching/pooled_matching_engine.cpp
    src/matching/reference_matching_engine.cpp
    src/oms/order_manager.cpp
    src/oms/portfolio.cpp
    src/oms/admission.cpp
    src/oms/simulated_gateway.cpp
    src/orderbook/l2_book.cpp
    src/strategy/policy.cpp)
add_library(hte::core ALIAS hte_core)

target_include_directories(hte_core
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(hte_core PUBLIC cxx_std_23)
find_package(Threads REQUIRED)
target_link_libraries(hte_core PUBLIC Threads::Threads)
hte_configure_target(hte_core)

# ---------------------------------------------------------------------------
# Venue adapters (protocol parsing and normalization; no networking)
# ---------------------------------------------------------------------------
add_library(hte_alpaca src/adapters/alpaca/market_data.cpp)
add_library(hte_paper src/paper/alpaca.cpp)
add_library(hte::paper ALIAS hte_paper)
target_link_libraries(hte_paper PUBLIC hte_core PRIVATE simdjson::simdjson)
hte_configure_target(hte_paper)
add_library(hte::alpaca ALIAS hte_alpaca)
target_link_libraries(hte_alpaca PUBLIC hte::core PRIVATE simdjson::simdjson)
hte_configure_target(hte_alpaca)

add_library(hte_coinbase
    src/paper/coinbase.cpp
    src/adapters/coinbase/coinbase_feed_handler.cpp
    src/adapters/coinbase/coinbase_log_source.cpp
    src/adapters/coinbase/coinbase_products.cpp
    src/adapters/coinbase/coinbase_protocol.cpp)
add_library(hte::coinbase ALIAS hte_coinbase)
target_link_libraries(hte_coinbase PUBLIC hte::core PRIVATE simdjson::simdjson)
hte_configure_target(hte_coinbase)

# ---------------------------------------------------------------------------
# Nasdaq TotalView-ITCH 5.0 (decoder is header-only; L3 book compiled)
# ---------------------------------------------------------------------------
add_library(hte_itch src/itch/order_book.cpp)
add_library(hte::itch ALIAS hte_itch)
target_link_libraries(hte_itch PUBLIC hte::core)
hte_configure_target(hte_itch)

# ---------------------------------------------------------------------------
# Networking (TLS WebSocket / HTTPS clients) and applications
# ---------------------------------------------------------------------------
if(HTE_BUILD_NETWORK)
    add_library(hte_net
        src/net/alpaca_paper.cpp
        src/net/https_client.cpp
        src/net/websocket_client.cpp)
    add_library(hte::net ALIAS hte_net)
    target_link_libraries(hte_net PUBLIC hte::core PRIVATE hte_net_deps)
    hte_configure_target(hte_net)
endif()

add_subdirectory(apps)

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

if(HTE_BUILD_PYTHON)
    set_target_properties(hte_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_subdirectory(python)
endif()
