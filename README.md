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

`RUNS`, `SIZE`, `MARCH` and `JOBS` change the benchmark: `docker run --rm -e JOBS=10 clang-warp`.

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
| `--warp-time` | time of each phase |
| `--warp-verify` | check the IR of every partition |

## How it works

1. clang's front end makes unoptimized IR, one thread per file.
2. The planner groups functions into partitions in source order. It keeps together what cannot be split
   (COMDATs, aliases, computed-goto tables), picks small callees to import for inlining, and gives local
   symbols used by several partitions a hidden, unique name.
3. The module is written to memory once. Each partition reads it lazily in its own `LLVMContext`, loads only its
   functions and imports, then inlines, optimizes and generates code. Inlining is therefore parallel too.
4. lld links from memory.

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
`-O3`, against 6.6% in the usual way. With 22 threads a simulation from the measured chunks gives about 25% less.
A different scheme that parses in parallel is described in [alternative/](alternative/frontend-parallel.md).

## An optimized LLVM

`pgo/build.sh <work dir>` builds the parts of LLVM 18.1.3 that clang-warp needs twice: once to collect a profile while it
compiles Lua, zlib, lz4, zstd and fmt, then optimized with it. `Dockerfile.pgo` does the same in a container. It takes
about two hours on 2 threads and 10 GB of disk.

| SQLite, 2 threads | Ubuntu's LLVM | With the profile |
|---|---|---|
| usual way | 6.26 s | 4.99 s |
| `--warp-stream` | 5.77 s | 4.64 s |
| `--warp-pipeline=full` | 9.42 s | 7.38 s |

SQLite is not in the profile. The object code for it is the same, byte for byte, apart from the version text.

## Limits

- `balanced` and `fast` do not vectorize loops: use `full` for numeric code.
- The front end of a single file is serial; `--warp-stream` overlaps it with the rest.
- Linux x86-64 only. Sanitizers, LTO, profiling, `-S` and `-E` go to the stock clang.
- `-g` passes the Lua tests, but the debug information has not been checked in a debugger.
- Experimental: not a qualified tool. Use a stock compiler for release builds.

## Results

`docker run --rm clang-warp`, `-O3 -march=haswell`, December 2026. "Program" is `speedtest1` time against clang.

| SQLite 3.47.2 | Core Ultra 9 185H, 22 threads, WSL | Program | Xeon 2.3 GHz, 2 threads | Program |
|---|---|---|---|---|
| gcc-14 | 22.44 s | -1.3% | 26.53 s | +1.7% |
| clang 18 | 15.94 s | | 18.03 s | |
| clang-warp full | 2.51 s (6.4x) | +1.5% | 8.17 s (2.2x) | +3.9% |
| clang-warp balanced | 1.95 s (8.2x) | +1.9% | 5.59 s (3.2x) | +4.2% |
| clang-warp fast | 1.97 s (8.1x) | +5.6% | 4.37 s (4.1x) | +7.4% |
| FTLC 0.4.25 | 0.33 s (49x) | +1.3% | 0.73 s (25x) | +1.7% |

These results are from the first version. Its build with 22 threads was as long as its critical path: the serial
front end (0.7 s) plus the longest partition (1.2 s). That partition held `sqlite3VdbeExec` and the 89 functions
that only it called; the planner now lets just the small ones follow a huge caller, which cuts the longest
partition from about 1.2 s to 0.5 s on the 2-thread machine. The 22-thread results have not been measured again.

## Checks

Lua's test suite (7 configurations), fmt 11.0.2's test programs (11) and SQLite's `veryquick` (330,215 tests, 0
errors) pass. The Docker benchmark repeats the Lua suite and compares SQLite's `speedtest1` verification hash;
the fmt and `veryquick` runs were done outside it.

`--warp-stream` passes the same Lua and SQLite tests; `tests/run.sh` checks it on the difficult cases of C.

## License

Apache License v2.0 with LLVM Exceptions, the same as clang: see [LICENSE](LICENSE). FTLC, which the Docker image
builds for comparison only, has its own license.
