#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Is it the processor that slows down when all its cores work, or do threads of one process hinder each other?
#   docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/scaling.sh
# "threads": one clang-warp with N threads builds SQLite. "copies": N clang-warp with one thread each build it at the
# same time, sharing nothing but the processor. user and sys are CPU seconds for each SQLite built. If they grow alike
# in both, the processor is the limit; if only in "threads", the program is.
set -u
RUNS=${RUNS:-3} SRC=${SRC:-/src/sqlite} WARP=${WARP:-clang-warp} MARCH=${MARCH:-haswell}
COUNTS=${COUNTS:-"1 4 8 12 16 $(nproc)"}
out=$(mktemp -d) && trap 'rm -rf "$out"' EXIT
TIMEFORMAT='%R %U %S'
build() { # threads, output, more flags
  local j=$1 o=$2; shift 2
  "$WARP" -j "$j" "$@" -O3 -march="$MARCH" -w -I"$SRC" -DSQLITE_THREADSAFE=1 -c "$SRC/sqlite3.c" -o "$o" || echo FAIL >&2
}
copies() { for i in $(seq "$1"); do build 1 "$out/$i.o" & done; wait; }
best() { # divisor, command...: best wall time of $RUNS runs, with its CPU seconds
  local d=$1; shift
  for _ in $(seq "$RUNS"); do { time "$@" >/dev/null; } 2>&1 | tail -1; done | sort -n | head -1 |
    awk -v d="$d" '{printf "%8.2f %8.2f %8.2f\n", $1, $2 / d, $3 / d}'
}
printf '%-16s %5s %8s %8s %8s\n' what N wall user sys
for n in $COUNTS; do
  printf '%-16s %5s %s\n' threads "$n" "$(best 1 build "$n" "$out/a.o")"
  printf '%-16s %5s %s\n' "threads, stream" "$n" "$(best 1 build "$n" "$out/a.o" --warp-stream)"
  printf '%-16s %5s %s\n' copies "$n" "$(best "$n" copies "$n")"
done
