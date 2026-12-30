import sys,re,glob,struct
def show(a,lim=230):
    for f in glob.glob('game/recompiled/ppu_recomp_*.cpp'):
        s=open(f,encoding='latin-1').read()
        i=s.find('\nvoid func_%s(ppu_context* ctx) {'%a)
        if i<0: continue
        b=s[i:s.find('\n}',i)].split('\n'); print('=====',a,f)
        n=0
        for l in b:
            t=l.strip()
            if not t or '_cs_' in t: continue
            t=re.sub(r'\{ (u?int64_t) a = \(u?int(32|64)_t\)ctx->gpr\[(\d+)\]; u?int64_t b = (.*?); uint32_t cr_val.*',r'CMP r\3, \4',t)
            t=re.sub(r'ctx->gpr\[(\d+)\]',r'r\1',t)
            for x in ('(int64_t)','(int32_t)','DRAIN_TRAMPOLINE(ctx);','ctx->'): t=t.replace(x,'')
            print(t[:110]); n+=1
            if n>lim: print('...');break
        return
    print('none',a)
for a in sys.argv[1:]: show(a)
