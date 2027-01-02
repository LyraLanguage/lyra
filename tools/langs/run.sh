#!/bin/sh
# Inside the image. Usage:
#   run.sh list                 one language name per line
#   run.sh <lang> version       one line: the language's name and version
#   run.sh <lang> run           run the program source read from stdin
# lang.py is the front end; it starts the container with no network, a
# read-only root and a tmpfs /tmp, which is the only place this writes.
# A new language is a `version` line, a `run` branch and an entry in `list`.
set -e

export PATH=/opt/racket/bin:/opt/clojure/bin:/opt/julia/bin:/opt/zig:/opt/janet/bin:/opt/node/bin:/opt/dotnet:/opt/kotlin/bin:/opt/scala/bin:/opt/nim/bin:/opt/lean/bin:/opt/roc:/opt/swift/bin:/opt/dmd/linux/bin64:$PATH
export ZIG_GLOBAL_CACHE_DIR=/tmp/zig-global ZIG_LOCAL_CACHE_DIR=/tmp/zig-local
export JULIA_DEPOT_PATH=/tmp/julia-depot
export GOCACHE=/tmp/gocache GOPATH=/tmp/gopath GOFLAGS=-buildvcs=false GOTOOLCHAIN=local
export HOME=/home/lang
export ERL_AFLAGS="-noshell"
# Caches and state that tools write at run time all go to the tmpfs /tmp.
export DOTNET_CLI_HOME=/tmp/dotnet-home DOTNET_NOLOGO=1 DOTNET_CLI_TELEMETRY_OPTOUT=1 \
       DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1 DOTNET_GENERATE_ASPNET_CERTIFICATE=false \
       DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK=1 DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE=1 NUGET_PACKAGES=/tmp/nuget
export CRYSTAL_CACHE_DIR=/tmp/crystal-cache
export CLANG_MODULE_CACHE_PATH=/tmp/swift-modcache
export R_LIBS_USER=/tmp/r-lib
# Pre-installed libraries (see the Dockerfile): JVM class paths, Rust rlibs, the opam switch for OCaml.
KOTLIN_CP=$(cat /opt/jvm-libs/kotlin.cp 2>/dev/null)
SCALA_CP=$(cat /opt/jvm-libs/scala.cp 2>/dev/null)
export OPAMROOT=/opt/opam OCAMLPATH=/opt/opam/default/lib CAML_LD_LIBRARY_PATH=/opt/opam/default/lib/stublibs OCAMLFIND_CONF=/opt/opam/default/lib/findlib.conf
export PATH=/opt/opam/default/bin:$PATH

LANGS="racket rhombus clojure julia zig sbcl chez go rust ocaml erlang elixir janet gleam c cpp python java kotlin scala csharp fsharp haskell swift nim ruby node typescript lean roc fennel hy crystal r coalton carp d"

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
        rust)    echo "$(rustc --version | sed 's/ (built.*//') with $(awk -F'"' '/^name = "(tokio|futures)"$/{n=$2; getline; printf "%s%s %s", sep, n, $2; sep=", "}' /opt/rust-libs-src/Cargo.lock)" ;;
        ocaml)   echo "OCaml $(ocaml -vnum) with Eio $(ls /opt/opam/default/.opam-switch/packages | sed -n 's/^eio\.//p')" ;;
        erlang)  echo "Erlang/OTP $(erl -noshell -eval 'io:format("~s (erts ~s)", [erlang:system_info(otp_release), erlang:system_info(version)]), halt().')" ;;
        elixir)  elixir --short-version 2>/dev/null | sed 's/^/Elixir /' || elixir --version ;;
        janet)   echo "Janet $(janet -v)" ;;
        gleam)   gleam --version ;;
        c)       gcc --version | head -n1 ;;
        cpp)     g++ --version | head -n1 ;;
        python)  echo "Python $(python3 -c 'import sys; from importlib.metadata import version as v; print(sys.version.split()[0], "with Trio", v("trio") + ", anyio", v("anyio"))')" ;;
        java)    echo "OpenJDK $(java -version 2>&1 | sed -n '1s/.*version "\(.*\)".*/\1/p')" ;;
        kotlin)  echo "Kotlin $(kotlinc -version 2>&1 | sed 's/.*kotlinc-jvm //;s/ (JRE.*//') on OpenJDK 21 with kotlinx-coroutines $(echo "$KOTLIN_CP" | tr ':' '\n' | sed -n 's|.*/kotlinx-coroutines-core-jvm-\(.*\)\.jar|\1|p')" ;;
        scala)   echo "Scala $(scalac -version 2>&1 | sed 's/.*version //;s/ --.*//') with cats-effect $(echo "$SCALA_CP" | tr ':' '\n' | sed -n 's|.*/cats-effect_3-\(.*\)\.jar|\1|p'), ZIO $(echo "$SCALA_CP" | tr ':' '\n' | sed -n 's|.*/zio_3-\(.*\)\.jar|\1|p')" ;;
        csharp)  echo "C# on .NET SDK $(dotnet --version)" ;;
        fsharp)  echo "F# $(ls /opt/dotnet/sdk/*/FSharp/library-packs/ | sed -n 's/^FSharp.Core.\(.*\).nupkg$/\1/p' | head -n1) (FSharp.Core) on .NET SDK $(dotnet --version)" ;;
        haskell) echo "GHC $(ghc --numeric-version) with $(ghc-pkg list --simple-output | tr ' ' '\n' | grep -E '^(async|stm)-' | paste -sd, | sed 's/,/, /g')" ;;
        swift)   echo "$(swiftc --version 2>&1 | head -n1)" ;;
        nim)     echo "$(nim --version | head -n1)" ;;
        ruby)    ruby --version ;;
        node)    echo "Node.js $(node --version)" ;;
        typescript) echo "TypeScript $(tsc --version | sed 's/Version //') checked, run by Node.js $(node --version) type stripping" ;;
        lean)    lean --version ;;
        roc)     echo "$(roc version 2>&1 | head -n1) (platform basic-cli 0.29.0)" ;;
        fennel)  echo "$(fennel --version 2>&1 | head -n1)" ;;
        hy)      hy --version ;;
        crystal) crystal --version | head -n1 ;;
        r)       R --version | head -n1 ;;
        coalton) echo "Coalton $(cat /opt/coalton/version) on $(sbcl --version)" ;;
        carp)    echo "Carp $(cat /opt/carp/version)" ;;
        d)       dmd --version | head -n1 ;;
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
    rust)    # tokio and futures are pre-built: `use tokio::...` works (edition 2021).
             cat > snippet.rs
             rustc --edition 2021 -L dependency=/opt/rust-libs $(cat /opt/rust-libs/externs) -o snippet snippet.rs; exec ./snippet ;;
    ocaml)   # A script can use Eio with `#use "topfind";; #require "eio_main";;` at the top.
             cat > snippet.ml; exec ocaml -I /opt/opam/default/lib/toplevel snippet.ml ;;
    erlang)  cat > snippet.escript; exec escript snippet.escript ;;
    elixir)  cat > snippet.exs; exec elixir snippet.exs ;;
    janet)   cat > snippet.janet; exec janet snippet.janet ;;
    gleam)   cp -r /opt/gleam-template/. .
             cat > src/snippet.gleam
             exec gleam run --no-print-progress ;;
    c)       cat > snippet.c; gcc -o snippet snippet.c -lm; exec ./snippet ;;
    cpp)     cat > snippet.cpp; g++ -std=c++23 -o snippet snippet.cpp; exec ./snippet ;;
    python)  cat > snippet.py; exec python3 snippet.py ;;
    java)    # JDK 21 launches a source file (JEP 330) by running the first top-level class it declares,
             # which must have a `main`. (Instance main methods, JEP 512, need JDK 25.)
             cat > Snippet.java; exec java Snippet.java ;;
    kotlin)  cat > snippet.kt
             kotlinc -cp "$KOTLIN_CP" snippet.kt -include-runtime -d snippet.jar
             exec java -cp "snippet.jar:$KOTLIN_CP" SnippetKt ;;
    scala)   cat > snippet.scala
             mkdir out; scalac -classpath "$SCALA_CP" -d out snippet.scala
             # The main class is the top-level one with a main method (an `object`, or `@main`).
             for c in out/*.class; do
                 n=$(basename "$c" .class); case $n in *'$'*) continue ;; esac
                 if javap -cp "out:$SCALA_CP" -public "$n" 2>/dev/null | grep -q 'static void main(java.lang.String\[\])'; then
                     exec java -cp "out:$SCALA_CP" "$n"; fi
             done
             echo "scala: no class with a main method (use an object with main, or @main)" >&2; exit 1 ;;
    csharp)  # Offline: no AOT (it wants packages from NuGet), no restore sources.
             export HOME=/tmp/dotnet-home; mkdir -p "$HOME" /tmp/empty-nuget; cat > snippet.cs
             exec dotnet run snippet.cs -p:PublishAot=false -p:NuGetAudit=false -p:RestoreSources=/tmp/empty-nuget ;;
    fsharp)  export HOME=/tmp/dotnet-home; mkdir -p "$HOME"; cat > snippet.fsx; exec dotnet fsi --quiet --exec snippet.fsx ;;
    haskell) cat > snippet.hs; exec runghc snippet.hs ;;
    swift)   cat > snippet.swift
             swiftc -module-cache-path /tmp/swift-modcache -o snippet snippet.swift; exec ./snippet ;;
    nim)     cat > snippet.nim; exec nim c -r --hints:off --nimcache:/tmp/nimcache --out:snippet snippet.nim ;;
    ruby)    cat > snippet.rb; exec ruby snippet.rb ;;
    node)    cat > snippet.js; exec node snippet.js ;;
    typescript) cat > snippet.ts
             # Check the types, then run with Node's type stripping.
             tsc --noEmit --strict --target es2023 --module nodenext --moduleResolution nodenext --lib es2023,dom snippet.ts
             exec node snippet.ts ;;
    lean)    cat > snippet.lean
             # With a `main` (def, partial def, unsafe def, with or without attributes), run it.
             # Without one, only `#eval`, `#check` and `#print` produce output. A file that checks
             # cleanly and prints nothing is not a run, so that is an error, not a silent exit 0.
             if grep -Eq '^[[:space:]]*(@\[[^]]*\][[:space:]]*)?((partial|unsafe)[[:space:]]+)*def[[:space:]]+main([^A-Za-z0-9_'"'"']|$)' snippet.lean; then
                 exec lean --run snippet.lean
             fi
             # `|| code=$?`: under `set -e` a failing lean must not skip the `cat` that shows its errors.
             code=0; lean snippet.lean > out.txt 2>&1 || code=$?
             cat out.txt
             if [ "$code" = 0 ] && [ ! -s out.txt ]; then
                 echo "lean: the file type-checked without errors, but there was no \`main\` to run and nothing was printed (#eval, #check, #print); add \`def main : IO Unit\` to run something" >&2; exit 1
             fi
             exit $code ;;
    roc)     # Apps need a platform; basic-cli 0.29.0 is cached, so only its URL works offline.
             # roc writes into its cache, so link the pre-filled one into /tmp.
             mkdir -p /tmp/roc-cache/roc/tmp
             for e in /opt/roc-cache/roc/*; do [ "$(basename "$e")" = tmp ] || ln -s "$e" /tmp/roc-cache/roc/; done
             cat > snippet.roc; XDG_CACHE_HOME=/tmp/roc-cache exec roc snippet.roc ;;
    fennel)  cat > snippet.fnl; exec fennel snippet.fnl ;;
    hy)      cat > snippet.hy; exec hy snippet.hy ;;
    crystal) cat > snippet.cr; exec crystal run snippet.cr ;;
    r)       cat > snippet.R; exec Rscript snippet.R ;;
    coalton) # A Lisp file run in an SBCL core that has Coalton loaded; it starts in coalton-user
             # (the Coalton prelude is in scope, Common Lisp's symbols are not: write `cl:format`, `cl:t`).
             cat > snippet.lisp
             exec sbcl --core /opt/coalton/coalton.core --noinform --non-interactive \
                 --eval '(in-package #:coalton-user)' --load snippet.lisp ;;
    carp)    # Carp's parser rejects CR, which a file saved on Windows has at each line end.
             # It also calls clang by default, which here would be Swift's, so name gcc. Carp puts
             # -lm before the source file, which Debian's --as-needed linker would drop.
             sed 's/\r$//' > snippet.carp
             CARP_DIR=/opt/carp exec /opt/carp/carp --eval-preload '(Project.config "compiler" "gcc -Wl,--no-as-needed")' -x snippet.carp ;;
    d)       cat > snippet.d; dmd -of=snippet snippet.d; exec ./snippet ;;
    *) echo "unknown language: $lang" >&2; exit 64 ;;
esac
