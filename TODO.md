# To do

What was measured and decided so far is in [test_history.md](test_history.md).

## Tests on the 22-thread machine

The machine should do nothing else meanwhile. Add each table to `test_history.md`, as R5, R6 and R7.

- [ ] **0. Before `git pull`**: name the optimized LLVM 18 that is still in the build cache, so as not to build it again.
  If this starts a long build, the cache is gone: stop it, and leave out `--build-arg LLVM=clang-warp-llvm` in test 1.

  ```sh
  docker build --target build -t clang-warp-llvm -f Dockerfile.pgo .
  git pull
  docker build -t clang-warp .
  ```

- [ ] **1. R5: the final benchmark, on LLVM 18.** About 12 minutes. It gives mean, standard deviation and worst case for
  the first time. Expected: about 1.04 s for `warp-stream` and 1.36 s for `warp-balanced`.

  ```sh
  docker build --build-arg LLVM=clang-warp-llvm -t clang-warp-pgo -f Dockerfile.pgo .
  docker run --rm clang-warp-pgo
  ```

- [ ] **2. R6: the two front-end options.** `stream-core` gives the front end a core of its own, `stream-late` lets other
  threads make the inlining copies, `stream-all` does both. If they are not faster than `warp-stream`, move them to
  `alternative/`.

  ```sh
  docker run --rm -e COMPILERS="warp-stream stream-core stream-late stream-all" clang-warp-pgo
  ```

- [ ] **3. R7: LLVM 23.1.8.** The build is long, as the first time: it builds LLVM twice. The image has never been built
  from start to end. Expected: about 0.9 s for `warp-stream`, and programs slightly faster than in R5.

  ```sh
  docker build --progress=plain --build-arg VERSION=23 -t clang-warp-pgo23 -f Dockerfile.pgo .
  docker run --rm -e COMPILERS="clang clang-23 warp-full warp-balanced warp-stream ftlc" clang-warp-pgo23
  ```

- [ ] **4. R8: a large C++ file.** Rebuild first, as in test 0 and 1. Expected with 22 threads: from about 8 to 3 or 4 s.

  ```sh
  git clone --depth 1 -b 11.0.2 https://github.com/fmtlib/fmt && cd fmt
  for c in "clang++-18" "clang-warp++ --warp-time"; do
    time docker run --rm -v "$PWD:/work" clang-warp-pgo $c -O3 -std=c++20 -w -Iinclude -Itest -Itest/gtest \
      -c test/format-test.cc -o /tmp/x.o
  done
  ```

In each table every result must say `same` or `pass`, and every IR check `0 wrong`.

## Then

- [ ] Write the new times in the README; if R7 confirms the gain, make LLVM 23 the default.
- [ ] **`-flto`**: measure it on 22 threads, where joining the files on one thread may count more. Then C++ and `-g`.

  ```sh
  docker run --rm -e COMPILERS="clang clang-lto warp-full warp-lto ftlc" clang-warp-pgo
  ```

- [ ] **Make `--warp-stream` the default** where it helps: few, large C files. With the optimized LLVM it is 24% faster on
  SQLite and 3% slower on Lua, whose 33 files already compile in parallel.
- [ ] **Link-time optimization of LLVM**, on top of the profile, to reduce the work further. Not written yet.

- [ ] **`--warp-layers` on 22 threads.** Not measured. The common start is read by one thread while the others wait, so the
  gain may be smaller. Any C++ project whose files all start with the same header will do; run each line three times:

  ```sh
  time clang-warp++ -O3 <options> -c src/*.cc
  time clang-warp++ --warp-layers -O3 <options> -c src/*.cc
  ```

## 2027

- [ ] **More data for `--warp-advise`.** Almost all of it is from 2 threads, where the modes differ less. First the programs in
  the image, then your own; each run ends with a line for `src/measured.h`. Build the image again first.

  ```sh
  docker run --rm -w /src/lua clang-warp-pgo bash -c 'evaluate -r "{} -e \"for i=1,2e6 do t={i} end\"" Lua clang-warp -O3 \
    -march=haswell -DLUA_USE_POSIX $(ls *.c | grep -v "onelua\|ltests") -lm'
  docker run --rm -w /src/sqlite clang-warp-pgo evaluate -r '{} --memdb --size 3' SQLite clang-warp -O3 -march=haswell \
    sqlite3.c speedtest1.c -lm
  docker run --rm -v "$PWD:/work" clang-warp-pgo evaluate -r '{} <arguments>' <name> clang-warp -O3 <options and files>
  ```

- [ ] **Choose the mode by itself** (`--warp-auto`): when the advice has proved right with that data. Never a slower program
  without being asked: only `--warp-layers`, which makes the same objects, can be automatic without a doubt.
- [ ] **A build server** that is told which files changed, or watches them, and builds again only what is needed.
  - It keeps the state of clang after the headers, as `--warp-layers` does with `fork`, so a changed file starts from there.
  - It keeps compiled partitions, by the hash of their IR. The planner must first be made stable: today a new function may
    move the borders of the partitions after it.
  - With a small client in place of the compiler, `make` could use it too, one file at a time. `--warp-layers` cannot do that.
  - The test: after any series of edits, the output must be that of a build from scratch, byte for byte.

  This reopens the decision not to cache partitions, taken when the only use was building from scratch.

## Backlog

- [ ] **Put the repository in order.** Either sort the modes by use, as in the [2026 milestone](CHANGELOG.md#milestone-2026), or settle on
  one and remove the rest.

- [ ] **Header layers for C++, next step.** `--warp-layers` shares starts that are already equal: a third less time in Ledger,
  nothing clear without a common header. To decide: whether to read standard headers first, step 3 of
  [design/header-layers.md](design/header-layers.md). The prototype saves 6 to 20% of front-end time there.
