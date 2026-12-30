import sys,time,subprocess,re,os,ctypes as C
from ctypes import wintypes as W
"""perf.py <tag> <seconds> [interval]: flips/s and CPU cores of a running game, then the busiest threads"""
os.chdir(os.path.dirname(os.path.abspath(__file__)))
tag,dur=sys.argv[1],float(sys.argv[2]); iv=float(sys.argv[3]) if len(sys.argv)>3 else 5
k=C.WinDLL('kernel32'); d=f'logs/{tag}/'
class TE(C.Structure): _fields_=[('s',W.DWORD),('u',W.DWORD),('tid',W.DWORD),('pid',W.DWORD),('a',W.LONG),('b',W.LONG),('f',W.DWORD)]
class PE(C.Structure): _fields_=[('s',W.DWORD),('u',W.DWORD),('pid',W.DWORD),('h',C.c_size_t),('m',W.DWORD),('n',W.DWORD),('pp',W.DWORD),('pr',W.LONG),('f',W.DWORD),('exe',C.c_char*260)]
k.CreateToolhelp32Snapshot.restype=W.HANDLE; k.OpenThread.restype=W.HANDLE; k.OpenProcess.restype=W.HANDLE
for f in ('Thread32First','Thread32Next','Process32First','Process32Next','CloseHandle'): getattr(k,f).argtypes=[W.HANDLE]+([C.c_void_p] if '32' in f else [])
k.GetThreadTimes.argtypes=[W.HANDLE]+[C.c_void_p]*4
k.QueryFullProcessImageNameW.argtypes=[W.HANDLE,W.DWORD,W.LPWSTR,C.c_void_p]
k.GetThreadDescription.argtypes=[W.HANDLE,C.c_void_p]
def snap(kind,S,a,b):
    h=k.CreateToolhelp32Snapshot(kind,0); e=S(); e.s=C.sizeof(S); r=[]; ok=getattr(k,a)(h,C.byref(e))
    while ok: r.append(S.from_buffer_copy(e)); ok=getattr(k,b)(h,C.byref(e))
    k.CloseHandle(h); return r
me=os.getcwd().lower(); pid=0
for p in snap(2,PE,'Process32First','Process32Next'):
    h=k.OpenProcess(0x1000,0,p.pid)
    if h:
        b=C.create_unicode_buffer(600); n=W.DWORD(600)
        if k.QueryFullProcessImageNameW(h,0,b,C.byref(n)) and b.value.lower().startswith(me): pid=p.pid
        k.CloseHandle(h)
assert pid,'no game'
def times():
    r={}
    for t in snap(4,TE,'Thread32First','Thread32Next'):
        if t.pid!=pid: continue
        h=k.OpenThread(0x1800,0,t.tid)
        if not h: continue
        q=[C.c_ulonglong() for _ in range(4)]
        if k.GetThreadTimes(h,*[C.byref(x) for x in q]): 
            nm=C.c_wchar_p(); k.GetThreadDescription(h,C.byref(nm)); r[t.tid]=((q[2].value+q[3].value)/1e7,nm.value)
        k.CloseHandle(h)
    return r
def flips():
    o=d+'dbg.txt.out'; sz=os.path.getsize(o) if os.path.exists(o) else 0
    open(d+'dbg.txt','w').write('stat\n')
    for _ in range(60):
        time.sleep(.05)
        if os.path.exists(o):
            s=open(o,errors='replace').read(); m=re.findall(r'uptime\s+([\d.]+) s\s+flips\s+(\d+)',s)
            if os.path.getsize(o)!=sz and m: return float(m[-1][0]),int(m[-1][1])
    return None
t0=time.time(); A=B=times(); fa=flips()
while time.time()-t0<dur:
    t=time.time(); time.sleep(iv); N=times(); f=flips(); dt=time.time()-t
    cpu=sum(v[0]-B.get(i,(0,))[0] for i,v in N.items())
    print(f'{f and f[0]} s: {(f[1]-fa[1])/(f[0]-fa[0]) if f and fa and f[0]>fa[0] else -1:.1f} flips/s, {cpu/dt:.2f} cores',flush=True); B=N; fa=f
el=time.time()-t0
for i,v in sorted(B.items(),key=lambda x:-(x[1][0]-A.get(x[0],(0,))[0]))[:14]: print(f'  tid {i} {v[1]!r}: {(v[0]-A.get(i,(0,))[0])/el*100:.0f}%')
