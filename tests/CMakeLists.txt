include(GoogleTest)

add_executable(hte_unit_tests
    unit/core/test_strong_id.cpp
    unit/core/test_checked.cpp
    unit/core/test_fixed_point.cpp
    unit/core/test_decimal.cpp
    unit/core/test_clock.cpp
    unit/core/test_time.cpp
    unit/data/test_event_log.cpp
    unit/adapters/test_alpaca.cpp
    unit/adapters/test_coinbase_products.cpp
    unit/adapters/test_coinbase_feed_handler.cpp
    unit/itch/test_itch_decode.cpp
    unit/itch/test_itch_order_book.cpp
    unit/market/test_instrument.cpp
    unit/market/test_instrument_registry.cpp
    unit/events/test_market_events.cpp
    unit/events/test_spsc_queue.cpp
    unit/events/test_event_loop.cpp
    unit/backtest/test_backtest.cpp
    unit/strategy/test_policy.cpp
    unit/paper/test_paper.cpp
    unit/oms/test_portfolio.cpp
    unit/oms/test_order_manager.cpp
    unit/oms/test_risk.cpp
    unit/orderbook/test_l2_book.cpp
    unit/matching/test_matching_lifecycle.cpp
    unit/matching/test_matching_randomized.cpp
    unit/matching/test_matching_differential.cpp
    unit/matching/test_pooled_matching_engine.cpp)

target_compile_definitions(hte_unit_tests PRIVATE HTE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_link_libraries(hte_unit_tests PRIVATE hte::paper hte::alpaca hte::coinbase hte::itch GTest::gtest_main)
hte_configure_target(hte_unit_tests)
gtest_discover_tests(hte_unit_tests DISCOVERY_MODE PRE_TEST)

# Replaces global operator new to count allocations, so it needs its own
# executable, and it is incompatible with sanitizer allocators.
if(NOT HTE_SANITIZE)
    add_executable(hte_alloc_tests alloc/test_hot_path_allocations.cpp)
    target_link_libraries(hte_alloc_tests PRIVATE hte::core GTest::gtest_main)
    hte_configure_target(hte_alloc_tests)
    gtest_discover_tests(hte_alloc_tests DISCOVERY_MODE PRE_TEST)
endif()

# Opt-in live integration test: records ~20 s of public Coinbase market data
# and verifies the log replays deterministically. Needs network access.
option(HTE_ENABLE_NETWORK_TESTS "Register tests that connect to live venues" OFF)
if(HTE_ENABLE_NETWORK_TESTS AND HTE_BUILD_NETWORK)
    add_test(NAME LiveCoinbaseRecordAndReplay
        COMMAND ${CMAKE_COMMAND}
            -DRECORDER=$<TARGET_FILE:hte_market_recorder>
            -DINSPECT=$<TARGET_FILE:hte_log_inspect>
            -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/live_recording
            -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/live_coinbase.cmake)
    set_tests_properties(LiveCoinbaseRecordAndReplay PROPERTIES LABELS network TIMEOUT 120)
endif()
