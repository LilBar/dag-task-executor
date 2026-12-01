# Each tests/test_*.cpp file is a standalone test program with its own main().
# It becomes an executable of the same name and is registered with CTest.
# A test passes when its program returns 0.
#
# Other .cpp/.hpp files in this directory (shared helpers) are not built
# automatically; add them explicitly if several tests need them.

file(GLOB DAG_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp")

foreach(test_source IN LISTS DAG_TEST_SOURCES)
    get_filename_component(test_name "${test_source}" NAME_WE)
    add_executable(${test_name} "${test_source}")
    target_link_libraries(${test_name} PRIVATE dag::executor)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

if(NOT DAG_TEST_SOURCES)
    message(STATUS "dag_task_executor: no tests/test_*.cpp found, no test targets created")
endif()
