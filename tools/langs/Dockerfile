# syntax=docker/dockerfile:1
#
# Other languages, for researchers to run what they cite (#297).
# Build and use: .claude/bin/lang.py --build ; .claude/bin/lang.py <lang> <file-or-source>
# Table of languages and how to add one: README.md, next to this file.
#
# Everything is pinned: the base image by digest, upstream downloads by version
# and sha256, Debian packages by the snapshot.debian.org date the base image was built from,
# Gleam and Rust packages by exact version and lock file, opam packages by an opam-repository commit.
# The image holds only what running needs, with dependencies pre-fetched,
# because lang.py runs it with no network.

# --- build-only stage: Janet is built from source -----------------------------
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS janet-build
# Debian packages come from the dated snapshot the base image itself was built from, not the
# live archive, so a rebuild gets the same versions.
ARG DEBIAN_SNAPSHOT=20261123T000000Z
RUN sed -i "s|http://deb.debian.org/debian-security|http://snapshot.debian.org/archive/debian-security/${DEBIAN_SNAPSHOT}|; s|http://deb.debian.org/debian$|http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}|" /etc/apt/sources.list.d/debian.sources \
 && echo 'Acquire::Check-Valid-Until "false";' > /etc/apt/apt.conf.d/99snapshot
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates curl
ARG JANET_VERSION=1.43.1
ARG JANET_SHA256=01e82762eac894af315db2e1e0cecdf3a935a27e2cde79ec1b8840a8a5ae0e85
RUN curl -fsSL -o janet.tar.gz https://github.com/janet-lang/janet/archive/refs/tags/v${JANET_VERSION}.tar.gz \
 && echo "${JANET_SHA256}  janet.tar.gz" | sha256sum -c - \
 && tar xzf janet.tar.gz && cd janet-${JANET_VERSION} \
 && make -j"$(nproc)" && make install PREFIX=/opt/janet

# --- build-only stage: Coalton, as an SBCL core with everything loaded (#22) --------------------
# Coalton has no releases of its own, so it is pinned by commit (the repository's `mine-v*` tags
# version the Mine IDE). Its dependencies are the archives of the Quicklisp dist 2026-11-29, listed
# with their sha256 in coalton/deps.sha256 and fetched over HTTPS; Quicklisp's client is not used,
# since it checks only an archive's size. SBCL's ASDF loads the lot. The result is one file, a core
# that starts with Coalton loaded, so a run needs no compiling.
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS coalton-build
ARG DEBIAN_SNAPSHOT=20261123T000000Z
RUN sed -i "s|http://deb.debian.org/debian-security|http://snapshot.debian.org/archive/debian-security/${DEBIAN_SNAPSHOT}|; s|http://deb.debian.org/debian$|http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}|" /etc/apt/sources.list.d/debian.sources \
 && echo 'Acquire::Check-Valid-Until "false";' > /etc/apt/apt.conf.d/99snapshot
RUN apt-get update && apt-get install -y --no-install-recommends sbcl ca-certificates curl
ARG COALTON_COMMIT=a67e20fb8a900699c54b9516bc43881eac7415af
ARG COALTON_DATE=2026-12-21
ARG COALTON_TAG=mine-v0.3.0
ARG COALTON_SHA256=312e2a676ece97d50bdd127080df22099905977f3fd0b946e0c6b47f330ce5dc
COPY coalton/deps.sha256 /tmp/deps.sha256
# `|| exit 1`: in a loop inside an && chain, `set -e` would not stop on a bad checksum.
RUN mkdir -p /tmp/dl /opt/coalton-src/coalton /opt/coalton \
 && while read -r sha path; do \
        f=/tmp/dl/${path##*/}; \
        curl -fsSL -o "$f" "https://beta.quicklisp.org/archive/$path" \
        && echo "$sha  $f" | sha256sum -c - \
        && tar xzf "$f" -C /opt/coalton-src || exit 1; \
    done < /tmp/deps.sha256 \
 && curl -fsSL -o /tmp/coalton.tgz https://github.com/coalton-lang/coalton/archive/${COALTON_COMMIT}.tar.gz \
 && echo "${COALTON_SHA256}  /tmp/coalton.tgz" | sha256sum -c - \
 && tar xzf /tmp/coalton.tgz -C /opt/coalton-src/coalton --strip-components=1
RUN sbcl --noinform --non-interactive \
        --eval '(require :asdf)' \
        --eval '(asdf:initialize-source-registry (quote (:source-registry (:tree "/opt/coalton-src/") :ignore-inherited-configuration)))' \
        --eval '(asdf:load-system "coalton")' \
        --eval '(sb-ext:save-lisp-and-die "/opt/coalton/coalton.core")' \
 && echo "$(echo ${COALTON_COMMIT} | cut -c1-7) (${COALTON_DATE}, tag ${COALTON_TAG})" > /opt/coalton/version

# --- build-only stage: Carp, built with Stack ----------------------------------
# Carp's latest release (0.6.0) has no binary, and 0.5.5 (2022) lacks recursive types and
# order independence, so it is built here. Its stack.yaml names the Stackage snapshot by URL (lts-20.12,
# GHC 9.2.6); carp/stack.yaml.lock pins that snapshot by sha256, and the build fails if it changes.
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS carp-build
ARG DEBIAN_SNAPSHOT=20261123T000000Z
RUN sed -i "s|http://deb.debian.org/debian-security|http://snapshot.debian.org/archive/debian-security/${DEBIAN_SNAPSHOT}|; s|http://deb.debian.org/debian$|http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}|" /etc/apt/sources.list.d/debian.sources \
 && echo 'Acquire::Check-Valid-Until "false";' > /etc/apt/apt.conf.d/99snapshot
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates curl git libgmp-dev zlib1g-dev libtinfo-dev xz-utils gnupg netbase
ARG STACK_VERSION=3.11.1
ARG STACK_SHA256=1fda71e657cd8d355625cc66b61b352699279dfee2664c014a392163bd19a952
ARG CARP_VERSION=0.6.0
ARG CARP_SHA256=b31ca5e05318aa0d34baf32215099e167b7cef84731b15a17ac23720305e3911
RUN curl -fsSL -o /tmp/stack.tgz https://github.com/commercialhaskell/stack/releases/download/v${STACK_VERSION}/stack-${STACK_VERSION}-linux-x86_64.tar.gz \
 && echo "${STACK_SHA256}  /tmp/stack.tgz" | sha256sum -c - \
 && tar xzf /tmp/stack.tgz -C /usr/local/bin --strip-components=1 stack-${STACK_VERSION}-linux-x86_64/stack
RUN curl -fsSL -o /tmp/carp.tgz https://github.com/carp-lang/Carp/archive/refs/tags/v${CARP_VERSION}.tar.gz \
 && echo "${CARP_SHA256}  /tmp/carp.tgz" | sha256sum -c - \
 && mkdir /opt/carp && tar xzf /tmp/carp.tgz -C /opt/carp --strip-components=1
WORKDIR /opt/carp
COPY carp/stack.yaml.lock /opt/carp/stack.yaml.lock
RUN stack build --install-ghc --lock-file error-on-write \
 && cp "$(stack path --local-install-root)/bin/carp" /opt/carp/carp \
 && find /opt/carp -mindepth 1 -maxdepth 1 ! -name core ! -name carp ! -name LICENSE -exec rm -rf {} + \
 && echo "${CARP_VERSION}" > /opt/carp/version

# --- the image ---------------------------------------------------------------
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0

# Debian packages come from the dated snapshot the base image itself was built from, not the
# live archive, so a rebuild gets the same versions.
ARG DEBIAN_SNAPSHOT=20261123T000000Z
RUN sed -i "s|http://deb.debian.org/debian-security|http://snapshot.debian.org/archive/debian-security/${DEBIAN_SNAPSHOT}|; s|http://deb.debian.org/debian$|http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}|" /etc/apt/sources.list.d/debian.sources \
 && echo 'Acquire::Check-Valid-Until "false";' > /etc/apt/apt.conf.d/99snapshot

# Languages from Debian trixie: versions are those of the pinned snapshot
# (SBCL 2.5.2, Chez Scheme 10.0.0, Erlang/OTP 27, Elixir 1.18, Go 1.24, Rust 1.85,
# OCaml 5.3, JDK 21); `lang.py --versions` prints what the image really has.
# gcc is for Rust and Go's linkers.
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl xz-utils \
        sbcl chezscheme \
        erlang-base erlang-dev erlang-eunit erlang-xmerl erlang-crypto elixir \
        golang-go rustc gcc libc6-dev \
        ocaml-nox \
        openjdk-21-jdk-headless rlwrap git \
 && rm -rf /var/lib/apt/lists/*

# Download helper: fetch URL, check sha256, leave the file at DEST.
RUN printf '#!/bin/sh\nset -e\ncurl -fsSL -o "$3" "$1"\necho "$2  $3" | sha256sum -c -\n' > /usr/local/bin/fetch \
 && chmod +x /usr/local/bin/fetch

# Racket (minimal) plus Rhombus.
ARG RACKET_VERSION=9.3
ARG RACKET_SHA256=7a1cc4b14a746add95eec2e549df54e5154b7dc94938a86330ce6a02ec7f75ce
RUN fetch https://download.racket-lang.org/installers/${RACKET_VERSION}/racket-minimal-${RACKET_VERSION}-x86_64-linux-buster-cs.sh ${RACKET_SHA256} /tmp/racket.sh \
 && sh /tmp/racket.sh --create-dir --unix-style --dest /opt/racket \
 && rm /tmp/racket.sh
ENV PATH=/opt/racket/bin:$PATH
ARG RHOMBUS_VERSION=1.1
ENV RHOMBUS_VERSION=${RHOMBUS_VERSION}
# Rhombus is pinned by its release catalog (releases/1.1), not the moving "current" one.
RUN raco pkg config --installation --set catalogs \
        https://download.racket-lang.org/releases/${RACKET_VERSION}/catalog/ \
        https://download.rhombus-lang.org/releases/${RHOMBUS_VERSION}/catalog/ \
 && raco pkg install --auto --scope installation --no-docs rhombus-lib

# Clojure: JDK above plus the CLI; deps (Clojure itself) are fetched into HOME now.
ARG CLOJURE_CLI_VERSION=1.12.8.1686
ARG CLOJURE_INSTALL_SHA256=c688df4b6a1308e9361d04592ccca57b4c206c1bf9cb77e65fc814954ecdf86e
ARG CLOJURE_VERSION=1.12.3
RUN useradd --create-home --uid 1000 lang
RUN fetch https://github.com/clojure/brew-install/releases/download/${CLOJURE_CLI_VERSION}/linux-install.sh ${CLOJURE_INSTALL_SHA256} /tmp/clj-install.sh \
 && bash /tmp/clj-install.sh --prefix /opt/clojure && rm /tmp/clj-install.sh
USER lang
WORKDIR /home/lang
RUN mkdir -p /home/lang/.clojure \
 && echo "{:deps {org.clojure/clojure {:mvn/version \"${CLOJURE_VERSION}\"}}}" > /home/lang/.clojure/deps.edn \
 && /opt/clojure/bin/clojure -P \
 && /opt/clojure/bin/clojure -M -e '(println (clojure-version))'
USER root

# Julia
ARG JULIA_VERSION=1.13.5
ARG JULIA_SHA256=3e43b510e4174d2cf711d181eeb6980f87116224eac9d8c9a0ec21d6ec8acad1
RUN fetch https://julialang-s3.julialang.org/bin/linux/x64/${JULIA_VERSION%.*}/julia-${JULIA_VERSION}-linux-x86_64.tar.gz ${JULIA_SHA256} /tmp/julia.tgz \
 && mkdir /opt/julia && tar xzf /tmp/julia.tgz -C /opt/julia --strip-components=1 && rm /tmp/julia.tgz

# Zig
ARG ZIG_VERSION=0.17.1
ARG ZIG_SHA256=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
RUN fetch https://ziglang.org/download/${ZIG_VERSION}/zig-x86_64-linux-${ZIG_VERSION}.tar.xz ${ZIG_SHA256} /tmp/zig.txz \
 && mkdir /opt/zig && tar xJf /tmp/zig.txz -C /opt/zig --strip-components=1 && rm /tmp/zig.txz

# Janet (built above)
COPY --from=janet-build /opt/janet /opt/janet

# Gleam: a template project with its stdlib already downloaded; run.sh copies it.
ARG GLEAM_VERSION=1.19.2
ARG GLEAM_SHA256=2ba2afb66ca9f6dcc01a4a6e9169b6942963bad6483bec9571ddc078cfe6f41f
RUN fetch https://github.com/gleam-lang/gleam/releases/download/v${GLEAM_VERSION}/gleam-v${GLEAM_VERSION}-x86_64-unknown-linux-musl.tar.gz ${GLEAM_SHA256} /tmp/gleam.tgz \
 && tar xzf /tmp/gleam.tgz -C /usr/local/bin && rm /tmp/gleam.tgz
RUN mkdir -p /opt/gleam-template/src && cd /opt/gleam-template \
 && printf 'name = "snippet"\nversion = "0.0.0"\n[dependencies]\ngleam_stdlib = "== 1.3.2"\n' > gleam.toml \
 && printf 'pub fn main() { Nil }\n' > src/snippet.gleam \
 && gleam deps download && gleam build \
 && chown -R lang /opt/gleam-template

# --- the second batch of languages (#297, Ysanne's list) ----------------------

# From Debian trixie: C and C++ (gcc 14), Python 3.13 with Trio, Ruby 3.3, Crystal 1.14,
# GHC 9.6 (with its boot libraries, stm among them), Fennel 1.5 (on Lua 5.4), Hy 1.0, R 4.5.
# unzip and zstd unpack the Kotlin and Lean downloads below.
RUN apt-get update && apt-get install -y --no-install-recommends \
        g++ make python3 python3-trio ruby crystal ghc fennel lua5.4 hy r-base-core \
        unzip zstd \
        libicu76 libssl3t64 zlib1g \
 && rm -rf /var/lib/apt/lists/*

# Node.js (current LTS) and TypeScript. Node runs a .ts file by stripping its types, so a
# pinned tsc checks the types first (`typescript` in run.sh).
ARG NODE_VERSION=26.15.0
ARG NODE_SHA256=8cca2e7a67e8e7d21ba7929638b18c5ad1c77a3229c1105b687dd1522b7c3fc6
ARG TYPESCRIPT_VERSION=5.9.3
RUN fetch https://nodejs.org/dist/v${NODE_VERSION}/node-v${NODE_VERSION}-linux-x64.tar.xz ${NODE_SHA256} /tmp/node.txz \
 && mkdir /opt/node && tar xJf /tmp/node.txz -C /opt/node --strip-components=1 && rm /tmp/node.txz \
 && PATH=/opt/node/bin:$PATH npm install -g --prefix /opt/node typescript@${TYPESCRIPT_VERSION} \
 && rm -rf /root/.npm

# .NET SDK (C# and F#). `dotnet fsi` runs F# scripts; C# runs as a file-based app.
ARG DOTNET_VERSION=10.0.405
ARG DOTNET_SHA256=503f51433c556f1e9c7dacfd2f30d0c77fa4a4d0d9fb0d80859255a15f7fd56f
RUN fetch https://builds.dotnet.microsoft.com/dotnet/Sdk/${DOTNET_VERSION}/dotnet-sdk-${DOTNET_VERSION}-linux-x64.tar.gz ${DOTNET_SHA256} /tmp/dotnet.tgz \
 && mkdir /opt/dotnet && tar xzf /tmp/dotnet.tgz -C /opt/dotnet && rm /tmp/dotnet.tgz

# Kotlin (on the JDK above) and Scala 3
ARG KOTLIN_VERSION=2.5.0
ARG KOTLIN_SHA256=eed3e0c994d7588d27f74e80c5623a97118006d78ed2c5bb756af97903815a27
RUN fetch https://github.com/JetBrains/kotlin/releases/download/v${KOTLIN_VERSION}/kotlin-compiler-${KOTLIN_VERSION}.zip ${KOTLIN_SHA256} /tmp/kotlin.zip \
 && unzip -q /tmp/kotlin.zip -d /opt && mv /opt/kotlinc /opt/kotlin && rm /tmp/kotlin.zip
ARG SCALA_VERSION=3.10.1
ARG SCALA_SHA256=54e644dc759b86d0d8124e1b9d91f0dfaf19935c5d1d4199cde48b873c3ee64d
RUN fetch https://github.com/scala/scala3/releases/download/${SCALA_VERSION}/scala3-${SCALA_VERSION}-x86_64-pc-linux.tar.gz ${SCALA_SHA256} /tmp/scala.tgz \
 && mkdir /opt/scala && tar xzf /tmp/scala.tgz -C /opt/scala --strip-components=1 && rm /tmp/scala.tgz

# Nim (needs gcc, above)
ARG NIM_VERSION=2.4.4
ARG NIM_SHA256=8b6b8f7c633d2dd90051dbf22ab3b7cbac24a59d33dcf9a6426dceac2ac4ecd2
RUN fetch https://nim-lang.org/download/nim-${NIM_VERSION}-linux_x64.tar.xz ${NIM_SHA256} /tmp/nim.txz \
 && mkdir /opt/nim && tar xJf /tmp/nim.txz -C /opt/nim --strip-components=1 && rm /tmp/nim.txz

# Lean 4 (the 4.x line moves monthly: pinned to the 2026-12-14 release)
ARG LEAN_VERSION=4.37.0
ARG LEAN_SHA256=7b808df6098591a7f3ce1d473e7a6d55043683fc9fb35242db744ce871f25a43
RUN fetch https://github.com/leanprover/lean4/releases/download/v${LEAN_VERSION}/lean-${LEAN_VERSION}-linux.tar.zst ${LEAN_SHA256} /tmp/lean.tzst \
 && mkdir /opt/lean && tar --zstd -xf /tmp/lean.tzst -C /opt/lean --strip-components=1 && rm /tmp/lean.tzst

# Roc (0.1.0, the first release of the Zig-based compiler, 2026-11-30)
ARG ROC_VERSION=0.1.0
ARG ROC_SHA256=40f3e43f762dbf18597201739a6f645badcd05edbf9ea353805c5453a9336cfd
RUN fetch https://github.com/roc-lang/roc/releases/download/${ROC_VERSION}/roc-linux_x86_64-${ROC_VERSION}.tar.gz ${ROC_SHA256} /tmp/roc.tgz \
 && mkdir /opt/roc && tar xzf /tmp/roc.tgz -C /opt/roc --strip-components=1 && rm /tmp/roc.tgz

# Roc apps name a platform by URL, and roc caches what it downloads. Run one app now, with
# network, so the platform (basic-cli 0.29.0) and its dependencies are in /opt/roc-cache.
ARG ROC_PLATFORM=https://github.com/roc-lang/basic-cli/releases/download/0.29.0/9WyaGWRAjfxQYBS6Q1BkXR3F1mauDvLUzQDaQmLVAWWC.tar.zst
RUN mkdir /opt/roc-cache && chown lang /opt/roc-cache
USER lang
RUN mkdir /tmp/roc-warm && cd /tmp/roc-warm \
 && printf 'app [main!] { pf: platform "%s" }\nimport pf.Stdout\nmain! = |_args| {\n    Stdout.line!("warm")?\n    Ok({})\n}\n' "${ROC_PLATFORM}" > warm.roc \
 && XDG_CACHE_HOME=/opt/roc-cache /opt/roc/roc warm.roc && rm -rf /tmp/roc-warm /opt/roc-cache/roc/tmp
USER root

# Swift (official Debian 13 toolchain). Its runtime dependencies come from Debian.
ARG SWIFT_VERSION=6.4.4
ARG SWIFT_SHA256=201f8c92f8e44b1553d0491f6a4eb411f92266c2ff6d875c6293342fdda9e767
RUN apt-get update && apt-get install -y --no-install-recommends \
        binutils libcurl4t64 libedit2 libxml2 libncurses6 libstdc++-14-dev libsqlite3-0 libz3-dev pkg-config tzdata zlib1g-dev \
 && rm -rf /var/lib/apt/lists/*
RUN fetch https://download.swift.org/swift-${SWIFT_VERSION}-release/debian13/swift-${SWIFT_VERSION}-RELEASE/swift-${SWIFT_VERSION}-RELEASE-debian13.tar.gz ${SWIFT_SHA256} /tmp/swift.tgz \
 && mkdir /opt/swift && tar xzf /tmp/swift.tgz -C /opt/swift --strip-components=2 && rm /tmp/swift.tgz

# --- libraries (#297): pinned, installed now, so runs stay offline ----------------
# Chosen for what research keeps citing: concurrency and async. Add one with the recipe in
# README.md, next to this file.

# Debian packages: Python's anyio (Trio is installed above), Haskell's async (stm ships with GHC),
# and, to build the rest, cargo, opam and their C dependencies.
RUN apt-get update && apt-get install -y --no-install-recommends \
        python3-anyio libghc-async-dev libghc-async-prof \
        cargo opam ocaml-findlib m4 liburing-dev libgmp-dev pkg-config bubblewrap patch unzip \
 && rm -rf /var/lib/apt/lists/*

# Rust: tokio and futures, compiled once here (Cargo.lock pins every crate). run.sh hands
# rustc the rlibs with --extern, so a snippet can `use tokio` with no cargo and no network.
COPY rust/Cargo.toml rust/Cargo.lock /opt/rust-libs-src/
RUN cd /opt/rust-libs-src && mkdir src && echo 'fn main() {}' > src/main.rs \
 && CARGO_HOME=/tmp/cargo CARGO_TARGET_DIR=/tmp/cargo-target cargo build --release --locked \
 && mkdir -p /opt/rust-libs \
 && cp /tmp/cargo-target/release/deps/*.rlib /tmp/cargo-target/release/deps/*.so /opt/rust-libs/ \
 && for c in tokio futures; do \
        echo "--extern $c=$(ls /opt/rust-libs/lib$c-*.rlib | head -n1)"; done > /opt/rust-libs/externs \
 && cat /opt/rust-libs/externs \
 && grep -A1 -E '^name = "(tokio|futures)"$' Cargo.lock | grep version | tr '\n' ' ' > /opt/rust-libs/versions \
 && rm -rf /tmp/cargo /tmp/cargo-target /opt/rust-libs-src/src

# JVM libraries: Coursier fetches each library with its dependencies into a classpath file,
# /opt/jvm-libs/<name>.cp, which run.sh puts on the Kotlin and Scala class path.
ARG COURSIER_SHA256=9bf62b300a043260f39bc738ddb90dd02a1d2cc998931251614e1749d3231e07
ARG COURSIER_VERSION=2.1.27
ARG KOTLINX_COROUTINES_VERSION=1.11.0
ARG CATS_EFFECT_VERSION=3.7.1
ARG ZIO_VERSION=2.1.28
RUN fetch https://github.com/coursier/coursier/releases/download/v${COURSIER_VERSION}/cs-x86_64-pc-linux.gz ${COURSIER_SHA256} /tmp/cs.gz \
 && gunzip /tmp/cs.gz && chmod +x /tmp/cs \
 && mkdir -p /opt/jvm-libs && export COURSIER_CACHE=/opt/jvm-libs/cache \
 && /tmp/cs fetch --classpath org.jetbrains.kotlinx:kotlinx-coroutines-core-jvm:${KOTLINX_COROUTINES_VERSION} > /opt/jvm-libs/kotlin.cp \
 && /tmp/cs fetch --classpath org.scala-lang:scala3-library_3:${SCALA_VERSION} org.typelevel:cats-effect_3:${CATS_EFFECT_VERSION} dev.zio:zio_3:${ZIO_VERSION} > /opt/jvm-libs/scala.cp \
 && rm /tmp/cs && tr ':' '\n' < /opt/jvm-libs/kotlin.cp /opt/jvm-libs/scala.cp | sed 's|.*/||' | sort -u

# OCaml: Eio, from opam into a switch that uses the system OCaml, installed read-only under /opt.
# opam's package list is the opam-repository tarball of one commit (checked by sha256), not the live repository.
ARG EIO_VERSION=1.3
ARG OPAM_REPO_COMMIT=99157f95cc18f9d3acb2656ef92c1e0df67d1968
ARG OPAM_REPO_SHA256=93501be69c721d3a436a25710d1a877f80e65a825055d72c8f8cef98c519f332
RUN fetch https://github.com/ocaml/opam-repository/archive/${OPAM_REPO_COMMIT}.tar.gz ${OPAM_REPO_SHA256} /tmp/opam-repo.tgz \
 && mkdir /tmp/opam-repo && tar xzf /tmp/opam-repo.tgz -C /tmp/opam-repo --strip-components=1 && rm /tmp/opam-repo.tgz \
 && export OPAMROOT=/opt/opam OPAMYES=1 OPAMCONFIRMLEVEL=unsafe-yes \
 && opam init --bare --disable-sandboxing --no-setup default /tmp/opam-repo \
 && opam switch create default ocaml-system \
 && eval "$(opam env)" && opam install eio_main.${EIO_VERSION} \
 && opam clean -a -c -r && rm -rf /opt/opam/download-cache /opt/opam/repo/*/packages /tmp/opam-repo

# D: DMD, the reference compiler (gcc, above, does the linking). Only the 64-bit compiler, its
# libraries and the druntime and Phobos sources it imports are kept.
ARG DMD_VERSION=2.114.0
ARG DMD_SHA256=9bf481ccf099e56d2acbde45fdcab8bcad86d7e134ad1fd1faa8e00b807e13e9
RUN fetch https://downloads.dlang.org/releases/2.x/${DMD_VERSION}/dmd.${DMD_VERSION}.linux.tar.xz ${DMD_SHA256} /tmp/dmd.txz \
 && mkdir /opt/dmd && tar xJf /tmp/dmd.txz -C /opt/dmd --strip-components=1 dmd2/license.txt dmd2/linux/bin64 dmd2/linux/lib64 dmd2/src/druntime/import dmd2/src/phobos \
 && rm /tmp/dmd.txz

# Coalton (an SBCL core, built above) and Carp (built above; it runs on the gcc and libgmp installed here)
COPY --from=coalton-build /opt/coalton /opt/coalton
COPY --from=carp-build /opt/carp /opt/carp
COPY run.sh /opt/lang/run.sh
RUN chmod +x /opt/lang/run.sh
# Record each language's version now, so `lang.py` can print it without starting the language.
RUN mkdir /opt/lang/versions && chown lang /opt/lang/versions
USER lang
# A failing or empty version fails the build.
RUN set -e; for l in $(/opt/lang/run.sh list); do \
        v=$(VERSION_LIVE=1 /opt/lang/run.sh $l version); \
        [ -n "$v" ] || { echo "no version for $l" >&2; exit 1; }; \
        echo "$v" > /opt/lang/versions/$l; \
    done

USER lang
WORKDIR /home/lang
ENTRYPOINT ["/opt/lang/run.sh"]
