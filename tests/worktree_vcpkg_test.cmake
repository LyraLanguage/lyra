# cmake/worktree_vcpkg.cmake on made-up directories: which checkouts count as
# worktrees, and that installed libraries are reused only under the same key.
#   cmake -DWORK=<scratch dir> -P tests/worktree_vcpkg_test.cmake

cmake_minimum_required(VERSION 3.21)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/worktree_vcpkg.cmake")
file(REMOVE_RECURSE "${WORK}")

function(expect what actual wanted)
    if(NOT actual STREQUAL wanted)
        message(FATAL_ERROR "${what}: got '${actual}', wanted '${wanted}'")
    endif()
endfunction()

# Worktrees
set(main "${WORK}/main")
file(WRITE "${main}/.git/worktrees/a/commondir" "../..\n")
file(WRITE "${WORK}/absolute/.git" "gitdir: ${main}/.git/worktrees/a\n")
file(WRITE "${WORK}/relative/.git" "gitdir: ../main/.git/worktrees/a\n")
file(WRITE "${main}/.git/modules/sub/HEAD" "")
file(WRITE "${WORK}/submodule/.git" "gitdir: ${main}/.git/modules/sub\n")
file(MAKE_DIRECTORY "${WORK}/download")

foreach(tree absolute relative)
    lyra_common_git_dir("${WORK}/${tree}" got)
    expect("${tree} gitdir" "${got}" "${main}/.git")
endforeach()
foreach(tree main submodule download)
    lyra_common_git_dir("${WORK}/${tree}" got)
    expect("${tree} is no worktree" "${got}" "")
endforeach()

# Keys
file(WRITE "${WORK}/one.json" "{\"dependencies\": [\"a\"]}")
file(WRITE "${WORK}/two.json" "{\"dependencies\": [\"a\", \"b\"]}")
lyra_vcpkg_key("${WORK}/one.json" commit1 one)
lyra_vcpkg_key("${WORK}/one.json" commit1 again)
lyra_vcpkg_key("${WORK}/two.json" commit1 two)
lyra_vcpkg_key("${WORK}/one.json" commit2 newer)
expect("same inputs, same key" "${again}" "${one}")
if(two STREQUAL one OR newer STREQUAL one)
    message(FATAL_ERROR "the key ignores vcpkg.json or the vcpkg commit")
endif()

# Reuse
set(cache "${WORK}/cache")
lyra_vcpkg_restore(${one} "${WORK}/first" "${cache}" got)
expect("empty cache" "${got}" FALSE)
file(WRITE "${WORK}/first/lib/one.lib" "1")
lyra_vcpkg_save(${one} "${WORK}/first" "${cache}")

lyra_vcpkg_restore(${one} "${WORK}/second" "${cache}" got)
expect("same key" "${got}" TRUE)
file(READ "${WORK}/second/lib/one.lib" got)
expect("copied library" "${got}" "1")

# vcpkg.json changed under an existing build: install, and forget the old key
lyra_vcpkg_restore(${two} "${WORK}/second" "${cache}" got)
expect("other key" "${got}" FALSE)
if(EXISTS "${WORK}/second/${LYRA_VCPKG_STAMP}")
    message(FATAL_ERROR "a stale key survived the mismatch")
endif()
file(REMOVE "${WORK}/second/lib/one.lib")
file(WRITE "${WORK}/second/lib/two.lib" "2")
lyra_vcpkg_save(${two} "${WORK}/second" "${cache}")

# and back: what the build holds is replaced, not merged
lyra_vcpkg_restore(${one} "${WORK}/second" "${cache}" got)
expect("cached key" "${got}" TRUE)
if(EXISTS "${WORK}/second/lib/two.lib" OR NOT EXISTS "${WORK}/second/lib/one.lib")
    message(FATAL_ERROR "restoring left libraries of another key")
endif()

file(GLOB partial "${cache}/*.partial-*")
expect("no partial copies left" "${partial}" "")
