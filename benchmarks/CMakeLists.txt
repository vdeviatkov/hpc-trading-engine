add_executable(hte_benchmarks
    core/bench_fixed_point.cpp)

target_link_libraries(hte_benchmarks PRIVATE hte::core benchmark::benchmark_main)
hte_configure_target(hte_benchmarks)
