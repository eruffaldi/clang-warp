# No lifetime markers

Status: working experiment, **not adopted**. Nothing in clang-warp uses it. The code is in
[`no-lifetimes/`](no-lifetimes), against commit `7353e87`, December 2026.

## The problem

With `--warp-stream` the front end is most of the build time. clang marks in the IR where each local variable begins and
ends its life. Without these markers there is less IR to make and to read: is the build faster?

## Principles

Use a switch that clang already has, and change nothing in the optimizer or in the code generator.

## Implementation

`--warp-no-lifetimes` sets clang's `DisableLifetimeMarkers` for every file, with or without `--warp-stream`.

## Results

SQLite 3.47.2, `--warp-stream`, 2 threads, mean and standard deviation of 8 builds:

| | With markers | Without |
|---|---|---|
| Front end | 1.00 +- 0.03 s | 1.03 +- 0.11 s |
| Whole build | 5.97 +- 0.16 s | 5.96 +- 0.26 s |
| Instructions run by `speedtest1` | 531.2 M | 519.4 M (-2.2%) |

The IR check found 0 wrong definitions and copies, and `tests/run.sh` passed. Not measured: other programs, running
time, stack use, and the 22-thread machine.

## Why it was not adopted

- It does not make the build faster, which was its purpose.
- LLVM uses the markers to give the same stack space to variables that are never alive together. Without them functions
  may need more stack, which matters for deep recursion and small stacks.
- The gain in the program is small, and known for SQLite only.

## What to keep

The markers cost SQLite about 2% of its instructions with the short `balanced` list of passes.

## Try it

```sh
git checkout 7353e87
git apply <(git show main:alternative/no-lifetimes/clang-warp.patch)
cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm && ninja -C build
build/clang-warp --warp-stream --warp-no-lifetimes -O3 -c sqlite3.c
```
