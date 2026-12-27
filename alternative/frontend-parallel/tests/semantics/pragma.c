// A pragma inside a body that changes what follows: this file must use the serial front end.
#include <stdio.h>
int before(void) { struct s { char c; int i; }; return sizeof(struct s); }
int leaks(void) {
#pragma pack(push, 1)
  struct s { char c; int i; };
  return sizeof(struct s);
}
struct after { char c; int i; };
#pragma pack(pop)
int alias_target(void) { return 4; }
int alias_name(void) __attribute__((alias("alias_target")));
int main(void) { printf("%d %d %d %d\n", before(), leaks(), (int)sizeof(struct after), alias_name()); }
