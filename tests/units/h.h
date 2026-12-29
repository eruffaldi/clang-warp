#include <cstdio>
#include <typeinfo>
inline int& counter(){ static int c=0; return c; }          // one object in the program
template<class T> struct Tag{ static int hits; }; template<class T> int Tag<T>::hits=0;
int fa(int); int fb(int); void* pa(); void* pb(); const char* ta(); const char* tb(); int* la(); int* lb();
extern int order[8]; extern int nord; int weak_fn();
struct Reg{ Reg(int k){ order[nord++]=k; } };
