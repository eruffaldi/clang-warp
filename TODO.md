# To do

What was measured and decided so far is in [test_history.md](test_history.md).

- [ ] **Measure the two front-end options on the 22-thread machine.** With `--warp-stream` and the optimized LLVM the
  front end is 0.84 s of the 1.03 s. `stream-core` and `stream-late` turn on one option each, `stream-all`
  both. If they gain nothing, move them to `alternative/`. The machine should do nothing else.

  ```sh
  # Before "git pull", if the build cache still has the optimized LLVM: give it a name, so as not to build it again.
  docker build --target build -t clang-warp-llvm -f Dockerfile.pgo .
  git pull
  docker build -t clang-warp .
  docker build --build-arg LLVM=clang-warp-llvm -t clang-warp-pgo -f Dockerfile.pgo .
  docker run --rm -e COMPILERS="warp-balanced warp-stream stream-core stream-late stream-all ftlc" clang-warp-pgo
  ```

- [ ] **LLVM 23.1.8 on the 22-thread machine.** On 2 threads it builds SQLite 13% faster with `--warp-stream`. It builds
  LLVM twice, as the first time.

  ```sh
  docker build -t clang-warp .
  docker build --build-arg VERSION=23 -t clang-warp-pgo23 -f Dockerfile.pgo .
  docker run --rm -e COMPILERS="clang clang-23 warp-full warp-balanced warp-stream ftlc" clang-warp-pgo23
  ```

- [ ] **Make `--warp-stream` the default** where it helps: few, large C files. With the optimized LLVM it is 24% faster on
  SQLite and 3% slower on Lua, whose 33 files already compile in parallel.
- [ ] **Link-time optimization of LLVM**, on top of the profile, to reduce the work further. Not written yet; to build and
  measure on the 22-thread machine.
