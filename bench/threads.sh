#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# How the phases of the SQLite build change with the number of threads: best total of $RUNS runs, with its phases.
#   docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/threads.sh
# With mimalloc, a memory allocator with less locking between threads, if it can be installed.
set -u
RUNS=${RUNS:-5} SRC=${SRC:-/src/sqlite} WARP=${WARP:-clang-warp} MARCH=${MARCH:-haswell}
THREADS=${THREADS:-"1 4 6 8 10 12 16 $(nproc)"}
find_lib() { ls /usr/lib/x86_64-linux-gnu/libmimalloc.so.2* 2>/dev/null | head -1; }
[ -n "$(find_lib)" ] || { apt-get update && apt-get install -y libmimalloc2.0; } >/dev/null 2>&1
lib=$(find_lib)
out=$(mktemp -d) && trap 'rm -rf "$out"' EXIT
printf '%-7s %-9s %8s %8s %8s %8s\n' mode memory threads front longest total
for memory in glibc ${lib:+mimalloc}; do
  # GLIBC_TUNABLES, when set, keeps clang-warp from asking glibc for huge pages.
  env=(); [ $memory = mimalloc ] && env=("LD_PRELOAD=$lib" GLIBC_TUNABLES=glibc.malloc.hugetlb=0)
  for mode in usual stream; do
    flag=(); [ $mode = stream ] && flag=(--warp-stream)
    for j in $THREADS; do
      for _ in $(seq "$RUNS"); do
        env "${env[@]}" "$WARP" -j "$j" --warp-time "${flag[@]}" -O3 -march="$MARCH" -w -I"$SRC" \
          -DSQLITE_THREADSAFE=1 -c "$SRC/sqlite3.c" -o "$out/x.o" 2>&1 |
          awk '/front end/ {f=$3} /longest partition/ {l=$3} $1=="total" {t=$2} END {if (t) print t, f, l; else print "999 fail fail"}'
      done | sort -n | head -1 | { read -r t f l
        printf '%-7s %-9s %8s %8s %8s %8s\n' $mode $memory "$j" "$f" "$l" "$t"; }
    done
  done
done
