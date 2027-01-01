# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Reproducible build of clang-warp and its benchmark.
#   docker build -t clang-warp .
#   docker run --rm clang-warp                       benchmark and checks
#   docker run --rm -v "$PWD:/work" clang-warp clang-warp -O3 main.c -o app
#
# For a bit-for-bit base, pin the image: --build-arg BASE=ubuntu:24.04@sha256:<digest>
ARG BASE=ubuntu:24.04
FROM ${BASE} AS base
ENV DEBIAN_FRONTEND=noninteractive
# LLVM is held at 18.1.3, any Ubuntu revision.
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates git make tcl bc ninja-build cmake zlib1g-dev libzstd-dev \
      clang-18=1:18.1.3-1* lld-18=1:18.1.3-1* llvm-18-dev=1:18.1.3-1* \
      libclang-18-dev=1:18.1.3-1* liblld-18-dev=1:18.1.3-1* \
      gcc-14 g++-14 libstdc++-14-dev libc6-dev \
    && rm -rf /var/lib/apt/lists/*
ENV PATH=/usr/lib/llvm-18/bin:$PATH

# Benchmark sources, pinned by commit. "ca" is an optional CA bundle for networks with a TLS proxy.
FROM base AS sources
RUN --mount=type=secret,id=ca,required=false \
    set -e; if [ -s /run/secrets/ca ]; then export GIT_SSL_CAINFO=/run/secrets/ca; fi; \
    get() { mkdir -p "/src/$1"; cd "/src/$1"; git init -q; git fetch -q --depth 1 "$2" "$3"; \
            git checkout -q FETCH_HEAD; test "$(git rev-parse HEAD)" = "$3"; }; \
    get sqlite https://github.com/sqlite/sqlite 262de1bebb0647eb6fa6a2b0434111c7d831a14d; \
    get lua https://github.com/lua/lua 1ab3208a1fceb12fca8f24ba57d6e13c5bff15e3; \
    get ftlc https://github.com/rysana-os/ftlc 9100b970363dee285913c3fffadda33a41986435
# The checkout has the canonical sources; the amalgamation only needs tclsh and a C compiler.
RUN mkdir /src/amalgamation && cd /src/amalgamation \
    && sed -n '1,1p' /src/sqlite/VERSION \
    && CC=gcc-14 /src/sqlite/configure --disable-tcl >/dev/null \
    && make BCC=gcc-14 sqlite3.c >/dev/null && cp /src/sqlite/test/speedtest1.c . \
    && test -s sqlite3.c && test -s sqlite3.h

# FTLC, built from source as its docs/build.md says; the build checks its published checksum.
FROM sources AS ftlc
WORKDIR /src/ftlc
COPY bench/build-ftlc.sh /usr/local/bin/
RUN build-ftlc.sh /opt/ftlc

FROM base AS build
WORKDIR /clang-warp
COPY CMakeLists.txt ./
COPY src ./src
RUN cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DCMAKE_INSTALL_PREFIX=/opt/clang-warp \
      -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm && ninja -C build install

FROM base
# Sanitizer runtimes, for the builds that clang-warp hands to the stock clang.
RUN apt-get update && apt-get install -y --no-install-recommends valgrind 'libclang-rt-18-dev=1:18.1.3-1*' \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/clang-warp/bin/ /usr/local/bin/
COPY --from=ftlc /opt/ftlc /usr/local/bin/ftlc
COPY --from=sources /src/amalgamation/sqlite3.c /src/amalgamation/sqlite3.h /src/amalgamation/speedtest1.c /src/sqlite/
COPY --from=sources /src/lua /src/lua
COPY bench/bench.sh /usr/local/bin/bench
COPY bench/evaluate.sh /usr/local/bin/evaluate
COPY tests /usr/local/share/clang-warp/tests
WORKDIR /work
CMD ["bench"]
