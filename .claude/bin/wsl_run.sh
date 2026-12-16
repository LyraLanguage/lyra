#!/bin/bash
# The WSL half of wsl.py (#298): put a commit of the Windows checkout on the
# Linux filesystem and run a command there. wsl.py calls it; agents don't.
#
#   wsl_run.sh GIT_DIR SHA BASE VCPKG NAME KEEP -- CMD...
#
#   GIT_DIR  the Windows checkout's common git dir, as a Windows path (C:/...)
#   SHA      the commit to check out
#   BASE     a commit to store as origin/main in the run's clone, or "-"
#   VCPKG    the external/vcpkg submodule commit to provide as VCPKG_ROOT, or "-"
#   NAME     the run directory's name, unique per run
#   KEEP     failure (keep the run dir if CMD fails), always, or never
#
# State lives under ${XDG_CACHE_HOME:-~/.cache}/lyra-wsl:
#   mirror.git      bare repo that the Windows checkout's commits are fetched
#                   into, so each run reads only new objects from /mnt/c
#   vcpkg/<commit>  vcpkg checkouts, bootstrapped, one per submodule commit
#   runs/<NAME>     one clone per run, removed afterwards (see KEEP); runs
#                   older than two days are swept at the start of every run
# vcpkg's own binary cache (~/.cache/vcpkg/archives) keeps built packages
# across runs. Shared state is written under flock, so concurrent runs from
# different worktrees are safe; each run has a directory of its own.

main() {
    set -euo pipefail
    local git_dir=$1 sha=$2 base=$3 vcpkg=$4 name=$5 keep=$6
    shift 6
    [ "${1:-}" = "--" ] && shift

    local state=${XDG_CACHE_HOME:-$HOME/.cache}/lyra-wsl
    local mirror=$state/mirror.git run=$state/runs/$name
    mkdir -p "$state/runs" "$state/vcpkg"
    find "$state/runs" -mindepth 1 -maxdepth 1 -type d -mtime +1 -exec rm -rf {} + 2>/dev/null || true

    local src
    src=$(wslpath -u "$git_dir")
    local wants=("$sha")
    [ "$base" != - ] && wants+=("$base")
    # Fetch by commit id: the Windows repo may have no ref naming the commit
    # (a detached worktree HEAD), so upload-pack must allow any wanted id.
    (
        flock 9
        [ -d "$mirror" ] || git init --quiet --bare "$mirror"
        local missing=()
        local w
        for w in "${wants[@]}"; do
            git -C "$mirror" cat-file -e "$w^{commit}" 2>/dev/null || missing+=("$w")
        done
        if [ ${#missing[@]} -gt 0 ]; then
            git -C "$mirror" -c gc.auto=0 fetch --quiet --no-tags --no-write-fetch-head \
                --upload-pack="git -c safe.directory='*' -c uploadpack.allowAnySHA1InWant=true upload-pack" \
                "$src" "${missing[@]}"
        fi
    ) 9>"$state/mirror.lock"

    if [ "$vcpkg" != - ]; then
        ensure_vcpkg "$state" "$vcpkg"
        export VCPKG_ROOT=$state/vcpkg/$vcpkg
    fi

    local refspecs=("$sha:refs/heads/run")
    [ "$base" != - ] && refspecs+=("$base:refs/remotes/origin/main")
    rm -rf "$run"
    git init --quiet "$run"
    git -C "$run" fetch --quiet --no-tags --no-write-fetch-head \
        --upload-pack="git -c uploadpack.allowAnySHA1InWant=true upload-pack" \
        "$mirror" "${refspecs[@]}"
    git -C "$run" -c advice.detachedHead=false checkout --quiet --detach "$sha"

    local status=0
    (cd "$run" && "$@") || status=$?

    if [ "$keep" = always ] || { [ "$keep" = failure ] && [ $status -ne 0 ]; }; then
        echo "wsl: kept the run directory $run"
        echo "     from Windows: \\\\wsl.localhost\\${WSL_DISTRO_NAME:-<distro>}$(echo "$run" | tr / '\\')"
    else
        rm -rf "$run"
    fi
    return $status
}

# A shallow vcpkg checkout at commit $2, bootstrapped, under $1/vcpkg/$2.
# Built in a temporary directory and renamed into place, under a lock, so a
# concurrent run either waits or finds it complete.
ensure_vcpkg() {
    local state=$1 commit=$2
    local dest=$state/vcpkg/$commit
    [ -x "$dest/vcpkg" ] && return 0
    (
        flock 8
        [ -x "$dest/vcpkg" ] && exit 0
        local tmp=$dest.tmp
        rm -rf "$tmp"
        echo "wsl: fetching vcpkg $commit (once per vcpkg commit)" >&2
        git init --quiet "$tmp"
        git -C "$tmp" fetch --quiet --depth 1 https://github.com/microsoft/vcpkg "$commit"
        git -C "$tmp" -c advice.detachedHead=false checkout --quiet --detach FETCH_HEAD
        "$tmp/bootstrap-vcpkg.sh" -disableMetrics >&2
        rm -rf "$dest"
        mv "$tmp" "$dest"
    ) 8>"$state/vcpkg.lock"
}

# Called last, so bash has read the whole file before running any of it: the
# file is on /mnt/c and may change under a running script.
main "$@"
