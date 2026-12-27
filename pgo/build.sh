#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#
# Builds clang-warp on an LLVM 18.1.3 that is optimized for it with a profile (PGO).
#   pgo/build.sh <work dir> [output]          about 10 GB of disk; two LLVM builds: 2 hours on 2 threads
# Steps that are already done in the work directory are not repeated.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"; work=$(cd "$1" && pwd); out=${2:-$work/bin/clang-warp}
sys=/usr/lib/llvm-18
commit=c13b7485b87909fcf739f62cfa382b55407433c0  # llvmorg-18.1.3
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
    -DLLVM_TABLEGEN=$sys/bin/llvm-tblgen "$@" >"$dir.log" 2>&1 || { tail -20 "$dir.log"; exit 1; }
  ninja -C "$dir" $libs >"$dir.ninja.log" 2>&1 || { grep -A3 'error:' "$dir.ninja.log" | head -20; exit 1; }
}
link() {  # llvm directory, output, flags...
  local b=$work/$1 o=$2 r=$work/src; shift 2
  mkdir -p "$(dirname "$o")"
  $sys/bin/clang++ -std=c++20 -O3 -fno-rtti -fno-exceptions "$@" -I"$b/include" -I"$r/llvm/include" \
    -I"$b/tools/clang/include" -I"$r/clang/include" -I"$r/lld/include" -DCLANG_WARP_LLVM_DIR="\"$sys\"" \
    -D_GNU_SOURCE -c "$here/src/clang-warp.cpp" -o "$work/clang-warp.o"
  $sys/bin/clang++ "$work/clang-warp.o" -o "$o" -no-pie "$@" -fuse-ld=lld -Wl,--gc-sections \
    -Wl,--start-group "$b"/lib/*.a -Wl,--end-group -lpthread -ldl -lm
  ln -sf "$(basename "$o")" "$o++"
}
train() {  # not SQLite: that is the benchmark
  local c=$work/bin/clang-warp-gen t=$work/train m l
  mkdir -p "$t" "$work/prof"
  fetch "$t/lua" lua/lua v5.4.7; fetch "$t/zlib" madler/zlib v1.3.1
  fetch "$t/lz4" lz4/lz4 v1.10.0; fetch "$t/zstd" facebook/zstd v1.5.6; fetch "$t/fmt" fmtlib/fmt 11.0.2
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
if [ ! -s "$work/warp.profdata" ]; then
  echo "1/3 instrumented LLVM"
  llvm gen -DLLVM_BUILD_INSTRUMENTED=IR -DLLVM_VP_COUNTERS_PER_SITE=6 \
    -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG"
  link gen "$work/bin/clang-warp-gen" -fprofile-generate -DCLANG_WARP_PROFILE
  echo "2/3 profile"
  train
fi
echo "3/3 optimized LLVM"
llvm pgo -DLLVM_PROFDATA_FILE="$work/warp.profdata"
link pgo "$out" -fprofile-instr-use="$work/warp.profdata"
echo "$out"
