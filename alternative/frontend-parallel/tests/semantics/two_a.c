// Two files with static names in common, linked together (with two_b.c).
#include <stdio.h>
static int state = 1;
static int step(void) { return state *= 3; }
#define PAD(n) int a_pad##n(int x) { int s = n; for (int i = 0; i < x; i++) s ^= i * n + step(); return s; }
PAD(1) PAD(2) PAD(3) PAD(4) PAD(5) PAD(6) PAD(7)
int b_value(void); int b_pad1(int); int b_pad7(int);
int main(void) { int x = step(), y = b_value(), z = step(); printf("%d %d %d %d\n", x, y, z, a_pad1(3) ^ a_pad7(2) ^ b_pad1(2) ^ b_pad7(3)); }
