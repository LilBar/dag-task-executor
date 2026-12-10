# Each examples/*.cpp file is a standalone demo program with its own main().
# The executable is named demo_<file name>, e.g. pipeline.cpp -> demo_pipeline.
# A source stem that already starts with demo_ is used as-is.

file(GLOB DAG_EXAMPLE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

foreach(example_source IN LISTS DAG_EXAMPLE_SOURCES)
    get_filename_component(example_target "${example_source}" NAME_WE)
    if(NOT example_target MATCHES "^demo_")
        set(example_target "demo_${example_target}")
    endif()
    add_executable(${example_target} "${example_source}")
    target_link_libraries(${example_target} PRIVATE dag::executor)
endforeach()
