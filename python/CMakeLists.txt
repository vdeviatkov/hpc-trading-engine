find_package(Python 3.11 REQUIRED COMPONENTS Interpreter Development.Module)
execute_process(COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
                OUTPUT_VARIABLE nanobind_DIR OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
find_package(nanobind CONFIG REQUIRED)

# Treat third-party headers as system includes, as for FetchContent dependencies.
# The binding itself is built with the project's full warning policy.
nanobind_add_module(_hte NB_SUPPRESS_WARNINGS bindings.cpp)
target_link_libraries(_hte PRIVATE hte::core)
hte_configure_target(_hte)
configure_file(hte.py hte.py COPYONLY)

if(HTE_BUILD_TESTS)
    add_executable(hte_research_fixture ../tests/python/fixture.cpp)
    target_link_libraries(hte_research_fixture PRIVATE hte::core)
    hte_configure_target(hte_research_fixture)
    add_test(NAME Python.Research
        COMMAND "${Python_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/python/test_research.py"
                "$<TARGET_FILE:hte_research_fixture>" "$<TARGET_FILE:hte_backtest>"
                "$<TARGET_FILE:hte_study>")
    set_tests_properties(Python.Research PROPERTIES
        ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}")
endif()
