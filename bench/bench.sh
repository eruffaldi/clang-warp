#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Build time, program speed and correctness on SQLite and Lua.
#   RUNS=10 SPEED_RUNS=30 SIZE=40 MARCH=haswell JOBS=$(nproc) bench
# RUNS: builds with each compiler; SPEED_RUNS: runs of each program. One more of each comes first and does not count.
# COMPILERS: which ones to compare; clang is always there. To try the experimental options:
#   COMPILERS="warp-stream stream-core stream-late stream-all" bench
# DATA=file also saves every single time, as "what,compiler,round,seconds".
#
# Each figure has its mean, standard deviation (sd) and worst case. "vs clang" compares program times of the same round,
# so that a drift that hits both cancels out: mean difference, and in brackets its 95% confidence range. The range covers
# the noise during this benchmark, not a change of conditions between two benchmarks.
set -u
RUNS=${RUNS:-10} SPEED_RUNS=${SPEED_RUNS:-30} DATA=${DATA:-}
SIZE=${SIZE:-40} MARCH=${MARCH:-haswell} JOBS=${JOBS:-$(nproc)}
export FTLC_NOCACHE=1 LC_ALL=C
W=$(mktemp -d) && cd "$W" || exit 1
trap 'rm -rf "$W"' EXIT
common="-O3 -march=$MARCH -w -static"
sqlite="-I/src/sqlite -DSQLITE_THREADSAFE=1 /src/sqlite/sqlite3.c /src/sqlite/speedtest1.c"
lua="-DLUA_USE_POSIX $(ls /src/lua/*.c | grep -vE '/(onelua|ltests)\.c$' | tr '\n' ' ')"
status=0
: >times

for v in RUNS SPEED_RUNS; do
  [ "${!v}" -ge 2 ] 2>/dev/null || { echo "$v must be 2 or more" >&2; exit 2; }
done

# Of the numbers on stdin: "count mean sd worst half", where mean +- half is the 95% range of the mean (Student's t).
stats() {
  awk '
    { x[NR] = $1; sum += $1; if (NR == 1 || $1 > worst) worst = $1 }
    END {
      if (NR < 2) { print 0, 0, 0, 0, 0; exit }
      mean = sum / NR
      for (i = 1; i <= NR; ++i) d += (x[i] - mean) ^ 2
      sd = sqrt(d / (NR - 1)); f = NR - 1; z = 1.959964
      t = z + (z^3 + z) / (4 * f) + (5 * z^5 + 16 * z^3 + 3 * z) / (96 * f^2) \
        + (3 * z^7 + 19 * z^5 + 17 * z^3 - 15 * z) / (384 * f^3)
      printf "%d %.6f %.6f %.6f %.6f\n", NR, mean, sd, worst, t * sd / sqrt(NR)
    }'
}
record() { echo "$1,$2,$3,$4" >>times; }
values() { awk -F, -v w="$1" -v n="$2" '$1 == w && $2 == n { print $4 }' times; }
# Time against clang in the same round, in percent: drift that hits both cancels out.
against_clang() {
  awk -F, -v w="$1" -v n="$2" '$1 != w { next } $2 == "clang" { c[$3] = $4 } $2 == n { v[$3] = $4 }
    END { for (r in v) if (r in c) print (v[r] / c[r] - 1) * 100 }' times
}
# The compilers, from a different one in each round, so that none always follows the same neighbour.
order() { local a=($names) k=$(($1 % $(wc -w <<<"$names"))); echo "${a[@]:k}" "${a[@]:0:k}"; }

names=${COMPILERS:-gcc-14 clang warp-full warp-balanced warp-stream warp-fast ftlc}
case " $names " in *" clang "*) ;; *) names="clang $names" ;; esac
declare -A broken
builds() {  # what, compiler arguments...: interleaved builds of <what>-<compiler>
  local what=$1 r n s e; shift
  for r in $(seq 0 "$RUNS"); do  # round 0 warms up and does not count
    for n in $(order "$r"); do
      [ -z "${broken[$what-$n]:-}" ] || continue
      s=$(date +%s%N)
      if ! $(compiler "$n") "$@" -o "$what-$n" -lm >log 2>&1; then
        echo "$n cannot build $what:" >&2; head -5 log >&2
        broken[$what-$n]=1 status=1; rm -f "$what-$n"
        continue
      fi
      e=$(date +%s%N)
      [ "$r" = 0 ] || record "$what" "$n" "$r" "$(awk -v t=$((e - s)) 'BEGIN { printf "%.4f", t / 1e9 }')"
    done
  done
}
columns() {  # what, compiler: mean, sd and worst time
  values "$1" "$2" | stats | awk '$1 { printf "%8.3f %6.3f %8.3f", $2, $3, $4; exit } { printf "%8s %6s %8s", "FAIL", "-", "-" }'
}
ratio() {  # what, compiler: how many times as fast as clang, from the means
  { values "$1" clang | stats; values "$1" "$2" | stats; } |
    awk 'NR == 1 { c = $2 } NR == 2 { if ($1 && c) printf "%6.1fx", c / $2; else printf "%7s", "-" }'
}
compiler() {  # its command
  case $1 in
    gcc-14) echo "gcc-14" ;;
    clang) echo "clang-18 -fuse-ld=lld" ;;
    clang-23) echo "/usr/local/lib/llvm-23/bin/clang -fuse-ld=lld" ;;  # only in the image on LLVM 23
    warp-stream) echo "clang-warp -j $JOBS --warp-stream" ;;
    warp-lto) echo "clang-warp -j $JOBS -flto" ;;
    clang-lto) echo "clang-18 -fuse-ld=lld -flto=thin" ;;
    stream-core) echo "clang-warp -j $JOBS --warp-stream --warp-front-core" ;;
    stream-late) echo "clang-warp -j $JOBS --warp-stream --warp-late-copies" ;;
    stream-all) echo "clang-warp -j $JOBS --warp-stream --warp-front-core --warp-late-copies" ;;
    warp-*) echo "clang-warp -j $JOBS --warp-pipeline=${1#warp-}" ;;
    ftlc) echo "ftlc -j $JOBS" ;;
    *) echo "unknown-compiler-$1" ;;
  esac
}
speed() {  # speedtest1's own total
  ./"$1" --memdb --size "$SIZE" | awk '/TOTAL/ { sub("s$", "", $NF); print $NF }'
}

echo "CPU: $(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -1), $JOBS threads"
echo "$(gcc-14 --version | head -1) | $(clang-18 --version | head -1) | $(ftlc --version)"
echo
echo "$RUNS builds with each compiler, $SPEED_RUNS runs of each program. Times in seconds."
echo
builds sqlite $common $sqlite
for r in $(seq 0 "$SPEED_RUNS"); do
  for n in $(order "$r"); do
    [ -x "sqlite-$n" ] || continue
    x=$(speed "sqlite-$n")
    [ "$r" = 0 ] || [ -z "$x" ] || record speedtest1 "$n" "$r" "$x"
  done
done
echo "SQLite 3 + speedtest1"
printf '%-14s %8s %6s %8s %7s  | %8s %6s %8s  %-28s %s\n' \
  "" build sd worst "vs clang" program sd worst "vs clang [95% range]" result
ref=$(./sqlite-clang --memdb --size 10 --verify | awk '/Verification Hash/ { print $NF }')
for n in $names; do
  got=$(./"sqlite-$n" --memdb --size 10 --verify 2>/dev/null | awk '/Verification Hash/ { print $NF }')
  if [ -n "$got" ] && [ "$got" = "$ref" ]; then ok=same; elif [ -x "sqlite-$n" ]; then ok=DIFFERENT status=1; else ok=FAIL status=1; fi
  d=$(against_clang speedtest1 "$n" | stats | awk -v n="$n" '
    n == "clang" || !$1 { exit }
    { lo = $2 - $5; hi = $2 + $5; printf "%+.1f%% [%+.1f%%, %+.1f%%]%s", $2, lo, hi, (lo <= 0 && hi >= 0 ? " ~" : "") }')
  printf '%-14s %s %8s  | %s  %-28s %s\n' "$n" "$(columns sqlite "$n")" "$(ratio sqlite "$n")" \
    "$(columns speedtest1 "$n")" "$d" "$ok"
done
echo "~ the range includes zero: no difference from clang can be told from the noise"

echo
echo "Lua 5.4 (33 files, one command) + its test suite"
builds lua $common $lua
printf '%-14s %8s %6s %8s %7s  %s\n' "" build sd worst "vs clang" result
for n in $names; do
  if (cd /src/lua/testes && timeout 300 "$W/lua-$n" -e '_U=true' all.lua 2>&1 | grep -q 'final OK'); then
    ok=pass
  else
    ok=FAIL status=1
  fi
  printf '%-14s %s  %s\n' "$n" "$(columns lua "$n") $(printf %8s "$(ratio lua "$n")")" "$ok"
done
if [ -n "$DATA" ]; then { echo "what,compiler,round,seconds"; cat times; } >"$DATA" || status=1; fi

echo
clang-warp -j 1 $common $sqlite -o one -lm && clang-warp -j 7 $common $sqlite -o seven -lm
if cmp -s one seven; then echo "clang-warp output does not depend on -j: ok"; else echo "OUTPUT DEPENDS ON -j"; status=1; fi
echo
clang-warp --warp-check-ir $common $sqlite -o checked -lm || status=1
/usr/local/share/clang-warp/tests/run.sh clang-warp || status=1
for n in $names; do
  case $n in warp-balanced | warp-stream | stream-*) ;; *) continue ;; esac
  echo
  echo "$n:"
  $(compiler "$n") --warp-time $common $sqlite -o timed -lm
done
exit $status
