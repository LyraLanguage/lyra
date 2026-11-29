# Process-level tests of the lyra executable: argument splitting, real argv
# contents, (exit) statuses, and panic statuses. Run by ctest as
#   cmake -DLYRA=<path to lyra> -DWORK=<scratch dir> -P cli_process_test.cmake
# The unit-level argument tests live in tests/test_cli.c.

file(MAKE_DIRECTORY "${WORK}")
set(failures 0)

# run(<name> EXPECT_STATUS n [EXPECT_OUT text] [EXPECT_ERR_CONTAINS text]
#     [STDIN text] ARGS ...)
# Runs lyra with ARGS in ${WORK}. Output is compared after stripping trailing
# whitespace (CRLF on Windows).
function(run name)
    cmake_parse_arguments(R "" "EXPECT_STATUS;EXPECT_OUT;EXPECT_ERR_CONTAINS;STDIN" "ARGS" ${ARGN})
    set(input_args)
    if(DEFINED R_STDIN)
        file(WRITE "${WORK}/stdin.txt" "${R_STDIN}")
        set(input_args INPUT_FILE "${WORK}/stdin.txt")
    endif()
    execute_process(
        COMMAND "${LYRA}" ${R_ARGS}
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE status
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        ${input_args})
    string(STRIP "${out}" out)
    set(ok TRUE)
    if(NOT status EQUAL R_EXPECT_STATUS)
        set(ok FALSE)
        message("  status ${status}, expected ${R_EXPECT_STATUS}")
    endif()
    if(DEFINED R_EXPECT_OUT AND NOT out STREQUAL R_EXPECT_OUT)
        set(ok FALSE)
        message("  stdout [${out}], expected [${R_EXPECT_OUT}]")
    endif()
    if(DEFINED R_EXPECT_ERR_CONTAINS)
        string(FIND "${err}" "${R_EXPECT_ERR_CONTAINS}" pos)
        if(pos EQUAL -1)
            set(ok FALSE)
            message("  stderr [${err}] lacks [${R_EXPECT_ERR_CONTAINS}]")
        endif()
    endif()
    if(ok)
        message("ok: ${name}")
    else()
        message("FAIL: ${name}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

# ---- (exit) ----
run("exit with no argument is status 0" EXPECT_STATUS 0 EXPECT_OUT "" ARGS -c "(exit)")
run("exit with a code" EXPECT_STATUS 7 EXPECT_OUT "" ARGS -c "(exit 7)")
run("exit stops evaluation, keeps earlier output" EXPECT_STATUS 3 EXPECT_OUT "a"
    ARGS -c "(begin (write \"a\") (exit 3) (write \"b\"))")
run("exit ends a file's run" EXPECT_STATUS 4 EXPECT_OUT "x" ARGS -c "(begin (write \"x\") (exit 4))")
run("exit with a non-int panics" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "exit expects an int exit code, but got \"1\""
    ARGS -c "(exit \"1\")")

# ---- panics keep their statuses ----
run("panic exits 1" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "panic: boom" ARGS -c "(panic \"boom\")")
run("panic-with-status exits with its status" EXPECT_STATUS 3 EXPECT_ERR_CONTAINS "panic: bad"
    ARGS -c "(panic-with-status 3 \"bad\")")

# ---- command-line-args ----
run("-c: index 0 is -c" EXPECT_STATUS 0 EXPECT_OUT "(\"-c\")" ARGS -c "(command-line-args)")
run("-c: program args follow, flags included" EXPECT_STATUS 0 EXPECT_OUT "(\"-c\" \"x\" \"-h\" \"--\")"
    ARGS -c "(command-line-args)" x -h --)

file(WRITE "${WORK}/script.lyra" "(command-line-args)\n")
run("file: path then args" EXPECT_STATUS 0 EXPECT_OUT "(\"script.lyra\" \"a\" \"b c\")"
    ARGS script.lyra a "b c")
run("file: flags after the file belong to the program" EXPECT_STATUS 0
    EXPECT_OUT "(\"script.lyra\" \"-c\" \"-h\")" ARGS script.lyra -c -h)

file(WRITE "${WORK}/-weird.lyra" "(command-line-args)\n")
run("-- allows a file starting with a dash" EXPECT_STATUS 0 EXPECT_OUT "(\"-weird.lyra\" \"a\")"
    ARGS -- -weird.lyra a)
run("a dashed file without -- is an unknown option" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "unknown option"
    ARGS -weird.lyra)
run("-c without code is an error" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "-c requires code" ARGS -c)

run("REPL: command-line-args is the empty string" EXPECT_STATUS 0 EXPECT_OUT "(\"\")"
    STDIN "(command-line-args)\n")
run("REPL: exit ends the session with its status" EXPECT_STATUS 5 STDIN "(exit 5)\n(write \"unreachable\")\n")

# Non-ASCII arguments reach the program as UTF-8 (count is in bytes).
file(WRITE "${WORK}/utf8.lyra" "(count (car (cdr (command-line-args))))\n")
run("file args are UTF-8" EXPECT_STATUS 0 EXPECT_OUT "6" ARGS utf8.lyra "héllo")
run("-c code is UTF-8" EXPECT_STATUS 0 EXPECT_OUT "6" ARGS -c "(count \"héllo\")")

# ---- source is read with its length, not as a C string (#75) ----
run("-c: a trailing comment is not a parse error" EXPECT_STATUS 0 EXPECT_OUT "3" ARGS -c "(+ 1 2) ; done")
file(WRITE "${WORK}/comment.lyra" "(+ 1 2)\n; trailing comment")
run("file: a trailing comment is not a parse error" EXPECT_STATUS 0 EXPECT_OUT "3" ARGS comment.lyra)
# CMake strings can't hold a NUL, so lyra writes the file itself (\0 escape).
run("write a source file containing a NUL" EXPECT_STATUS 0
    ARGS -c "(write-file \"nul.lyra\" \"(write \\\"a\\\")\\n(write \\\"b\\\") \\0 (write \\\"c\\\")\")")
run("file: a NUL in source is a syntax error with its position" EXPECT_STATUS 1 EXPECT_OUT "ab"
    EXPECT_ERR_CONTAINS "Syntax error: NUL byte in source (line 2, column 13)" ARGS nul.lyra)

if(failures GREATER 0)
    message(FATAL_ERROR "${failures} CLI process test(s) failed")
endif()
