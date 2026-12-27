// Diagnostics: each once, in source order.
int f1(int x) { int unused1; return x; }
int f2(unsigned x) { if (x < 0) return 1; return 0; }
struct empty_decl { int a; };;
int f3(void) { }
static int g(int x) { return x == x; }
int f4(int x) { return g(x) + g(x + 1); }
int f5(int x) { return g(x) + g(x + 2); }
int f6(int x) { return g(x) + g(x + 3) + f4(x); }
int main(void) { return f1(0) + f2(1); }
