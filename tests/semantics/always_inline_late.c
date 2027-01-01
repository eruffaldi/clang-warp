// A static function is declared and called first, and is always_inline only at its definition, far below (as in Duktape).
#include <stdio.h>
static unsigned mix(unsigned s);
int first(int x) { return (int)mix((unsigned)x) + 1; }
unsigned filler(unsigned s) {
  s ^= (s << 1) + 5u; s += s >> 2;
  s ^= (s << 2) + 42u; s += s >> 3;
  s ^= (s << 3) + 79u; s += s >> 4;
  s ^= (s << 4) + 116u; s += s >> 5;
  s ^= (s << 5) + 153u; s += s >> 6;
  s ^= (s << 6) + 190u; s += s >> 7;
  s ^= (s << 7) + 227u; s += s >> 8;
  s ^= (s << 8) + 264u; s += s >> 2;
  s ^= (s << 9) + 301u; s += s >> 3;
  s ^= (s << 10) + 338u; s += s >> 4;
  s ^= (s << 11) + 375u; s += s >> 5;
  s ^= (s << 12) + 412u; s += s >> 6;
  s ^= (s << 13) + 449u; s += s >> 7;
  s ^= (s << 1) + 486u; s += s >> 8;
  s ^= (s << 2) + 523u; s += s >> 2;
  s ^= (s << 3) + 560u; s += s >> 3;
  s ^= (s << 4) + 597u; s += s >> 4;
  s ^= (s << 5) + 634u; s += s >> 5;
  s ^= (s << 6) + 671u; s += s >> 6;
  s ^= (s << 7) + 708u; s += s >> 7;
  s ^= (s << 8) + 745u; s += s >> 8;
  s ^= (s << 9) + 782u; s += s >> 2;
  s ^= (s << 10) + 819u; s += s >> 3;
  s ^= (s << 11) + 856u; s += s >> 4;
  s ^= (s << 12) + 893u; s += s >> 5;
  s ^= (s << 13) + 930u; s += s >> 6;
  s ^= (s << 1) + 967u; s += s >> 7;
  s ^= (s << 2) + 1004u; s += s >> 8;
  s ^= (s << 3) + 1041u; s += s >> 2;
  s ^= (s << 4) + 1078u; s += s >> 3;
  s ^= (s << 5) + 1115u; s += s >> 4;
  s ^= (s << 6) + 1152u; s += s >> 5;
  s ^= (s << 7) + 1189u; s += s >> 6;
  s ^= (s << 8) + 1226u; s += s >> 7;
  s ^= (s << 9) + 1263u; s += s >> 8;
  s ^= (s << 10) + 1300u; s += s >> 2;
  s ^= (s << 11) + 1337u; s += s >> 3;
  s ^= (s << 12) + 1374u; s += s >> 4;
  s ^= (s << 13) + 1411u; s += s >> 5;
  s ^= (s << 1) + 1448u; s += s >> 6;
  return s;
}
int second(int x) { return (int)mix((unsigned)x) + 2; }
static inline __attribute__((always_inline)) unsigned mix(unsigned s) { return s * 31u + 7u; }
int third(int x) { return (int)mix((unsigned)x) + 3; }
int main(void) {
  printf("%d %d %d %u\n", first(1), second(2), third(3), filler(4));
  return 0;
}
