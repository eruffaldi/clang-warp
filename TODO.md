# To do

## To confirm on the 22-thread machine (Emanuele)

Core Ultra 9 185H, WSL. Everything below was measured on 2 threads; the figures for 22 threads are estimates.

- [ ] **The new benchmark image.** It has not been built since `--warp-stream` was added to it.

  ```sh
  git pull && docker build -t clang-warp . && docker run --rm clang-warp
  ```

- [ ] **The shorter slowest partition and huge pages** (`10908cc`). Before: 1.95 s in total, `longest partition` 1.2 s,
  `read` 2.0 s. Expected: 1.3 to 1.5 s in total. If `read` stays high, the threads still contend for memory.
- [ ] **`--warp-stream`** (row `warp-stream`). Expected: 1.0 to 1.1 s. Every result must say `same`, and every test pass.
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
