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

## Backlog

- [ ] **Read a common start of C++ files only once.** Not started; to be discussed again.

  A header can mean something else after other headers or macros, so headers cannot be shared one by one. What can be
  shared is the identical start of several files: same `#include` lines, same order, same macros and options. clang then
  reaches the same state, for Boost as for the standard library, and no missing `#include` is hidden.

  How much of the text to read is such a start (measured on the preprocessed text, macros included):

  | Project | Files | Shared start |
  |---|---|---|
  | Ledger `112bdbc`, one common header first | 54 | 91% |
  | i2pd `b8abc5a`, no common header | 93 | 21% |

  Eight files of Ledger, clang 18 with a precompiled header, sums, 2 threads:

  | | Front end | Whole compilation |
  |---|---|---|
  | Without | 28.8 s | 54.0 s |
  | Shared start | 18.3 s | 42.3 s |
  | Also with its template instances | 11.3 s | 34.8 s |

  Making the shared part takes 2.4 to 3.3 s, once. The machine code is identical in all eight files with the shared start
  alone; with the instances it differs in five. Find out why before using them.

  It helps only projects with a common header first, and those can already precompile it with CMake, as Ledger does. What
  clang-warp could add is to find the start by itself, with nothing to configure and nothing kept on disk.
  See also [alternative/shared-headers.md](alternative/shared-headers.md), which shared standard headers only.
