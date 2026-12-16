#!/bin/bash
# The WSL half of wsl.py (#298): put a commit of the Windows checkout on the
# Linux filesystem and run a command there. wsl.py calls it; agents don't.
#
#   wsl_run.sh GIT_DIR SHA BASE VCPKG NAME KEEP -- CMD...
#   wsl_run.sh --clean
#
#   GIT_DIR  the Windows checkout's common git dir, as a Windows path (C:/...)
#   SHA      the commit to check out
#   BASE     a commit to store as origin/main in the run's clone, or "-"
#   VCPKG    the external/vcpkg submodule commit to provide as VCPKG_ROOT, or "-"
#   NAME     the run directory's name, unique per run
#   KEEP     failure (keep the run dir if CMD fails), always, or never
#
# --clean removes every run directory and vcpkg checkout that no run is using.
#
# State lives under ${XDG_CACHE_HOME:-~/.cache}/lyra-wsl:
#   mirror.git      bare repo the Windows checkout's commits are fetched into.
#                   Each fetched commit keeps a ref, refs/lyra-wsl/<sha>, so a
#                   later fetch negotiates against them and reads only the new
#                   objects from /mnt/c. Every fetch lands as one pack (never
#                   as loose objects), the newest $LYRA_WSL_MIRROR_REFS refs
#                   (by commit date) are kept, and once there are more than
#                   $LYRA_WSL_MIRROR_PACKS packs, gc repacks the mirror and
#                   drops the objects only pruned refs reached.
#   vcpkg/<commit>  vcpkg checkouts, bootstrapped, one per submodule commit
#   runs/<NAME>     one clone per run, removed afterwards (see KEEP); runs
#                   older than two days are swept at the start of every run
# vcpkg's own binary cache (~/.cache/vcpkg/archives) keeps built packages
# across runs.
#
# Locks (flock; the kernel drops them when a process dies, so none go stale):
#   mirror.lock       held while writing to or reading from mirror.git
#   runs/NAME/        the run directory itself, locked by its run for its
#                     whole life; it is created and locked as runs/.new-NAME
#                     and then renamed, so no one else can lock it first
#   vcpkg/C.lock      shared by every run using vcpkg C, exclusive to create it
# --clean and the sweep remove only what they can lock exclusively, so they
# never pull a tree out from under a live run. Lock files are never deleted:
# a process waiting on a deleted one would hold a lock that guards nothing.

MIRROR_REFS=${LYRA_WSL_MIRROR_REFS:-200}
MIRROR_PACKS=${LYRA_WSL_MIRROR_PACKS:-20}

main() {
    set -euo pipefail
    local state=${XDG_CACHE_HOME:-$HOME/.cache}/lyra-wsl
    mkdir -p "$state/runs" "$state/vcpkg"
    if [ "${1:-}" = --clean ]; then
        remove_unused "$state/runs" -1
        remove_unused "$state/vcpkg" -1
        echo "wsl: cleaned $state/runs and $state/vcpkg"
        return 0
    fi

    local git_dir=$1 sha=$2 base=$3 vcpkg=$4 name=$5 keep=$6
    shift 6
    [ "${1:-}" = "--" ] && shift
    local run=$state/runs/$name

    remove_unused "$state/runs" 1
    rm -rf "$state/runs/.new-$name"
    mkdir "$state/runs/.new-$name"
    exec 7<"$state/runs/.new-$name"
    flock -n 7
    mv "$state/runs/.new-$name" "$run"

    local src
    src=$(wslpath -u "$git_dir")
    local wants=("$sha")
    [ "$base" != - ] && wants+=("$base")
    local refspecs=("$sha:refs/heads/run")
    [ "$base" != - ] && refspecs+=("$base:refs/remotes/origin/main")
    (
        flock 9
        update_mirror "$state/mirror.git" "$src" "${wants[@]}"
        # The clone reads the mirror under the lock too, so a repack or
        # prune never runs while a clone is fetching.
        git init --quiet "$run"
        git -C "$run" fetch --quiet --no-tags --no-write-fetch-head \
            "$state/mirror.git" "${refspecs[@]}"
    ) 9>"$state/mirror.lock"
    git -C "$run" -c advice.detachedHead=false checkout --quiet --detach "$sha"

    if [ "$vcpkg" != - ]; then
        use_vcpkg "$state/vcpkg" "$vcpkg"
        export VCPKG_ROOT=$state/vcpkg/$vcpkg
    fi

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

# Fetch commits $3... from repo $2 into bare repo $1, each under a ref of its
# own. The caller holds mirror.lock.
update_mirror() {
    local mirror=$1 src=$2
    shift 2
    [ -d "$mirror" ] || git init --quiet --bare "$mirror"
    local refspecs=() w
    for w in "$@"; do
        if git -C "$mirror" cat-file -e "$w^{commit}" 2>/dev/null; then
            git -C "$mirror" update-ref "refs/lyra-wsl/$w" "$w"
        else
            refspecs+=("+$w:refs/lyra-wsl/$w")
        fi
    done
    if [ ${#refspecs[@]} -gt 0 ]; then
        # Fetch by commit id: the Windows repo may have no ref naming the
        # commit (a detached worktree HEAD), so upload-pack must allow any id.
        git -C "$mirror" -c gc.auto=0 -c fetch.unpackLimit=1 fetch --quiet --no-tags --no-write-fetch-head \
            --upload-pack="git -c safe.directory='*' -c uploadpack.allowAnySHA1InWant=true upload-pack" \
            "$src" "${refspecs[@]}"
    fi
    # Keep the newest refs, and never the ones this run needs.
    local old ref
    old=$(git -C "$mirror" for-each-ref --sort=-committerdate --format='%(refname)' refs/lyra-wsl/ \
        | tail -n +$((MIRROR_REFS + 1)))
    for ref in $old; do
        for w in "$@"; do
            [ "$ref" = "refs/lyra-wsl/$w" ] && continue 2
        done
        git -C "$mirror" update-ref -d "$ref"
    done
    local packs
    packs=$(find "$mirror/objects/pack" -name '*.pack' 2>/dev/null | wc -l)
    if [ "$packs" -gt "$MIRROR_PACKS" ]; then
        git -C "$mirror" -c gc.reflogExpire=now -c gc.pruneExpire=now gc --quiet
    fi
}

# Remove each directory in $1 that no live run holds and that is older than
# $2 days (-1: any age). A run directory is its own lock; a vcpkg checkout C
# (and a half-built C.tmp) is guarded by C.lock, which stays.
remove_unused() {
    local dir=$1 days=$2 d
    for d in "$dir"/*/ "$dir"/.new-*/; do
        [ -d "$d" ] || continue
        d=${d%/}
        [ "$days" -lt 0 ] || [ -n "$(find "$d" -maxdepth 0 -mtime +"$days")" ] || continue
        # Errors are hidden (and don't stop the script under set -e): the
        # directory may vanish between the glob and the open.
        if [ "$(basename "$dir")" = runs ]; then
            ( flock -n 5 && rm -rf "$d" || echo "wsl: skipped $d: in use" ) 5<"$d" 2>/dev/null || true
        else
            ( flock -n 5 && rm -rf "$d" || echo "wsl: skipped $d: in use" ) 5>>"${d%.tmp}.lock" 2>/dev/null || true
        fi
    done
}

# Make sure $1/$2 is a bootstrapped vcpkg checkout at commit $2, then hold a
# shared lock on it (fd 6) for the rest of the run, so --clean leaves it be.
# It is built in a temporary directory and renamed into place under the
# exclusive lock, so a concurrent run either waits or finds it complete.
use_vcpkg() {
    local dest=$1/$2
    exec 6>>"$dest.lock"
    while :; do
        flock -s 6
        [ -x "$dest/vcpkg" ] && return 0
        flock -x 6
        if [ ! -x "$dest/vcpkg" ]; then
            local tmp=$dest.tmp
            rm -rf "$tmp"
            echo "wsl: fetching vcpkg $2 (once per vcpkg commit)" >&2
            git init --quiet "$tmp"
            git -C "$tmp" fetch --quiet --depth 1 https://github.com/microsoft/vcpkg "$2"
            git -C "$tmp" -c advice.detachedHead=false checkout --quiet --detach FETCH_HEAD
            "$tmp/bootstrap-vcpkg.sh" -disableMetrics >&2
            rm -rf "$dest"
            mv "$tmp" "$dest"
        fi
        # Back to shared; converting may briefly drop the lock, so check again.
    done
}

# Called last, so bash has read the whole file before running any of it: the
# file is on /mnt/c and may change under a running script.
main "$@"
