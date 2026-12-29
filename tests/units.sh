#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# --warp-whole must keep what C++ says about translation units: static names and anonymous namespaces of each file, one
# object for inline functions and templates, weak symbols, order of initialization.   tests/units.sh <clang-warp++>
W=${1:-clang-warp++}; D=$(cd "$(dirname "$0")/units" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; cd "$D" || exit 1
for f in "m.cc a.cc b.cc" "b.cc a.cc m.cc"; do
  clang++-18 -O2 $f -o "$T/ref"
  for o in "" "--warp-partition=3" "--warp-pipeline=full"; do
    "$W" --warp-whole $o -O2 $f -o "$T/out" && [ "$("$T/ref")" = "$("$T/out")" ] && echo "$f $o: ok" || echo "$f $o: FAIL"
  done
done
