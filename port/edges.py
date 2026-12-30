"""edges.py <tag> <from block> <to block>: roughness at block edges of logs/<tag>.port0 against mid-block"""
import numpy as np,os,sys
rec=np.dtype([('n','<u4'),('ch','<u4'),('ready','<u4'),('z','<u4'),('x','>f4',(256,8))])
def rough(tag,a,b):
    p='logs\\'+tag+'.port0'
    r=np.memmap(p,dtype=rec,mode='r',shape=os.path.getsize(p)//rec.itemsize); r=r[(r['n']>=a)&(r['n']<b)]
    x=np.array(r['x'],dtype='f4')[:,:,0]; rd=r['ready']; n=r['n']
    print(tag,'blocks',len(x),'late (not ready)',[int(v) for v in n[rd==0]][:40])
    y=x[:,::2].reshape(-1); d=np.abs(y[2:]-2*y[1:-1]+y[:-2]).astype('f8'); d=np.append(d,[0,0])
    D=d.reshape(-1,128); act=np.median(D[:,8:120],1)>1e-4
    edge=np.maximum(D[:-1,126],D[:-1,127]); ctl=np.maximum(D[:-1,62],D[:-1,63]); med=np.median(D[:-1,8:120],1); a_=act[:-1]
    print('  sounding blocks',int(a_.sum()),' over 8x the usual roughness: at the edge',int((edge[a_]>8*med[a_]).sum()),', in the middle',int((ctl[a_]>8*med[a_]).sum()))
rough(sys.argv[1],int(sys.argv[2]),int(sys.argv[3]))
