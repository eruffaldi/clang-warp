# clang-warp

A faster way to run clang 18: one process, partitions of each file compiled in parallel, lld in memory.
It brings to clang the structure that makes [FTLC](https://github.com/rysana-os/ftlc) fast. It does not
replace LLVM's instruction selection, which is now most of the time.

## Run it

```sh
docker build -t clang-warp .        # also builds FTLC from source, for the comparison
docker run --rm clang-warp          # benchmark: SQLite and Lua, gcc-14, clang, clang-warp, ftlc
docker run --rm -v "$PWD:/work" clang-warp clang-warp -O3 main.c -o app
```

`RUNS` (builds with each compiler, 10), `SPEED_RUNS` (runs of each program, 30), `COMPILERS`, `SIZE`, `MARCH` and `JOBS`
change the benchmark: `docker run --rm -e RUNS=20 clang-warp`. `DATA=<file>` saves every single time.

Without Docker, on Ubuntu 24.04, install the packages in the Dockerfile, then:

```sh
cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
ninja -C build
```

## Use

Options are clang's; `clang-warp++` links the C++ library. `CC=clang-warp CXX=clang-warp++` works with `-c`.

| Option | Meaning |
|---|---|
| `-j <n>` | threads (default: all cores); the output does not depend on it |
| `--warp-pipeline=balanced` | short list of optimizer passes, no vectorizer (default) |
| `--warp-pipeline=fast` | shorter still |
| `--warp-pipeline=full` | clang's own `-O1`/`-O2`/`-O3` passes on every partition |
| `--warp-stream` | compile one C file while it is parsed (experimental, see below) |
| `--warp-check-ir` | the same, and compare all its IR with that of the whole file |
| `--warp-front-core` | with `--warp-stream`: a fast core of its own for the front end (experiment) |
| `--warp-late-copies` | with `--warp-stream`: other threads make the inlining copies (experiment) |
| `-flto`, `-flto=thin` | optimize all C files of the command as one program, see below |
| `--warp-whole` | the same without `-flto`: also for C++, and with the `balanced` passes (experiment) |
| `--warp-layers` | C++ files of one command that start with the same lines share the reading of them (experiment) |
| `--warp-advise` | compile nothing, and say which of these options suit the files, see below |
| `--warp-time` | time of each phase |
| `--warp-verify` | check the IR of every partition |

### Which options?

Put `--warp-advise` before the options and files of a command:

```sh
clang-warp --warp-advise -O3 sqlite3.c speedtest1.c -lm
```

It runs the front end on C files and the preprocessor on C++ files, compiles nothing, and names the options for the fastest
build and for the fastest program. The advice comes from the programs measured so far, in [src/measured.h](src/measured.h):
what paid for the most similar one. How much speed a program loses with the default passes cannot be told from its
sources, so it gives the range instead. To know, measure it; `{}` stands for the program:

```sh
bench/evaluate.sh -r '{} -9 < big.txt' zlib clang-warp -O3 *.c test/minigzip.c
docker run --rm -v "$PWD:/work" clang-warp evaluate -r '{} -9 < big.txt' zlib clang-warp -O3 ...    # in Docker
```

That builds the program in each mode, counts the instructions it runs, says what following the advice costs, and prints a
line for `src/measured.h`.

## How it works

1. clang's front end makes unoptimized IR, one thread per file.
2. The planner groups functions into partitions in source order. It keeps together what cannot be split
   (COMDATs, aliases, computed-goto tables), picks small callees to import for inlining, and gives local
   symbols used by several partitions a hidden, unique name.
3. The module is written to memory once. Each partition reads it lazily in its own `LLVMContext`, loads only its
   functions and imports, then inlines, optimizes and generates code. Inlining is therefore parallel too.
4. lld links from memory.

The phases of clang, which of them each mode changes, and where more cores help:

![The four phases of clang, what each clang-warp mode changes in them, and the time with 1 to 22 threads](docs/phases.svg)

## Streaming

With many threads, one large file waits for clang to parse it. With `--warp-stream`, clang still parses it once and on
one thread, but closes a module as soon as it holds enough functions, gives it to a free thread, and goes on with a new
module in a new `LLVMContext`. Nothing is written or read back.

- Every function and variable has one definition; static names that later chunks may mention become hidden symbols.
- Small static functions are offered again to later chunks for inlining. A function defined later in the file cannot be
  inlined into an earlier chunk.
- `--warp-check-ir` also compiles the file whole, and compares every definition and inlining copy.
- Plain C only. C++, `-g`, `-O0`, aliases, file-scope assembly and some `always_inline` functions use the usual way.

SQLite on 2 threads takes about 10% less than in the usual way. `speedtest1` runs 7.4% more instructions than with clang
`-O3`, against 6.6% in the usual way. On a 22-thread
laptop it was 9% slower in one benchmark and 15 to 23% faster in two others, and 24% faster with the optimized LLVM below.
A different scheme that parses in parallel is described in [alternative/](alternative/frontend-parallel.md).

## Whole program

`clang-warp -O3 -flto *.c -o app` joins the IR of all files in memory, makes local every name that nothing outside can see,
drops what nobody uses, and cuts the result into partitions. It uses clang's own passes (`full`) unless `--warp-pipeline` says
otherwise. On 2 threads it takes 40 to 70% less time than clang `-flto`, and the programs run about the same number of
instructions.

- It is worth it for programs that call small functions across files all the time: Lua gains 11%. zlib, lz4, zstd, QuickJS
  and SQLite gain 0 to 2%, with clang's own LTO too. So it is not on by default.
- The names that must stay come from the symbol tables of the libraries and objects on the link line, from assembly, and from
  custom sections. `-rdynamic` keeps all of them.
- C++, `-g`, `-O0`, `-c`, `-shared` and unusual linker options go to the stock clang, and so does everything whose link fails.

## An optimized LLVM

`pgo/build.sh <work dir>` builds the parts of LLVM 18.1.3 that clang-warp needs twice: once to collect a profile while it
compiles Lua, zlib, lz4, zstd and fmt, then optimized with it. `Dockerfile.pgo` does the same in a container. It takes
about two hours on 2 threads and 10 GB of disk.

| SQLite, 2 threads | Ubuntu's LLVM | With the profile |
|---|---|---|
| usual way | 6.26 s | 4.99 s |
| `--warp-stream` | 5.77 s | 4.64 s |
| `--warp-pipeline=full` | 9.42 s | 7.38 s |

On 22 threads it saves more: see the results.

SQLite is not in the profile. The object code for it is the same, byte for byte, apart from the version text.

`LLVM=23 pgo/build.sh <work dir>` does the same with LLVM 23.1.8; with Docker, `--build-arg VERSION=23`. On 2 threads
SQLite then builds 10 to 13% faster than with the optimized LLVM 18, and runs slightly faster too:
see [test_history.md](test_history.md). Not measured on the 22-thread machine yet. clang-warp's own `CMakeLists.txt` still
uses the system's LLVM 18.

## Limits

- `balanced` and `fast` do not vectorize loops: use `full` for numeric code.
- The front end of a single file is serial; `--warp-stream` overlaps it with the rest.
- Linux x86-64 only. Sanitizers, LTO, profiling, `-S` and `-E` go to the stock clang.
- `-g` passes the Lua tests, but the debug information has not been checked in a debugger.
- Experimental: not a qualified tool. Use a stock compiler for release builds.

## Results

`docker run --rm clang-warp`, `-O3 -march=haswell`, December 2026. "Program" is `speedtest1` time against clang.

| SQLite 3.47.2 | Core Ultra 9 185H, 22 threads, WSL | With the optimized LLVM | Program |
|---|---|---|---|
| gcc-14 | 22.30 s | | -2.7%, +0.8% |
| clang 18 | 16.30 s | | |
| clang-warp full | 2.19 s (7.4x) | 1.59 s (10.3x) | -2.1%, -5.0% |
| clang-warp balanced | 1.76 s (9.3x) | 1.36 s (12.0x) | +9.7%, -1.3% |
| clang-warp stream | 1.92 s (8.5x) | 1.04 s (15.8x) | +4.8%, -1.3% |
| clang-warp fast | 2.14 s (7.6x) | 1.17 s (14.0x) | +3.6%, +1.0% |
| FTLC 0.4.25 | 0.34 s (47x) | | +2.3%, -1.9% |

The last column is the speed of the compiled program, not of the compiler: how much longer or shorter SQLite's
`speedtest1` takes than when clang `-O3` builds it. Negative is faster, positive is slower. The first value is from the
benchmark with Ubuntu's LLVM (R1), the second from the one with the optimized LLVM (R4), each the best of 5 runs.

An optimized LLVM makes the same SQLite code, so the two values of a clang-warp row should be equal: how far apart they
are, up to 11 points, is the noise of this machine. Do not read a few percent as a gain or a loss. Counting
instructions on the 2-thread machine, `balanced` runs 6.6% more than clang and `stream` 7.4% more.

The benchmark now gives the mean, standard deviation and worst case of many runs, for the builds and for the program,
and a 95% range for the difference from clang. This table is older than that.

More threads would not help here. When 22 separate one-thread builds run at once, the processor finishes one SQLite
every 1.4 s, about what one build with 22 threads takes: only less work makes it faster, and the optimized LLVM is that.
The measurements are in [test_history.md](test_history.md); `bench/threads.sh` and `bench/scaling.sh` repeat them.

What changed over time, and why, is in [CHANGELOG.md](CHANGELOG.md).

## Checks

Lua's test suite (7 configurations), fmt 11.0.2's test programs (11) and SQLite's `veryquick` (330,215 tests, 0
errors) pass. The Docker benchmark repeats the Lua suite and compares SQLite's `speedtest1` verification hash;
the fmt and `veryquick` runs were done outside it.

`--warp-stream` passes the same Lua and SQLite tests; `tests/run.sh` checks it on the difficult cases of C.

## License

Apache License v2.0 with LLVM Exceptions, the same as clang: see [LICENSE](LICENSE). FTLC, which the Docker image
builds for comparison only, has its own license.
