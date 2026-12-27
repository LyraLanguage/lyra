# Each way utstring, utarray and uthash can fail to allocate must say so on
# stderr and abort (#394). Run by ctest as
#   cmake -DPROBE=<path to oom_probe> -P oom_test.cmake

set(failures 0)

function(expect which message)
    execute_process(
        COMMAND "${PROBE}" ${which}
        TIMEOUT 30
        RESULT_VARIABLE status
        ERROR_VARIABLE err)
    set(ok TRUE)
    # What abort() looks like: a signal on POSIX, status 3 on Windows (the
    # probe turns off the fail-fast Windows would otherwise add).
    if(NOT status MATCHES "^(Subprocess aborted|3)$")
        set(ok FALSE)
        message("  status [${status}], expected an abort")
    endif()
    string(FIND "${err}" "lyra: out of memory ${message}" pos)
    if(pos EQUAL -1)
        set(ok FALSE)
        message("  stderr [${err}] lacks [lyra: out of memory ${message}]")
    endif()
    if(ok)
        message("ok: ${which}")
    else()
        message("FAIL: ${which}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

expect(string-new "growing a string")
expect(string-grow "growing a string")
expect(string-printf "growing a string")
expect(array-new "growing an array")
expect(array-grow "growing an array")
expect(hash-new "growing a hash table")

if(failures GREATER 0)
    message(FATAL_ERROR "${failures} out-of-memory case(s) failed")
endif()
