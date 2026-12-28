# SPDX-License-Identifier: GPL-2.0-or-later
"""match.py RECORD LIBRARY OUTPUT: which functions of LIBRARY hold recorded code"""
import sys,bisect
import pathlib; sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / 'build/kernarium/tools/aot')); import elf64
import array
d=open(sys.argv[1],'rb').read(); r={d[i:i+40] for i in range(0,len(d)//40*40,40)}
elf=elf64.Elf(open(sys.argv[2],'rb').read()); g=elf.executable_segment()
b=bytes(elf.data[g.offset:g.offset+g.filesz]); q=array.array('I',b[:len(b)//4*4])
import collections
# where the file was: the first words of a place that is there once in it
at=collections.defaultdict(list)
for i in range(0,len(q)-3): at[(q[i],q[i+1],q[i+2],q[i+3])].append(i) if q[i]&0xff000000 in(0xd1000000,0xa9000000,0xf8000000) else None
votes=collections.Counter()
pcs=[(int.from_bytes(x[:8],'little'),x) for x in r]
for pc,x in pcs:
    m=at.get(tuple(int.from_bytes(x[j:j+4],'little') for j in(8,12,16,20)))
    if m and len(m)==1: votes[pc-g.vaddr-4*m[0]]+=1
bases=[k for k,n in votes.items() if n>=200 and k%4096==0]; print({hex(k):votes[k] for k in bases})
hit=set()
for pc,x in pcs:
    for k in bases:
        o=pc-k-g.vaddr
        if 0<=o<len(b):
            e=32
            while e>8 and x[4+e:8+e]==bytes(4): e-=4
            if b.startswith(x[8:8+e],o): hit.add(g.vaddr+o)
f=elf.functions(); st=[x.start for x in f]; used=set()
for v in hit:
    k=bisect.bisect_right(st,v)-1
    if k>=0 and v<f[k].end: used.add(k)
print(sys.argv[2].split('/')[-1],"records",len(r),"places",len(hit),"functions",len(used),"of",len(f),"KiB",sum(f[k].end-f[k].start for k in used)>>10,"of",g.filesz>>10)
open(sys.argv[3],'w').write("".join(f"{f[k].start:x} {f[k].end:x}\n" for k in sorted(used)))
