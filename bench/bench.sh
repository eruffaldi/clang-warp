#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Build time, program speed and correctness on SQLite and Lua.
#   RUNS=3 SIZE=40 MARCH=haswell JOBS=$(nproc) bench
set -u
RUNS=${RUNS:-3} SIZE=${SIZE:-40} MARCH=${MARCH:-haswell} JOBS=${JOBS:-$(nproc)}
export FTLC_NOCACHE=1 LC_ALL=C
W=$(mktemp -d) && cd "$W" || exit 1
trap 'rm -rf "$W"' EXIT
common="-O3 -march=$MARCH -w -static"
sqlite="-I/src/sqlite -DSQLITE_THREADSAFE=1 /src/sqlite/sqlite3.c /src/sqlite/speedtest1.c"
lua="-DLUA_USE_POSIX $(ls /src/lua/*.c | grep -vE '/(onelua|ltests)\.c$' | tr '\n' ' ')"
status=0

best() {  # best wall time of $RUNS runs, in seconds
  local b=999999 s e x
  for _ in $(seq "$RUNS"); do
    s=$(date +%s%N)
    "$@" >log 2>&1 || { head -5 log >&2; echo FAIL; return 1; }
    e=$(date +%s%N)
    x=$(((e - s) / 1000000))
    [ "$x" -lt "$b" ] && b=$x
  done
  printf '%d.%03d\n' $((b / 1000)) $((b % 1000))
}
compiler() {
  case $1 in
    gcc-14) echo "gcc-14" ;;
    clang) echo "clang-18 -fuse-ld=lld" ;;
    warp-stream) echo "clang-warp -j $JOBS --warp-stream" ;;
    warp-*) echo "clang-warp -j $JOBS --warp-pipeline=${1#warp-}" ;;
    ftlc) echo "ftlc -j $JOBS" ;;
  esac
}
speed() {  # speedtest1's own total
  ./"$1" --memdb --size "$SIZE" | awk '/TOTAL/ { sub("s$", "", $NF); print $NF }'
}

echo "CPU: $(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -1), $JOBS threads"
echo "$(gcc-14 --version | head -1) | $(clang-18 --version | head -1) | $(ftlc --version)"
echo
names="gcc-14 clang warp-full warp-balanced warp-stream warp-fast ftlc"
declare -A build run
for n in $names; do
  build[$n]=$(best $(compiler "$n") $common $sqlite -o "sqlite-$n" -lm) || status=1
  run[$n]=999999
done
for _ in $(seq $((RUNS + 2))); do  # interleaved, so that drift hits every compiler alike
  for n in $names; do
    [ -x "sqlite-$n" ] || continue
    x=$(speed "sqlite-$n")
    run[$n]=$(awk -v a="${run[$n]}" -v b="$x" 'BEGIN { print a < b ? a : b }')
  done
done
echo "SQLite 3 + speedtest1"
printf '%-14s %9s %9s %11s %10s  %s\n' compiler "build s" "vs clang" "speedtest s" "vs clang" result
ref=$(./sqlite-clang --memdb --size 10 --verify | awk '/Verification Hash/ { print $NF }')
for n in $names; do
  got=$(./"sqlite-$n" --memdb --size 10 --verify 2>/dev/null | awk '/Verification Hash/ { print $NF }')
  if [ -n "$got" ] && [ "$got" = "$ref" ]; then ok=same; else ok=DIFFERENT status=1; fi
  awk -v n="$n" -v b="${build[$n]}" -v cb="${build[clang]}" -v r="${run[$n]}" -v cr="${run[clang]}" -v ok="$ok" \
    'BEGIN { printf "%-14s %9.2f %8.1fx %11.3f %+9.1f%%  %s\n", n, b, cb / b, r, (r / cr - 1) * 100, ok }'
done

echo
echo "Lua 5.4 (33 files, one command) + its test suite"
for n in $names; do
  b=$(best $(compiler "$n") $common $lua -o "lua-$n" -lm) || status=1
  if (cd /src/lua/testes && timeout 300 "$W/lua-$n" -e '_U=true' all.lua 2>&1 | grep -q 'final OK'); then
    ok=pass
  else
    ok=FAIL status=1
  fi
  printf '%-14s %9s s  %s\n' "$n" "$b" "$ok"
done

echo
clang-warp -j 1 $common $sqlite -o one -lm && clang-warp -j 7 $common $sqlite -o seven -lm
if cmp -s one seven; then echo "clang-warp output does not depend on -j: ok"; else echo "OUTPUT DEPENDS ON -j"; status=1; fi
echo
clang-warp --warp-check-ir $common $sqlite -o checked -lm || status=1
/usr/local/share/clang-warp/tests/run.sh clang-warp || status=1
for mode in "" --warp-stream; do
  echo
  clang-warp -j "$JOBS" --warp-time $mode $common $sqlite -o timed -lm
done
exit $status
