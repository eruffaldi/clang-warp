# To do

What was measured and decided so far is in [test_history.md](test_history.md).

- [ ] **Make `--warp-stream` the default** where it helps: few, large C files. With the optimized LLVM it is 24% faster on
  SQLite and 3% slower on Lua, whose 33 files already compile in parallel.
- [ ] **Link-time optimization of LLVM**, on top of the profile, to reduce the work further. Not written yet; to build and
  measure on the 22-thread machine.
- [ ] **A cache of compiled partitions**, for rebuilds after an edit.
