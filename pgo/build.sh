#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Builds clang-warp on an LLVM that is optimized for it with a profile (PGO).
#   pgo/build.sh <work dir> [output]          about 10 GB of disk; two LLVM builds: 2 hours on 2 threads
# LLVM=18 (default): 18.1.3, with the clang 18 of the system for headers and for what clang-warp does not handle.
# LLVM=23: 23.1.8, which also builds its own clang. It goes to CLANG_DIR (default: llvm-23 next to the output) and
# must stay there. The system's clang 18 only compiles LLVM. Use another work directory for each version.
# Steps that are already done in the work directory are not repeated.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"; work=$(cd "$1" && pwd); out=${2:-$work/bin/clang-warp}
sys=/usr/lib/llvm-18
LLVM=${LLVM:-18} fmt=11.0.2 clang=$sys
CLANG_DIR=${CLANG_DIR:-$(dirname "$out")/llvm-23}
case $LLVM in
  18) commit=c13b7485b87909fcf739f62cfa382b55407433c0 tables="-DLLVM_TABLEGEN=$sys/bin/llvm-tblgen" ;;  # llvmorg-18.1.3
  23) commit=8bd1f7f0e77138b8a5a310dd1d74e74510aa32a3 fmt=11.1.4 t=$work/tools/bin  # llvmorg-23.1.8
      tables="-DLLVM_TABLEGEN=$t/llvm-tblgen -DCLANG_TABLEGEN=$t/clang-tblgen -DLLVM_NATIVE_TOOL_DIR=$t" ;;
  *) echo "LLVM must be 18 or 23" >&2; exit 2 ;;
esac
libs="clangCodeGen clangFrontend clangDriver lldELF LLVMPasses LLVMX86CodeGen LLVMX86AsmParser LLVMX86Disassembler"
export LLVM_PROFILE_FILE=/dev/null

fetch() {  # directory, repository, commit or tag
  [ -d "$1/.git" ] && return
  git init -q "$1"
  git -C "$1" fetch -q --depth 1 "https://github.com/$2" "$3"
  git -C "$1" checkout -q FETCH_HEAD
}
llvm() {  # directory, cmake options...
  local dir=$work/$1; shift
  cmake -G Ninja -S "$work/src/llvm" -B "$dir" -DCMAKE_BUILD_TYPE=Release -DLLVM_ENABLE_PROJECTS="clang;lld" \
    -DLLVM_TARGETS_TO_BUILD=X86 -DCMAKE_C_COMPILER=$sys/bin/clang -DCMAKE_CXX_COMPILER=$sys/bin/clang++ \
    -DLLVM_USE_LINKER=lld -DLLVM_ENABLE_ASSERTIONS=OFF -DLLVM_ENABLE_PIC=OFF -DLLVM_ENABLE_UNWIND_TABLES=OFF \
    -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_ENABLE_ZSTD=OFF \
    -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF -DLLVM_ENABLE_LIBEDIT=OFF \
    -DLLVM_ENABLE_BINDINGS=OFF -DCLANG_ENABLE_STATIC_ANALYZER=OFF -DCLANG_ENABLE_ARCMT=OFF \
 "$@" >"$dir.log" 2>&1 || { tail -20 "$dir.log"; exit 1; }
  ninja -C "$dir" ${targets:-$libs} >"$dir.ninja.log" 2>&1 || { grep -A3 'error:' "$dir.ninja.log" | head -20; exit 1; }
}
link() {  # llvm directory, output, flags...
  local b=$work/$1 o=$2 r=$work/src; shift 2
  mkdir -p "$(dirname "$o")"
  $sys/bin/clang++ -std=c++20 -O3 -fno-rtti -fno-exceptions "$@" -I"$b/include" -I"$r/llvm/include" \
    -I"$b/tools/clang/include" -I"$r/clang/include" -I"$r/lld/include" -DCLANG_WARP_LLVM_DIR="\"$clang\"" \
    -D_GNU_SOURCE -c "$here/src/clang-warp.cpp" -o "$work/clang-warp.o"
  $sys/bin/clang++ "$work/clang-warp.o" -o "$o" -no-pie "$@" -fuse-ld=lld -Wl,--gc-sections \
    -Wl,--start-group "$b"/lib/*.a -Wl,--end-group -lpthread -ldl -lm
  ln -sf "$(basename "$o")" "$o++"
}
train() {  # not SQLite: that is the benchmark
  local c=$work/bin/clang-warp-gen t=$work/train m l
  mkdir -p "$t" "$work/prof"
  fetch "$t/lua" lua/lua v5.4.7; fetch "$t/zlib" madler/zlib v1.3.1
  fetch "$t/lz4" lz4/lz4 v1.10.0; fetch "$t/zstd" facebook/zstd v1.5.6; fetch "$t/fmt" fmtlib/fmt $fmt
  export LLVM_PROFILE_FILE=$work/prof/%p-%m.profraw
  for m in "--warp-stream --warp-partition=2000" "--warp-partition=3000" "--warp-pipeline=full"; do
    l=$(ls "$t"/lua/*.c | grep -vE '/(onelua|ltests)\.c$')
    "$c" -j 1 $m -O3 -w -DLUA_USE_POSIX $l -o "$t/out" -lm
    "$c" -j 1 $m -O2 -w "$t/lua/onelua.c" -o "$t/out" -lm
    (cd "$t/zlib" && "$c" -j 1 $m -O3 -w -DHAVE_UNISTD_H -I. ./*.c test/example.c -o "$t/out")
    (cd "$t/lz4" && "$c" -j 1 $m -O3 -w -DXXH_NAMESPACE=LZ4_ -Ilib lib/*.c programs/*.c -o "$t/out")
    (cd "$t/zstd" && "$c" -j 1 $m -O3 -w -DZSTD_DISABLE_ASM -DXXH_NAMESPACE=ZSTD_ -Ilib -Ilib/common -Iprograms \
      lib/common/*.c lib/compress/*.c lib/decompress/*.c -c)
  done
  (cd "$t/fmt" && "$c++" -j 1 -O2 -std=c++20 -w -Iinclude src/format.cc src/os.cc -c)
  export LLVM_PROFILE_FILE=/dev/null
  $sys/bin/llvm-profdata merge -o "$work/warp.profdata" "$work"/prof/*.profraw
}

fetch "$work/src" llvm/llvm-project $commit
if [ "$LLVM" = 23 ]; then
  echo "0/3 LLVM's own tools"
  targets="llvm-tblgen clang-tblgen clang-resource-headers" llvm tools
  clang=$work/tools  # for the headers, until its clang is built
fi
if [ ! -s "$work/warp.profdata" ]; then
  echo "1/3 instrumented LLVM"
  llvm gen $tables -DLLVM_BUILD_INSTRUMENTED=IR -DLLVM_VP_COUNTERS_PER_SITE=6 \
    -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG"
  link gen "$work/bin/clang-warp-gen" -fprofile-generate -DCLANG_WARP_PROFILE
  echo "2/3 profile"
  train
fi
echo "3/3 optimized LLVM"
targets="$libs"
if [ "$LLVM" = 23 ]; then targets="$libs clang lld"; fi
llvm pgo $tables -DLLVM_PROFDATA_FILE="$work/warp.profdata"
if [ "$LLVM" = 23 ]; then
  clang=$CLANG_DIR
  mkdir -p "$clang/bin" "$clang/lib"
  cp "$work/pgo/bin/clang-23" "$clang/bin/clang"
  ln -sf clang "$clang/bin/clang++"
  cp "$work/pgo/bin/lld" "$clang/bin/ld.lld"
  cp -r "$work/pgo/lib/clang" "$clang/lib/"
fi
link pgo "$out" -fprofile-instr-use="$work/warp.profdata"
echo "$out"
