# Turbo: a cheaper LLVM configuration

Status: working prototype, **not adopted**. Nothing in clang-warp uses it. The code is in [`turbo/`](turbo), against
commit `f277c9f`, December 2026.

## The problem

Code generation is about 60% of the processor time of a build with the default passes, and the optimizer most of the
rest. FTLC spends about 1 s there on SQLite where clang `-O3` spends about 21 s, on one thread. How much can be saved
with settings that LLVM already has, without changing its code generator?

## Principles

1. **Settings only.** No new code in the optimizer or in the code generator.
2. **A separate mode.** The default passes stay as they are.
3. **Accept slower programs** for faster development builds, and measure by how much.

## Implementation

`--warp-pipeline=turbo` runs the default passes and passes four options to LLVM:

| Option | Effect |
|---|---|
| `-inline-threshold=45` | less inlining, so less code for everything that follows (LLVM's threshold is 225) |
| `-fast-isel` | the fast instruction selector; what it cannot do goes to the usual one |
| `-enable-misched=false` | no instruction scheduling before register allocation |
| `-disable-lsr` | no loop strength reduction |

### What was tried and left out

- **Skipping passes by the content of a function**, as FTLC does: no loops, no loop passes; one block, no GVN; no
  writes, no dead store elimination. It saved nothing. LLVM already returns early in these cases.
- **Single switches.** On their own they save 0 to 9% of code generation: the scheduler, post-allocation passes, machine
  LICM, CSE and sinking, tail duplication, block placement, a lighter register allocator.

- **Less inlining alone**, with the normal code generator. It looked free on SQLite, but not on Lua:

  | Threshold | SQLite build | program | Lua build | program | lz4 build | program | zstd build | program |
  |---|---|---|---|---|---|---|---|---|
  | 225 (default) | 6.3 s | +6% | 1.6 s | +8% | 1.6 s | +3% | 5.2 s | +10% |
  | 100 | -7% | +4% | -10% | +18% | -2% | +4% | -9% | +14% |
  | 45 | -13% | +6% | -14% | +21% | 0% | +2% | -8% | +11% |

  Build: change against 225. Program: time against clang `-O3`, best of 9, with 1 to 2 points of noise. For Lua the
  instruction count agrees: +5% with 225, +18 to 19% with the others.

## Results

SQLite 3.47.2 with `speedtest1`, `-O3 -march=haswell`, on a 2-thread Xeon, with Ubuntu's LLVM:

| | Default | Turbo |
|---|---|---|
| Build | 6.1 s | 4.3 s |
| Build with `--warp-stream` | 5.7 s | 3.9 s |

Program speed against clang `-O3`:

| Program | Default | Turbo |
|---|---|---|
| SQLite (`speedtest1`) | 6 to 7% slower | 10 to 12% slower |
| lz4 | the same | 14% slower |
| Lua | 2% slower | 19% slower |
| zstd | 4% slower | 26% slower |
| Loops that clang vectorizes | 3 to 5 times slower | about 6 times slower |

Correctness:

- SQLite's `veryquick` (330,214 tests, 0 errors), Lua's test suite and four of fmt's test programs pass; lz4 and zstd
  restore a 9 MB file exactly.
- LLVM's machine code verifier finds nothing wrong in SQLite.
- 133 random C programs from csmith, each in three turbo variants and with the default passes, give the results of
  `clang -O0` ([`turbo/fuzz.py`](turbo/fuzz.py)).

## Why it was not adopted

- **The programs lose too much.** SQLite was the lucky case: other programs lose 14 to 26%.
- **It is less tested.** LLVM uses the fast selector mostly for unoptimized code. 133 random programs are far too few to
  trust the combination; thousands would be needed.
- **The gain is bounded.** Code generation remains the largest part, and FTLC is still several times faster.

## What is worth keeping

- `fuzz.py` compares any mode of the compiler with clang on random programs.

## Try it

From the root of the repository, at commit `f277c9f` or a later one where the patch still applies:

```sh
git apply alternative/turbo/clang-warp.patch
cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
ninja -C build
build/clang-warp --warp-pipeline=turbo --warp-time -O3 file.c -o program
python3 alternative/turbo/fuzz.py build/clang-warp 480      # seconds; needs csmith and libcsmith-dev
```
