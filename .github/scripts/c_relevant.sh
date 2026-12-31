#!/usr/bin/env bash
# Reads changed file paths on stdin (one per line). Prints "true" if any is
# relevant to the C build, else "false". Used by the `changes` job in ci.yml;
# C_RELEVANT_PATTERN overrides the pattern, for tests. Tested by .claude/bin/test_c_relevant.py. When in doubt, add a path: a
# missed one lets a PR merge without its C build.
relevant=${C_RELEVANT_PATTERN:-'^(src|tests|bench|examples|cmake|lib|external|docs/reference|editors|\.github)/|^(CMakeLists\.txt|vcpkg[^/]*\.json|\.gitmodules|\.gitattributes)$|^\.claude/bin/|\.lyra$'}
# Read everything first and match with a here-string: `echo | grep -q` under
# pipefail reads as failure when grep exits early and echo gets SIGPIPE.
files=$(cat)
# Only grep's exit 1 means "no match"; an error (2, a broken pattern) must
# build too, so that a broken filter can't skip its own tests.
grep -Eq "$relevant" <<< "$files"
case $? in
  1) echo false ;;
  *) echo true ;;
esac
