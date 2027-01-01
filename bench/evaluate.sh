#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Builds one program in the modes of clang-warp, and says what following --warp-advise costs against the best of them. The last lines are ready
# for src/measured.h, where they make the advice better for programs like this one.
#
#   bench/evaluate.sh [-n builds] [-r 'command'] <name> <clang-warp or clang-warp++> <options and files>
#
# With -r, the program is also run: {} in the command stands for it. Its instructions are counted with perf or valgrind; without
# them it is timed, 10 runs. Example:
#   bench/evaluate.sh -r '{} -9 < big.txt' zlib clang-warp -O3 *.c test/minigzip.c
# With -c only builds are measured. The machine should do nothing else meanwhile.
set -u
builds=3; run=
while getopts n:r: o; do case $o in n) builds=$OPTARG;; r) run=$OPTARG;; *) exit 2;; esac; done
shift $((OPTIND - 1))
[ $# -ge 3 ] || { sed -n '5,15s/^# \{0,1\}//p' "$0"; exit 2; }
name=$1; warp=$(command -v "$2") || { echo "no $2"; exit 2; }; warp=$(realpath -s "$warp"); shift 2
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT

row=$("$warp" --warp-advise=row "$@") || { echo "clang-warp does not compile this by itself:"; "$warp" --warp-advise "$@"; exit 1; }
IFS=$'\t' read -r cxx threads files insts largest common build program <<<"$row"
echo "$name: $files files, $insts IR instructions, largest $largest, common text $common, $threads threads"

link=1; args=()
for a in "$@"; do
  [ "$a" = -c ] && link=0
  case $a in
    -I?*) args+=("-I$(realpath -sm "${a#-I}")");;
    -*) args+=("$a");;
    *) if [ -e "$a" ]; then args+=("$(realpath -s "$a")"); else args+=("$a"); fi;;
  esac
done
here=$PWD
# the command of each mode
declare -A cmd=([normal]="$warp" [full]="$warp --warp-pipeline=full")
modes="normal"
if [ "$cxx" = 1 ]; then
  modes="$modes layers full"; cmd[layers]="$warp --warp-layers"
else
  clang=clang; command -v clang-18 >/dev/null && clang=clang-18
  modes="clang $modes stream full"; cmd[clang]="$clang -fuse-ld=lld"; cmd[stream]="$warp --warp-stream"
  [ $link = 1 ] && [ "$files" -gt 1 ] && modes="$modes whole" && cmd[whole]="$warp -flto"
fi

for ((i = 0; i < builds; ++i)); do
  for m in $modes; do
    mkdir -p "$t/$m"; out=(); [ $link = 1 ] && out=(-o "$t/$m/program")
    s=$EPOCHREALTIME
    (cd "$t/$m" && ${cmd[$m]} "${args[@]}" "${out[@]}") 2>"$t/err" || { echo "$m failed:"; tail -5 "$t/err"; exit 1; }
    e=$EPOCHREALTIME
    echo $(((${e/[.,]/} - ${s/[.,]/}) / 1000)) >>"$t/$m.ms"
  done
done
mean() { awk '{n++; s+=$1; q+=$1*$1} END {m=s/n; d=n>1 ? (q-n*m*m)/(n-1) : 0; printf "%.2f %.2f", m/1000, sqrt(d>0?d:0)/1000}' "$1"; }

how=
work() {  # what a run of the program costs
  local c=${run//\{\}/$1}
  case $how in
    perf) perf stat -x, -e instructions:u -o "$t/p" bash -c "exec $c" >"$t/out" 2>/dev/null; awk -F, '/instructions/ {print $1}' "$t/p";;
    valgrind) valgrind --tool=cachegrind --cache-sim=no --cachegrind-out-file=/dev/null --log-file="$t/p" --trace-children=yes \
                bash -c "exec $c" >"$t/out" 2>/dev/null
              awk '/refs:/ {gsub(",", "", $NF); n=$NF} END {print n}' "$t/p";;
    time) local s=$EPOCHREALTIME k
          for k in 1 2 3 4 5 6 7 8 9 10; do bash -c "exec $c" >"$t/out" 2>/dev/null; done
          local e=$EPOCHREALTIME; echo $((${e/[.,]/} - ${s/[.,]/}));;
  esac
}
declare -A B R
for m in $modes; do read -r B[$m] sd <<<"$(mean "$t/$m.ms")"; B[$m.sd]=$sd; done
if [ -n "$run" ] && [ $link = 1 ]; then
  how=time
  if perf stat -x, -e instructions:u -o "$t/p" true 2>/dev/null && grep -q '^[0-9]' "$t/p"; then how=perf
  elif command -v valgrind >/dev/null; then how=valgrind; fi
  cd "$here"; base=normal; [[ $modes = clang* ]] && base=clang
  for m in $modes; do
    w=$(work "$t/$m/program"); [ "$m" = "${modes%% *}" ] && { first=$w; cp "$t/out" "$t/out0"; }
    R[$m]=$(awk -v a="$w" -v b="$first" 'BEGIN {v = sprintf("%.1f", 100 * (a / b - 1)); print v == "-0.0" ? "0.0" : v}')
    cmp -s "$t/out" "$t/out0" || R[$m.note]="another output"
  done
fi

unit="instructions run, against clang -O3"; [ "$how" = time ] && unit="time of the program, against clang -O3"
[ "$cxx" = 1 ] && unit="${unit/clang -O3/the default}"
printf '\n%-8s %16s   %s\n' mode "build, s" "${run:+$unit}"
for m in $modes; do printf '%-8s %7.2f +- %5.2f   %s %s\n' "$m" "${B[$m]}" "${B[$m.sd]}" "${R[$m]:+${R[$m]}%}" "${R[$m.note]:-}"; done

# What following the advice costs, against the best mode.
echo
other=stream; [ "$cxx" = 1 ] && other=layers
best=default b=${B[normal]}
awk -v a="${B[$other]}" -v b="$b" 'BEGIN {exit !(a < b)}' && best=--warp-$other b=${B[$other]}
mine=${B[normal]}; [ "$build" != default ] && mine=${B[$other]}
awk -v w="$build" -v x="$best" -v a="$mine" -v b="$b" 'BEGIN {printf "fastest build:   advice %s, best %s: %.2f s more (%.0f%%)\n", w, x, a - b, 100 * (a / b - 1)}'
if [ -n "${R[whole]:-}" ]; then
  best=--warp-pipeline=full b=${R[full]} mine=${R[full]}
  awk -v a="${R[whole]}" -v b="$b" 'BEGIN {exit !(a < b)}' && best=-flto b=${R[whole]}
  [ "$program" = -flto ] && mine=${R[whole]}
  awk -v w="$program" -v x="$best" -v a="$mine" -v b="$b" 'BEGIN {printf "fastest program: advice %s, best %s: %.1f points more\n", w, x, a - b}'
fi

printf '\n    // %s: %s, %s builds%s\n' "$name" "$(sed -n 's/^model name[^:]*: //p' /proc/cpuinfo | head -1)" "$builds" "${how:+, program by $how}"
[ "$cxx" = 1 ] && b=true || b=false
p() { if [ "$cxx" = 0 ] && [ -n "${R[$1]:-}" ]; then echo "${R[$1]}"; else echo none; fi; }
printf '    {"%s", %s, %s, %s, %s, %s, %s,   %s, %s, %s, %s, %s, %s,   %s, %s, %s, %s},\n' "$name" $b "$threads" "$files" "$insts" \
  "$largest" "$common" "${B[clang]:-0}" "${B[normal]}" "${B[stream]:-0}" "${B[full]}" "${B[whole]:-0}" "${B[layers]:-0}" \
  "$(p normal)" "$(p stream)" "$(p full)" "$(p whole)"
