# Compares the IR with that of mode none: eq.py <group>:<modes>...
import sys,subprocess as sp,os
from go import run
for g,modes in (a.split(':') for a in sys.argv[1:]):
    run(g,'none',out='/tmp/t/ln')
    for m in modes.split(','):
        run(g,m,out='/tmp/t/lm');n=len(open(f'L/{g}.txt').read().split('\n'))-1;T=[0]*4;bad=0;ex=''
        for i in range(n):
            r=sp.run(['./cmpir',f'/tmp/t/ln/{i}.bc',f'/tmp/t/lm/{i}.bc'],capture_output=True,text=True).stdout.split(' ',4)
            k=[int(x) for x in r[:4]];T=[a+b for a,b in zip(T,k)]
            if any(k[1:]): bad+=1;ex=ex or r[4] if len(r)>4 else ex
        print(g,m,'files',n,'with differences',bad,'| definitions',T[0],'missing',T[1],'extra',T[2],'different',T[3],ex.strip()[:420],flush=True)
