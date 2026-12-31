# Runs one example program and compares what it prints with its session.txt
# (README.md describes the format). Run by ctest, once per example, as
#   cmake -DLYRA=<path to lyra> -DEXAMPLE=<examples/NAME> -DWORK=<scratch dir>
#         -P run_session.cmake
# To accept a program's new output, run that with -DUPDATE=ON, which rewrites
# session.txt, and read the diff.

cmake_minimum_required(VERSION 3.21)

set(session "${EXAMPLE}/session.txt")
if(NOT EXISTS "${session}")
    message(FATAL_ERROR "${EXAMPLE} has a program but no session.txt (examples/README.md)")
endif()

# A fresh copy, so that a program may write files. Those are named *.data, and
# any that running the program by hand left in EXAMPLE stay out of the copy.
file(REMOVE_RECURSE "${WORK}")
file(COPY "${EXAMPLE}/" DESTINATION "${WORK}" PATTERN "*.data" EXCLUDE)

file(READ "${session}" expected)
file(STRINGS "${session}" commands REGEX "^\\$ ")
if(NOT commands)
    message(FATAL_ERROR "${session} has no command: a line starting with \"$ lyra \"")
endif()

set(actual "")
foreach(command IN LISTS commands)
    if(NOT command MATCHES "^\\$ lyra (.+)$")
        message(FATAL_ERROR "${session}: a command must start with \"$ lyra \", but got: ${command}")
    endif()
    separate_arguments(arguments UNIX_COMMAND "${CMAKE_MATCH_1}")
    execute_process(
        COMMAND "${LYRA}" ${arguments}
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE status
        OUTPUT_VARIABLE output
        ERROR_VARIABLE errors)
    if(NOT status STREQUAL "0" OR NOT errors STREQUAL "")
        message(FATAL_ERROR "${command}\nended with status ${status}. It printed:\n${output}\n"
            "and on stderr:\n${errors}")
    endif()
    # On Windows, print ends lines with CRLF (#385).
    string(REPLACE "\r\n" "\n" output "${output}")
    string(APPEND actual "${command}\n${output}")
endforeach()

if(UPDATE)
    # Not file(WRITE), which ends lines with CRLF on Windows. This one adds
    # a newline at the end.
    string(REGEX REPLACE "\n$" "" actual "${actual}")
    file(CONFIGURE OUTPUT "${session}" CONTENT "@actual@" @ONLY NEWLINE_STYLE LF)
elseif(NOT actual STREQUAL expected)
    # NOTICE prints text as it is; FATAL_ERROR squeezes spaces.
    message(NOTICE "---- expected ----\n${expected}---- actual ----\n${actual}----")
    message(FATAL_ERROR "The output differs from ${session}.")
endif()
