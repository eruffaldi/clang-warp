static int state = 100;
static int step(void) { return state -= 7; }
#define PAD(n) int b_pad##n(int x) { int s = n; for (int i = 0; i < x; i++) s ^= i * n + step(); return s; }
PAD(1) PAD(2) PAD(3) PAD(4) PAD(5) PAD(6) PAD(7)
int b_value(void) { return step(); }
