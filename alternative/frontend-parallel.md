# Parallel front end for C

Status: working prototype, **not adopted**. Nothing in clang-warp uses it. The code is in
[`frontend-parallel/`](frontend-parallel), against commit `10908cc`, December 2026.

## The problem

clang-warp optimizes and generates code for the partitions of a file in parallel, but clang parses the file on one
thread first. With many threads a large file such as SQLite's amalgamation then takes at least

    front end (parse, semantic analysis, IR)  +  serialization  +  the slowest partition

and the first term is about half of it.

## Principles

1. **Every partition parses the file, but not every body.** clang can skip function bodies. Parsing `sqlite3.c`
   without making IR takes 354 ms with all of its 2,564 bodies, 121 ms with one in 22, and 107 ms with none.
2. **The meaning of a body does not change.** clang itself parses each body, after everything that comes before it in
   the file: the same macros, types and declarations. In C, what a body declares is not visible outside it.
3. **The risk is in putting the pieces together**: one owner for every function and variable, one copy of static data,
   one address for each object, the rules of `inline`, weak symbols and tentative definitions.
4. **Check, and fall back.** The plan is made from tokens, before any IR exists, so every partition checks its IR
   against it. Anything unexpected sends the whole file back to the serial front end.

## Implementation

| Step | What it does |
|---|---|
| Scan | Parses with all bodies skipped. A token watcher notes the size of each body, the identifiers it mentions, those it calls, and whether it holds `static` or a pragma. An AST visitor reads the initializers. |
| Plan | Groups functions into partitions, chooses small callees to import for inlining, and gives every function and variable one owner. |
| Workers | Each partition parses only the bodies that it owns or imports, and makes IR in its own `LLVMContext`. |
| Linkage | Imported bodies become `available_externally`; data of other partitions becomes a declaration; a static name that others may mention becomes a hidden symbol with a unique name. |
| Diagnostics | File-scope ones come from the scan, those in a body from its owner, then all are sorted in source order. With an error, the serial front end runs again and reports it. |

Two choices keep it sound:

- "Mentions" is a superset of the real references, because it is made of tokens. An extra name only costs a shared
  symbol. A missing one is found by the check on the IR.
- A function that holds `static` data is never imported, so its data cannot be duplicated.

It goes back to the serial front end for C++, `-g`, `-O0`, errors, aliases and ifuncs, file-scope assembly, renamed
static symbols, function multiversioning, and pragmas whose effect outlives a function.

### The IR checker

`--warp-check-ir` compiles the file both ways and compares every function, variable and inlining copy: opcodes, types,
operands, flags, alignment, attributes, metadata, and the contents of private data. Numbering and internal names do
not count. Nine faults put in on purpose (a changed predicate, constant, index, flag, volatile, type metadata, string,
initializer or owner) were all found: eight by the comparison, which named the right symbol, and one by the linkage
check.

## Results

SQLite 3.47.2 with `speedtest1`, `-O3 -march=haswell`, on a 2-thread Xeon:

| | Serial front end | Parallel front end |
|---|---|---|
| Build | 4.7 s | 5.6 s |
| Front end, sum over threads | 0.6 s | 2.8 s, after a scan of 0.13 s |
| Critical path (scan or front end, serialization, slowest partition) | about 1.15 s | about 0.8 s |

The critical path is the least time a build could take with unlimited threads. It was **not measured on a machine with
many threads**: for a Core Ultra 9 185H (22 threads) the estimate was 0.9 to 1.1 s, against 1.3 to 1.5 s expected from
the serial front end.

Correctness:

- No difference in the IR of SQLite (2,641 definitions, 2,245 inlining copies), Lua, zlib, lz4 and zstd.
- SQLite's `veryquick` (330,215 tests, 0 errors) and Lua's test suite pass.
- `tests/run.sh` checks small programs with the difficult cases: static locals, addresses, the three kinds of
  `inline`, weak symbols, constructor order, thread-local data, computed goto, `setjmp`, `always_inline`, and two files
  with the same static names. It uses four optimization levels and three partition sizes.
- The output does not depend on `-j`.

## Why it was not adopted

- **It does more work, not less.** SQLite is parsed 23 times, once for the scan and once for each partition. The front
  end costs almost five times as much processor time, and with 2 threads the build is about 20% slower.
- **It works around a slow front end.** FTLC, whose speed is the model for this project, parses once, on one thread;
  only its lexer and its lowering to IR are parallel. Its parser is simply faster than clang's.
- **It is narrow.** Plain C only, without `-g` or `-O0`. Templates make the same idea much harder in C++.
- **It loses warnings** that need the whole file, such as `-Wunused-function`.
- **It is a delicate piece to maintain**: about 1,000 lines that repeat clang's rules on linkage and depend on the
  internals of one clang version.
- **The gain is limited.** At best about 0.35 s of 1.15 s on the critical path; after that the slowest partition
  dominates.

## What is worth keeping

- The IR checker is useful for any other change to the front end or to the partitions.
- The programs in `tests/semantics` apply to every way of splitting a C file.
- Skipping bodies gives a cheap outline of a file (about 0.1 s for SQLite) that could guide other schemes.

## Try it

From the root of the repository, at commit `10908cc` or a later one where the patch still applies:

```sh
cp alternative/frontend-parallel/parallel-front.h src/
git apply alternative/frontend-parallel/clang-warp.patch
cmake -G Ninja -B build -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm
ninja -C build
alternative/frontend-parallel/tests/run.sh "$PWD/build/clang-warp"
build/clang-warp --warp-parallel-frontend --warp-time -O3 file.c -o program
```
