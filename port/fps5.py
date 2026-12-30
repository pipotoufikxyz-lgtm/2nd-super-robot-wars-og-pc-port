import sys
for f in sys.argv[1:]:
    t=[int(x) for x in open(f).read().split('\n')[:-1] if x]
    v={}
    for x in t: v[x//5000000]=v.get(x//5000000,0)+1
    k=sorted(v); print(f,' '.join('%.0f'%(v[i]/5) for i in k))
