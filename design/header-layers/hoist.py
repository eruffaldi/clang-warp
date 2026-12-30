# The same with standard headers first; writes <project>.std.json for mk.py: hoist.py <project> x
import json,sys,subprocess as sp,hashlib,re,os,collections,shlex
from concurrent.futures import ThreadPoolExecutor
proj=sys.argv[1]
cc={}
for c in json.load(open(f'{proj}/b/compile_commands.json')):
    if re.search(r'\.(cc|cpp)$',c['file']) and '/ledger/test/' not in c['file'] and 'cmake_pch' not in c['command']: cc.setdefault(c['file'],c)
cc=list(cc.values())
def cmd(c):
    a=shlex.split(c['command']);o=a.index('-o');del a[o:o+2];a.remove('-c');a.remove(c['file']);return a
STD=lambda p:'/c++/' in p and p.startswith('/usr/')
def kind(p):
    if STD(p): return 'std'
    if '/boost/' in p: return 'boost'
    if p.startswith('/usr/') : return 'system'
    return 'own'
def scan(c):
    f=c['file'];r=sp.run(cmd(c)+[f,'-E','-H','-dD','-w'],capture_output=True,text=True,cwd=c['directory'],errors='replace')
    if r.returncode: return None
    want={'std':[],'boost':[]};stack=[f]
    for l in r.stderr.split('\n'):
        m=re.match(r'(\.+) (.*)$',l)
        if not m: continue
        d=len(m[1]);p=os.path.normpath(m[2]);del stack[d:];par=stack[d-1] if d<=len(stack) else stack[-1];stack.append(p)
        k=kind(p)
        if k=='std' and not STD(par) and kind(par)!='boost': want['std'].append(p)
        if k=='boost' and kind(par)!='boost': want['boost'].append(p)
        if k=='std' and kind(par)=='boost': want['boost'].append(p)
    per=collections.Counter();cur=None
    for l in r.stdout.split('\n'):
        m=re.match(r'# \d+ "([^"]*)"',l)
        if m: cur=m[1];continue
        if l.strip(): per[cur]+=1
    src=open(f,errors='replace').read();pre=src[:src.find('#include')] if '#include' in src else ''
    return f,want,per,bool(re.search(r'^\s*#\s*define',pre,re.M))
with ThreadPoolExecutor(2) as ex: R=[(c,x) for c,x in zip(cc,ex.map(scan,cc)) if x]
tot=collections.Counter();mx=collections.Counter()
for _,(f,w,per,_m) in R:
    for p,n in per.items(): tot[kind(p) if p!=f else 'main']+=n; mx[p]=max(mx[p],n)
T=sum(tot.values());print(proj,len(R),'files; share of text:',{k:f'{v/T:.0%}' for k,v in tot.items()},f'ceiling, every header once: saved {1-sum(mx.values())/T:.0%}','; files with a macro before the first include',sum(x[3] for _,x in R))
def tree(order):
    os.makedirs('/tmp/t/hoist',exist_ok=True)
    def one(a):
        i,(c,(f,w,per,m))=a;t=f'/tmp/t/hoist/{proj}{i}.cc'
        hs=order(w);open(t,'w').write(''.join(f'#include "{h}"\n' for h in hs)+open(f,errors='replace').read())
        r=sp.run(cmd(c)+['-iquote',os.path.dirname(f),t,'-E','-dD','-w'],capture_output=True,text=True,cwd=c['directory'],errors='replace')
        if r.returncode:
            if i<1: print(r.stderr[:600])
            return None
        st=hashlib.sha1();n=0;ch=[]
        for l in r.stdout.split('\n'):
            q=re.match(r'# (\d+) "([^"]*)"(.*)',l)
            if q:
                if q[2]==t and ' 2' in q[3]: ch.append((st.hexdigest(),n))
                elif q[2]!=t: st.update(q[2].encode())
                continue
            if l.strip(): st.update(l.encode());n+=1
        return ch,n,len(hs)
    with ThreadPoolExecutor(2) as ex: Q=[x for x in ex.map(one,enumerate(R)) if x]
    node={};tail=0;tt=0;cnt=collections.Counter()
    for ch,n,_ in Q:
        p=0
        for h,l in ch: node[h]=l-p;p=l;cnt[h]+=1
        tail+=n-p;tt+=n
    sh=[h for h in node if cnt[h]>1]
    return f'files {len(Q)}, saved {1-(sum(node.values())+tail)/tt:.0%}, text {tt/T-1:+.1%}, shared layers {len(sh)}'
json.dump([[f,w['std'],w['boost']] for _,(f,w,_a,_b) in R],open(proj+'.std.json','w'))
fr={k:collections.Counter(p for _,x in R for p in set(x[1][k])) for k in('std','boost')}
key=lambda k:lambda p:(-fr[k][p],p)
if len(sys.argv)<3: sys.exit()
print('  std first, most common first:',tree(lambda w:sorted(set(w['std']),key=key('std'))))
if fr['boost']: print('  std and boost first (no guarantee for boost):',tree(lambda w:sorted(set(w['std']),key=key('std'))+[p for p in sorted(set(w['boost']),key=key('boost')) if kind(p)=='boost']))
