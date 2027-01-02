# The exact text of every error, in one file (#443): expected.txt, so that a
# change of wording or format shows up in review. Run by ctest as
#   cmake -DLYRA=<path to lyra> -DLYRA_KEEPS_GOING=<path to lyra_keeps_going>
#         -DWORK=<scratch dir> -P errors_test.cmake
#
# Each *.lyra here is piped into the REPL, in the build that goes on after an
# error (CMakeLists.txt), so one file holds many. Each files/*.lyra is run as a
# program of its own, for errors that need a file. A new error gets a line at
# the end of the file it belongs to. After a change, look at the difference
# between expected.txt and the file the failure names, and copy that over
# expected.txt.

set(HERE "${CMAKE_CURRENT_LIST_DIR}")
set(actual "")

# Append what lyra wrote to stderr, under a heading.
function(record title)
    cmake_parse_arguments(R "" "STDIN" "ARGS" ${ARGN})
    set(program "${LYRA}")
    set(input_args)
    if(DEFINED R_STDIN)
        set(program "${LYRA_KEEPS_GOING}")
        set(input_args INPUT_FILE "${HERE}/${R_STDIN}")
    endif()
    execute_process(COMMAND "${program}" ${R_ARGS} WORKING_DIRECTORY "${HERE}/files"
                    RESULT_VARIABLE status OUTPUT_QUIET ERROR_VARIABLE err ENCODING UTF-8 ${input_args})
    string(REPLACE "\r\n" "\n" err "${err}")
    set(actual "${actual}==== ${title} (exit status ${status})\n${err}\n" PARENT_SCOPE)
endfunction()

record("lyra -c \"(car 5)\"" ARGS -c "(car 5)")
file(GLOB piped RELATIVE "${HERE}" "${HERE}/*.lyra")
foreach(name IN LISTS piped)
    record("lyra_keeps_going < ${name}" STDIN "${name}")
endforeach()
file(GLOB programs RELATIVE "${HERE}/files" "${HERE}/files/*.lyra")
foreach(name IN LISTS programs)
    record("lyra ${name}" ARGS "${name}")
endforeach()

file(READ "${HERE}/expected.txt" expected)
if(NOT actual STREQUAL expected)
    file(MAKE_DIRECTORY "${WORK}")
    file(WRITE "${WORK}/actual.txt" "${actual}")
    execute_process(COMMAND git --no-pager diff --no-index "${HERE}/expected.txt" "${WORK}/actual.txt")
    message(FATAL_ERROR "The errors' texts differ from tests/errors/expected.txt. "
                        "The new ones are in ${WORK}/actual.txt")
endif()
