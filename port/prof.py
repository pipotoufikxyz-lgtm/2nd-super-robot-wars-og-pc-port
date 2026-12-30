"""prof.py <tag> <seconds> [thread name part,...]: outside sampler; needs game/build/srwog2.map"""
import sys,time,os,re,bisect,struct,ctypes as C,collections as Co
from ctypes import wintypes as W
os.chdir(os.path.dirname(os.path.abspath(__file__)))
tag,dur=sys.argv[1],float(sys.argv[2]); want=[x.lower() for x in (sys.argv[3].split(',') if len(sys.argv)>3 else ['gamethread'])]
import types
src=open('perf.py').read().split('def times')[0]; sys.argv=sys.argv[:3]; exec(src)
k.SuspendThread.argtypes=k.ResumeThread.argtypes=[W.HANDLE]; k.GetThreadContext.argtypes=[W.HANDLE,C.c_void_p]
k.ReadProcessMemory.argtypes=[W.HANDLE,C.c_void_p,C.c_void_p,C.c_size_t,C.c_void_p]
syms=[]
for l in open('game/build/srwog2.map',errors='replace'):
    m=re.match(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\b',l)
    if m: syms.append((int(m[2],16)-0x140000000,m[1]))
syms=sorted(set(s for s in syms if s[0]>=0)); keys=[s[0] for s in syms]
ph=k.OpenProcess(0x1410,0,pid)
ps=C.WinDLL('psapi'); ps.EnumProcessModules.argtypes=[W.HANDLE,C.c_void_p,W.DWORD,C.c_void_p]
ps.GetModuleBaseNameA.argtypes=[W.HANDLE,C.c_void_p,C.c_char_p,W.DWORD]
class MI(C.Structure): _fields_=[('b',C.c_void_p),('s',W.DWORD),('e',C.c_void_p)]
ps.GetModuleInformation.argtypes=[W.HANDLE,C.c_void_p,C.c_void_p,W.DWORD]
ms=(C.c_void_p*300)(); n=W.DWORD(); ps.EnumProcessModules(ph,ms,C.sizeof(ms),C.byref(n)); mods=[]
for x in ms[:n.value//8]:
    b=C.create_string_buffer(200); ps.GetModuleBaseNameA(ph,x,b,200); i=MI(); ps.GetModuleInformation(ph,x,C.byref(i),C.sizeof(i)); mods.append((x,i.s,b.value.decode()))
base,size,_=mods[0]
def name(a):
    if base<=a<base+size:
        i=bisect.bisect_right(keys,a-base)-1; return syms[i][1] if i>=0 else '?'
    for b,s,nm in mods:
        if b<=a<b+s: return '['+nm+']'
    return '[?]'
th=[]
for t in snap(4,TE,'Thread32First','Thread32Next'):
    if t.pid!=pid: continue
    h=k.OpenThread(0x85A if 0 else 0x000A|0x0040|0x0800|0x1000,0,t.tid)
    if not h: continue
    nm=C.c_wchar_p(); k.GetThreadDescription(h,C.byref(nm)); q=(nm.value or '')+'#'+str(t.tid)
    if any(w in q.lower() for w in want): th.append((h,q))
raw=C.create_string_buffer(1232+16); ctx=(C.addressof(raw)+15)&~15
self_=Co.defaultdict(Co.Counter); incl=Co.defaultdict(Co.Counter); tot=Co.Counter(); stk=C.create_string_buffer(6144); chains=Co.defaultdict(Co.Counter)
t0=time.time()
while time.time()-t0<dur:
    for h,q in th:
        if k.SuspendThread(h)==0xFFFFFFFF: continue
        C.c_uint32.from_address(ctx+0x30).value=0x100003
        ok=k.GetThreadContext(h,ctx); rip=C.c_uint64.from_address(ctx+0xF8).value; rsp=C.c_uint64.from_address(ctx+0x98).value
        g=C.c_size_t(); r=k.ReadProcessMemory(ph,rsp,stk,6144,C.byref(g)); k.ResumeThread(h)
        if not ok: continue
        tot[q]+=1; a=name(rip); self_[q][a]+=1
        seen=[a]
        if g.value:
            for v in struct.unpack_from('<%dQ'%(g.value//8),stk):
                if base+0x1000<=v<base+size:
                    s=name(v)
                    if s not in seen: seen.append(s)
        for s in seen: incl[q][s]+=1
        chains[q][' < '.join(seen[:5])]+=1
    time.sleep(.002)
for h,q in th:
    N=max(1,tot[q]); print(f'== {q}: {N} samples')
    print('  self:',', '.join(f'{s[:44]} {c*100/N:.1f}%' for s,c in self_[q].most_common(22)))
    print('  on stack:',', '.join(f'{s[:44]} {c*100/N:.0f}%' for s,c in incl[q].most_common(26)))
    for s,c in chains[q].most_common(6): print('   ',f'{c*100/N:.1f}%',s[:230])
