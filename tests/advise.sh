#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# What --warp-advise says of small made-up programs, and that it compiles nothing.
# usage: tests/advise.sh <clang-warp>      (clang-warp++ must be next to it)
w=$(realpath -s "$1"); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; cd "$t" || exit 1; bad=0
# advice <name> <pattern for the whole answer> <command...>
advice() {
  local n=$1 want=$2 got; shift 2
  got=$("$@" 2>&1 | tr '\n' ' ')
  if [[ $got =~ $want ]]; then echo "ok   $n"; else echo "FAIL $n: $got"; bad=1; fi
}
{ for i in $(seq 300); do echo "int f$i(int x) { int s = 0; for (int i = 0; i < x; ++i) s += i * $i ^ x; return s; }"; done; } >big.c
echo 'int f1(int); int main(void) { return f1(3); }' >main.c
for i in 1 2 3 4; do echo "int g$i(int x) { return x * $i; }" >g$i.c; done
echo 'int g1(int); int main(void) { return g1(3); }' >gmain.c
build="Fastest build: +" program="Fastest program: +"
advice "one large file, 22 threads" "$build--warp-stream.*$program-flto" "$w" --warp-advise -j22 -O3 big.c main.c
advice "one large file, 2 threads" "$build(the default|--warp-stream)" "$w" --warp-advise -j2 -O3 big.c main.c
advice "files of equal size" "${build}the default.*$program-flto" "$w" --warp-advise -j22 -O3 g?.c gmain.c
advice "without a link" "$program--warp-pipeline=full.*-flto does not apply: the command does not link" "$w" --warp-advise -O3 -c g1.c g2.c
advice "one file" "$program--warp-pipeline=full.*nothing for -flto" "$w" --warp-advise -O3 main.c
advice "a shared library" "$program--warp-pipeline=full.*does not apply: the option -shared" "$w" --warp-advise -O3 -fPIC -shared g1.c g2.c -o l.so
advice "-flto already given" "$program-flto" "$w" --warp-advise -O3 -flto g?.c gmain.c
advice "-O0" "measured with -O3" "$w" --warp-advise -O0 g?.c gmain.c
advice "a job for clang itself" "use clang itself.*unknown|use clang itself" "$w" --warp-advise -O3 -S g1.c
advice "an error in the program" "error:" "$w" --warp-advise -O3 -c "$t/none.c"
{ echo '#include <vector>'; echo '#include <string>'; } >all.h
for i in 1 2 3 4; do printf '#include "all.h"\nint c%d(std::vector<int> v) { return v.size(); }\n' $i >c$i.cc; done
printf '#include <vector>\nint d1() { return std::vector<int>(3).size(); }\n' >d1.cc
printf '#include <cstdio>\nint d2() { return puts("x"); }\n' >d2.cc
advice "C++ with a common header" "$build--warp-layers.*$program--warp-pipeline=full --warp-layers" "$w++" --warp-advise -O3 -c c?.cc
advice "C++ without one" "${build}the default" "$w++" --warp-advise -O3 -c d?.cc
advice "C++ with -g" "--warp-layers does not work with -g" "$w++" --warp-advise -O3 -g -c c?.cc
left=$(ls | grep -cE '\.o$|\.so$|a\.out'); if [ "$left" = 0 ]; then echo "ok   nothing was compiled"; else echo "FAIL $left files were made"; bad=1; fi
exit $bad
