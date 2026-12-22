# libFuzzer targets (README.md), added by the top-level CMakeLists.txt only
# with -DLYRA_FUZZ=ON. Each fuzz_<name>.c becomes an executable fuzz_<name>.
file(GLOB FUZZ_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fuzz_*.c")
foreach(FUZZ_SRC ${FUZZ_SOURCES})
    get_filename_component(FUZZ_NAME ${FUZZ_SRC} NAME_WE)
    add_executable(${FUZZ_NAME} ${FUZZ_SRC})
    target_link_libraries(${FUZZ_NAME} PRIVATE lyra_core)
    target_link_options(${FUZZ_NAME} PRIVATE -fsanitize=fuzzer)
endforeach()
