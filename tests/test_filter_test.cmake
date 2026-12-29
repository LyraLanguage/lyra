# A test binary fails, naming the filter, when a filter leaves nothing to run
# (#363). Run by ctest with -DTEST_BINARY=<a Check test binary whose one TCase
# is "Core">.

# Run TEST_BINARY with `filter` (NAME=VALUE) set and ARGN as arguments.
function(run_filtered filter status_var output_var)
    execute_process(COMMAND ${CMAKE_COMMAND} -E env ${filter} ${TEST_BINARY} ${ARGN}
        RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(${status_var} "${status}" PARENT_SCOPE)
    set(${output_var} "${out}${err}" PARENT_SCOPE)
endfunction()

function(expect_nothing_ran filter named)
    run_filtered(${filter} status output ${ARGN})
    if(NOT status EQUAL 1 OR NOT output MATCHES "no tests ran: nothing matches ${named}")
        message(FATAL_ERROR "${filter} ${ARGN}: expected status 1 naming '${named}', "
            "got status ${status}:\n${output}")
    endif()
endfunction()

# Case names are case-sensitive, the slip in #363.
expect_nothing_ran(CK_RUN_CASE=core "CK_RUN_CASE=core")
expect_nothing_ran(CK_RUN_SUITE=NoSuchSuite "CK_RUN_SUITE=NoSuchSuite")
expect_nothing_ran(CK_INCLUDE_TAGS=no_such_tag "CK_INCLUDE_TAGS=no_such_tag")
expect_nothing_ran(CK_RUN_CASE=Core "--heavy with CK_RUN_CASE=Core" --heavy)

run_filtered(CK_RUN_CASE=Core status output)
if(NOT status EQUAL 0 OR output MATCHES "no tests ran")
    message(FATAL_ERROR "a filter that matches: got status ${status}:\n${output}")
endif()
