# The collector reports a GC bug on stderr and ends the process at once, on
# Windows too (#411). Run by ctest as
#   cmake -DPROBE=<path to gc_bug_probe> -P gc_bug_test.cmake

set(failures 0)

function(expect which message)
    execute_process(
        COMMAND "${PROBE}" ${which}
        TIMEOUT 30
        RESULT_VARIABLE status
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(out MATCHES "^not checked in this build")
        message("skipped: ${which}")
        return()
    endif()
    # What abort() looks like: a signal on POSIX; on Windows status 3, or
    # 0xC0000409 (fail fast) where error reporting is on
    string(FIND "${err}" "lyra: GC bug: ${message}" pos)
    if(status MATCHES "^(Subprocess aborted|3|-1073740791|0xc0000409|Exit code 0xc0000409.*)$" AND NOT pos EQUAL -1)
        message("ok: ${which}")
    else()
        message("FAIL: ${which}: status [${status}], stderr [${err}], expected an abort and [${message}]")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

expect(marked "freed object")
expect(written "freed object")
expect(cons "a list cell")

if(failures GREATER 0)
    message(FATAL_ERROR "${failures} GC bug case(s) failed")
endif()
