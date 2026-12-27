# Shared standard headers for C++

Status: working prototype, **not adopted**. Nothing in clang-warp uses it. The code is in
[`shared-headers/`](shared-headers), against commit `f277c9f`, December 2026.

## The problem

FTLC reads each header once for the whole program. clang-warp compiles all the files of a command in one process, but
clang still analyzes the same headers again for every file. How much does that cost, and can it be shared?

| Project | Files | Reading headers, share of clang's time |
|---|---|---|
| Lua | 33 | 7% |
| zstd | 40 | 7% |
| fmt and its tests | 14 | 18% |

In C there is nothing to gain: a small file of Lua spends 10 ms in the whole front end. Only C++ is worth the effort.

## Principles

1. **clang's own format.** The shared part is an ordinary precompiled header (PCH), written and read by clang. Only its
   choice and its handling are new.
2. **Standard headers only.** They are the same for every file and do not change between builds.
3. **Fall back.** A file that fails with the shared headers is compiled again without them.

## Implementation

| Step | What it does |
|---|---|
| Group | Puts together the C++ files of a command whose options are equal; it needs three or more. |
| Scan | Follows the `#include` lines of the sources and of the project's headers, as text, and collects the standard headers they name. |
| Exclude | Leaves out a file that defines a macro before its first `#include`, and the whole group if the program sets a macro that configures the library, such as `_GLIBCXX_...`, `..._SOURCE` or `NDEBUG`. |
| Build | Compiles the collected headers to a PCH with `-fpch-instantiate-templates`, so that common template instances are shared too. |
| Keep | Stores it in `~/.cache/clang-warp`, or `CLANG_WARP_CACHE`, under a hash of the LLVM version, the options and the list of headers. |
| Use | Gives it to each file as clang's implicit PCH. clang checks that options and headers still match. |
| Recover | If every file fails with it, deletes it, so that the next build makes a new one. |

## Results

Thirteen files of fmt 11.0.2 with `-O3 -std=c++20`, on a 2-thread Xeon, best times; twelve of them used the headers:

| | Without | With, first build | With, later builds |
|---|---|---|---|
| Making the headers | | 2.7 s | |
| Front end, sum over threads | 58.6 s | 41.3 s | 38.3 s |
| Build | 67.0 s | 62.2 s | 55.3 s |

- **The code is the same.** In five files compiled without partitions, all 870 functions are equal. With partitions the
  functions of a file can be grouped in another way, so some are inlined differently.
- Four of fmt's test programs pass. Errors in the source are reported as clang reports them.

## Why it was not adopted

- **It does nothing for C**, and so nothing for SQLite, the target of this project.
- **It can hide a mistake.** Every file sees all the shared headers, so one that forgets a standard `#include` may
  compile. The text scan of macros is also an approximation: it does not follow conditions.
- **It adds a state on disk.** The cache grows with each project and set of options (20 MB for fmt) and nothing cleans it.
- **With many threads the first build gains little or nothing**, because all files wait for the headers. This was not
  measured.
- **Build systems already offer it.** CMake's `target_precompile_headers` gives most of the gain, under the control of
  the project.

## What is worth keeping

- The measurements: in C, headers are not worth optimizing.
- `-fpch-instantiate-templates` matters: in a manual test the front end went from 57 s to 46 s with a plain PCH, and to
  37 s with the instances.

## Try it

From the root of the repository, at commit `f277c9f` or a later one where the patch still applies:

```sh
cp alternative/shared-headers/share-headers.h src/
git apply alternative/shared-headers/clang-warp.patch
cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
ninja -C build
build/clang-warp++ --warp-share-headers --warp-time -O2 a.cc b.cc c.cc -o program
```
