#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# C semantics of the parallel front end: alternative/frontend-parallel/tests/run.sh <clang-warp> [clang]
# Each program is cut into many tiny partitions; its IR and its output must be those of the stock clang.
warp=$1 clang=${2:-clang-18}
cd "$(dirname "$0")/semantics" || exit 1
out=$(mktemp -d)
trap 'rm -r "$out"' EXIT
failed=0
check() {  # name, expected front end, files...
  local name=$1 want=$2; shift 2
  $clang -O2 -w "$@" -o "$out/ref" && "$out/ref" >"$out/ref.txt"
  for opt in -O1 -O2 -O3 -Os; do
    for size in 4 15 60; do
      $warp $opt -w --warp-check-ir --warp-verify --warp-partition=$size "$@" -o "$out/new" 2>"$out/log"
      "$out/new" >"$out/new.txt"
      kind=parallel; grep -q 'serial front end' "$out/log" && kind=serial
      if ! cmp -s "$out/ref.txt" "$out/new.txt" || [ $kind != "$want" ]; then
        echo "FAIL $name $opt partition=$size ($kind)"; cat "$out/log"; diff "$out/ref.txt" "$out/new.txt" | head -5
        failed=1
        break 2
      fi
    done
  done
  echo "$name: $(grep 'IR check' "$out/log" | tail -1 | sed 's/clang-warp: //') ($kind)"
}
check statics parallel statics.c
check linkage parallel linkage.c
check control parallel control.c
check always-inline parallel always_inline.c
check two-files parallel two_a.c two_b.c
check pragma-and-alias serial pragma.c
warn="-O2 -Wall -Wextra -c warnings.c -fno-color-diagnostics"
$clang $warn -o "$out/a.o" 2>&1 | grep -E 'warning:|error:' >"$out/ref.txt"
$warp $warn --warp-parallel-frontend --warp-partition=4 -o "$out/a.o" 2>&1 | grep -E 'warning:|error:' >"$out/new.txt"
if cmp -s "$out/ref.txt" "$out/new.txt"; then echo "warnings: $(wc -l <"$out/ref.txt") equal, in order"
else echo "FAIL warnings"; diff "$out/ref.txt" "$out/new.txt"; failed=1; fi
for opt in -g -O0; do
  $warp -O2 $opt -w --warp-parallel-frontend --warp-partition=4 statics.c -o "$out/new" 2>"$out/log"
  "$out/new" >"$out/new.txt"; $clang -O2 statics.c -w -o "$out/ref" && "$out/ref" >"$out/ref.txt"
  if grep -q "not compatible with $opt" "$out/log" && cmp -s "$out/ref.txt" "$out/new.txt"; then echo "$opt: refused with a warning"
  else echo "FAIL $opt"; cat "$out/log"; failed=1; fi
done
exit $failed
