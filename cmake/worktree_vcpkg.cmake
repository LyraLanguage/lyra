# Building in a git worktree, where the external/vcpkg submodule is empty: use
# the main checkout's vcpkg, and copy libraries that another build already
# installed instead of queueing on vcpkg's lock to install them again.
#
# Installed libraries are kept in <main checkout>/.git/lyra-vcpkg/<key>/, where
# the key hashes vcpkg.json, the vcpkg commit and the triplet. Any difference is
# a different key, and then vcpkg installs as usual. The environment variable
# LYRA_VCPKG_CACHE names another directory, or "off" to turn reuse off.
#
# The functions here also run in script mode (tests/worktree_vcpkg_test.cmake).

set(LYRA_VCPKG_TOOLCHAIN scripts/buildsystems/vcpkg.cmake)
# The key of what a vcpkg_installed directory holds. Written only once it is
# complete, and removed before anything changes the libraries.
set(LYRA_VCPKG_STAMP lyra-key)

# Sets `out` to the shared .git directory if `source` is a linked worktree, and
# to "" otherwise. Reads git's files, so it works without git on PATH.
function(lyra_common_git_dir source out)
    set(${out} "" PARENT_SCOPE)
    # A directory in an ordinary clone, absent from a source download.
    if(NOT EXISTS "${source}/.git" OR IS_DIRECTORY "${source}/.git")
        return()
    endif()
    file(STRINGS "${source}/.git" line LIMIT_COUNT 1)
    if(NOT line MATCHES "^gitdir: (.+)$")
        return()
    endif()
    get_filename_component(git_dir "${CMAKE_MATCH_1}" ABSOLUTE BASE_DIR "${source}")
    if(NOT EXISTS "${git_dir}/commondir") # a submodule, not a worktree
        return()
    endif()
    file(STRINGS "${git_dir}/commondir" common LIMIT_COUNT 1)
    get_filename_component(common "${common}" ABSOLUTE BASE_DIR "${git_dir}")
    set(${out} "${common}" PARENT_SCOPE)
endfunction()

# The key of what vcpkg would install for `manifest` at vcpkg commit `commit`.
function(lyra_vcpkg_key manifest commit out)
    file(READ "${manifest}" text)
    string(SHA256 key "${text}\n${commit}\nx64-windows")
    set(${out} "${key}" PARENT_SCOPE)
endfunction()

# Makes `installed` hold the libraries for `key` from `cache`, if it can. Sets
# `out` to whether it does; if not, vcpkg has to install.
function(lyra_vcpkg_restore key installed cache out)
    set(stamp "")
    if(EXISTS "${installed}/${LYRA_VCPKG_STAMP}")
        file(READ "${installed}/${LYRA_VCPKG_STAMP}" stamp)
    endif()
    if(stamp STREQUAL key)
        set(${out} TRUE PARENT_SCOPE)
    elseif(IS_DIRECTORY "${cache}/${key}")
        # The old key first: stopping halfway must leave none.
        file(REMOVE "${installed}/${LYRA_VCPKG_STAMP}")
        file(REMOVE_RECURSE "${installed}")
        file(COPY "${cache}/${key}/" DESTINATION "${installed}"
            PATTERN "${LYRA_VCPKG_STAMP}" EXCLUDE)
        file(WRITE "${installed}/${LYRA_VCPKG_STAMP}" "${key}")
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

# Records that vcpkg installed `key` into `installed`, and copies it to `cache`.
# Failing to copy only warns: the libraries are installed.
function(lyra_vcpkg_save key installed cache)
    if(NOT IS_DIRECTORY "${cache}/${key}")
        # Copy aside, then rename, so no build sees half a copy. If another build
        # saved the same key meanwhile, the rename fails and theirs stays.
        string(RANDOM LENGTH 8 suffix)
        set(partial "${cache}/${key}.partial-${suffix}")
        # Not file(COPY), whose failure would stop the configure.
        execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_directory "${installed}" "${partial}"
            RESULT_VARIABLE result ERROR_QUIET)
        if(result EQUAL 0)
            file(RENAME "${partial}" "${cache}/${key}" RESULT result)
        else()
            message(WARNING "Could not save the vcpkg libraries for reuse in ${cache}")
        endif()
        file(REMOVE_RECURSE "${partial}")
    endif()
    file(WRITE "${installed}/${LYRA_VCPKG_STAMP}" "${key}")
endfunction()

# Call before project(). Chooses the default toolchain file, and in a worktree
# that builds with the main checkout's vcpkg, turns the vcpkg install off when
# the libraries can be reused.
macro(lyra_vcpkg_before_project)
    set(LYRA_VCPKG_KEY "")
    set(lyra_reused FALSE)
    # An OFF that an earlier run stored is ours, not the caller's: decide again.
    if(DEFINED CACHE{LYRA_VCPKG_TURNED_OFF})
        unset(VCPKG_MANIFEST_INSTALL CACHE)
        unset(LYRA_VCPKG_TURNED_OFF CACHE)
    endif()
    set(lyra_vcpkg "${CMAKE_CURRENT_SOURCE_DIR}/external/vcpkg")
    lyra_common_git_dir("${CMAKE_CURRENT_SOURCE_DIR}" lyra_git_dir)
    set(lyra_main_vcpkg "")
    if(lyra_git_dir AND NOT EXISTS "${lyra_vcpkg}/${LYRA_VCPKG_TOOLCHAIN}")
        get_filename_component(lyra_main_vcpkg "${lyra_git_dir}/../external/vcpkg" ABSOLUTE)
        if(EXISTS "${lyra_main_vcpkg}/${LYRA_VCPKG_TOOLCHAIN}")
            set(lyra_vcpkg "${lyra_main_vcpkg}")
        else()
            set(lyra_main_vcpkg "")
        endif()
    endif()
    if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
        set(CMAKE_TOOLCHAIN_FILE "${lyra_vcpkg}/${LYRA_VCPKG_TOOLCHAIN}"
            CACHE STRING "Vcpkg toolchain file")
    endif()
    if(lyra_main_vcpkg)
        lyra_vcpkg_reuse("${lyra_main_vcpkg}" "${lyra_git_dir}/lyra-vcpkg")
    endif()
    # Otherwise vcpkg may change the libraries, with reuse off too.
    if(NOT lyra_reused)
        file(REMOVE "${CMAKE_BINARY_DIR}/vcpkg_installed/${LYRA_VCPKG_STAMP}")
    endif()
endmacro()

# In a worktree, with `vcpkg` the main checkout's: decides whether to reuse.
macro(lyra_vcpkg_reuse vcpkg default_cache)
    file(TO_CMAKE_PATH "${CMAKE_TOOLCHAIN_FILE}" lyra_chosen)
    get_filename_component(lyra_chosen "${lyra_chosen}" REALPATH)
    get_filename_component(lyra_expected "${vcpkg}/${LYRA_VCPKG_TOOLCHAIN}" REALPATH)
    string(TOLOWER "${lyra_chosen}" lyra_chosen)
    string(TOLOWER "${lyra_expected}" lyra_expected)
    set(lyra_cache "$ENV{LYRA_VCPKG_CACHE}")
    if(lyra_cache STREQUAL "")
        set(lyra_cache "${default_cache}")
    endif()
    set(lyra_installed "${CMAKE_BINARY_DIR}/vcpkg_installed")
    find_program(LYRA_GIT git)
    # The triplet isn't known until project(), so reuse only where it is sure to
    # be x64-windows. Leave alone anything the caller set for themselves.
    if(lyra_chosen STREQUAL lyra_expected
       AND NOT lyra_cache STREQUAL "off"
       AND LYRA_GIT AND EXISTS "${vcpkg}/.git"
       AND CMAKE_HOST_WIN32 AND "$ENV{PROCESSOR_ARCHITECTURE}" STREQUAL "AMD64"
       AND "${CMAKE_GENERATOR_PLATFORM}" MATCHES "^(x64)?$"
       AND "${VCPKG_TARGET_TRIPLET}" MATCHES "^(x64-windows)?$"
       AND "$ENV{VCPKG_DEFAULT_TRIPLET}" MATCHES "^(x64-windows)?$"
       AND (NOT DEFINED VCPKG_INSTALLED_DIR OR VCPKG_INSTALLED_DIR STREQUAL lyra_installed)
       AND (NOT DEFINED CACHE{VCPKG_MANIFEST_INSTALL} OR "$CACHE{VCPKG_MANIFEST_INSTALL}"))
        execute_process(COMMAND "${LYRA_GIT}" -C "${vcpkg}" rev-parse HEAD
            OUTPUT_VARIABLE lyra_commit OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE lyra_result)
        if(lyra_result EQUAL 0)
            lyra_vcpkg_key("${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" "${lyra_commit}" LYRA_VCPKG_KEY)
            # With the install off, vcpkg doesn't watch the manifest itself.
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json")
            lyra_vcpkg_restore("${LYRA_VCPKG_KEY}" "${lyra_installed}" "${lyra_cache}" lyra_reused)
            if(lyra_reused)
                message(STATUS "Reusing installed vcpkg libraries (no vcpkg install)")
                set(VCPKG_MANIFEST_INSTALL OFF CACHE BOOL "Install vcpkg.json" FORCE)
                set(LYRA_VCPKG_TURNED_OFF TRUE CACHE INTERNAL "")
            endif()
        endif()
    endif()
endmacro()

# Call after project(), which has stopped the configure if vcpkg failed.
macro(lyra_vcpkg_after_project)
    if(LYRA_VCPKG_KEY)
        if(NOT VCPKG_TARGET_TRIPLET STREQUAL "x64-windows")
            message(FATAL_ERROR "Expected the x64-windows triplet, not ${VCPKG_TARGET_TRIPLET}: "
                                "set LYRA_VCPKG_CACHE=off and use a new build directory")
        endif()
        if(NOT lyra_reused)
            lyra_vcpkg_save("${LYRA_VCPKG_KEY}" "${lyra_installed}" "${lyra_cache}")
        endif()
    endif()
endmacro()
