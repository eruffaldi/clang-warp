# Header layers: reading common C++ headers once

Status: **steps 1 and 2 are in clang-warp** as `--warp-layers`, off by default (`src/layers.h`). Whole builds are measured in
[test_history.md](../test_history.md). Step 3, standard headers first, is not built. The prototype behind the
results below is in [`header-layers/`](header-layers).

## The idea

In C++ most of the text that clang reads is headers, and each file reads them again. They cannot be shared one by one: what a
header means depends on the headers and macros before it. So share *states*, not headers.

- **As in a Merkle tree**, the state of the front end after an `#include` has a key: the key of the state before it, and the
  text of the new lines. Same key, same state. The order of headers is part of the key, so it is always respected.
- **As in the layers of Docker**, a state is built on the one before it, once. A file starts from the deepest layer that it
  shares and reads only the rest.

The files of a command become a tree: they go down together while their lines are equal, and part where they differ.

## A layer is a process

clang can store such states as chained precompiled headers, which must be written, read back and looked up. Linux already has
layers for memory: `fork`. The child sees all the memory of the parent, and only the pages that one of them changes are copied.

1. One process reads the first common lines.
2. Where files part, it forks once for each branch. The child adds its own next lines to the main file, in memory, and
   clang goes on as if they had always been there.
3. Each leaf ends as the front end of one file and hands over its IR.

| | Chained PCH | `fork` |
|---|---|---|
| Making a layer | serialize the AST: 2.4 s and 52 MB for Ledger's common header | nothing |
| Using a layer | read and look up | copy of page tables; system time did not grow in the tests |
| Same state | almost: clang restores what it saves | by construction, all of it |
| Kept for the next build | possible | no |
| Threads | any | one per process: front ends must run outside the main process |

The critical path of a file does not get longer: it goes through the same text as before, only shared.

## Standard headers first

An exact tree needs files that start with the same lines. Many style guides want the file's own header first, and then
nothing is shared. But the C++ standard lets its library headers be included in any order. So the ones that a file reaches
anyway, directly or through the project's headers, can be read first, in one order for all files: the most common first.
Each file still gets its own set, not that of others.

Rules, not all in the prototype:

- **Macros.** A file is left out if, before one of those headers, it defines or removes a macro whose name the library
  mentions (`NDEBUG`, `_GNU_SOURCE`, `private`). clang knows all names that the library mentions once it has read it.
- **`<cassert>`** depends on `NDEBUG` each time it is included: never moved.
- **Boost and other libraries** give no such promise: never moved.
- **On any error or warning** the file is compiled again in the usual way, so messages are the usual ones.

What stays different: code of the project between two standard headers now sees both. Code that lacked an `#include` may
compile, and with `using namespace std` a call could in theory find another function.

## Results

Four projects, front ends only, clang 18.1.3, 2 threads. *Text* is what need not be read again, macros included; *time* is
the saving in CPU time of all front ends, IR generation included. One run each, except fmt: take differences of a few points as noise.

| | Files | Style | Text, exact | Time, exact | Text, standard first | Time, standard first |
|---|---|---|---|---|---|---|
| Ledger | 52 | one common header, Boost | 86% | **-40%** (255 to 153 s) | 87% | -32% |
| i2pd | 93 | no common header, Boost | 16% | -11% (398 to 355 s) | 39% | **-20%** (317 s) |
| fmt tests | 24 | various | 6% | -4% | 63% | **-13 to -20%** in three runs |
| LLVM `Transforms/Scalar` | 80 | own header first | 0% | | 53% | **-6%** (234 to 220 s) |

- **Time follows text only in part.** What a file does with the headers costs more than reading them: template instances,
  checks, IR. In LLVM the project's own headers are the expensive ones.
- **In clang-warp's builds of C++ the front end is most of the work**: 80% in Ledger, 69% in i2pd, 75% in LLVM, 48% in fmt.
  So the whole build would take about 32%, 14%, 5% and 6 to 10% less work. These are products of the two figures, not measured.
- **For Ledger the exact tree is better**: its files need different sets of standard headers, and part before the common one.
  The start that is already common should come first, then the standard headers.
- **Memory:** 2.5 GB at most for Ledger, with 49 processes alive, shared pages counted once.

### Is the code the same?

Each function and variable of the IR was compared with that of clang alone.

| | Definitions | Different |
|---|---|---|
| Ledger, exact | 113,469 | 0 |
| i2pd, exact (54 of the 93 files) | 106,357 | 0 |
| i2pd, standard first | 193,326 | 0 |
| LLVM, standard first | 124,418 | 0 |
| fmt, both | 54,841 | 1: the source position kept for messages about an `asm` |
| Ledger, standard first | 113,469 | 13 reported by the hash, identical as text; why the hash differs was not found |

None is missing or added. Names that contain the file name (`_GLOBAL__sub_I_...`) were not compared.

## Limits

- One command with several C++ files and the same options. With `make`, each file is a command of its own.
- `-g` stores the name of the main file at the start: not supported at first.
- Finer layers, inside a header, do not work: once two files are in different headers, their states differ (at least by the
  include guard), so they never have the same key again.

## In clang-warp

| Step | Work |
|---|---|
| 1 | Front ends of C++ in processes, IR handed over in shared memory. The planner and all that follows stay as they are. |
| 2 | The exact tree, for files with equal options. No risk for the meaning of the program. |
| 3 | Standard headers first, behind an option, with the rules above. Needs a quick scan of includes (clang has one). |
| 4 | Perhaps: make pending template instances in a layer before it forks. With a precompiled header this took Ledger's front end from 18 to 11 s, but the code differed in 5 files of 8. |

## The proposal, before steps 1 and 2 were built

Do steps 1 and 2, and measure Ledger from start to end. It is worth it for projects with a common header, also when they are
generated. Decide on step 3 after that: it gains 6 to 20%, for rules that are harder to check. Header layers do not help C,
where headers are 7% of the time.
