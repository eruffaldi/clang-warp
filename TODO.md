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
- [ ] **Why the front end slows down**: too many threads for the cores, or the memory allocator?

  ```sh
  docker run --rm -v "$PWD/bench:/b" clang-warp bash /b/threads.sh
  ```

- [ ] **LLVM optimized with a profile (PGO).** Expected: about 0.8 s with `--warp-stream`. On 2 threads it saves about
  20%. It builds LLVM twice and needs 10 GB of disk; `Dockerfile.pgo` has not been run from start to end yet.

  ```sh
  docker build -t clang-warp-pgo -f Dockerfile.pgo . && docker run --rm clang-warp-pgo
  ```

- [ ] Extra: **link-time optimization of LLVM**, on top of the profile. Not written or tried yet: too slow to build on
  2 threads.
- [ ] Write the measured times in the README, in place of the estimates.

For comparison, on the same machine: clang 15.94 s, FTLC 0.33 s.

## Next optimizations

- [x] Why the front end is slower with `--warp-stream` (SQLite, 2 threads: about 0.93 s against 0.76 s). About 0.12 s
  goes into the copies of small functions that each chunk needs for inlining, work that the usual mode does later, on
  the other threads. Giving clang only the small functions that a chunk mentions, instead of all of them, produced
  identical object code and no measurable gain, so it was dropped.
- [ ] Only if the 22-thread measurements show that the front end is the limit: let the other threads import those copies.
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
