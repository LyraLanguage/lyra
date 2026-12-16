#!/usr/bin/env bash
# Reads changed file paths on stdin (one per line). Prints "true" if any is
# relevant to the C build, else "false". Used by the `changes` job in ci.yml;
# tested by .claude/bin/test_c_relevant.py. When in doubt, add a path: a
# missed one lets a PR merge without its C build.
relevant='^(src|tests|bench|cmake|lib|external|docs/reference|\.github)/|^(CMakeLists\.txt|vcpkg[^/]*\.json|\.gitmodules|\.gitattributes)$|^\.claude/bin/|\.lyra$'
# Read everything first and match with a here-string: `echo | grep -q` under
# pipefail reads as failure when grep exits early and echo gets SIGPIPE.
files=$(cat)
if grep -Eq "$relevant" <<< "$files"; then echo true; else echo false; fi
