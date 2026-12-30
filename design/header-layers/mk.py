# Writes L/<project><n>.txt and .json, one for each set of options: mk.py <project>...
import sys,json,shlex,collections,os
for p in sys.argv[1:]:
    d='';cc={}
    for c in json.load(open(f'{d}{p}/b/compile_commands.json')): cc.setdefault(c['file'],c)
    S={f:s for f,s,_ in json.load(open(d+p+'.std.json'))};fr=collections.Counter(h for s in S.values() for h in set(s));g=collections.defaultdict(list)
    for f,s in S.items():
        a=shlex.split(cc[f]['command'])[1:];o=a.index('-o');del a[o:o+2];a=[x for x in a if x not in('-c',f)];g[(cc[f]['directory'],tuple(a))].append(f+''.join('\t'+h for h in sorted(set(s),key=lambda h:(-fr[h],h))))
    os.makedirs('L',exist_ok=True)
    for i,((dr,a),fs) in enumerate(sorted(g.items(),key=lambda x:-len(x[1]))):
        open(f'L/{p}{i}.txt','w').write('\n'.join(fs)+'\n');json.dump([dr,list(a)],open(f'L/{p}{i}.json','w'));print(p,i,len(fs),dr)
