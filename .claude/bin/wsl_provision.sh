#!/bin/bash
# Install Lyra's Linux toolchain in a Fedora WSL distro (#298). Runs as root;
# `python .claude/bin/wsl.py provision` runs it for you. Safe to re-run: if
# every package is already installed it changes nothing.
#
# To add a tool, add its Fedora package name to PACKAGES, one per line.

PACKAGES=(
    # Compilers and build tools
    gcc
    gcc-c++
    clang
    make          # CMake's default generator on Linux, as in CI
    cmake
    ninja-build
    git
    python3       # check.py runs inside WSL
    util-linux    # flock, which serializes the shared caches in wsl_run.sh
    # vcpkg and the ports it builds from source (README.md, Linux prerequisites)
    automake
    autoconf
    autoconf-archive
    libtool
    perl
    curl
    zip
    unzip
    tar
    pkgconf-pkg-config
    # Sanitizer runtimes, for check.py --sanitize (gcc's, then clang's)
    libasan
    libubsan
    liblsan
    compiler-rt
    llvm          # llvm-symbolizer, for symbolized clang sanitizer reports
    # Instruction counts for bench/ (bench/instr.py)
    perf
    valgrind      # callgrind if perf has no counters; memcheck by hand (check.py uses ASan)
    # Later deliverables of #298 add theirs here, e.g. aflplusplus.
)

main() {
    set -eu
    if [ "$(id -u)" != 0 ]; then
        echo "wsl_provision.sh: run as root (wsl -u root), or via: python .claude/bin/wsl.py provision" >&2
        exit 2
    fi
    if ! command -v dnf >/dev/null; then
        echo "wsl_provision.sh: no dnf here; this script targets Fedora (see .claude/bin/wsl.md)." >&2
        exit 2
    fi
    local missing=()
    local p
    for p in "${PACKAGES[@]}"; do
        rpm -q --whatprovides "$p" >/dev/null 2>&1 || missing+=("$p")
    done
    if [ ${#missing[@]} -eq 0 ]; then
        echo "provision: all ${#PACKAGES[@]} packages already installed"
    else
        echo "provision: installing ${missing[*]}"
        dnf install -y --setopt=install_weak_deps=False "${missing[@]}"
    fi
    echo "provision: $(gcc --version | head -1); $(clang --version | head -1); $(cmake --version | head -1)"
}

# Called last, so bash has read the whole file before running any of it.
main "$@"
