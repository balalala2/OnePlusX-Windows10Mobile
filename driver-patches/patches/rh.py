import struct
class H:
    def __init__(s,f):
        s.d=open(f,'rb').read(); assert s.d[:4]==b'regf'; s.root=struct.unpack_from('<I',s.d,0x24)[0]
    def c(s,o): return o+0x1000+4
    def nk(s,o):
        d=s.d; p=s.c(o); assert d[p:p+2]==b'nk',hex(o); fl=struct.unpack_from('<H',d,p+2)[0]
        nsub,_,sl=struct.unpack_from('<III',d,p+0x14); nv,vl=struct.unpack_from('<II',d,p+0x24); nl=struct.unpack_from('<H',d,p+0x48)[0]
        n=d[p+0x4c:p+0x4c+nl]; return n.decode('latin1') if fl&0x20 else n.decode('utf-16le'),nsub,sl,nv,vl
    def li(s,o):
        d=s.d; p=s.c(o); t=d[p:p+2]; n=struct.unpack_from('<H',d,p+2)[0]
        if t in(b'lf',b'lh'): return [struct.unpack_from('<I',d,p+4+8*i)[0] for i in range(n)]
        if t==b'li': return [struct.unpack_from('<I',d,p+4+4*i)[0] for i in range(n)]
        if t==b'ri': return [x for i in range(n) for x in s.li(struct.unpack_from('<I',d,p+4+4*i)[0])]
    def subs(s,o):
        n=s.nk(o); return {s.nk(x)[0].lower():x for x in s.li(n[2])} if n[1] else {}
    def vals(s,o):
        d=s.d; _,_,_,nv,vl=s.nk(o); r={}
        for i in range(nv):
            v=struct.unpack_from('<I',d,s.c(vl)+4*i)[0]; p=s.c(v); nl,sz,off,ty,fl=struct.unpack_from('<HIIIH',d,p+2); n=d[p+0x14:p+0x14+nl]; n=n.decode('latin1') if fl&1 else n.decode('utf-16le')
            if sz&0x80000000: b=d[p+8:p+8+(sz&0x7fffffff)]
            elif sz>16344 and d[s.c(off):s.c(off)+2]==b'db':
                k,l=struct.unpack_from('<HI',d,s.c(off)+2); b=b''
                for j in range(k): b+=d[s.c(struct.unpack_from('<I',d,s.c(l)+4*j)[0]):][:16344]
                b=b[:sz]
            else: b=d[s.c(off):s.c(off)+sz]
            r[n.lower()]=(n,ty,b)
        return r
    def go(s,path):
        o=s.root
        for k in path.split('\\'):
            if k:
                o=s.subs(o).get(k.lower())
                if o is None: return None
        return o
def fmt(v):
    n,t,b=v
    if t in(1,2): return '"%s"'%b.decode('utf-16le','replace').rstrip('\0')
    if t==7: return str([x for x in b.decode('utf-16le','replace').split('\0') if x])
    if t==4 and len(b)==4: return 'dword:%x'%struct.unpack('<I',b)[0]
    return 'hex(%x):%s%s'%(t,b[:40].hex(),'..%d'%len(b) if len(b)>40 else '')
