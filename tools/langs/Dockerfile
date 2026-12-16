# syntax=docker/dockerfile:1
#
# Other languages, for researchers to run what they cite (#297).
# Build and use: .claude/bin/lang.py --build ; .claude/bin/lang.py <lang> <file-or-source>
# Table of languages and how to add one: .claude/README.md, "Other languages".
#
# Everything is pinned: the base image by digest, upstream downloads by version
# and sha256, Debian packages by the Debian release the digest is (trixie).
# The image holds only what running needs, with dependencies pre-fetched,
# because lang.py runs it with no network.

# --- build-only stage: Janet is built from source -----------------------------
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS janet-build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates curl
ARG JANET_VERSION=1.43.1
ARG JANET_SHA256=01e82762eac894af315db2e1e0cecdf3a935a27e2cde79ec1b8840a8a5ae0e85
RUN curl -fsSL -o janet.tar.gz https://github.com/janet-lang/janet/archive/refs/tags/v${JANET_VERSION}.tar.gz \
 && echo "${JANET_SHA256}  janet.tar.gz" | sha256sum -c - \
 && tar xzf janet.tar.gz && cd janet-${JANET_VERSION} \
 && make -j"$(nproc)" && make install PREFIX=/opt/janet

# --- the image ---------------------------------------------------------------
FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0

# Languages from Debian trixie: versions are those of the pinned base's archive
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
 && printf 'name = "snippet"\nversion = "0.0.0"\n[dependencies]\ngleam_stdlib = ">= 0.34.0"\n' > gleam.toml \
 && printf 'pub fn main() { Nil }\n' > src/snippet.gleam \
 && gleam deps download && gleam build \
 && chown -R lang /opt/gleam-template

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
