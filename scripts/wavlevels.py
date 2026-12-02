import sys,struct,wave
f=open(sys.argv[1],'rb').read()
# qemu wav may have bogus sizes; parse manually
i=f.find(b'data'); d=f[i+8:]
n=len(d)//4
import array
a=array.array('h'); a.frombytes(d[:n*4])
sec=48000
import math
for s in range(0,n//sec+1):
    seg=a[s*sec*2:(s+1)*sec*2]
    if not len(seg): break
    pk=max(abs(x) for x in seg); rms=math.sqrt(sum(x*x for x in seg)/len(seg))
    print(s,pk,int(rms))
