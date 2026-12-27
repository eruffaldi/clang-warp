// Static data has one copy, also when its function is inlined elsewhere; addresses are the same everywhere.
#include <stdio.h>
static int counter;
static const int table[4] = {1, 2, 3, 4};
static int bump(void) { return ++counter; }
static int next_id(void) { static int id = 100; return id++; }
static int *id_address(void) { static int id; return &id; }
static const int *table_address(void) { return table; }
static int twice(int x) { return x * 2; }
typedef int (*op)(int);
static op pick(void) { return twice; }
static const op ops[] = {twice, 0};
extern int shared;
int shared;
int shared;
int shared = 7;
static int later;
#define PAD(n) int pad##n(int x) { int s = 0; for (int i = 0; i < x; i++) s += (i ^ n) * table[i & 3] + bump(); return s; }
PAD(1) PAD(2) PAD(3) PAD(4) PAD(5) PAD(6)
int a1(void) { return next_id() + bump(); }
PAD(7) PAD(8) PAD(9)
int a2(void) { return next_id() + bump(); }
int same_table(const int *t) { return t == table && t == table_address(); }
PAD(10) PAD(11)
int same_function(op f) { return f == twice && f == pick() && f == ops[0]; }
int same_local(int *p) { return p == id_address(); }
PAD(12) PAD(13)
void set_later(int v) { later = v; }
int get_later(void) { return later; }
static int later = 5;
int two_scopes(int w) { if (w) { static int x = 1; return x++; } else { static int x = 50; return x--; } }
int block_extern(void) { extern int shared; return shared; }
int main(void) {
  int r = a1(); r = r * 10 + a2(); r = r * 10 + a1();
  printf("%d %d\n", r, pad1(9) + pad7(5) + pad12(3));
  printf("%d %d %d\n", same_table(table), same_function(twice), same_local(id_address()));
  printf("%d ", get_later()); set_later(9); printf("%d %d\n", get_later(), counter);
  printf("%d %d %d %d\n", two_scopes(1), two_scopes(0), two_scopes(1), two_scopes(0));
  printf("%d %d\n", block_extern(), shared);
}
