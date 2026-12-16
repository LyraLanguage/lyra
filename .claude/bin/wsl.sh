#!/bin/sh
# Git Bash entry point for wsl.py (#298): `.claude/bin/wsl.sh run -- CMD...`.
# Git Bash rewrites arguments that look like POSIX paths when it starts a
# Windows program, so `python wsl.py run -- ls /usr` would reach Linux as
# `ls C:/Program Files/Git/usr`. This turns that off for the call to Python,
# after converting this script's own path, which Python does need in Windows form.
here=$(cygpath -w "$(dirname "$0")")
MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' exec python "$here/wsl.py" "$@"
