include(GoogleTest)

add_executable(hte_unit_tests
    unit/core/test_strong_id.cpp
    unit/core/test_checked.cpp
    unit/core/test_fixed_point.cpp
    unit/core/test_decimal.cpp
    unit/core/test_clock.cpp
    unit/market/test_instrument.cpp
    unit/market/test_instrument_registry.cpp
    unit/events/test_market_events.cpp
    unit/orderbook/test_l2_book.cpp
    unit/matching/test_reference_matching_engine.cpp
    unit/matching/test_matching_randomized.cpp)

target_link_libraries(hte_unit_tests PRIVATE hte::core GTest::gtest_main)
hte_configure_target(hte_unit_tests)

gtest_discover_tests(hte_unit_tests DISCOVERY_MODE PRE_TEST)
