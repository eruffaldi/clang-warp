# Times the front ends: go.py <runs> <groups> <modes>
import subprocess as sp,json,sys,os,time,resource,shutil,statistics as st
H=os.path.dirname(os.path.abspath(__file__))
def run(g,mode,j=2,out=None):
    d,a=json.load(open(f'{H}/L/{g}.json'));o=out or '/tmp/t/lay';shutil.rmtree(o,ignore_errors=True);os.makedirs(o)
    b=resource.getrusage(resource.RUSAGE_CHILDREN);t=time.time()
    r=sp.run([H+'/layers',mode,str(j),o,f'{H}/L/{g}.txt',*a,'-w'],cwd=d,capture_output=True,text=True)
    w=time.time()-t;e=resource.getrusage(resource.RUSAGE_CHILDREN);return w,e.ru_utime+e.ru_stime-b.ru_utime-b.ru_stime,r,len(os.listdir(o)),e.ru_stime-b.ru_stime
if __name__=='__main__':
    for g in sys.argv[2].split(','):
        for m in sys.argv[3].split(','):
            X=[run(g,m) for _ in range(int(sys.argv[1]))];r=X[0][2]
            print(f'{g:9}{m:6} wall {min(x[0] for x in X):6.1f}s cpu {min(x[1] for x in X):6.1f}s (sys {min(x[4] for x in X):.1f})  files {X[0][3]}/{sum(1 for _ in open(f"{H}/L/{g}.txt"))} rc {r.returncode}',(r.stderr[:500] if r.returncode else ''),flush=True)
