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
    unit/matching/test_matching_lifecycle.cpp
    unit/matching/test_matching_randomized.cpp
    unit/matching/test_matching_differential.cpp
    unit/matching/test_pooled_matching_engine.cpp)

target_link_libraries(hte_unit_tests PRIVATE hte::core GTest::gtest_main)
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
