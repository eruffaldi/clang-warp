# Changelog

What changed and why, newest first. There are no numbered versions yet, so entries go by date. All measurements are in
[test_history.md](test_history.md), what is left to do in [TODO.md](TODO.md), and what was tried and set aside in
[alternative/](alternative).

"2 threads" is the development machine; "22 threads" is a Core Ultra 9 185H under WSL.

## 2027-01-01

### `--warp-advise`: which options suit a program

It looks at the files of a command, compiles nothing, and names the options for the fastest build and the fastest program.
`bench/evaluate.sh` measures a program in every mode and prints a line for the table behind the advice, `src/measured.h`.
How they work is in the [README](README.md#which-options).

**What it is based on.** Eleven C and six C++ programs in all modes. Seven of them were first measured after the first rules were
written, and changed them:

- The rule for `-flto` was the number of calls between files. It failed on Wren and Duktape, and is gone: `-flto` is now
  the advice for the fastest program whenever it applies. It never ran more than 3.4% more instructions than clang.
- "Programs that compress data lose most" was wrong: bzip2 loses 3%, the interpreter Duktape 25%. No property of the
  sources that was tried predicts this, so the range is printed instead.
- The rules as they are now were then right on the last four, Gravity, wasm3, Squirrel and ninja, to 2% of the build time.

**Also corrected:** `-flto` gains more often than the 2026 milestone says. Against clang, Gravity runs 7% and wasm3 6% fewer
instructions, besides Lua.

### Fixed: undefined symbols with `--warp-stream`

A static function that is called first and is `always_inline` only at its definition, much later in the file, was left
undefined: the link failed, or with `-c` the object was broken without a message. Found with Duktape. Such a file is now
compiled in the usual way, and no object can be left with a static name that nobody defines. Other output is unchanged.

## Milestone 2026

Where the project stands at the end of 2026: which mode suits which kind of program. All builds are from scratch,
compared with clang at `-O3`.

| Program | Mode | Build | Price |
|---|---|---|---|
| One huge C file (SQLite) | `--warp-stream` | 1.04 s against 16.4 s, 22 threads | the program is 5% slower with LLVM 23, 8.5% with LLVM 18: for development more than for releases |
| The same, for a release | `--warp-pipeline=full` | 1.59 s against 16.4 s, 22 threads | none measured |
| Many C files (Lua) | `-flto` | 4.0 s against 7.4 s of clang's own `-flto`, 2 threads | none: 11.4% fewer instructions than without it, 14.2% with clang's. Of six programs only Lua gains much |
| C++ files with a common first header (Ledger, Boost) | `--warp-layers` | 93 s against 143 s without it and 195 s of clang, 2 threads | none from the option: same objects, byte for byte. Only for several files in one command |
| C++ files without a common start (i2pd) | default | `--warp-layers` has no clear effect | |
| One heavy C++ file (`format-test.cc` of fmt) | default | 6.7 s against 9.1 s before files with `<iostream>` were cut, 2 threads | the front end sets the limit |
| Loops that vectorize (zlib, lz4, zstd) | `--warp-pipeline=full` | | the default passes run 18 to 30% more instructions |

The 22-thread and SQLite figures use the LLVM optimized with a profile (`Dockerfile.pgo`), and so do those for Lua and Ledger. FTLC
builds the same SQLite in 0.33 s: it has its own code generator, while clang-warp keeps LLVM's.

`-flto` and `--warp-layers` are not measured on 22 threads yet. The modes are still separate options; choosing among them,
or making one of them the only one, is left for later.

## 2026-12-30

### `--warp-layers`: read a common C++ start once

```sh
clang-warp++ --warp-layers -O3 -c src/*.cc
```

**Before**, each C++ file read all its headers again. **Now**, with this option, files that start with the same lines are
read together by one process. Where they part, the process forks, and each child goes on with the state of clang that is
already in memory. The design is in [design/header-layers.md](design/header-layers.md).

| 2 threads, `-O3`, optimized LLVM | Files read together | Whole build |
|---|---|---|
| Ledger, 52 files with a common header and Boost | 50 | 30 to 35% faster, three runs (last one 143 to 93 s; stock clang, two at a time: 195 s) |
| i2pd, 54 files without a common header | 36 | no clear change: 0, -8 and +7% |
| i2pd, 39 more | 29 | -7%, one run |
| fmt tests, 24 files | 4 | no change |

**Same output.** All 169 object files are the usual ones, byte for byte. If a process fails or is killed, its files are
compiled in the usual way. `tests/layers.sh` checks this, and that messages do not change, on LLVM 18 and 23.

**Off by default** because it helps only one command with several C++ files, equal options and a common start. It does not
help `make`, which gives each file a command of its own. Files with `-g` or `-MD` are compiled as before.

Also, "1 warning generated." now follows the messages of its file, as with clang.

### `-flto` optimizes all C files of a command as one program

```sh
clang-warp -O3 -flto *.c -o app
```

**Before**, clang-warp left every `-flto` to the stock clang. **Now** it joins the files in memory, makes local every name
that nothing outside the program can see, drops what nobody uses, and compiles the result in parallel partitions, as it does
for one large file. It uses clang's own passes (`full`), because who asks for `-flto` wants a fast program.

| 2 threads, `-O3` | clang `-flto` | clang-warp `-flto` | Instructions run, clang-warp against clang without `-flto` |
|---|---|---|---|
| Lua | 7.4 s | 4.0 s | -11.4% |
| zstd | 22.8 s | 8.2 s | 0% |
| QuickJS | 24.1 s | 9.8 s | -2.4% |
| SQLite | 28.9 s | 11.6 s | -1.5% |

**Why not always?** That was the plan. But of six C programs only Lua gains much, and clang's own LTO gains nothing on the
others either: they have few hot calls between files. Always on, most builds would only take longer. `-flto` is the sign that
the user wants it.

**Safety.** A library may call a function of the program by its name, so the symbol tables of the libraries and objects on the
link line are read, and those names stay visible; so do names in assembly and in custom sections. What clang-warp cannot
handle goes to the stock clang: C++, `-g`, `-O0`, `-c`, `-shared`, unusual linker options, and any program whose link
fails. `tests/whole.sh` checks 23 such cases.

**Limits.** One command must make the executable, and the files are joined on one thread. Not measured on 22 threads yet.

### Design: header layers for C++

Files that start with the same headers could share the state of clang after them, like the layers of Docker, with a process
that forks where files part. Measured with a prototype on four projects:
[design/header-layers.md](design/header-layers.md).

### Also

- `--warp-whole` does the same without `-flto`, also for C++ and with the `balanced` passes. An experiment.
- The build of LLVM 23 now includes its linker, which the stock clang 23 needs for `-flto`.
- This changelog.

## 2026-12-29

- **Backlog:** read the common start of C++ files only once. Measured on two projects with Boost: 91% of the text to read is
  shared in Ledger, 21% in i2pd. Nothing implemented.

## 2026-12-28

- **Large C++ files are cut into partitions.** Since GCC 13, `<iostream>` holds one line of assembly, and any assembly used to
  forbid partitions: most C++ files were compiled as one block. That one harmless form is now allowed. `format-test.cc` of
  fmt goes from 1 partition to 15, and from 9.1 to 6.7 s on 2 threads.
- **LLVM 23.1.8** can replace LLVM 18.1.3 in the build with a profile. On 2 threads SQLite builds 10 to 13% faster, and runs
  slightly faster. LLVM 18 is still the default.
- `--warp-front-core` and `--warp-late-copies`: two experiments on the front end of `--warp-stream`, off by default.
- The benchmark gives mean, standard deviation and worst case, and a 95% range for the difference from clang.
- Set aside: IR without lifetime markers.

## 2026-12-27

- **First version:** clang, optimizer and lld in one process; each file cut into partitions that are compiled in parallel.
  SQLite with 22 threads: 15.9 s with clang, 1.95 s with clang-warp.
- **`--warp-stream`:** compiles one large C file while clang is still reading it.
- **LLVM optimized with a profile** (`pgo/build.sh`, `Dockerfile.pgo`), without changes to its code. SQLite with 22 threads:
  **1.04 s** with `--warp-stream`, 1.36 s without.
- Shorter slowest partition, the heaviest first, and huge pages for large inputs.
- Measured that with 22 threads the processor is the limit, not the way the work is split.
- Set aside, each with its results: a parallel C front end, LLVM's fast code generator, shared standard headers, less
  inlining alone.
