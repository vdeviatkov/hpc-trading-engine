# Offline tools (no networking).
add_executable(hte_log_inspect log_inspect/main.cpp)
target_link_libraries(hte_log_inspect PRIVATE hte::coinbase)
hte_configure_target(hte_log_inspect)

# Live connectivity.
if(HTE_BUILD_NETWORK)
    add_executable(hte_market_recorder market_recorder/main.cpp)
    target_link_libraries(hte_market_recorder PRIVATE hte::coinbase hte::net)
    hte_configure_target(hte_market_recorder)
endif()
