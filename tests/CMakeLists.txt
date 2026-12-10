# Each registered test_*.cpp file is a standalone
# test program with its own main().
# A test passes when its program returns 0.

file(GLOB DAG_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp"
)

# Permanently register production integration tests.
list(APPEND DAG_TEST_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_graph_parallel.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_scheduler.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_scheduler_faults.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_executor.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_executor_faults.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/test_graph_parallel.cpp"
)

foreach(test_source IN LISTS DAG_TEST_SOURCES)
    get_filename_component(test_name "${test_source}" NAME_WE)

    add_executable(${test_name} "${test_source}")

    target_link_libraries(${test_name} PRIVATE dag::executor)

    add_test(NAME ${test_name} COMMAND ${test_name})

    # Prevent deadlocked tests from hanging CTest indefinitely.
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)
endforeach()
