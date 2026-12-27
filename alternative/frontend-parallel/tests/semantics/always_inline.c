// always_inline functions: inlined in every partition, but one definition when their address is taken.
#include <stdio.h>
#if defined(__x86_64__)
#include <emmintrin.h>
static int lanes(int x) { __m128i v = _mm_set1_epi32(x); return _mm_cvtsi128_si32(_mm_add_epi32(v, _mm_shuffle_epi32(v, 0x1b))); }
#else
static int lanes(int x) { return x + x; }
#endif
static inline __attribute__((always_inline)) int both(int x) { return x * 7; }
static inline __attribute__((always_inline)) int only_called(int x) { return x - 3; }
typedef int (*fn)(int);
static const fn in_table[] = {both};
#define P(n) int p##n(int x) { int s = 0; for (int i = 0; i < x; i++) s += both(i ^ n) + only_called(i) + lanes(n); return s; } \
             fn q##n(int x) { return both(x) ? both : 0; }
P(1) P(2) P(3) P(4) P(5)
int main(void) { printf("%d %d %d\n", p1(4) + p5(6), q1(1) == q5(1) && q2(1) == in_table[0], q3(1)(6)); }
