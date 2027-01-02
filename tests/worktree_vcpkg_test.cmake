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
# Only a finished build directory has a key, so that a copy that stops halfway
# can't pass for one.
if(EXISTS "${cache}/${one}/${LYRA_VCPKG_STAMP}")
    message(FATAL_ERROR "the cache entry holds a key")
endif()

# A cache that can't be written doesn't fail the configure.
file(WRITE "${WORK}/not-a-directory" "")
file(WRITE "${WORK}/uncached/lib/one.lib" "1")
lyra_vcpkg_save(${one} "${WORK}/uncached" "${WORK}/not-a-directory")
file(READ "${WORK}/uncached/${LYRA_VCPKG_STAMP}" got)
expect("key without a cache" "${got}" "${one}")

lyra_vcpkg_restore(${one} "${WORK}/second" "${cache}" got)
expect("same key" "${got}" TRUE)
file(READ "${WORK}/second/lib/one.lib" got)
expect("copied library" "${got}" "1")

# vcpkg.json changed under an existing build: install
lyra_vcpkg_restore(${two} "${WORK}/second" "${cache}" got)
expect("other key" "${got}" FALSE)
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

# Configure runs on a made-up project and toolchain, in a worktree of `main`.
# Reuse is for x64 Windows only.
find_program(GIT git)
if(NOT GIT OR NOT CMAKE_HOST_WIN32 OR NOT "$ENV{PROCESSOR_ARCHITECTURE}" STREQUAL "AMD64")
    return()
endif()

set(vcpkg "${main}/external/vcpkg")
file(WRITE "${vcpkg}/scripts/buildsystems/vcpkg.cmake" [=[
include(CMakeDependentOption)
set(VCPKG_TARGET_TRIPLET x64-windows CACHE STRING "")
set(VCPKG_INSTALLED_DIR "${CMAKE_BINARY_DIR}/vcpkg_installed" CACHE PATH "")
cmake_dependent_option(VCPKG_MANIFEST_INSTALL "" ON "TRUE" OFF)
if(VCPKG_MANIFEST_INSTALL)
    file(WRITE "${CMAKE_BINARY_DIR}/installed-now" "")
    file(READ "${CMAKE_SOURCE_DIR}/vcpkg.json" manifest)
    file(WRITE "${VCPKG_INSTALLED_DIR}/lib/a.lib" "${manifest}")
    if(manifest MATCHES "broken")
        message(FATAL_ERROR "the install fails halfway")
    endif()
endif()
]=])
foreach(args "init;-q" "add;." "-c;user.name=t;-c;user.email=t@t;commit;-qm;t")
    execute_process(COMMAND "${GIT}" -C "${vcpkg}" ${args} COMMAND_ERROR_IS_FATAL ANY)
endforeach()

set(tree "${WORK}/absolute")
file(WRITE "${tree}/vcpkg.json" "{}")
file(WRITE "${tree}/CMakeLists.txt" "
cmake_minimum_required(VERSION 3.21)
include([=[${CMAKE_CURRENT_LIST_DIR}/../cmake/worktree_vcpkg.cmake]=])
lyra_vcpkg_before_project()
project(fake NONE)
lyra_vcpkg_after_project()
")

# Configures `build`, and checks whether vcpkg's install step ran.
function(configure what build cache installs)
    file(REMOVE "${WORK}/${build}/installed-now")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "LYRA_VCPKG_CACHE=${cache}"
            "${CMAKE_COMMAND}" -S "${tree}" -B "${WORK}/${build}"
        OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
    set(ran FALSE)
    if(EXISTS "${WORK}/${build}/installed-now")
        set(ran TRUE)
    endif()
    expect("${what}: install ran" "${ran}" ${installs})
endfunction()

set(shared "${WORK}/shared")
configure("first build" b1 "${shared}" TRUE)
configure("second build" b2 "${shared}" FALSE)
configure("second build again" b2 "${shared}" FALSE)
file(WRITE "${tree}/vcpkg.json" "{\"dependencies\": []}")
configure("vcpkg.json changed" b2 "${shared}" TRUE)
configure("new build after the change" b3 "${shared}" FALSE)
configure("reuse turned off" b3 off TRUE)

# What vcpkg installs with reuse off isn't what the old key names.
file(WRITE "${tree}/vcpkg.json" "{}")
configure("changed with reuse off" b3 off TRUE)
file(WRITE "${tree}/vcpkg.json" "{\"dependencies\": []}")
configure("changed back, reuse on" b3 "${shared}" FALSE)
file(READ "${WORK}/b3/vcpkg_installed/lib/a.lib" got)
expect("libraries after changing back" "${got}" "{\"dependencies\": []}")

file(WRITE "${tree}/vcpkg.json" "broken")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "LYRA_VCPKG_CACHE=${shared}"
        "${CMAKE_COMMAND}" -S "${tree}" -B "${WORK}/b3"
    OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE result)
if(result EQUAL 0)
    message(FATAL_ERROR "the broken install passed")
endif()
file(WRITE "${tree}/vcpkg.json" "{\"dependencies\": []}")
configure("changed back after a failed install" b3 "${shared}" FALSE)
file(READ "${WORK}/b3/vcpkg_installed/lib/a.lib" got)
expect("libraries after a failed install" "${got}" "{\"dependencies\": []}")
