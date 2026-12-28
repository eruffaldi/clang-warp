#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Module-level assembly: a large C++ file with <iostream> must be cut into partitions; one whose assembly names a local
# symbol, or defines anything, must not. All must run as with clang.   tests/iostream.sh <clang-warp++>
W=${1:-clang-warp++}; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; cd "$T" || exit 1
body() {
  for i in $(seq 900); do echo "int g$i(int a){int s=$i;for(int j=0;j<a;j++){s+=j*$i^s;if(s%7==$((i % 7)))s-=j;}return s;}"; done
  echo "int main(){long t=0;"; for i in $(seq 900); do echo "t+=g$i(9);"; done; echo "$1 __builtin_printf(\"%ld\\n\",t);}"
}
check() {  # name, yes if it must be cut, head, code in main
  { printf '%s\n' "$3"; body "$4"; } >x.cc
  clang++-18 -O1 x.cc -o ref && "$W" -O3 --warp-time x.cc -o out 2>log || { echo "$1: FAIL to build"; return; }
  n=$(grep -oE '[0-9]+ partitions' log | cut -d' ' -f1); [ "$n" -gt 1 ] && cut=yes || cut=no
  if [ "$(./ref)" = "$(./out)" ] && [ "$cut" = "$2" ]; then echo "$1: ok, $n partitions"; else echo "$1: FAIL, $n partitions"; fi
}
check iostream yes '#include <iostream>
struct S { S() { std::cout << "init\n"; } } s;' ''
check local-symbol no 'asm(".globl one"); static int one asm("one") __attribute__((used)) = 5;' ''
check definition no 'asm(".text\nfoo_asm: ret\n.globl foo_asm"); extern "C" void foo_asm();' 'foo_asm();'
