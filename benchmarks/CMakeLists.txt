add_executable(hte_benchmarks
    core/bench_fixed_point.cpp
    matching/bench_matching.cpp
    orderbook/bench_l2_book.cpp)

target_include_directories(hte_benchmarks PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(hte_benchmarks PRIVATE hte::core benchmark::benchmark_main)
hte_configure_target(hte_benchmarks)

# Inter-thread queue benchmark (standalone: pins threads, measures RTT).
add_executable(hte_spsc_bench concurrency/spsc_bench.cpp)
target_include_directories(hte_spsc_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(hte_spsc_bench PRIVATE hte::core)
hte_configure_target(hte_spsc_bench)
