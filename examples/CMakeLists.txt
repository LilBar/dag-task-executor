# Each examples/*.cpp file is a standalone demo program with its own main().
# The executable is named demo_<file name>, e.g. pipeline.cpp -> demo_pipeline.

file(GLOB DAG_EXAMPLE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

foreach(example_source IN LISTS DAG_EXAMPLE_SOURCES)
    get_filename_component(example_name "${example_source}" NAME_WE)
    add_executable(demo_${example_name} "${example_source}")
    target_link_libraries(demo_${example_name} PRIVATE dag::executor)
endforeach()
