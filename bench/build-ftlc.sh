#!/bin/sh
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Builds FTLC from its own source (docs/build.md, without an installed ftlc) and checks its checksum.
set -e
out=$1
export FTLC_NOCACHE=1
flags="-std=c++23 -O3 -Wall -Wextra -Wno-unused-parameter"
boot="g++-14 -std=c++23 -O0 -w"
mkdir -p build/gen build/rtmemo
$boot src/tools/mkembed.cpp -o build/mkembed
build/mkembed src build/gen
$boot -Isrc -Ibuild/gen src/tools/mkimage.cpp -o build/mkimage
build/mkimage build/gen/libimage.bin build/gen/libimage_embed.cpp
$boot -Isrc -Ibuild/gen src/unity.cpp -static -o build/stage0
build/stage0 $flags -Isrc -Ibuild/gen src/unity.cpp -static -o build/stage1
top=$PWD
n=0
for f in src/tools/train/*.c src/tools/train/*.cpp; do
  for o in -O0 -O3; do
    n=$((n + 1))
    mkdir -p build/rtmemo/$n
    (cd build/rtmemo && FTLC_RTMEMO_RECORD="$PWD/$n" "$top/build/stage1" $o "$top/$f" -o /dev/null)
  done
done
build/mkembed --rtmemo build/rtmemo build/gen
memo=-DFTLC_RTMEMO_IMAGE=$(sha256sum build/gen/rtmemo.inc | cut -c1-64)
build/stage1 $flags $memo -Isrc -Ibuild/gen src/unity.cpp -static -o build/stage2
want=$(awk '$2 == "ftlc-x64-linux" { print $1 }' checksums.txt)
got=$(sha256sum build/stage2 | cut -c1-64)
[ "$want" = "$got" ] || { echo "FTLC checksum mismatch: $got, expected $want" >&2; exit 1; }
install -m 755 build/stage2 "$out"
