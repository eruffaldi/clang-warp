# Share of text in common starts: prefix.py <project>, a directory with b/compile_commands.json
import json,sys,subprocess as sp,hashlib,re,os,collections,shlex,time
from concurrent.futures import ThreadPoolExecutor
proj=sys.argv[1]
cc=[c for c in json.load(open(f'{proj}/b/compile_commands.json')) if re.search(r'\.(cc|cpp)$',c['file']) and '/ledger/test/' not in c['file'] and 'cmake_pch' not in c['command']]
seen={}
for c in cc: seen.setdefault(c['file'],c)
cc=list(seen.values())
def cmd(c):
    a=shlex.split(c['command']);o=a.index('-o');del a[o:o+2];a.remove('-c');return a
def run(c):
    a=cmd(c);f=c['file']
    r=sp.run(a+['-E','-dD','-w'],capture_output=True,text=True,cwd=c['directory'],errors='replace')
    if r.returncode: return None
    # split at each return to the main file: pieces of text, with macros, in order
    pieces=[];cur=[];main=False;depth_main=True;state=hashlib.sha1((' '.join(x for x in a if x!=f)).encode())
    base=os.path.abspath(f);incs=[];n=0
    chain=[];lines=0
    for l in r.stdout.split('\n'):
        m=re.match(r'# (\d+) "([^"]*)"(.*)',l)
        if m:
            p=os.path.abspath(os.path.join(c['directory'],m[2])) if not m[2].startswith('<') else m[2]
            was=main;main=(p==base)
            if main and ' 2' in m[3]:
                chain.append((state.hexdigest(),lines))   # an include of the main file has just ended
            if not main: state.update(('@'+p).encode())
            continue
        if not l.strip(): continue
        state.update(l.encode());lines+=1
    return f,chain,lines
t=time.time()
with ThreadPoolExecutor(2) as ex: R=[x for x in ex.map(run,cc) if x]
def syn(c):
    t=time.time();r=sp.run(cmd(c)+['-fsyntax-only','-w'],capture_output=True,cwd=c['directory']);return c['file'],time.time()-t,r.returncode
cnt=collections.Counter(h for _,ch,_ in R for h in {h for h,_ in ch})
tot=sum(n for *_,n in R);sh=0;groups=collections.defaultdict(list)
for f,ch,n in R:
    best=max(((l,h) for h,l in ch if cnt[h]>=2),default=(0,None))
    sh+=best[0];groups[best[1]].append((os.path.basename(f),best[0],n,len(ch)))
print(proj,'files',len(R),'of',len(cc),f'lines {tot/1e6:.1f}M, header share of lines {sum((ch[-1][1] if ch else 0) for _,ch,_ in R)/tot:.0%}, common prefix {sh/tot:.0%}')
for h,g in sorted(groups.items(),key=lambda x:-sum(a[1] for a in x[1]))[:8]: print(' ',len(g),'files, prefix',g[0][1],'of about',sum(x[2] for x in g)//len(g),'lines:',', '.join(x[0] for x in g[:6]))
json.dump([[f,ch,n] for f,ch,n in R],open(f'{proj}.json','w'))
S=[syn(c) for c in cc[::6]];print('front end only, sample',len(S),'files, mean',f'{sum(x[1] for x in S)/len(S):.2f}s rc',{x[2] for x in S})
