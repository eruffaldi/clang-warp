// Computed goto, recursion across partitions, setjmp, variadic functions, volatile, bit-fields, generic, literals.
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
static jmp_buf env;
static volatile int hits;
struct bits { unsigned a : 3; signed b : 5; unsigned long long c : 40; };
struct node { int v; const struct node *next; };
static const struct node n3 = {3, 0}, n2 = {2, &n3}, n1 = {1, &n2};
static const char *const names[] = {"zero", "one", "two"};
static int *literal = (int[]){7, 8, 9};
static int odd(int n);
static int even(int n) { return n == 0 ? 1 : odd(n - 1); }
#define PAD(n) double pad##n(double x) { double s = 0; for (int i = 1; i < 9; i++) s += x / (i + n) - (i & 1 ? x : 0); return s; }
PAD(1) PAD(2) PAD(3) PAD(4) PAD(5) PAD(6)
int interpret(const char *p) {
  static const void *const go[] = {&&inc, &&dbl, &&end};
  int x = 1;
  goto *go[(int)*p++];
inc: x++; goto *go[(int)*p++];
dbl: x *= 2; goto *go[(int)*p++];
end: return x;
}
PAD(7) PAD(8) PAD(9)
static int odd(int n) { return n == 0 ? 0 : even(n - 1); }
int sum(int n, ...) { va_list a; va_start(a, n); int s = 0; while (n--) s += va_arg(a, int); va_end(a); return s; }
static void thrower(int d) { hits++; if (d) thrower(d - 1); else longjmp(env, 5); }
PAD(10) PAD(11)
int guarded(void) { int r = setjmp(env); if (!r) thrower(3); return r * 10 + hits; }
int packed(int v) { struct bits b = {.a = v, .b = -v, .c = 1ull << 39}; b.a += 5; return b.a * 100 + b.b + (int)(b.c >> 36); }
int walk(const struct node *n) { int s = 0; for (; n; n = n->next) s = s * 10 + n->v; return s; }
const char *kind(int w) { return w ? _Generic(1.0f, float: "float", default: "other") : _Generic(names[0], const char *: __func__, default: "?"); }
int vla(int n) { int a[n]; memset(a, 1, sizeof a); return a[n - 1] + (int)sizeof a; }
int main(void) {
  char prog[] = {0, 1, 1, 0, 2};
  printf("%d %d %d\n", interpret(prog), even(10), odd(7));
  printf("%d %d %d\n", sum(4, 1, 2, 3, 4), guarded(), packed(3));
  printf("%d %s %s %s %d\n", walk(&n1), names[2], kind(1), kind(0), vla(5));
  literal[1] += 1;
  printf("%d %.6f\n", literal[1] + literal[2], pad1(3) + pad7(2.5) + pad11(1.25));
}
