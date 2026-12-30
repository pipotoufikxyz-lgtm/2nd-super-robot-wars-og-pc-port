"""frames.py <file> <from> <to>: frame-time figures from a FRAME_TIMES file; from/to are time.perf_counter() seconds (same clock)"""
import sys
a,b=float(sys.argv[2])*1e6,float(sys.argv[3])*1e6
t=[int(x) for x in open(sys.argv[1]).read().split('\n')[:-1] if x]
t=[x for x in t if a<=x<=b]
d=[(y-x)/1000 for x,y in zip(t,t[1:])]; s=sorted(d); n=len(d)
p=lambda q:s[min(n-1,int(n*q))]
v=[0]*int((t[-1]-t[0])//1000000)
for x in t:
    i=int((x-t[0])//1000000)
    if i<len(v): v[i]+=1
print(f'{(t[-1]-t[0])/1e6:.1f} s, {n/((t[-1]-t[0])/1e6):.2f} fps average; lowest second {min(v)}, {sum(x<59 for x in v)} of {len(v)} seconds below 59')
print(f'  frame time ms: 1% {p(.01):.1f}, median {p(.5):.1f}, 95% {p(.95):.1f}, 99% {p(.99):.1f}, 99.9% {p(.999):.1f}, longest {s[-1]:.1f}; over 25 ms: {sum(x>25 for x in d)}, over 40 ms: {sum(x>40 for x in d)}')
