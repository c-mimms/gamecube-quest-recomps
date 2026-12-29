"""Translate a PowerPC ELF to C. Usage: recomp.py ELF OUTDIR [HLE_FILE]

Each guest function becomes `void f_ADDR(Cpu *c)`. Lines `ADDR NAME` in HLE_FILE make
f_ADDR call the native hle_NAME instead; the recompiled body stays available as o_ADDR.
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from image import Image, sx

CHUNK = 90

class Unknown(Exception):
    pass

def mask(b, e):
    m = 0
    i = b
    while True:
        m |= 1 << (31 - i)
        if i == e: return m
        i = (i + 1) & 31

def rc(w, d): return f' cmp_s(c,0,(s32)R({d}),0);' if w & 1 else ''

def ea(a, imm):
    return f'(u32)({imm})' if a == 0 else (f'R({a})' if imm == 0 else f'R({a})+(u32)({imm})')

def eax(a, b): return f'R({b})' if a == 0 else f'R({a})+R({b})'

def spr_read(n):
    return {1: 'get_xer(c)', 8: 'c->lr', 9: 'c->ctr', 22: 'c->dec', 26: 'c->srr0', 27: 'c->srr1', 268: '(u32)guest_timebase()',
            269: '(u32)(guest_timebase()>>32)', 284: '(u32)guest_timebase()', 285: '(u32)(guest_timebase()>>32)',
            920: 'c->hid2', 1008: 'c->hid0', 921: 'c->wpar', 922: 'c->dmau', 923: 'c->dmal', 1017: 'c->l2cr'}.get(n) or \
        (f'c->gqr[{n-912}]' if 912 <= n < 920 else f'c->sprg[{n-272}]' if 272 <= n < 276 else f'c->spr_misc[{n}]')

def spr_write(n, v):
    if n == 1: return f'set_xer(c,{v});'
    if n == 923: return f'c->dmal={v}; if(c->dmal&2) locked_cache_dma(c);'
    if n in (268, 269, 284, 285): return ';'
    return f'{spr_read(n)}={v};'

def op31(w, pc):
    d, a, b, x = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 1 & 0x3ff
    D, A, B, S = f'R({d})', f'R({a})', f'R({b})', f'R({d})'
    if x == 0: return f'cmp_s(c,{d>>2},(s32){A},(s32){B});'
    if x == 32: return f'cmp_u(c,{d>>2},{A},{B});'
    arith = {266: f'{D}={A}+{B};', 40: f'{D}={B}-{A};', 10: f'{D}=add_c(c,{A},{B},0);', 8: f'{D}=add_c(c,~{A},{B},1);',
             138: f'{D}=add_c(c,{A},{B},c->ca);', 136: f'{D}=add_c(c,~{A},{B},c->ca);', 202: f'{D}=add_c(c,{A},0,c->ca);',
             200: f'{D}=add_c(c,~{A},0,c->ca);', 234: f'{D}=add_c(c,{A},0xffffffffu,c->ca);', 232: f'{D}=add_c(c,~{A},0xffffffffu,c->ca);',
             104: f'{D}=0u-{A};', 235: f'{D}={A}*{B};', 75: f'{D}=(u32)(((s64)(s32){A}*(s32){B})>>32);', 11: f'{D}=(u32)(((u64){A}*{B})>>32);',
             491: f'{D}=divw({A},{B});', 459: f'{D}=divwu({A},{B});'}
    if x in arith: return arith[x] + rc(w, d)
    logic = {28: f'{A}={S}&{B};', 60: f'{A}={S}&~{B};', 444: f'{A}={S}|{B};' if d != b else f'{A}={S};', 412: f'{A}={S}|~{B};',
             316: f'{A}={S}^{B};', 284: f'{A}=~({S}^{B});', 124: f'{A}=~({S}|{B});', 476: f'{A}=~({S}&{B});',
             954: f'{A}=(u32)(s32)(s8){S};', 922: f'{A}=(u32)(s32)(s16){S};', 26: f'{A}=clz({S});',
             24: f'{{u32 n={B}&63; {A}=n>31?0:{S}<<n;}}', 536: f'{{u32 n={B}&63; {A}=n>31?0:{S}>>n;}}',
             792: f'{A}=sraw(c,{S},{B});', 824: f'{A}=sraw(c,{S},{b});'}
    if x in logic: return logic[x] + rc(w, a)
    load = {23: 'rd32', 87: 'rd8', 279: 'rd16'}
    for k, fn in load.items():
        if x == k: return f'{D}={fn}({eax(a,b)});'
        if x == k + 32: return f'{{u32 e={A}+{B}; {D}={fn}(e); {A}=e;}}'
    if x == 343: return f'{D}=(u32)(s32)(s16)rd16({eax(a,b)});'
    if x == 375: return f'{{u32 e={A}+{B}; {D}=(u32)(s32)(s16)rd16(e); {A}=e;}}'
    store = {151: 'wr32', 215: 'wr8', 407: 'wr16'}
    for k, fn in store.items():
        if x == k: return f'{fn}({eax(a,b)},{S});'
        if x == k + 32: return f'{{u32 e={A}+{B}; {fn}(e,{S}); {A}=e;}}'
    if x == 534: return f'{D}=__builtin_bswap32(rd32({eax(a,b)}));'
    if x == 790: return f'{D}=__builtin_bswap16((u16)rd16({eax(a,b)}));'
    if x == 662: return f'wr32({eax(a,b)},__builtin_bswap32({S}));'
    if x == 918: return f'wr16({eax(a,b)},__builtin_bswap16((u16){S}));'
    if x == 20: return f'{D}=rd32({eax(a,b)});'
    if x == 150: return f'wr32({eax(a,b)},{S}); c->cr[0]=(u8)(2|(c->so&1));'
    if x == 535: return f'F({d})=P({d})=(double)b2f(rd32({eax(a,b)}));'
    if x == 567: return f'{{u32 e={A}+{B}; F({d})=P({d})=(double)b2f(rd32(e)); {A}=e;}}'
    if x == 599: return f'F({d})=b2d(rd64({eax(a,b)}));'
    if x == 663: return f'wr32({eax(a,b)},f2b((float)F({d})));'
    if x == 695: return f'{{u32 e={A}+{B}; wr32(e,f2b((float)F({d}))); {A}=e;}}'
    if x == 727: return f'wr64({eax(a,b)},d2b(F({d})));'
    if x == 983: return f'wr32({eax(a,b)},(u32)d2b(F({d})));'
    if x == 19: return f'{D}=get_cr(c);'
    if x == 144: return f'set_cr(c,{S},0x{w>>12&0xff:x});'
    if x == 83: return f'{D}=c->msr;'
    if x == 146: return f'c->msr={S}; if(c->msr&0x8000) poll_irq(c);'
    spr = (w >> 16 & 31) | (w >> 6 & 0x3e0)
    if x in (339, 371): return f'{D}={spr_read(spr)};'
    if x == 467: return spr_write(spr, S)
    if x == 1014: return f'cache_zero({eax(a,b)});'
    if x in (54, 86, 246, 278, 470, 598, 854, 982, 306, 566): return ';'
    if x == 595: return f'{D}=c->spr_misc[{0x300 + (a & 15)}];'
    if x == 210: return f'c->spr_misc[{0x300 + (a & 15)}]={S};'
    if x == 4: return f'if({trap_cond(d, A, B)}) guest_trap(c,0x{pc:x}u,"trap");'
    if x == 512: return f'{{u32 v=get_xer(c); c->cr[{d>>2}]=v>>28; set_xer(c,v&0x0fffffff);}}'
    raise Unknown(f'31/{x}')

def trap_cond(to, a, b):
    if to == 31: return '1'
    t = [(16, f'(s32){a}<(s32){b}'), (8, f'(s32){a}>(s32){b}'), (4, f'{a}=={b}'), (2, f'{a}<{b}'), (1, f'{a}>{b}')]
    return '||'.join(s for k, s in t if to & k) or '0'

def fparith(w, single, fprf=False):
    d, a, b, k, x = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31, w >> 1 & 31
    A, B, C = f'F({a})', f'F({b})', f'F({k})'
    e = {18: f'{A}/{B}', 20: f'{A}-{B}', 21: f'{A}+{B}', 25: f'{A}*{C}' if not single else f'{A}*c25({C})',
         28: f'fma({A},{C},-{B})', 29: f'fma({A},{C},{B})', 30: f'-fma({A},{C},-{B})', 31: f'-fma({A},{C},{B})',
         24: f'1.0/{B}', 26: f'1.0/sqrt({B})', 22: f'sqrt({B})'}.get(x)
    if x == 23 and not single: return f'F({d})=fsel({A},{C},{B});'
    if not e: raise Unknown(f'fp/{x}')
    if w & 1: raise Unknown('fp rc')
    tail = f' set_fprf(c,F({d}));' if fprf else ''
    return (f'F({d})=P({d})=(double)(float)({e});' if single else f'F({d})={e};') + tail

def op63(w, fprf=False):
    d, a, b, x = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 1 & 0x3ff
    if (x & 31) >= 18: return fparith(w, False, fprf)
    if x in (0, 32): return f'cmp_f(c,{d>>2},F({a}),F({b}));'
    if x == 64: return f'c->cr[{d>>2}]=(c->fpscr>>{28-(a>>2)*4})&15;'
    t = {12: f'F({d})=P({d})=(double)(float)F({b});' + (f' set_fprf(c,F({d}));' if fprf else ''), 14: f'F({d})=b2d(fctiw(F({b}),c->fpscr&3));', 15: f'F({d})=b2d(fctiw(F({b}),1));',
         40: f'F({d})=-F({b});', 72: f'F({d})=F({b});', 136: f'F({d})=-fabs(F({b}));', 264: f'F({d})=fabs(F({b}));',
         583: f'F({d})=b2d(0xfff8000000000000ull|c->fpscr);', 38: f'c->fpscr|=0x{1<<(31-d):x}u;', 70: f'c->fpscr&=~0x{1<<(31-d):x}u;',
         711: f'{{u32 v=(u32)d2b(F({b})),m=0x{sum(15 << 4*i for i in range(8) if (w>>17&0xff)>>i&1):x}u; c->fpscr=(c->fpscr&~m)|(v&m);}}'}
    if x in t and not w & 1: return t[x]
    if x in t and x in (72, 583, 711): return t[x]
    raise Unknown(f'63/{x}')

def op4(w):
    d, a, b, k, x = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31, w >> 1 & 0x3ff
    x5 = x & 31
    if x == 1014: return f'cache_zero({eax(a,b)});'
    if x5 in (6, 7):
        i, one = w >> 7 & 7, w >> 10 & 1
        upd = x >> 5 & 1
        fn = 'psq_l' if x5 == 6 else 'psq_st'
        return f'{{u32 e={eax(a,b)}; {fn}(c,{d},e,{one},{i});' + (f' R({a})=e;' if upd else '') + '}'
    pair = lambda e0, e1: f'{{double x=(double)(float)({e0}),y=(double)(float)({e1}); F({d})=x; P({d})=y;}}'
    raw = lambda e0, e1: f'{{double x={e0},y={e1}; F({d})=x; P({d})=y;}}'
    FA, PA, FB, PB, FC, PC = f'F({a})', f'P({a})', f'F({b})', f'P({b})', f'F({k})', f'P({k})'
    t5 = {10: (f'{FA}+{PB}', PC), 11: (FC, f'{FA}+{PB}'), 12: (f'{FA}*{FC}', f'{PA}*{FC}'), 13: (f'{FA}*{PC}', f'{PA}*{PC}'),
          14: (f'fma({FA},{FC},{FB})', f'fma({PA},{FC},{PB})'), 15: (f'fma({FA},{PC},{FB})', f'fma({PA},{PC},{PB})'),
          18: (f'{FA}/{FB}', f'{PA}/{PB}'), 20: (f'{FA}-{FB}', f'{PA}-{PB}'), 21: (f'{FA}+{FB}', f'{PA}+{PB}'),
          23: (f'fsel({FA},{FC},{FB})', f'fsel({PA},{PC},{PB})'), 24: (f'1.0/{FB}', f'1.0/{PB}'), 25: (f'{FA}*{FC}', f'{PA}*{PC}'),
          26: (f'1.0/sqrt({FB})', f'1.0/sqrt({PB})'), 28: (f'fma({FA},{FC},-{FB})', f'fma({PA},{PC},-{PB})'),
          29: (f'fma({FA},{FC},{FB})', f'fma({PA},{PC},{PB})'), 30: (f'-fma({FA},{FC},-{FB})', f'-fma({PA},{PC},-{PB})'),
          31: (f'-fma({FA},{FC},{FB})', f'-fma({PA},{PC},{PB})')}
    if x5 in t5 and x5 >= 10 and not w & 1: return pair(*t5[x5])
    tx = {40: (f'-{FB}', f'-{PB}'), 72: (FB, PB), 136: (f'-fabs({FB})', f'-fabs({PB})'), 264: (f'fabs({FB})', f'fabs({PB})'),
          528: (FA, FB), 560: (FA, PB), 592: (PA, FB), 624: (PA, PB)}
    if x in tx and not w & 1: return raw(*tx[x])
    if x in (0, 32): return f'cmp_f(c,{d>>2},{FA},{FB});'
    if x in (64, 96): return f'cmp_f(c,{d>>2},{PA},{PB});'
    raise Unknown(f'4/{x}')

def plain(w, pc, fprf=False):
    """C for one instruction that is not a branch."""
    op, d, a, u = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xffff
    s = sx(u, 16)
    D, A = f'R({d})', f'R({a})'
    if op == 3: return f'if({trap_cond(d, A, f"(u32)({s})")}) guest_trap(c,0x{pc:x}u,"trap");'
    if op == 7: return f'{D}={A}*(u32)({s});'
    if op == 8: return f'{D}=add_c(c,~{A},(u32)({s}),1);'
    if op == 10: return f'cmp_u(c,{d>>2},{A},{u}u);'
    if op == 11: return f'cmp_s(c,{d>>2},(s32){A},{s});'
    if op in (12, 13): return f'{D}=add_c(c,{A},(u32)({s}),0);' + (rc(1, d) if op == 13 else '')
    if op == 14: return f'{D}={ea(a, s)};'
    if op == 15: return f'{D}=0x{u<<16:x}u;' if a == 0 else f'{D}={A}+0x{u<<16:x}u;'
    if op in (20, 21, 23):
        sh, m = w >> 11 & 31, mask(w >> 6 & 31, w >> 1 & 31)
        r = f'rotl({D},{sh})' if op != 23 else f'rotl({D},R({sh}))'
        if op != 23 and sh == 0: r = D
        return (f'{A}=({A}&0x{~m & 0xffffffff:x}u)|({r}&0x{m:x}u);' if op == 20 else f'{A}={r}&0x{m:x}u;') + rc(w, a)
    if op == 24: return ';' if w == 0x60000000 else f'{A}={D}|0x{u:x}u;'
    if op == 25: return f'{A}={D}|0x{u<<16:x}u;'
    if op == 26: return f'{A}={D}^0x{u:x}u;'
    if op == 27: return f'{A}={D}^0x{u<<16:x}u;'
    if op == 28: return f'{A}={D}&0x{u:x}u;' + rc(1, a)
    if op == 29: return f'{A}={D}&0x{u<<16:x}u;' + rc(1, a)
    if op == 31: return op31(w, pc)
    if 32 <= op <= 45:
        fn = {32: 'rd32', 34: 'rd8', 40: 'rd16', 42: 'rd16', 36: 'wr32', 38: 'wr8', 44: 'wr16'}[op & ~1]
        cast = '(u32)(s32)(s16)' if op >> 1 == 21 else ''
        e = ea(a, s)
        if op & ~1 in (36, 38, 44):
            return f'{fn}({e},{D});' if not op & 1 else f'{{u32 e={e}; {fn}(e,{D}); {A}=e;}}'
        return f'{D}={cast}{fn}({e});' if not op & 1 else f'{{u32 e={e}; {D}={cast}{fn}(e); {A}=e;}}'
    if op == 46: return f'{{u32 e={ea(a, s)}; for(int i={d};i<32;i++,e+=4) R(i)=rd32(e);}}'
    if op == 47: return f'{{u32 e={ea(a, s)}; for(int i={d};i<32;i++,e+=4) wr32(e,R(i));}}'
    if 48 <= op <= 55:
        body = {24: f'F({d})=P({d})=(double)b2f(rd32(e));', 25: f'F({d})=b2d(rd64(e));',
                26: f'wr32(e,f2b((float)F({d})));', 27: f'wr64(e,d2b(F({d})));'}[op >> 1]
        return f'{{u32 e={ea(a, s)}; {body}' + (f' {A}=e;' if op & 1 else '') + '}'
    if op in (56, 57, 60, 61):
        fn = 'psq_l' if op < 60 else 'psq_st'
        return f'{{u32 e={ea(a, sx(w & 0xfff, 12))}; {fn}(c,{d},e,{w>>15&1},{w>>12&7});' + (f' {A}=e;' if op & 1 else '') + '}'
    if op == 59: return fparith(w, True, fprf)
    if op == 63: return op63(w, fprf)
    if op == 4: return op4(w)
    if op == 19:
        x, b = w >> 1 & 0x3ff, w >> 11 & 31
        if x == 150: return ';'
        if x == 0: return f'c->cr[{d>>2}]=c->cr[{a>>2}];'
        fn = {257: '{x}&{y}', 129: '{x}&!{y}', 289: '!({x}^{y})', 225: '!({x}&{y})', 33: '!({x}|{y})', 449: '{x}|{y}', 417: '{x}|!{y}', 193: '{x}^{y}'}.get(x)
        if fn: return f'set_crbit(c,{d},{fn.format(x=f"crbit(c,{a})", y=f"crbit(c,{b})")});'
        raise Unknown(f'19/{x}')
    raise Unknown(f'op {op}')

def cond(bo, bi):
    """Return (setup, condition) for a conditional branch."""
    parts, pre = [], ''
    if not bo & 4:
        pre = 'c->ctr--;'
        parts.append('c->ctr==0' if bo & 2 else 'c->ctr!=0')
    if not bo & 16:
        t = f'(c->cr[{bi>>2}]&{8>>(bi&3)})'
        parts.append(t if bo & 8 else '!' + t)
    return pre, '&&'.join(parts) or '1'

class Recompiler:
    def __init__(self, path, hle, prefix=''):
        self.im = Image(path)
        self.hle = hle
        self.prefix = prefix
        self.words = dict(self.im.words())
        self.entries = set(self.im.funcs) | set(hle)
        rel_dir = os.path.join(os.path.dirname(os.path.abspath(path)), '..', 'files', 'test')
        if os.path.isdir(rel_dir):
            import glob
            for rp in sorted(glob.glob(os.path.join(rel_dir, '*.rel'))):
                rd = open(rp, 'rb').read()
                imp_off, imp_sz = struct.unpack('>II', rd[0x28:0x30])
                for o in range(imp_off, imp_off + imp_sz, 8):
                    imod, roff = struct.unpack('>II', rd[o:o+8])
                    if imod != 0: continue
                    pos = roff
                    while pos < len(rd):
                        _, rtype, _, addend = struct.unpack('>HBBI', rd[pos:pos+8]); pos += 8
                        if rtype == 203: break
                        if rtype in (1, 10) and self.im.is_code(addend): self.entries.add(addend)
        self.unknown = {}
        self.tables = {}
        self.find_tables()

    def find_tables(self):
        """Jump tables: cmplwi rX,N ... lis/addi table ... lwzx ... mtctr; bctr."""
        for a, w in self.words.items():
            if w != 0x4e800420: continue
            n = hi = base = None
            regs = {}
            for q in range(self.start_of(a), a, 4):
                x = self.words.get(q, 0)
                op, d, s, imm = x >> 26, x >> 21 & 31, x >> 16 & 31, x & 0xffff
                if op == 10: n = imm
                if op == 15 and s == 0: regs[d] = imm << 16
                if op == 14 and s in regs and s: regs[d] = (regs[s] + sx(imm, 16)) & 0xffffffff
                if op == 31 and (x >> 1 & 0x3ff) == 23: base = regs.get(s) or regs.get(x >> 11 & 31)
            t = []
            if base and n is not None:
                for i in range(n + 1):
                    v = self.im.word(base + 4*i)
                    if v is None or not self.im.is_code(v): break
                    t.append(v)
            self.tables[a] = t

    def start_of(self, a):
        return max(f for f in self.im.funcs if f <= a)

    def settle_entries(self):
        """Any branch leaving its function must land on an entry point."""
        while True:
            self.im.funcs = sorted(self.entries)
            new = set()
            for f in self.im.funcs:
                e = self.im.end(f)
                for pc in range(f, e, 4):
                    w = self.words[pc]
                    t = self.target(pc, w)
                    ts = [t] if t is not None else self.tables.get(pc, [])
                    for t in ts:
                        if not f <= t < e and self.im.is_code(t) and t not in self.entries: new.add(t)
            if not new: return
            self.entries |= new

    @staticmethod
    def target(pc, w):
        op = w >> 26
        if op == 18: return ((0 if w & 2 else pc) + sx(w & 0x3fffffc, 26)) & 0xffffffff
        if op == 16: return ((0 if w & 2 else pc) + sx(w & 0xfffc, 16)) & 0xffffffff
        return None

    def jump(self, t, f, e):
        if f <= t < e: return f'goto L{t:x};'
        if t in self.entries: return f'TAIL {self.prefix}f_{t:x}(c);'
        return f'{{guest_trap(c,0x{t:x}u,"branch to non-code"); return;}}'

    def spin(self, t, pc):
        """A short backward loop that loads, never stores and never counts: it waits on hardware or an interrupt."""
        if not (t <= pc and pc - t <= 64): return False
        load = False
        for q in range(t, pc + 4, 4):
            op = self.words[q] >> 26
            if 36 <= op <= 39 or 44 <= op <= 45 or op in (47, 14) or 52 <= op <= 55: return False
            load |= 32 <= op <= 35 or 40 <= op <= 43 or (op == 18 and self.words[q] & 1 == 1)
        return load or t == pc

    def func(self, f):
        e = self.im.end(f)
        labels = set()
        for pc in range(f, e, 4):
            t = self.target(pc, self.words[pc])
            for x in ([t] if t is not None else self.tables.get(pc, [])):
                if f <= x < e: labels.add(x)
        p = self.prefix
        out = [f'void {p}{"o" if f in self.hle else "f"}_{f:x}(Cpu *restrict c) {{']
        has_mcrfs = any((self.words[q] >> 26) == 63 and ((self.words[q] >> 1) & 0x3ff) == 64 for q in range(f, e, 4)) or (0x80007000 <= f < 0x80008300)
        reach = True
        for pc in range(f, e, 4):
            if pc in labels:
                out.append(f'L{pc:x}:;'); reach = True
            if not reach: continue
            w = self.words[pc]
            op = w >> 26
            if op == 18:
                t = self.target(pc, w)
                if w & 1:
                    if t == pc + 4: out.append(f'c->lr=0x{t:x}u;')
                    elif t in self.entries: out.append(f'c->lr=0x{pc+4:x}u; {p}f_{t:x}(c);')
                    else: out.append(f'guest_trap(c,0x{pc:x}u,"call to non-code");')
                else:
                    if self.spin(t, pc): out.append('poll_irq(c);')
                    elif t <= pc: out.append('tick_irq(c);')
                    out.append(self.jump(t, f, e)); reach = False
            elif op == 16:
                pre, cnd = cond(w >> 21 & 31, w >> 16 & 31)
                t = self.target(pc, w)
                if w & 1:
                    out.append(f'{pre} if({cnd}) {{c->lr=0x{pc+4:x}u; {p}f_{t:x}(c);}}' if t in self.entries else f'guest_trap(c,0x{pc:x}u,"bcl");')
                else:
                    p_irq = 'poll_irq(c); ' if self.spin(t, pc) else ('tick_irq(c); ' if t <= pc else '')
                    out.append(f'{pre} if({cnd}) {{{p_irq}{self.jump(t, f, e)}}}')
            elif op == 19 and (w >> 1 & 0x3ff) in (16, 528):
                pre, cnd = cond(w >> 21 & 31, w >> 16 & 31)
                reg = 'lr' if (w >> 1 & 0x3ff) == 16 else 'ctr'
                if w & 1:
                    out.append(f'{pre} if({cnd}) {{u32 t=c->{reg}; c->lr=0x{pc+4:x}u; guest_call(c,t);}}')
                elif reg == 'lr':
                    out.append(f'{pre} if({cnd}) return;'); reach = cnd != '1'
                else:
                    t = self.tables.get(pc)
                    if t:
                        out.append('switch(c->ctr){' + ''.join(f'case 0x{x:x}u: {self.jump(x, f, e)}' for x in sorted(set(t))) + '}')
                    out.append('guest_call(c,c->ctr); return;'); reach = False
            elif op == 19 and (w >> 1 & 0x3ff) == 50:
                out.append(f'guest_rfi(c,0x{pc:x}u); return;'); reach = False
            elif op == 17:
                out.append(f'guest_syscall(c,0x{pc:x}u);')
            else:
                try:
                    s = plain(w, pc, has_mcrfs)
                    if s != ';': out.append(s)
                except Unknown as u:
                    self.unknown.setdefault(f, []).append((pc, w, str(u)))
                    out.append(f'guest_trap(c,0x{pc:x}u,"unknown {u}");'); reach = False
                    out.append('return;')
        if reach:
            n = e
            out.append(f'TAIL {p}f_{n:x}(c);' if n in self.entries else 'return;')
        out.append('}')
        return '\n'.join(out)

    def run(self, outdir):
        p = self.prefix
        os.makedirs(outdir, exist_ok=True)
        for x in os.listdir(outdir):
            if x.startswith(f'{p}code_') or x == f'{p}table.c': os.remove(os.path.join(outdir, x))
        self.settle_entries()
        fs = sorted(self.entries)
        hdr = f'{p}funcs.h'
        with open(f'{outdir}/{hdr}', 'w') as h:
            h.write('#pragma once\n#include "cpu.h"\n#define R(n) c->r[n]\n#define F(n) c->f[n]\n#define P(n) c->p[n]\n')
            for f in fs: h.write(f'void {p}f_{f:x}(Cpu *restrict c);\n')
            for f, n in self.hle.items(): h.write(f'void {p}o_{f:x}(Cpu *restrict c);\nvoid hle_{n}(Cpu *c);\n')
        for i in range(0, len(fs), CHUNK):
            with open(f'{outdir}/{p}code_{i//CHUNK:03d}.c', 'w') as o:
                o.write(f'#include "{hdr}"\n#pragma STDC FP_CONTRACT OFF\n')
                for f in fs[i:i+CHUNK]:
                    o.write(self.func(f) + '\n')
                    if f in self.hle: o.write(f'void {p}f_{f:x}(Cpu *restrict c) {{ hle_{self.hle[f]}(c); }}\n')
        with open(f'{outdir}/{p}table.c', 'w') as o:
            base = min(fs)
            n = (max(fs) - base) // 4 + 1
            o.write(f'#include "{hdr}"\nconst u32 g_{p}table_base=0x{base:x}u;\nconst u32 g_{p}table_size={n};\nGuestFn g_{p}table[{n}]={{\n')
            for f in fs: o.write(f'[{(f - base)//4}]={p}f_{f:x},\n')
            o.write('};\n')
        bad = sum(len(v) for v in self.unknown.values())
        print(f'{len(fs)} functions, {len(self.hle)} native, {bad} unknown instructions in {len(self.unknown)} functions')

if __name__ == '__main__':
    hle = {}
    if len(sys.argv) > 3 and sys.argv[3]:
        for l in open(sys.argv[3]):
            l = l.split('#')[0].split()
            if l: hle[int(l[0], 16)] = l[1]
    prefix = sys.argv[4] if len(sys.argv) > 4 else ''
    r = Recompiler(sys.argv[1], hle, prefix)
    r.run(sys.argv[2])
    for f, v in sorted(r.unknown.items()):
        print(hex(f), len(v), v[0][2], hex(v[0][0]), hex(v[0][1]))
    print('unresolved tables', [hex(a) for a, t in r.tables.items() if not t])
