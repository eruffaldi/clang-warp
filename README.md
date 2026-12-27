# clang-ftl

A faster way to run clang 18: one process, partitions of each file compiled in parallel, lld in memory.
It brings to clang the structure that makes [FTLC](https://github.com/rysana-os/ftlc) fast. It does not
replace LLVM's instruction selection, which is now most of the time.

## Run it

```sh
docker build -t clang-ftl .        # also builds FTLC from source, for the comparison
docker run --rm clang-ftl          # benchmark: SQLite and Lua, gcc-14, clang, clang-ftl, ftlc
docker run --rm -v "$PWD:/work" clang-ftl clang-ftl -O3 main.c -o app
```

`RUNS`, `SIZE`, `MARCH` and `JOBS` change the benchmark: `docker run --rm -e JOBS=10 clang-ftl`.

Without Docker, on Ubuntu 24.04, install the packages in the Dockerfile, then:

```sh
cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
ninja -C build
```

## Use

Options are clang's; `clang-ftl++` links the C++ library. `CC=clang-ftl CXX=clang-ftl++` works with `-c`.

| Option | Meaning |
|---|---|
| `-j <n>` | threads (default: all cores); the output does not depend on it |
| `--ftl-pipeline=balanced` | short list of optimizer passes, no vectorizer (default) |
| `--ftl-pipeline=fast` | shorter still |
| `--ftl-pipeline=full` | clang's own `-O1`/`-O2`/`-O3` passes on every partition |
| `--ftl-time` | time of each phase |
| `--ftl-verify` | check the IR of every partition |

## How it works

1. clang's front end makes unoptimized IR, one thread per file.
2. The planner groups functions into partitions in source order. It keeps together what cannot be split
   (COMDATs, aliases, computed-goto tables), picks small callees to import for inlining, and gives local
   symbols used by several partitions a hidden, unique name.
3. The module is written to memory once. Each partition reads it lazily in its own `LLVMContext`, loads only its
   functions and imports, then inlines, optimizes and generates code. Inlining is therefore parallel too.
4. lld links from memory.

## Limits

- `balanced` and `fast` do not vectorize loops: use `full` for numeric code.
- The front end of a single file is serial.
- Linux x86-64 only. Sanitizers, LTO, profiling, `-S` and `-E` go to the stock clang.
- `-g` passes the Lua tests, but the debug information has not been checked in a debugger.
- Experimental: not a qualified tool. Use a stock compiler for release builds.

## Checks

Lua's test suite (7 configurations), fmt 11.0.2's test programs (11) and SQLite's `veryquick` (330,215 tests, 0
errors) pass. The Docker benchmark repeats the Lua suite and compares SQLite's `speedtest1` verification hash;
the fmt and `veryquick` runs were done outside it.
