# To do

## To confirm on the 22-thread machine (Emanuele)

Core Ultra 9 185H, WSL. Everything below was measured on 2 threads; the figures for 22 threads are estimates.

- [X] **The new benchmark image.** It has not been built since `--warp-stream` was added to it.

  ```sh
  git pull && docker build -t clang-warp . && docker run --rm clang-warp
  ```

  Executed See Result R1
- [x] **The shorter slowest partition and huge pages** (`10908cc`). Before: 1.95 s in total, `longest partition` 1.2 s,
  `read` 2.0 s. Expected: 1.3 to 1.5 s in total. If `read` stays high, the threads still contend for memory.

  Measured (R1): 1.76 s in total, `longest partition` 0.96 s, `read` 0.92 s. Better than before, short of the estimate.

- [x] **`--warp-stream`** (row `warp-stream`). Expected: 1.0 to 1.1 s. Every result must say `same`, and every test pass.

  Measured (R1): 1.92 s, not faster than the default. Results and tests are right. The front end takes 1.58 s while the
  other threads work, against 0.68 s in the default mode, where it runs first.
- [x] **Why the front end slows down**: too many threads for the cores, or the memory allocator?

  ```sh
  docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/threads.sh
  ```

  Measured (R2): not the allocator, as mimalloc changes nothing. Everything slows down gradually as more threads work:
  from 1 to 22 threads the front end with `--warp-stream` goes from 0.77 to 1.32 s, the longest partition in the default
  mode from 0.43 to 1.20 s. Beyond 8 to 12 threads the total hardly improves: 1.55 s with `--warp-stream`, 2.0 s without.
- [x] **Is the processor the limit, or do the threads of one process hinder each other?**

  ```sh
  docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/scaling.sh
  ```
  
  Measured (R3): the processor. Separate builds slow down even more than threads: 8.1 CPU seconds for each SQLite alone,
  25.5 with 22 at once, against 12.3 to 18.8 with 22 threads. The system time stays low. 22 separate builds give one
  SQLite every 1.4 s, so splitting the work better cannot gain much: there must be less work.
- [X] **LLVM optimized with a profile (PGO).** Expected: about 0.8 s with `--warp-stream`. On 2 threads it saves about
  20%. It builds LLVM twice and needs 10 GB of disk; `Dockerfile.pgo` has not been run from start to end yet.

  ```sh
  docker build -t clang-warp-pgo -f Dockerfile.pgo . && docker run --rm clang-warp-pgo
  ```

  Measured (R4): 1.04 s with `--warp-stream` (1.92 s in R1, 1.55 to 1.67 s in R2 and R3), 1.36 s in the default mode
  (1.76 s), 1.59 s with `full` (2.19 s). More than the 20% seen on 2 threads. All results and tests are right, and
  `Dockerfile.pgo` works from start to end.
- [ ] Extra: **link-time optimization of LLVM**, on top of the profile. Not written or tried yet: too slow to build on
  2 threads.
- [x] Write the measured times in the README, in place of the estimates.

For comparison, on the same machine: clang 15.94 s, FTLC 0.33 s.

## Next optimizations

- [x] Why the front end is slower with `--warp-stream` (SQLite, 2 threads: about 0.93 s against 0.76 s). About 0.12 s
  goes into the copies of small functions that each chunk needs for inlining, work that the usual mode does later, on
  the other threads. Giving clang only the small functions that a chunk mentions, instead of all of them, produced
  identical object code and no measurable gain, so it was dropped.
- [x] Let the other threads import those copies: not worth it, as R3 shows that moving work does not help.
- [ ] Make `--warp-stream` the default for the files it can handle? With the optimized LLVM it is 24% faster on SQLite and
  3% slower on Lua, whose 33 files already compile in parallel.
- [ ] A cache of compiled partitions, for rebuilds after an edit.

# Result R1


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

# Result R2 

docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/threads.sh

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

# Result R3 scaling


docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/scaling.sh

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


# Result R4 PGO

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
