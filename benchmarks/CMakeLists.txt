add_executable(hte_benchmarks
    core/bench_fixed_point.cpp
    matching/bench_reference_matching.cpp
    orderbook/bench_l2_book.cpp)

target_include_directories(hte_benchmarks PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(hte_benchmarks PRIVATE hte::core benchmark::benchmark_main)
hte_configure_target(hte_benchmarks)
