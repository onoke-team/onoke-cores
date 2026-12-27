# repes.py <all.a> <RetroArch's objects folder>: files of the core that RetroArch brings as well.
# Not the ones with something that only the core has and uses: MAME's chd.c shares names with RetroArch's.
import os, shutil, subprocess, sys
from collections import defaultdict
N=os.path.join(os.path.dirname(os.path.realpath(shutil.which('emcc'))),'../bin/llvm-nm')
def syms(files):
    for l in subprocess.run([N,'-A','--extern-only',*files],capture_output=True,text=True).stdout.splitlines():
        where,rest=l.rsplit(': ',1) if ': ' in l else (l,''); p=rest.split()
        if len(p)>1: yield where.split(':')[-1].strip(),p[-2],p[-1]
objs=[os.path.join(d,f) for d,_,fs in os.walk(sys.argv[2]) for f in fs if f.endswith('.o')]
ra={s for _,k,s in syms(objs) if k in 'TDBVR'}
has,asks=defaultdict(set),defaultdict(set)
for w,k,s in syms([sys.argv[1]]):
    if k in 'TDBVR': has[w].add(s)
    elif k=='U': asks[s].add(w)
print('\n'.join(sorted(w for w,own in has.items() if own&ra and not any(asks[s]-{w} for s in own-ra))))
