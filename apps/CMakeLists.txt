# Offline tools (no networking).
add_executable(hte_study study/main.cpp)
target_link_libraries(hte_study PRIVATE hte::core)
hte_configure_target(hte_study)

add_executable(hte_backtest backtest/main.cpp)
target_link_libraries(hte_backtest PRIVATE hte::core)
hte_configure_target(hte_backtest)

add_executable(hte_log_inspect log_inspect/main.cpp)
target_link_libraries(hte_log_inspect PRIVATE hte::coinbase)
hte_configure_target(hte_log_inspect)

add_executable(hte_replay replay/main.cpp)
target_link_libraries(hte_replay PRIVATE hte::coinbase)
hte_configure_target(hte_replay)

add_executable(hte_itch_replay itch_replay/main.cpp)
target_link_libraries(hte_itch_replay PRIVATE hte::itch)
target_include_directories(hte_itch_replay PRIVATE ${PROJECT_SOURCE_DIR}/benchmarks)
hte_configure_target(hte_itch_replay)

# Live connectivity.
if(HTE_BUILD_NETWORK)
    add_executable(hte_alpaca_paper alpaca_paper/main.cpp)
    target_link_libraries(hte_alpaca_paper PRIVATE hte::paper hte::alpaca hte::net)
    hte_configure_target(hte_alpaca_paper)

    add_executable(hte_alpaca_data alpaca_data/main.cpp)
    target_link_libraries(hte_alpaca_data PRIVATE hte::alpaca hte::net)
    hte_configure_target(hte_alpaca_data)

    add_executable(hte_coinbase_paper coinbase_paper/main.cpp)
    target_link_libraries(hte_coinbase_paper PRIVATE hte::coinbase hte::net)
    hte_configure_target(hte_coinbase_paper)

    add_executable(hte_market_recorder market_recorder/main.cpp)
    target_link_libraries(hte_market_recorder PRIVATE hte::coinbase hte::net)
    hte_configure_target(hte_market_recorder)
endif()
