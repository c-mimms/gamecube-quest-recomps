"""Print sections, symbol counts and source files of a big-endian ELF32."""
import struct,sys,collections
def load(path):
    d=open(path,'rb').read()
    assert d[:6]==b'\x7fELF\x01\x02'
    shoff,=struct.unpack('>I',d[32:36]); n,si=struct.unpack('>HH',d[48:52])
    S=[struct.unpack('>10I',d[shoff+i*40:shoff+i*40+40]) for i in range(n)]
    st=lambda sec,o:d[S[sec][4]+o:].split(b'\0',1)[0].decode('latin1') if False else d[S[sec][4]+o:d.index(b'\0',S[sec][4]+o)].decode('latin1')
    secs=[(st(si,s[0]),)+s[1:] for s in S]
    syms=[]
    for i,s in enumerate(S):
        if s[1]==2:
            for o in range(s[4],s[4]+s[5],16):
                nm,v,sz,inf,ot,sh=struct.unpack('>IIIBBH',d[o:o+16])
                syms.append((st(s[6],nm),v,sz,inf&15,inf>>4,sh))
    return d,secs,syms
if __name__=='__main__':
    for p in sys.argv[1:]:
        d,secs,syms=load(p)
        print('==',p,'entry',hex(struct.unpack('>I',d[24:28])[0]))
        for s in secs: print('  %-22s type %x addr %08x size %x'%(s[0],s[1],s[3],s[5]))
        print('  symbols by type',collections.Counter(s[3] for s in syms))
        fn=[s for s in syms if s[3]==2]
        print('  functions',len(fn),'sized',sum(s[2]>0 for s in fn),'bytes',sum(s[2] for s in fn))
        print('  files',sum(s[3]==4 for s in syms),[s[0] for s in syms if s[3]==4][:400])
