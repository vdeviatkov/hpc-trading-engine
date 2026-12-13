# Live integration test (opt-in): record public Coinbase market data for a
# short time, then require an intact log that replays deterministically.
file(REMOVE_RECURSE "${OUT_DIR}")
execute_process(
    COMMAND "${RECORDER}" --out "${OUT_DIR}" --duration-s 20 --health-interval-s 5
    RESULT_VARIABLE recorder_result)
if(NOT recorder_result EQUAL 0)
    message(FATAL_ERROR "recorder exited with ${recorder_result}")
endif()
file(GLOB logs "${OUT_DIR}/*.hlog")
if(NOT logs)
    message(FATAL_ERROR "no log files written")
endif()
execute_process(COMMAND "${INSPECT}" --verify-replay ${logs} RESULT_VARIABLE inspect_result)
if(NOT inspect_result EQUAL 0)
    message(FATAL_ERROR "log inspection failed (${inspect_result})")
endif()
