Measuring prototype for [header layers](../header-layers.md). For LLVM 18 on Linux. Not part of clang-warp.

```sh
L=/usr/lib/llvm-18
clang++-18 -std=c++20 -O2 -fno-rtti -I$L/include layers.cpp -o layers -L$L/lib -Wl,-rpath,$L/lib -l:libclang-cpp.so.18.1 -lLLVM -lpthread
clang++-18 -std=c++20 -O2 -fno-rtti -I$L/include cmpir.cpp -o cmpir -L$L/lib -Wl,-rpath,$L/lib -lLLVM
# project/b/compile_commands.json must exist
python3 hoist.py project x && python3 mk.py project
python3 go.py 1 project0 none,exact,std     # time
python3 eq.py project0:exact,std            # is the IR the same?
```

`project0` is the largest group of files with the same options. The macro rules of the design are not in the prototype.
