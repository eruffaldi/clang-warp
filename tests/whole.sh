#!/bin/bash
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# -flto on C programs whose names are used from outside: each must run as with clang without -flto, and take the expected way
# ("whole", or "stock" when clang-warp must leave it to clang).   tests/whole.sh <clang-warp>
W=${1:-clang-warp}; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; cd "$T" || exit 1
C=clang-18
check() {  # name, whole|stock, arguments
  local name=$1 way=$2; shift 2
  $C -O2 "$@" -o ref 2>ref.err; local r=$?
  "$W" -O2 -flto --warp-time "$@" -o out 2>out.err; local o=$?
  grep -q "using stock clang" out.err && got=stock || got=whole
  if [ $r != $o ]; then echo "$name: FAIL, status $o, not $r"; return; fi
  if [ $r = 0 ] && [ $got = whole ] && [ "$(./ref 2>&1)" != "$(./out 2>&1)" ]; then echo "$name: FAIL, other output"; return; fi
  [ "$got" = "$way" ] && echo "$name: ok ($got)" || echo "$name: FAIL, took the $got way: $(grep stock out.err)"
}
cat >a.c <<'E1'
#include <stdio.h>
int twice(int); static int hidden(int x) { return x + 1; }
int main(int c, char **v) { printf("%d %d\n", twice(c), hidden(c)); return 0; }
E1
echo 'static int hidden(int x) { return x * 2; } int twice(int x) { return hidden(x); } int unused(int x) { return x * 77; }' >b.c
check inline whole a.c b.c
nm out | grep -qE "twice|unused" && echo "inline: FAIL, a name is left"
check static whole a.c b.c -static

cat >alloc.c <<'E1'
#include <stddef.h>
static char heap[1 << 20]; static size_t used; volatile int calls;
void *malloc(size_t n) { ++calls; void *p = heap + used; used += (n + 15) & ~15ul; return p; }
void free(void *p) {}
void *calloc(size_t a, size_t b) { return malloc(a * b); }
void *realloc(void *p, size_t n) { char *q = malloc(n); if (p) for (size_t i = 0; i < n; ++i) q[i] = ((char *)p)[i]; return q; }
E1
printf '#include <string.h>\n#include <unistd.h>\n#include <stdio.h>\nextern volatile int calls;\nint main(){ int b=calls; char *s=strdup("x"); char t[40]; int n=snprintf(t,40,"%%s %%d\\n",s,calls-b); write(1,t,n); return 0; }\n' >use.c
check malloc whole use.c alloc.c

echo 'int callback(int); int library(int x) { return callback(x) + 1; }' >lib.c
clang-18 -c lib.c -o lib.o && llvm-ar-18 rc libcb.a lib.o && clang-18 -shared -fPIC lib.c -o libcbs.so
printf '#include <stdio.h>\nint library(int);\nint main(){ printf("%%d\\n",library(4)); return 0; }\n' >m.c
echo 'int callback(int x) { return x * 10; }' >cb.c
check archive whole m.c cb.c -L. -l:libcb.a
check object whole m.c cb.c lib.o
check shared-library whole m.c cb.c -L. -lcbs -Wl,-rpath,.
check rpath-less whole m.c cb.c ./libcbs.so

printf '#include <stdio.h>\nint viaasm(int x){ int r; __asm__("call target_fn" : "=a"(r) : "D"(x) : "rcx","rdx","rsi","r8","r9","r10","r11","memory","cc"); return r; }\nint main(){ printf("%%d\\n",viaasm(5)); return 0; }\n' >asm1.c
echo 'int target_fn(int x) { return x + 100; }' >asm2.c
check inline-assembly whole asm1.c asm2.c
printf '__asm__(".text\\n.globl tramp\\ntramp: jmp target_fn\\n");\nint tramp(int);\n#include <stdio.h>\nint main(){ printf("%%d\\n",tramp(6)); return 0; }\n' >asm3.c
check file-assembly whole asm3.c asm2.c

printf '#include <stdio.h>\ntypedef int (*fn)(void);\nextern fn __start_cmds[], __stop_cmds[];\nint main(){ int s=0; for(fn *f=__start_cmds; f<__stop_cmds; ++f) s=s*10+(*f)(); printf("%%d\\n",s); return 0; }\n' >set1.c
printf 'typedef int (*fn)(void);\nstatic int one(void){return 1;} static int two(void){return 2;}\n__attribute__((section("cmds"),used)) fn c1=one; __attribute__((section("cmds"),used)) fn c2=two;\n' >set2.c
check linker-set whole set1.c set2.c
printf '#include <dlfcn.h>\n#include <stdio.h>\nint main(){ int (*f)(int)=(int(*)(int))dlsym(RTLD_DEFAULT,"callback"); printf("%%d\\n",f?f(3):-1); return 0; }\n' >dl.c
check dlsym-rdynamic whole dl.c cb.c -rdynamic
check dlsym whole dl.c cb.c
printf '#include <stdio.h>\n__attribute__((weak)) int hook(void); int main(){ printf("%%d\\n",hook?hook():0); return 0; }\n' >weak.c
check weak-missing whole weak.c b.c
echo 'int hook(void) { return 8; }' >hook.c
check weak-present whole weak.c hook.c
printf '#include <stdio.h>\nstatic int n; __attribute__((constructor)) static void c(void){ n+=5; } __attribute__((destructor)) static void d(void){ puts("bye"); } int main(){ printf("%%d\\n",n); return 0; }\n' >ctor.c
check constructors whole ctor.c b.c
check one-file whole ctor.c

check debug stock a.c b.c -g
check O0 stock a.c b.c -O0
echo 'int __real_twice(int); int __wrap_twice(int x) { return __real_twice(x) + 1000; }' >wrap.c
check wrap stock a.c b.c wrap.c -Wl,--wrap=twice
check undefined stock a.c
check duplicate stock a.c b.c asm2.c asm2.c
"$W" -O2 -flto -c b.c -o b.o && llvm-bcanalyzer-18 b.o >/dev/null 2>&1 && echo "object: ok (stock)" || echo "object: FAIL"
echo 'int main(){ int x; return 0; } int f(){ }' >warn.c
[ "$("$W" -O2 -flto -Wall warn.c b.c -o w 2>&1 | grep -c "warning: unused")" = 1 ] && echo "warnings: ok, once" || echo "warnings: FAIL"
