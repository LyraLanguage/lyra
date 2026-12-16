#!/bin/sh
# Inside the image. Usage:
#   run.sh list                 one language name per line
#   run.sh <lang> version       one line: the language's name and version
#   run.sh <lang> run           run the program source read from stdin
# lang.py is the front end; it starts the container with no network, a
# read-only root and a tmpfs /tmp, which is the only place this writes.
# A new language is a `version` line, a `run` branch and an entry in `list`.
set -e

export PATH=/opt/racket/bin:/opt/clojure/bin:/opt/julia/bin:/opt/zig:/opt/janet/bin:$PATH
export ZIG_GLOBAL_CACHE_DIR=/tmp/zig-global ZIG_LOCAL_CACHE_DIR=/tmp/zig-local
export JULIA_DEPOT_PATH=/tmp/julia-depot
export GOCACHE=/tmp/gocache GOPATH=/tmp/gopath GOFLAGS=-buildvcs=false GOTOOLCHAIN=local
export HOME=/home/lang
export ERL_AFLAGS="-noshell"

LANGS="racket rhombus clojure julia zig sbcl chez go rust ocaml erlang elixir janet gleam"

lang=${1:-list}
mode=${2:-run}

if [ "$lang" = list ]; then
    for l in $LANGS; do echo "$l"; done
    exit 0
fi

if [ "$mode" = version ]; then
    # Baked in at build time (see the Dockerfile), so this starts no JVM.
    if [ -z "$VERSION_LIVE" ] && [ -f "/opt/lang/versions/$lang" ]; then cat "/opt/lang/versions/$lang"; exit 0; fi
    case $lang in
        racket)  echo "Racket $(racket --version | sed 's/.*Racket v\([^ ]*\) \[\(.*\)\]\./\1 (\2)/')" ;;
        rhombus) echo "Rhombus ${RHOMBUS_VERSION:-1.1} (rhombus-lib checksum $(raco pkg show -a | awk '/^ *rhombus-lib /{print substr($2,1,8)}')) on Racket $(racket --version | sed 's/.*Racket v\([^ ]*\) .*/\1/')" ;;
        clojure) echo "Clojure $(clojure -M -e '(print (clojure-version))') (CLI $(clojure --version | sed 's/.*version //'))" ;;
        julia)   julia --version ;;
        zig)     echo "Zig $(zig version)" ;;
        sbcl)    sbcl --version ;;
        chez)    echo "Chez Scheme $(chezscheme --version 2>&1)" ;;
        go)      go version ;;
        rust)    rustc --version ;;
        ocaml)   echo "OCaml $(ocaml -vnum)" ;;
        erlang)  echo "Erlang/OTP $(erl -noshell -eval 'io:format("~s (erts ~s)", [erlang:system_info(otp_release), erlang:system_info(version)]), halt().')" ;;
        elixir)  elixir --short-version 2>/dev/null | sed 's/^/Elixir /' || elixir --version ;;
        janet)   echo "Janet $(janet -v)" ;;
        gleam)   gleam --version ;;
        *) echo "unknown language: $lang" >&2; exit 64 ;;
    esac
    exit 0
fi

# run: the source arrives on stdin. The whole run, compile included, is killed
# after LANG_TIMEOUT seconds from inside the container, so a runaway program
# dies even if the client that started it is gone.
if [ -z "$IN_TIMEOUT" ]; then
    # `timeout 0` means no limit, so refuse anything but a positive integer.
    case ${LANG_TIMEOUT:-} in
        ""|*[!0-9]*|0*) echo "run.sh: LANG_TIMEOUT must be a positive integer (seconds), got '${LANG_TIMEOUT:-}'" >&2; exit 64 ;;
    esac
    IN_TIMEOUT=1 exec timeout -s KILL "$LANG_TIMEOUT" "$0" "$@"
fi
d=$(mktemp -d /tmp/snippet.XXXXXX)
cd "$d"
case $lang in
    racket)  cat > snippet.rkt
             # A bare expression (no #lang line) is run as racket.
             if ! head -c 5 snippet.rkt | grep -q '^#lang'; then
                 { echo '#lang racket'; cat snippet.rkt; } > s2.rkt && mv s2.rkt snippet.rkt
             fi
             exec racket snippet.rkt ;;
    rhombus) cat > snippet.rhm
             if ! head -c 5 snippet.rhm | grep -q '^#lang'; then
                 { echo '#lang rhombus'; cat snippet.rhm; } > s2.rhm && mv s2.rhm snippet.rhm
             fi
             exec racket snippet.rhm ;;
    clojure) cat > snippet.clj; exec clojure -M snippet.clj ;;
    julia)   cat > snippet.jl; exec julia --startup-file=no snippet.jl ;;
    zig)     cat > snippet.zig; exec zig run snippet.zig ;;
    sbcl)    cat > snippet.lisp; exec sbcl --noinform --non-interactive --load snippet.lisp ;;
    chez)    cat > snippet.ss; exec chezscheme --quiet --script snippet.ss ;;
    go)      cat > snippet.go; exec go run snippet.go ;;
    rust)    cat > snippet.rs; rustc -o snippet snippet.rs; exec ./snippet ;;
    ocaml)   cat > snippet.ml; exec ocaml snippet.ml ;;
    erlang)  cat > snippet.escript; exec escript snippet.escript ;;
    elixir)  cat > snippet.exs; exec elixir snippet.exs ;;
    janet)   cat > snippet.janet; exec janet snippet.janet ;;
    gleam)   cp -r /opt/gleam-template/. .
             cat > src/snippet.gleam
             exec gleam run --no-print-progress ;;
    *) echo "unknown language: $lang" >&2; exit 64 ;;
esac
