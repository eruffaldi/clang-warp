// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// The programs that --warp-advise knows. Its advice is what was best for the most similar of them, so a new line here can
// change it. bench/evaluate.sh measures a program and prints its line.

#pragma once

struct Measured {
  const char *name;
  bool cxx;
  unsigned threads;
  // What the sources look like; "Features" in advise.h says what each number is.
  unsigned files;
  uint64_t insts;
  double largest, common;
  // Seconds to build with -O3; 0: not measured.
  double clang, normal, stream, full, whole, layers;
  // Instructions that the program runs, in % against clang -O3; "none": not measured.
  double runNormal, runStream, runFull, runWhole;
};
constexpr double none = 1000;

static const Measured measured[] = {
    // C: LLVM 18 optimized with a profile, mean of 3 builds, SQLite of 4; 22 threads: one build on a Core Ultra 9 185H.
    //                files   insts largest common  clang normal stream  full whole layers   program
    {"Lua", false, 2, 33, 72592, 0.17, 0,       6.03, 1.55, 1.47, 1.92, 3.80, 0,       6.8, 6.0, 0.2, -11.2},
    {"Lua", false, 22, 33, 72592, 0.17, 0,      3.48, 0.52, 0.53, 0.51, 0, 0,          6.8, 6.0, 0.2, -11.2},
    {"zlib", false, 2, 16, 28972, 0.28, 0,      2.05, 0.43, 0.46, 0.66, 0.66, 0,       18.3, 18.3, 0.0, -0.1},
    {"lz4", false, 2, 12, 39948, 0.25, 0,       5.12, 1.49, 1.40, 2.06, 2.72, 0,       27.2, 32.8, 0.0, 0.0},
    {"zstd", false, 2, 40, 157339, 0.17, 0,     19.49, 4.87, 6.69, 7.42, 8.65, 0,      25.1, 25.1, 0.0, 0.0},
    {"QuickJS", false, 2, 8, 232895, 0.84, 0,   20.08, 5.08, 4.52, 7.18, 9.86, 0,      4.7, 7.3, -0.3, -2.4},
    {"SQLite", false, 2, 2, 296022, 0.98, 0,    25.14, 5.37, 5.05, 8.12, 13.40, 0,     6.4, 7.3, -0.6, -1.5},
    {"SQLite", false, 22, 2, 296022, 0.98, 0,   16.36, 1.36, 1.04, 1.59, 0, 0,         6.4, 7.3, -0.6, -1.5},
    {"Wren", false, 2, 28, 35768, 0.30, 0,      3.12, 0.68, 0.82, 0.92, 1.74, 0,       -0.6, 2.8, 0.0, -1.9},
    {"bzip2", false, 2, 8, 28143, 0.25, 0,      2.65, 0.57, 0.50, 1.01, 1.18, 0,       3.0, -0.7, 0.0, 3.4},
    {"Gravity", false, 2, 25, 127873, 0.21, 0,  5.70, 1.54, 1.62, 2.11, 3.53, 0,       2.3, 6.1, 0.0, -7.2},
    {"wasm3", false, 2, 20, 128469, 0.52, 0,    6.28, 1.63, 1.78, 2.27, 3.45, 0,       6.7, 3.4, 3.3, -5.6},
    // --warp-stream gives Duktape up, so its time says nothing about programs of this shape.
    {"Duktape", false, 2, 3, 137747, 0.99, 0,   12.36, 1.83, 0, 2.78, 5.13, 0,         25.3, none, 10.6, -0.6},
    // C++: only the time of the build was measured. Means of 3 runs for Ledger and i2pd, 1 for its other files, 2 for fmt, 2 for ninja, 3 for Squirrel.
    {"Ledger", true, 2, 52, 0, 0.02, 0.86,      195.0, 149.5, 0, 0, 0, 101.1,          none, none, none, none},
    {"Squirrel", true, 2, 12, 0, 0.24, 0.75,    0, 1.41, 0, 1.91, 0, 1.21,             none, none, none, none},
    {"i2pd", true, 2, 54, 0, 0.03, 0.10,        0, 132.5, 0, 0, 0, 131.9,              none, none, none, none},
    {"i2pd, others", true, 2, 39, 0, 0.05, 0.21, 0, 100.4, 0, 0, 0, 93.6,              none, none, none, none},
    {"ninja", true, 2, 33, 0, 0.05, 0.04,       0, 6.95, 0, 7.99, 0, 6.80,             none, none, none, none},
    {"fmt tests", true, 2, 24, 0, 0.05, 0.05,   0, 69.8, 0, 0, 0, 72.4,                none, none, none, none},
};
