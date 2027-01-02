cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR
        "In-source builds are not allowed. Remove CMakeCache.txt and CMakeFiles/ "
        "from the repo root, then configure into a separate directory instead, e.g.:\n"
        "  cmake -S . -B build")
endif()

# The vcpkg toolchain file, which must be set before project() to take effect.
include(cmake/worktree_vcpkg.cmake)
lyra_vcpkg_before_project()

# CXX is enabled only so the lyra executable can be linked by the C++ driver
# (see LINKER_LANGUAGE below); every Lyra source file is still C.
project(lyra C CXX)
lyra_vcpkg_after_project()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra)
endif()

# GC stress mode: collect before every allocation, so a GC object some C code
# forgot to root is freed (and poisoned) right away. Very slow; meant for a
# separate build directory, e.g. cmake -S . -B build-stress -DLYRA_GC_STRESS=ON
option(LYRA_GC_STRESS "Collect garbage before every allocation (slow; finds missing GC roots)" OFF)
if(LYRA_GC_STRESS)
    add_compile_definitions(LYRA_GC_STRESS)
    # Check's per-test timeouts (4 s by default) are sized for normal builds
    # and are enforced only where Check forks (not on Windows); scale them
    # for the test binaries, set on each ctest entry below.
    set(LYRA_TEST_ENV CK_TIMEOUT_MULTIPLIER=20)
endif()

# Sanitizers (GCC/Clang only): a comma-separated list of `undefined` (UBSan)
# and `address` (ASan, with LeakSanitizer), e.g.
#   cmake -S . -B build-san -DLYRA_SANITIZE=undefined,address
# Under ctest every finding fails the test that hit it: ASan always stops,
# and UBSan stops through halt_on_error=1 in the UBSAN_OPTIONS set on each
# ctest entry below. That, rather than -fno-sanitize-recover, because UBSan's
# non-recovering checks abort even on a report its suppression file matches.
# Run a binary by hand with UBSAN_OPTIONS=halt_on_error=1 for the same effect.
# A sanitizer that stops exits with LYRA_SANITIZER_EXIT, not its default 1,
# which is also Lyra's panic status: cli_process_test expects 1 from many
# cases, and would otherwise take a report for an ordinary panic. (It also
# fails any case whose stderr holds a report.)
# Suppressions, each with its reason, are in tests/sanitizers/.
set(LYRA_SANITIZE "" CACHE STRING "Sanitizers to build with: undefined, address, or both, comma-separated (GCC/Clang)")
if(LYRA_SANITIZE)
    if(MSVC)
        message(FATAL_ERROR "LYRA_SANITIZE is for GCC and Clang (Linux); this is MSVC. "
            "On Windows, run it in WSL: python .claude/bin/check.py --linux --sanitize ...")
    endif()
    string(REPLACE "," ";" LYRA_SANITIZE_LIST "${LYRA_SANITIZE}")
    foreach(SAN ${LYRA_SANITIZE_LIST})
        if(NOT SAN MATCHES "^(undefined|address)$")
            message(FATAL_ERROR "LYRA_SANITIZE: unknown sanitizer '${SAN}' (expected undefined, address)")
        endif()
    endforeach()
    list(JOIN LYRA_SANITIZE_LIST "," LYRA_SANITIZE_FLAGS)
    set(LYRA_SANITIZER_EXIT 99)  # no test expects it
    set(SAN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/sanitizers")
    add_compile_options(-fsanitize=${LYRA_SANITIZE_FLAGS} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${LYRA_SANITIZE_FLAGS})
    # Instrumented code runs a few times slower, and more so under ASan's
    # use-after-return detection in deep recursion; scale Check's timeouts as
    # for GC stress (which sets its own, larger multiplier above).
    if(NOT LYRA_GC_STRESS)
        list(APPEND LYRA_TEST_ENV CK_TIMEOUT_MULTIPLIER=10)
    endif()
    if("undefined" IN_LIST LYRA_SANITIZE_LIST)
        list(APPEND LYRA_TEST_ENV
            "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1:exitcode=${LYRA_SANITIZER_EXIT}:suppressions=${SAN_DIR}/ubsan.supp")
    endif()
    if("address" IN_LIST LYRA_SANITIZE_LIST)
        list(APPEND LYRA_TEST_ENV
            "ASAN_OPTIONS=detect_leaks=1:detect_stack_use_after_return=1:strict_string_checks=1:exitcode=${LYRA_SANITIZER_EXIT}"
            "LSAN_OPTIONS=suppressions=${SAN_DIR}/lsan.supp:print_suppressions=0:exitcode=${LYRA_SANITIZER_EXIT}")
    endif()
endif()

find_path(UTHASH_INCLUDE_DIR NAMES uthash.h REQUIRED)
find_package(Threads REQUIRED)
find_package(replxx CONFIG REQUIRED)
find_package(check CONFIG REQUIRED)
set(CHECK_LIBRARY $<IF:$<TARGET_EXISTS:Check::check>,Check::check,Check::checkShared>)

# GC measurement instrumentation (src/gc/gc_stats.h, bench/gc/). Off by default.
option(LYRA_GC_STATS "Build with GC measurement instrumentation" OFF)
if(LYRA_GC_STATS)
    add_compile_definitions(LYRA_GC_STATS)
endif()

# One malloc per GC object instead of cells in blocks (src/gc/heap.h), for tools
# that watch malloc: valgrind, or ASan's "allocated here, freed here" stacks.
option(LYRA_GC_MALLOC "Give every GC object its own malloc (slow; for memory checkers)" OFF)
if(LYRA_GC_MALLOC)
    add_compile_definitions(LYRA_GC_MALLOC)
endif()

# libFuzzer targets (fuzz/README.md): clang only, in a build directory of
# their own. Instruments every target, lyra_core included, with ASan, UBSan
# and coverage, so this must precede add_library(lyra_core).
option(LYRA_FUZZ "Build the libFuzzer targets in fuzz/ (clang only)" OFF)
if(LYRA_FUZZ)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang" OR MSVC)
        message(FATAL_ERROR "LYRA_FUZZ needs clang (configure with -DCMAKE_C_COMPILER=clang "
                            "-DCMAKE_CXX_COMPILER=clang++); fuzz/run.sh does this")
    endif()
    # A fuzz build is already an ASan+UBSan build, with UBSan non-recovering
    # so libFuzzer sees every report as a crash; LYRA_SANITIZE's recoverable
    # UBSan (for its suppression file) would only conflict with that.
    if(LYRA_SANITIZE)
        message(FATAL_ERROR "LYRA_FUZZ already builds with ASan and UBSan; "
                            "leave LYRA_SANITIZE empty in a fuzz build directory")
    endif()
    set(LYRA_FUZZ_SANITIZERS -fsanitize=address,undefined -fno-sanitize-recover=undefined)
    add_compile_options(-fsanitize=fuzzer-no-link ${LYRA_FUZZ_SANITIZERS} -fno-omit-frame-pointer)
    add_link_options(${LYRA_FUZZ_SANITIZERS})
endif()

file(GLOB_RECURSE LYRA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
list(REMOVE_ITEM LYRA_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/cli/main.c")

# Core interpreter, shared by the CLI executable and the test binaries.
add_library(lyra_core STATIC ${LYRA_SOURCES})
target_include_directories(lyra_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src" ${UTHASH_INCLUDE_DIR})
# panic/oom.h goes in front of every file that builds against the core, so
# utstring, utarray and uthash can't be included without its out-of-memory
# hooks (#394).
set(LYRA_OOM_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/src/panic/oom.h")
if(MSVC)
    target_compile_options(lyra_core PUBLIC "/FI${LYRA_OOM_HEADER}")
else()
    target_compile_options(lyra_core PUBLIC "SHELL:-include \"${LYRA_OOM_HEADER}\"")
endif()

add_executable(lyra src/cli/main.c)
# The same program, except that piped input goes on after an error, as the
# prompt does, which can't be tested on Windows otherwise. For tests that need
# several errors in one session.
add_executable(lyra_keeps_going src/cli/main.c)
target_compile_definitions(lyra_keeps_going PRIVATE LYRA_REPL_KEEPS_GOING)
foreach(PROGRAM lyra lyra_keeps_going)
    target_link_libraries(${PROGRAM} PRIVATE lyra_core replxx::replxx)
    # replxx is a C++ library and vcpkg builds it static, but its exported target
    # doesn't declare a dependency on the C++ standard library. Linking with the
    # C++ driver pulls that in (libstdc++/libc++ on Linux/macOS; a no-op on MSVC).
    set_target_properties(${PROGRAM} PROPERTIES LINKER_LANGUAGE CXX)
    if(MSVC)
        # MSVC executables default to a 1 MiB main-thread stack, Linux to 8 MiB.
        # Match Linux so ordinary non-tail recursion (foldr over 10k elements, ...)
        # works on both. Only the CLI gets it: the unit tests size their deep inputs
        # from the real stack (depth_to_exhaust_stack), so an 8x stack would make
        # them ~8x slower for no extra coverage. The stack guard reads the real size
        # at run time (src/platform/platform_stack.c); cli_process_test covers it on this exe.
        target_link_options(${PROGRAM} PRIVATE /STACK:8388608)
    endif()
endforeach()

if(WIN32)
    # BCryptGenRandom, for the per-process hash key (src/platform/platform_random.c)
    target_link_libraries(lyra_core PUBLIC bcrypt)
else()
    target_link_libraries(lyra_core PUBLIC m)
endif()

# Allocation/time benchmark (bench/bench.c); built but not run by the tests.
file(GLOB BENCH_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/bench/*.c")
add_executable(lyra_bench ${BENCH_SOURCES})
target_link_libraries(lyra_bench PRIVATE lyra_core)
if(WIN32)
    target_link_libraries(lyra_bench PRIVATE psapi)
endif()

enable_testing()

# GC bugs the collector detects (gc_abort in src/gc/heap.h) must end the
# process at once. Not a Check binary, since each case ends the process. Not
# for ASan, which reports first, or LYRA_GC_MALLOC, which can't detect them.
if(NOT LYRA_GC_MALLOC AND NOT LYRA_SANITIZE MATCHES "address")
    add_executable(gc_bug_probe tests/gc/gc_bug_probe.c)
    target_link_libraries(gc_bug_probe PRIVATE lyra_core)
    add_test(NAME gc_bug_test
        COMMAND ${CMAKE_COMMAND} -DPROBE=$<TARGET_FILE:gc_bug_probe>
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/gc/gc_bug_test.cmake)
    if(LYRA_TEST_ENV)
        set_tests_properties(gc_bug_test PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
    endif()
endif()

# Register the heavy test tier too (ctest -L heavy). See README.md "Tests".
option(LYRA_HEAVY_TESTS "Also register the heavy (slow stress) test tier, label 'heavy'" OFF)
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.c")
foreach(TEST_SRC ${TEST_SOURCES})
    get_filename_component(TEST_NAME ${TEST_SRC} NAME_WE)
    add_executable(${TEST_NAME} ${TEST_SRC})
    # A runner of its own would pass a filter that matches nothing.
    file(READ ${TEST_SRC} TEST_TEXT)
    if(TEST_TEXT MATCHES "srunner_run")
        message(FATAL_ERROR "${TEST_SRC}: run the suite with run_test_tier "
            "(tests/test_support.h), not Check's srunner_run*")
    endif()
    target_link_libraries(${TEST_NAME} PRIVATE lyra_core ${CHECK_LIBRARY})
    if(LYRA_SANITIZE)
        # Instrumented frames are bigger: tests scale their stack budgets
        # (TEST_STACK_BUDGET in tests/test_support.h).
        target_compile_definitions(${TEST_NAME} PRIVATE LYRA_SANITIZE_BUILD)
    endif()
    add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME})
    if(LYRA_TEST_ENV)
        set_tests_properties(${TEST_NAME} PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
    endif()
    # The console code page belongs to the console, not the process: every
    # `lyra` process switches it to UTF-8 and back (src/main.c), so this test
    # races any concurrently running test that spawns lyra. RUN_SERIAL keeps
    # it from running alongside any other test under ctest --parallel.
    if(TEST_NAME STREQUAL "test_platform_console")
        set_tests_properties(${TEST_NAME} PROPERTIES RUN_SERIAL TRUE)
    endif()
    # If the expansion depth limit (#370) breaks, this test's memory grows
    # until it is stopped, and Check's own timeouts don't work on Windows.
    if(TEST_NAME STREQUAL "test_eager_expansion")
        # As for `lyra`: the limit must come before the stack runs out
        if(MSVC)
            target_link_options(${TEST_NAME} PRIVATE /STACK:8388608)
        endif()
        if(LYRA_GC_STRESS OR LYRA_SANITIZE)
            set_tests_properties(${TEST_NAME} PROPERTIES TIMEOUT 1200)
        else()
            set_tests_properties(${TEST_NAME} PROPERTIES TIMEOUT 120)
        endif()
    endif()
    # Heavy tier (tests/test_support.h): a test whose source uses
    # TEST_TIER_HEAVY also gets a `<name>_heavy` entry running its heavy
    # TCases, labelled `heavy`. Off by default so plain `ctest` stays fast;
    # CI turns it on and runs both tiers.
    if(LYRA_HEAVY_TESTS)
        string(FIND "${TEST_TEXT}" "TEST_TIER_HEAVY" HEAVY_POS)
        if(NOT HEAVY_POS EQUAL -1)
            add_test(NAME ${TEST_NAME}_heavy COMMAND ${TEST_NAME} --heavy)
            set_tests_properties(${TEST_NAME}_heavy PROPERTIES LABELS heavy)
            if(LYRA_TEST_ENV)
                set_tests_properties(${TEST_NAME}_heavy PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
            endif()
        endif()
    endif()
endforeach()

# A test filter that matches nothing fails, in the runner the test binaries
# share (run_test_tier, tests/test_support.h); test_list stands for them all.
add_test(NAME test_filter_test
    COMMAND ${CMAKE_COMMAND} -DTEST_BINARY=$<TARGET_FILE:test_list>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_filter_test.cmake)
if(LYRA_TEST_ENV)
    set_tests_properties(test_filter_test PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
endif()

# Process-level CLI tests: run the real lyra executable (see the script).
add_test(NAME cli_process_test
    COMMAND ${CMAKE_COMMAND} -DLYRA=$<TARGET_FILE:lyra> -DWORK=${CMAKE_BINARY_DIR}/cli_process_test
            -DLYRA_KEEPS_GOING=$<TARGET_FILE:lyra_keeps_going>
            -DGC_STRESS=${LYRA_GC_STRESS}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_process_test.cmake)
if(LYRA_TEST_ENV)
    set_tests_properties(cli_process_test PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
endif()

# The programs cli_process_test runs, as one target of the same name, so that
# check.py --quick can build just the tests it selected.
add_custom_target(cli_process_test)
add_dependencies(cli_process_test lyra lyra_keeps_going)

# Finding the main checkout's vcpkg and reusing its libraries in a worktree.
add_test(NAME worktree_vcpkg_test
    COMMAND ${CMAKE_COMMAND} -DWORK=${CMAKE_BINARY_DIR}/worktree_vcpkg_test
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/worktree_vcpkg_test.cmake)

# The exact text of every error (see the script).
add_test(NAME errors_test
    COMMAND ${CMAKE_COMMAND} -DLYRA=$<TARGET_FILE:lyra> -DWORK=${CMAKE_BINARY_DIR}/errors_test
            -DLYRA_KEEPS_GOING=$<TARGET_FILE:lyra_keeps_going>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/errors/errors_test.cmake)
if(LYRA_TEST_ENV)
    set_tests_properties(errors_test PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
endif()

# The REPL as another program sees it: through a live pipe, and at a real prompt
# through a pseudo-terminal, which Python has on Unix only.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    set(REPL_TESTS piped_input_test)
    if(UNIX)
        list(APPEND REPL_TESTS repl_prompt_test)
    endif()
    foreach(TEST_NAME ${REPL_TESTS})
        add_test(NAME ${TEST_NAME}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/${TEST_NAME}.py $<TARGET_FILE:lyra>)
        if(LYRA_TEST_ENV)
            set_tests_properties(${TEST_NAME} PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
        endif()
    endforeach()
endif()

# The example programs: each directory in examples/ that holds a .lyra file is
# a test, which compares what the program prints with its session.txt
# (examples/README.md).
file(GLOB EXAMPLE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/examples/*/*.lyra")
set(EXAMPLE_DIRS)
foreach(EXAMPLE_SRC ${EXAMPLE_SOURCES})
    get_filename_component(EXAMPLE_DIR ${EXAMPLE_SRC} DIRECTORY)
    list(APPEND EXAMPLE_DIRS ${EXAMPLE_DIR})
endforeach()
list(REMOVE_DUPLICATES EXAMPLE_DIRS)
foreach(EXAMPLE_DIR ${EXAMPLE_DIRS})
    get_filename_component(EXAMPLE_NAME ${EXAMPLE_DIR} NAME)
    add_test(NAME example_${EXAMPLE_NAME}
        COMMAND ${CMAKE_COMMAND} -DLYRA=$<TARGET_FILE:lyra> -DEXAMPLE=${EXAMPLE_DIR}
                -DWORK=${CMAKE_BINARY_DIR}/examples/${EXAMPLE_NAME}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/examples/run_session.cmake)
    if(LYRA_TEST_ENV)
        set_tests_properties(example_${EXAMPLE_NAME} PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
    endif()
endforeach()

# Running out of memory inside utstring, utarray and uthash (#394): a probe
# that makes each one's allocation fail (see the script). Not a Check binary,
# since each case ends the process.
add_executable(oom_probe tests/oom/oom_probe.c)
target_link_libraries(oom_probe PRIVATE lyra_core)
add_test(NAME oom_test
    COMMAND ${CMAKE_COMMAND} -DPROBE=$<TARGET_FILE:oom_probe>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/oom/oom_test.cmake)
if(LYRA_TEST_ENV)
    set_tests_properties(oom_test PROPERTIES ENVIRONMENT "${LYRA_TEST_ENV}")
endif()

if(LYRA_FUZZ)
    add_subdirectory(fuzz)
endif()
