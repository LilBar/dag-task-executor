# Each benchmarks/bench_*.cpp file is a standalone program with its own main().
# Benchmarks are built but never run by CTest: run them manually,
# preferably from the release preset.

file(GLOB DAG_BENCH_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/bench_*.cpp")

foreach(bench_source IN LISTS DAG_BENCH_SOURCES)
    get_filename_component(bench_name "${bench_source}" NAME_WE)
    add_executable(${bench_name} "${bench_source}")
    target_link_libraries(${bench_name} PRIVATE dag::executor)
endforeach()
