#include "h.h"
static int state=1*100;                       // same name, different variable
static int helper(int x){ return x*1+state++; } // same name, different function
namespace { struct Local{ char pad[1*8]; int v=1; int get()const{return v+(int)sizeof(*this);} }; int hidden=1; Reg early(1); }
static Reg r1(1+10);
__attribute__((weak)) int weak_fn(){ return 1; }
#define LIMIT (1*7)
int fa(int x){ ++counter(); ++Tag<int>::hits; static int s=1; s+=x; return helper(x)+Local().get()+hidden+LIMIT+s; }
void* pa(){ return (void*)&helper; } const char* ta(){ return typeid(Local).name(); } int* la(){ return &state; }
