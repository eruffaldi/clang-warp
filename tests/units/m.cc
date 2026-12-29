#include "h.h"
int order[8]; int nord;
static int state=7; static int helper(int x){ return state-x; }
int main(){ int t=0; for(int i=0;i<5;i++) t=t*3+fa(i)+fb(i)*5+helper(i);
 printf("%d counter %d hits %d static-data-distinct %d functions-distinct %d weak %d order",t,counter(),Tag<int>::hits,la()!=lb()&&*la()!=*lb(),pa()!=pb()&&pa()!=(void*)&helper,weak_fn()); for(int i=0;i<nord;i++) printf(" %d",order[i]); puts(""); }
