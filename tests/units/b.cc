#include "h.h"
static int state=2*100;                       // same name, different variable
static int helper(int x){ return x*2+state++; } // same name, different function
namespace { struct Local{ char pad[2*8]; int v=2; int get()const{return v+(int)sizeof(*this);} }; int hidden=2; Reg early(2); }
static Reg r1(2+10);
int weak_fn(){ return 2; }
#define LIMIT (2*7)
int fb(int x){ ++counter(); ++Tag<int>::hits; static int s=2; s+=x; return helper(x)+Local().get()+hidden+LIMIT+s; }
void* pb(){ return (void*)&helper; } const char* tb(){ return typeid(Local).name(); } int* lb(){ return &state; }
