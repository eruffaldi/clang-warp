# Test history

What was measured, and what was decided from it. What is left to do is in [TODO.md](TODO.md).

Reference machine: Core Ultra 9 185H, 22 threads, WSL. Development machine: Xeon, 2 threads. Input: SQLite 3.47.2 in one
file, `-O3 -march=haswell`, unless noted. December 2026.

## Summary

| SQLite and `speedtest1`, 22 threads | First version | R1 | R4, optimized LLVM |
|---|---|---|---|
| clang 18 | 15.94 s | 16.30 s | 16.36 s |
| `full` | 2.51 s | 2.19 s | 1.59 s |
| `balanced` (default) | 1.95 s | 1.76 s | 1.36 s |
| `fast` | 1.97 s | 2.14 s | 1.17 s |
| `--warp-stream` | | 1.92 s | **1.04 s** |
| FTLC 0.4.25 | 0.33 s | 0.34 s | 0.33 s |

## Decisions

| Question | Measured | Decision |
|---|---|---|
| Smaller partitions? | first version, 22 threads: the longest went from 1.20 to 1.03 s, the total stayed at 2.0 s | no |
| Keep the 89 functions that only `sqlite3VdbeExec` calls with it? | they made the longest partition | only the small ones; huge pages too (`10908cc`): 1.95 to 1.76 s (R1) |
| Parse in parallel? | [alternative/frontend-parallel.md](alternative/frontend-parallel.md) | not adopted |
| LLVM's fast code generator (turbo)? | [alternative/turbo.md](alternative/turbo.md) | not adopted |
| Share headers between files? | [alternative/shared-headers.md](alternative/shared-headers.md) | not adopted |
| Only less inlining (threshold 45)? | SQLite builds 13% faster at no loss, but Lua runs 21% slower than with clang, not 8% ([table](alternative/turbo.md)) | no |
| Recover the slower front end of `--warp-stream`? | 2 threads: 0.93 s against 0.76 s; 0.12 s of it is copies for inlining. Offering clang only the functions a chunk mentions gave the same code and no gain | no |
| Another memory allocator? | R2: mimalloc changes nothing | no |
| Fewer threads than cores? | R2, R3: between 8 and 22 the differences are noise | no, keep all |
| Split the work better, or move it to other threads? | R3: the processor is the limit | no: reduce the work |
| LLVM optimized with a profile? | R4: 1.92 to 1.04 s with `--warp-stream`; same object code | yes, `Dockerfile.pgo` |
| Move from LLVM 18.1.3 to 23.1.8? | 2 threads: SQLite builds 10 to 13% faster | to confirm on 22 threads |
| Cut C++ files that include `<iostream>`? | 2 threads: `format-test.cc` of fmt, 9.1 to 6.7 s | yes: see below |
| Join all C files of a command by default? | 6 programs: only Lua gains | no: `-flto` turns it on |
| Cache compiled partitions for rebuilds? | not measured | no: the use here is building from scratch |
| Leave out the lifetime markers of local variables? | [alternative/no-lifetimes.md](alternative/no-lifetimes.md) | not adopted |

## LLVM 23.1.8 against 18.1.3, 2 threads

Both optimized with a profile, trained in the same way. SQLite and `speedtest1`, linked; mean and standard deviation of 8
builds (4 for `full`), 11 runs of each program.

| | LLVM 18 | LLVM 23 | |
|---|---|---|---|
| `--warp-stream`, total | 3.94 +- 0.23 s | 3.44 +- 0.22 s | -13% |
| `balanced`, total | 4.39 +- 0.59 s | 3.88 +- 0.50 s | -12% |
| `full`, total | 5.97 +- 0.08 s | 5.40 +- 0.14 s | -10% |
| `--warp-stream`, front end | 0.61 +- 0.07 s | 0.70 +- 0.11 s | |
| `--warp-stream`, optimize | 1.97 +- 0.12 s | 1.75 +- 0.12 s | -11% |
| `--warp-stream`, codegen | 5.15 +- 0.30 s | 4.30 +- 0.25 s | -17% |

The gain is in the optimizer and, above all, in the code generator. The front end is no faster, perhaps a little slower.

| Program, against clang 18 `-O3` | Instructions | Time |
|---|---|---|
| clang 23 | -1.4% | -1.7% +- 0.4 |
| `balanced`, LLVM 18 | +6.6% | +6.2% +- 0.6 |
| `balanced`, LLVM 23 | +5.1% | +3.1% +- 0.6 |
| `--warp-stream`, LLVM 18 | +7.5% | +8.5% +- 0.7 |
| `--warp-stream`, LLVM 23 | +6.3% | +5.0% +- 0.4 |
| `full`, LLVM 18 | -0.6% | -0.4% +- 0.4 |
| `full`, LLVM 23 | -0.1% | -0.1% +- 0.6 |

Checks with LLVM 23: 0 wrong of 2641 definitions and 2604 copies; output independent of `-j`; `tests/run.sh`; Lua's test
suite in four modes; zstd compresses and restores a file; SQLite's `veryquick` with `--warp-stream`, 0 errors. fmt 11.0.2
does not compile with clang 23 itself; 11.1.4 does, so the profile for LLVM 23 should use that one. Here it did not: the
profile measured above lacks most of fmt's C++.

## fmt, 2 threads

fmt 11.0.2, `-O3 -std=c++20`, optimized LLVM 18. Until now most C++ files were never cut: since GCC 13, `<iostream>` holds one
line of assembly (`.globl _ZSt21ios_base_library_initv`), and any assembly forbade partitions. Now that one form is allowed.

| `format-test.cc`, 195,416 IR instructions | Before | Now |
|---|---|---|
| Partitions | 1 | 15 |
| Build with 2 threads, Ubuntu's LLVM | 9.1 s | 6.7 s |
| Critical path, optimized LLVM: front end + longest partition | 2.4 + 5.6 s | 2.3 + 0.45 s |

All of fmt's 14 test programs built both ways give the same results: 444 tests pass. Building each of them, seven files
at once, takes as long as before on 2 threads (99 s against 101 s): the gain needs more threads than files. Not measured
on 22 threads yet.

## The whole program as one, 2 threads

Can it be on by default for C? Six programs, `-O3 -march=haswell`, optimized LLVM 18. Instructions run by a small workload,
against clang `-O3`; the times of the programs were too noisy to use.

| | Files, largest | clang | clang ThinLTO | clang LTO | clang-warp `-flto` | the same, `balanced` |
|---|---|---|---|---|---|---|
| Lua | 33, 8% | 4.6 s | 5.8 s, -10.3% | 7.4 s, -14.2% | 4.0 s, -11.4% | 2.2 s, -1.4% |
| zlib | 16, 24% | 1.9 s | 1.6 s, 0% | 2.1 s, +2.6% | 0.6 s, -0.1% | 0.4 s, +18.3% |
| lz4 | 12, 21% | 4.6 s | 3.7 s, +1.8% | 5.1 s, +0.5% | 3.1 s, 0% | 1.9 s, +30.3% |
| zstd | 40, 18% | 18.4 s | 15.7 s, -1.1% | 22.8 s, +0.2% | 8.2 s, 0% | 5.7 s, +25.1% |
| QuickJS 2026-06-04 | 8, 82% | 18.7 s | 21.2 s, +1.4% | 24.1 s, +2.7% | 9.8 s, -2.4% | 5.8 s, +3.8% |
| SQLite and `speedtest1` | 2, 99% | 21.9 s | 26.9 s, -0.6% | 28.9 s, -0.7% | 11.6 s, -1.5% | 6.5 s, +5.0% |

- **No.** Only Lua gains, and clang's own LTO gains nothing on the others either: they have few hot calls between files.
  Against `balanced` without it, the build of the larger ones takes 13 to 40% longer.
- **So `-flto` turns it on.** Who writes it asks for just this, and until now clang-warp left it to the stock clang.
- With `balanced`, functions of up to 300 IR instructions are copied for inlining instead of 60. Copying more only between
  different files kept half of Lua's gain and helped nobody else.
- `balanced` costs zlib, lz4 and zstd 18 to 30% more instructions, with or without `-flto`: they have loops to vectorize.

`tests/whole.sh` has 23 cases of names used from outside (own `malloc`, callbacks from libraries, assembly, linker sets,
`dlsym`, weak symbols) and of errors; all behave as with clang, on LLVM 18 and 23. Lua's suite passes.

## All modes on eleven C programs, 2 threads

For `--warp-advise`. `-O3 -march=haswell`, LLVM 18 optimized with a profile; mean of 3 builds, 4 for SQLite. Instructions run by a
small workload, against clang `-O3` (valgrind). Build seconds, and program:

| | clang | `fast` | default | `--warp-stream` | `full` | `-flto` |
|---|---|---|---|---|---|---|
| Lua | 6.03 | 2.85, +7.8% | 1.55, +6.8% | 1.47, +6.0% | 1.92, +0.2% | 3.80, -11.2% |
| zlib | 2.05 | 0.36, +18.7% | 0.43, +18.3% | 0.46, +18.3% | 0.66, 0% | 0.66, -0.1% |
| lz4 | 5.12 | 1.25, +28.5% | 1.49, +27.2% | 1.40, +32.8% | 2.06, 0% | 2.72, 0% |
| zstd | 19.49 | 4.29, +28.1% | 4.87, +25.1% | 6.69, +25.1% | 7.42, 0% | 8.65, 0% |
| QuickJS | 20.08 | 7.18, +5.2% | 5.08, +4.7% | 4.52, +7.3% | 7.18, -0.3% | 9.86, -2.4% |
| SQLite and `speedtest1` | 25.14 | 4.66, +4.7% | 5.37, +6.4% | 5.05, +7.3% | 8.12, -0.6% | 13.40, -1.5% |
| bzip2 | 2.65 | | 0.57, +3.0% | 0.50, -0.7% | 1.01, 0% | 1.18, +3.4% |
| Wren | 3.12 | | 0.68, -0.6% | 0.82, +2.8% | 0.92, 0% | 1.74, -1.9% |
| Duktape 2.0.1 | 12.36 | | 1.83, +25.3% | given up: 2.16 | 2.78, +10.6% | 5.13, -0.6% |
| Gravity | 5.70 | | 1.54, +2.3% | 1.62, +6.1% | 2.11, 0% | 3.53, -7.2% |
| wasm3 | 6.28 | | 1.63, +6.7% | 1.78, +3.4% | 2.27, +3.3% | 3.45, -5.6% |

C++, build only: Squirrel (12 files, 75% of the text in common) 1.41 s, 1.21 s with `--warp-layers`; ninja (33 files, 4%) 6.95
and 6.80 s.

- With 2 threads `--warp-stream` is no safe choice: 37% slower on zstd, 20% on Wren, 12% faster on bzip2.
- `full` is not always clang's speed: Duktape runs 10.6% more. With `--warp-import=300` it is level with clang, but the build
  takes twice as long, as with `-flto`.

## Header layers for C++, 2 threads

`--warp-layers` against the same command without it: `clang-warp++ -O3 -w -c` with all files, `balanced`. Time of the whole
command; runs with and without the option alternate. The machine is noisy: several points between equal runs.

| | LLVM | Without | With | |
|---|---|---|---|---|
| Ledger, 52 files | 18 | 204.8 s | 148.9 s | -27% |
| | 18 | 190.0 s | 123.8 s | -35% |
| | 18, profile | 143.6 s | 98.4 s | -31% |
| | 18, profile | 161.7 s | 112.5 s | -30% |
| | 18, profile | 143.3 s | 92.5 s | -35% |
| i2pd, 54 files | 18 | 195.8 s | 178.8 s | -9% |
| | 18, profile | 140.0 s | 140.1 s | 0% |
| | 18, profile | 132.8 s | 122.5 s | -8% |
| | 18, profile | 124.7 s | 133.0 s | +7% |
| i2pd, the other 39 | 18 | 121.6 s | 103.4 s | -15% |
| | 18, profile | 100.4 s | 93.6 s | -7% |
| fmt tests, 24 files | 18 | 65.5 s | 70.6 s | +8% |
| | 18 | 74.0 s | 74.2 s | 0% |

- Ledger with clang 18.1.3 itself, two files at a time: 195.0 s, one run.
- All 169 objects are equal, byte for byte, in every run. LLVM `Transforms/Scalar` was started twice and not finished.
- Ledger's front ends: 212 to 117 s in the last run. Memory in use at the peak: 0.5 to 0.9 GB without, 0.9 to 1.3 GB with; i2pd 1.2
  to 1.3 GB without, 1.3 to 1.8 GB with. A first version kept finished processes alive and needed 3.6 GB.
- Decision: keep it, off by default. It pays with a common header and does nothing measurable otherwise.

## Front-end options, 2 threads

SQLite with `--warp-stream`, mean and standard deviation of 8 builds. Not measured on the reference machine yet.

| | Front end | Copies on other threads | Total | `speedtest1` instructions |
|---|---|---|---|---|
| none | 1.00 +- 0.03 s | | 5.97 +- 0.16 s | 531.2 M |
| `--warp-late-copies` | 0.93 +- 0.11 s | 0.48 s | 6.13 +- 0.22 s | 531.2 M |
| [no lifetime markers](alternative/no-lifetimes.md) | 1.03 +- 0.11 s | | 5.96 +- 0.26 s | 519.4 M (-2.2%) |
| both | 0.82 +- 0.03 s | 0.49 s | 6.01 +- 0.13 s | |

The copies move work off the front end but add more than they save, so they can only pay with threads to spare. Without
lifetime markers the build is no faster; that option is no longer in the program.
`--warp-front-core` cannot be judged with two equal cores. With all options the IR check finds 0 wrong definitions and
copies, and `tests/run.sh` passes.

## How far to trust program speed

An optimized LLVM makes the same SQLite code, byte for byte apart from the version text. Yet against clang `balanced`
measured +9.7% in R1 and -1.3% in R4. So on the reference machine differences of a few percent, and even 10%, are noise.
Instructions counted on the development machine are steadier: +6.6% for `balanced`, +7.4% for `--warp-stream`.

## R1: the benchmark image

`docker run --rm clang-warp`

```
CPU: Intel(R) Core(TM) Ultra 9 185H, 22 threads
gcc-14 (Ubuntu 14.2.0-4ubuntu2~24.04.2) 14.2.0 | Ubuntu clang version 18.1.3 (1ubuntu1) | ftlc 0.4.25 (x64-linux)

SQLite 3 + speedtest1
compiler         build s  vs clang speedtest s   vs clang  result
gcc-14             22.30      0.7x       0.510      -2.7%  same
clang              16.30      1.0x       0.524      +0.0%  same
warp-full           2.19      7.4x       0.513      -2.1%  same
warp-balanced       1.76      9.3x       0.575      +9.7%  same
warp-stream         1.92      8.5x       0.549      +4.8%  same
warp-fast           2.14      7.6x       0.543      +3.6%  same
ftlc                0.34     47.4x       0.536      +2.3%  same

Lua 5.4 (33 files, one command) + its test suite
gcc-14             4.853 s  pass
clang              3.501 s  pass
warp-full          0.667 s  pass
warp-balanced      0.606 s  pass
warp-stream        0.589 s  pass
warp-fast          0.846 s  pass
ftlc               0.128 s  pass

clang-warp output does not depend on -j: ok

clang-warp: IR check: 2641 definitions, 2604 inlining copies, 0 wrong
clang-warp: IR check: 40 definitions, 4 inlining copies, 0 wrong
statics: IR check: 34 definitions, 0 inlining copies, 0 wrong (streamed)
linkage: IR check: 30 definitions, 2 inlining copies, 0 wrong (streamed)
control: IR check: 29 definitions, 2 inlining copies, 0 wrong (streamed)
always-inline:  (serial)
two-files: IR check: 10 definitions, 0 inlining copies, 0 wrong (streamed)
pragma-and-alias:  (serial)
warnings: 3 equal, in order
-g: refused with a warning
-O0: refused with a warning

clang-warp: 2 files, 296022 IR instructions, 23 partitions, 1501 locals shared, 49870 instructions imported (17%), 22 threads
  front end   0.679 s   (thread time, all files)
  plan        0.012 s
  serialize   0.097 s
  read        0.920 s
  optimize    5.034 s
  codegen    11.484 s
  longest partition 0.958 s, with lookupName
  link        0.054 s   (wall)
  total       1.784 s   (wall; compiled by 1.730 s)

clang-warp: 2 files, 0 IR instructions, 63 partitions, 0 locals shared, 0 instructions imported (0%), 22 threads
  front end   1.576 s   (thread time, all files)
  plan        0.000 s
  serialize   0.000 s
  read        0.000 s
  optimize    3.839 s
  codegen     8.544 s
  longest partition 0.830 s, with sqlite3VdbeExec
  link        0.050 s   (wall)
  total       1.821 s   (wall; compiled by 1.770 s)
```

The default mode is faster than the first version, but short of the 1.3 to 1.5 s expected. `--warp-stream` did not reach
1.0 to 1.1 s: its front end took 1.58 s while the other threads worked, against 0.68 s alone. The estimates came from a
simulation that ignored this.

## R2: number of threads and allocator

`docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/threads.sh`

```
mode    memory     threads    front  longest    total
usual   glibc            1    0.625    0.430    7.796
usual   glibc            4    0.631    0.461    2.676
usual   glibc            6    0.627    0.639    2.335
usual   glibc            8    0.618    0.566    2.019
usual   glibc           10    0.628    0.737    2.056
usual   glibc           12    0.700    0.728    1.987
usual   glibc           16    0.699    0.971    1.998
usual   glibc           22    0.685    1.201    2.011
stream  glibc            1    0.767    0.390    7.719
stream  glibc            4    0.840    0.404    2.032
stream  glibc            6    1.073    0.519    1.847
stream  glibc            8    1.293    0.604    1.629
stream  glibc           10    1.363    0.742    1.592
stream  glibc           12    1.355    0.684    1.574
stream  glibc           16    1.360    0.636    1.582
stream  glibc           22    1.324    0.682    1.547
usual   mimalloc         1    0.605    0.419    7.575
usual   mimalloc         4    0.627    0.502    2.707
usual   mimalloc         6    0.598    0.645    2.508
usual   mimalloc         8    0.674    0.664    2.238
usual   mimalloc        10    0.711    0.684    2.028
usual   mimalloc        12    0.621    0.869    1.980
usual   mimalloc        16    0.658    0.998    2.042
usual   mimalloc        22    0.658    1.111    1.891
stream  mimalloc         1    0.834    0.357    7.159
stream  mimalloc         4    1.021    0.503    2.401
stream  mimalloc         6    1.129    0.622    1.974
stream  mimalloc         8    1.301    0.640    1.654
stream  mimalloc        10    1.442    0.684    1.663
stream  mimalloc        12    1.507    0.778    1.743
stream  mimalloc        16    1.412    0.728    1.620
stream  mimalloc        22    1.413    0.755    1.627
```

Everything slows down gradually as more threads work, with either allocator. Here `--warp-stream` is 23% faster than the
default mode with 22 threads; unlike R1, `speedtest1.c` is not compiled too.

## R3: the processor or the program

`docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/scaling.sh`

"copies" are separate builds with one thread each, at the same time; user and sys are CPU seconds for each SQLite.

```
what                 N     wall     user      sys
threads              1     7.67     7.82     0.13
threads, stream      1     7.32     7.46     0.11
copies               1     7.93     8.10     0.10
threads              4     2.77     8.43     0.13
threads, stream      4     2.05     7.74     0.12
copies               4     8.97     9.10     0.11
threads              8     2.13    10.14     0.14
threads, stream      8     1.35     9.52     0.22
copies               8    13.53    13.60     0.12
threads             12     2.11    13.01     0.33
threads, stream     12     1.65    12.58     0.20
copies              12    18.56    18.43     0.21
threads             16     2.04    14.62     0.33
threads, stream     16     1.59    12.22     0.20
copies              16    22.77    22.12     0.28
threads             22     1.96    18.82     0.86
threads, stream     22     1.67    12.30     0.34
copies              22    30.86    25.51     0.4
```

Separate builds slow down even more than threads, and the system time stays low: the processor is the limit. 22 separate
builds give one SQLite every 1.4 s, about what one build with 22 threads takes.

## R4: LLVM optimized with a profile

`docker build -t clang-warp-pgo -f Dockerfile.pgo . && docker run --rm clang-warp-pgo`

```
CPU: Intel(R) Core(TM) Ultra 9 185H, 22 threads
gcc-14 (Ubuntu 14.2.0-4ubuntu2~24.04.2) 14.2.0 | Ubuntu clang version 18.1.3 (1ubuntu1) | ftlc 0.4.25 (x64-linux)

SQLite 3 + speedtest1
compiler         build s  vs clang speedtest s   vs clang  result
gcc-14             23.12      0.7x       0.526      +0.8%  same
clang              16.36      1.0x       0.522      +0.0%  same
warp-full           1.59     10.3x       0.496      -5.0%  same
warp-balanced       1.36     12.0x       0.515      -1.3%  same
warp-stream         1.04     15.8x       0.515      -1.3%  same
warp-fast           1.17     14.0x       0.527      +1.0%  same
ftlc                0.33     49.6x       0.512      -1.9%  same

Lua 5.4 (33 files, one command) + its test suite
gcc-14             4.864 s  pass
clang              3.476 s  pass
warp-full          0.508 s  pass
warp-balanced      0.520 s  pass
warp-stream        0.534 s  pass
warp-fast          0.748 s  pass
ftlc               0.124 s  pass

clang-warp output does not depend on -j: ok

clang-warp: IR check: 2641 definitions, 2604 inlining copies, 0 wrong
clang-warp: IR check: 40 definitions, 4 inlining copies, 0 wrong
statics: IR check: 34 definitions, 0 inlining copies, 0 wrong (streamed)
linkage: IR check: 30 definitions, 2 inlining copies, 0 wrong (streamed)
control: IR check: 29 definitions, 2 inlining copies, 0 wrong (streamed)
always-inline:  (serial)
two-files: IR check: 10 definitions, 0 inlining copies, 0 wrong (streamed)
pragma-and-alias:  (serial)
warnings: 3 equal, in order
-g: refused with a warning
-O0: refused with a warning

clang-warp: 2 files, 296022 IR instructions, 23 partitions, 1501 locals shared, 49870 instructions imported (17%), 22 threads
  front end   0.453 s   (thread time, all files)
  plan        0.011 s
  serialize   0.085 s
  read        1.464 s
  optimize    4.740 s
  codegen     7.844 s
  longest partition 0.831 s, with sqlite3Pragma
  link        0.054 s   (wall)
  total       1.421 s   (wall; compiled by 1.367 s)

clang-warp: 2 files, 0 IR instructions, 63 partitions, 0 locals shared, 0 instructions imported (0%), 22 threads
  front end   0.839 s   (thread time, all files)
  plan        0.000 s
  serialize   0.000 s
  read        0.000 s
  optimize    2.582 s
  codegen     5.746 s
  longest partition 0.595 s, with sqlite3VdbeExec
  link        0.055 s   (wall)
  total       1.031 s   (wall; compiled by 0.976 s)
```

More than the 20% saved on 2 threads. `Dockerfile.pgo` works from start to end.
