import ctypes as C, time, subprocess
class F(C.Structure): _fields_=[('l',C.c_uint32),('h',C.c_uint32)]
k=C.WinDLL('kernel32')
def st():
    a,b,c=F(),F(),F(); k.GetSystemTimes(C.byref(a),C.byref(b),C.byref(c)); return [x.h*2**32+x.l for x in (a,b,c)]
def ps():
    o=subprocess.check_output(['powershell','-NoProfile','-c','Get-Process | % { "$($_.Id)|$($_.Name)|$($_.TotalProcessorTime.TotalSeconds)|$($_.PriorityClass)" }'],text=True,errors='replace')
    d={}
    for l in o.splitlines():
        p=l.split('|')
        try: d[p[0]]=(p[1],float(p[2].replace(',','.')),p[3])
        except Exception: pass
    return d
p=ps(); t=time.time(); a=st()
for i in range(6):
    x=st(); time.sleep(1); y=st(); print('busy %.0f%%'%(100-100*(y[0]-x[0])/((y[1]-x[1])+(y[2]-x[2]))),end=' ')
print(); q=ps(); d=time.time()-t; b=st(); print('total cores busy %.1f of 16'%(((b[1]-a[1])+(b[2]-a[2])-(b[0]-a[0]))/1e7/d))
r=sorted(((q[i][1]-p.get(i,(0,0))[1])/d,q[i][0],i,q[i][2]) for i in q)[::-1][:12]
for v in r: print('%.2f cores %s %s %s'%v)
