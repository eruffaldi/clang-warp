// inline in its three forms, weak definitions, constructors in order, thread-local data, sections, noreturn.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
static char trace[64]; static int at;
static void note(char c) { trace[at++] = c; }
__attribute__((constructor)) static void c1(void) { note('a'); }
#define PAD(n) int pad##n(int x) { int s = n; while (x-- > 0) s = s * 31 + (x & n) + toupper('a' + x % 26); return s; }
PAD(1) PAD(2) PAD(3) PAD(4) PAD(5)
__attribute__((constructor)) static void c2(void) { note('b'); }
inline int plain_inline(int x) { return x + 1; }
extern inline int plain_inline(int x);
extern inline __attribute__((gnu_inline)) int gnu(int x) { return x + 2; }
static inline __attribute__((always_inline)) int forced(int x) { return x + 3; }
PAD(6) PAD(7) PAD(8)
__attribute__((constructor)) void c3(void) { note('c'); }
__attribute__((weak)) int weak_one(void) { return 40; }
__attribute__((weak)) int weak_data = 2;
extern int absent(void) __attribute__((weak));
static _Thread_local int tls = 11;
_Thread_local int public_tls = 12;
int *tls_address(void) { return &tls; }
PAD(9) PAD(10)
int tls_same(int *p) { return p == &tls && ++tls == 12 && ++public_tls == 13; }
__attribute__((section("mysec"))) int sectioned = 3;
__attribute__((noinline)) static int cold(int x) { return x ^ 0x55; }
int use(int x) { return plain_inline(x) + forced(x) + cold(x) + (absent ? absent() : 0); }
static _Noreturn void leave(int c) { printf("leave %d\n", c); exit(c); }
int old_style(a, b) int a; char b; { return a - b; }
int main(void) {
  printf("%s %d %d\n", trace, use(5), plain_inline(1));
  printf("%d %d %d %d\n", weak_one() + weak_data, tls_same(tls_address()), sectioned, old_style(70, 'A'));
  printf("%d\n", pad1(9) ^ pad6(8) ^ pad10(7));
  leave(0);
}
