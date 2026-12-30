r"""play_test.py [seconds]: run play\Play.exe muted on a hidden desktop, count its windows there, report exit code and log"""
import ctypes as C, ctypes.wintypes as W, subprocess, sys, time, os
u=C.WinDLL('user32',use_last_error=True); u.CreateDesktopW.restype=W.HANDLE
u.CreateDesktopW.argtypes=[W.LPCWSTR,C.c_void_p,C.c_void_p,W.DWORD,W.DWORD,C.c_void_p]
d=u.CreateDesktopW('srwog2_play',None,None,0,0x10000000,None); assert d
s=sys.argv[1] if len(sys.argv)>1 else '22'; w=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),'play')
p=subprocess.Popen([w+r'\Play.exe','--mute','--test-desktop','srwog2_play','--exit-after',s],cwd=w); t=time.time()
F=C.WINFUNCTYPE(W.BOOL,W.HWND,W.LPARAM); u.EnumDesktopWindows.argtypes=[W.HANDLE,F,W.LPARAM]; seen=set()
def cb(h,_):
    b=C.create_unicode_buffer(200); u.GetWindowTextW(h,b,200); r=W.RECT(); u.GetClientRect(h,C.byref(r))
    if u.IsWindowVisible(h): seen.add((b.value,r.right,r.bottom))
    return True
f=F(cb)
while p.poll() is None: u.EnumDesktopWindows(d,f,0); time.sleep(.5)
print('ran %.0f s, exit code %s, windows %s'%(time.time()-t,p.returncode,seen))
l=open(w+r'\log.txt',encoding='utf-8',errors='replace').read(); print('log bytes',len(l),'| movie opened:','m_op_00' in l,'| faults:',[x for x in l.splitlines() if any(k in x.lower() for k in ('not supported','decompile fail',' fault','crash','exception'))][:5])
