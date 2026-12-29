"""Translate GameCube REL modules to relocation-aware C alongside main.dol.
Usage: recomp_rel.py MAIN.DOL REL_DIR OUT_DIR"""
import bisect, glob, os, struct, sys
from image import Image, sx
from recomp import plain, cond, Unknown

def parse_rel(path):
    d = open(path, 'rb').read()
    (mid, _, _, nsec, sec_off, name_off, name_sz, ver, bss_sz, rel_off,
     imp_off, imp_sz, prolog_s, epilog_s, unres_s, bss_s,
     prolog, epilog, unres) = struct.unpack('>IIIIIIIIIIIIBBBBIII', d[:0x40])
    secs = []
    for i in range(nsec):
        off, sz = struct.unpack('>II', d[sec_off + 8*i : sec_off + 8*i + 8])
        secs.append((off & ~1, sz, bool(off & 1)))
    text_off, text_sz, _ = secs[1]
    words = struct.unpack('>%dI' % (text_sz // 4), d[text_off : text_off + (text_sz // 4) * 4])

    text_relocs = {}   # pc_off -> (imod, rtype, rsec, addend)
    data_ptr32 = {}    # (sec, off) -> (imod, rsec, addend)
    for o in range(imp_off, imp_off + imp_sz, 8):
        imod, roff = struct.unpack('>II', d[o : o + 8])
        pos = roff
        cur_sec = 0
        cur_off = 0
        while pos < len(d):
            delta, rtype, rsec, addend = struct.unpack('>HBBI', d[pos : pos + 8])
            pos += 8
            if rtype == 203: break
            if rtype == 202:
                cur_sec = rsec; cur_off = 0; continue
            if rtype == 201:
                cur_off += delta; continue
            cur_off += delta
            if cur_sec == 1:
                text_relocs[cur_off & ~3] = (imod, rtype, rsec, addend)
            elif rtype == 1:
                data_ptr32[(cur_sec, cur_off)] = (imod, rsec, addend)

    return {
        'path': path, 'mid': mid, 'nsec': nsec, 'secs': secs, 'bss_sz': bss_sz,
        'prolog': (prolog_s, prolog), 'epilog': (epilog_s, epilog), 'unres': (unres_s, unres),
        'text_sz': text_sz, 'words': words, 'text_relocs': text_relocs, 'data_ptr32': data_ptr32,
    }

def rel_plain_self(w, pc, mid, rtype, rsec, addend):
    """Translate an instruction that has a self-relocation (R_PPC_ADDR16_HA or R_PPC_ADDR16_LO)."""
    op, d, a = w >> 26, w >> 21 & 31, w >> 16 & 31
    D, A = f'R({d})', f'R({a})'
    if rtype == 6:  # R_PPC_ADDR16_HA (always op 15: lis/addis)
        assert op == 15, f'unexpected HA op {op}'
        base = f'{A}+' if a else ''
        return f'{{u32 _a=g_rel_sec[{mid}][{rsec}]+0x{addend:x}u; {D}={base}((_a+0x8000u)&0xffff0000u);}}'
    if rtype == 4:  # R_PPC_ADDR16_LO
        lo = f'(u32)(s32)(s16)(g_rel_sec[{mid}][{rsec}]+0x{addend:x}u)'
        ea = f'({A}+{lo})' if a else lo
        if op == 14:
            return f'{D}={ea};'
        if 32 <= op <= 45:
            fn = {32: 'rd32', 34: 'rd8', 40: 'rd16', 42: 'rd16', 36: 'wr32', 38: 'wr8', 44: 'wr16'}[op & ~1]
            cast = '(u32)(s32)(s16)' if op >> 1 == 21 else ''
            if op & ~1 in (36, 38, 44):
                return f'{fn}({ea},{D});' if not op & 1 else f'{{u32 e={ea}; {fn}(e,{D}); {A}=e;}}'
            return f'{D}={cast}{fn}({ea});' if not op & 1 else f'{{u32 e={ea}; {D}={cast}{fn}(e); {A}=e;}}'
        if 48 <= op <= 55:
            body = {24: f'F({d})=P({d})=(double)b2f(rd32(e));', 25: f'F({d})=b2d(rd64(e));',
                    26: f'wr32(e,f2b((float)F({d})));', 27: f'wr64(e,d2b(F({d})));'}[op >> 1]
            return f'{{u32 e={ea}; {body}' + (f' {A}=e;' if op & 1 else '') + '}'
    raise Unknown(f'rel {rtype} op {op}')

class RelRecompiler:
    def __init__(self, rel, dol_funcs):
        self.rel = rel
        self.mid = rel['mid']
        self.words = rel['words']
        self.text_sz = len(self.words) * 4
        self.text_relocs = rel['text_relocs']
        self.data_ptr32 = rel['data_ptr32']
        self.dol_funcs = dol_funcs
        self.unknown = {}
        self.tables = {}
        self.find_functions()
        self.find_tables()
        self.settle_entries()

    def is_code(self, off):
        return 0 <= off < self.text_sz and off % 4 == 0

    def _ptr(self, starts, off):
        i = off // 4
        if 0 <= i < len(self.words):
            p = i - 1
            while p >= 0 and self.words[p] in (0, 0x60000000): p -= 1
            if p < 0 or self.words[p] in (0x4e800020, 0x4c000064) or (self.words[p] >> 26 == 18 and not self.words[p] & 1):
                starts.add(off)

    def find_functions(self):
        starts = {0}
        for key in ('prolog', 'epilog', 'unres'):
            sec, off = self.rel[key]
            if sec == 1 and self.is_code(off): starts.add(off)
        for i, w in enumerate(self.words):
            pc = i * 4
            if w >> 26 == 18 and w & 1 and pc not in self.text_relocs:
                t = (pc + sx(w & 0x3fffffc, 26)) & 0xffffffff
                if self.is_code(t): starts.add(t)
        for (sec, off), (imod, rsec, addend) in self.data_ptr32.items():
            if imod == self.mid and rsec == 1 and self.is_code(addend):
                self._ptr(starts, addend)
        for (imod, rtype, rsec, addend) in self.text_relocs.values():
            if imod == self.mid and rsec == 1 and rtype in (4, 6) and self.is_code(addend):
                self._ptr(starts, addend)
        prev_end = True
        for i, x in enumerate(self.words):
            if x in (0, 0x60000000): continue
            if prev_end and (x >> 16 == 0x9421 or x == 0x7c0802a6):
                starts.add(i * 4)
            prev_end = x in (0x4e800020, 0x4c000064)
        self.entries = set(starts)
        self.funcs = sorted(self.entries)

    def end(self, f):
        i = bisect.bisect_right(self.funcs, f)
        return self.funcs[i] if i < len(self.funcs) else self.text_sz

    def start_of(self, a):
        i = bisect.bisect_right(self.funcs, a) - 1
        return self.funcs[max(i, 0)]

    def find_tables(self):
        for i, w in enumerate(self.words):
            a = i * 4
            if w != 0x4e800420: continue
            n = None
            base = None
            regs = {}  # reg -> (rsec, off)
            for q in range(self.start_of(a), a, 4):
                x = self.words[q // 4]
                op, d, s, imm = x >> 26, x >> 21 & 31, x >> 16 & 31, x & 0xffff
                if op == 10: n = imm
                r = self.text_relocs.get(q)
                if r and r[0] == self.mid:
                    _, rtype, rsec, addend = r
                    if rtype == 6 and op == 15 and s == 0:
                        regs[d] = (rsec, addend)
                    elif rtype == 4 and op == 14 and s in regs:
                        regs[d] = (rsec, addend)
                if op == 31 and (x >> 1 & 0x3ff) == 23:
                    base = regs.get(s) or regs.get(x >> 11 & 31)
            t = []
            if base and n is not None:
                rsec, roff = base
                for k in range(n + 1):
                    ent = self.data_ptr32.get((rsec, roff + 4 * k))
                    if not ent or ent[0] != self.mid or ent[1] != 1 or not self.is_code(ent[2]): break
                    t.append(ent[2])
            self.tables[a] = t

    def target(self, pc, w):
        if pc in self.text_relocs: return None
        op = w >> 26
        if op == 18: return (pc + sx(w & 0x3fffffc, 26)) & 0xffffffff
        if op == 16: return (pc + sx(w & 0xfffc, 16)) & 0xffffffff
        return None

    def settle_entries(self):
        while True:
            self.funcs = sorted(self.entries)
            new = set()
            for f in self.funcs:
                e = self.end(f)
                for pc in range(f, e, 4):
                    w = self.words[pc // 4]
                    t = self.target(pc, w)
                    ts = [t] if t is not None else self.tables.get(pc, [])
                    for t in ts:
                        if not f <= t < e and self.is_code(t) and t not in self.entries:
                            new.add(t)
            if not new: return
            self.entries |= new

    def jump(self, t, f, e):
        if f <= t < e: return f'goto L{t:x};'
        if t in self.entries: return f'TAIL rel{self.mid}_f_{t:x}(c);'
        return f'{{guest_trap(c,g_rel_sec[{self.mid}][1]+0x{t:x}u,"rel branch to non-code"); return;}}'

    def func(self, f):
        e = self.end(f)
        m = self.mid
        labels = set()
        for pc in range(f, e, 4):
            t = self.target(pc, self.words[pc // 4])
            for x in ([t] if t is not None else self.tables.get(pc, [])):
                if f <= x < e: labels.add(x)
        out = [f'void rel{m}_f_{f:x}(Cpu *restrict c) {{']
        reach = True
        for pc in range(f, e, 4):
            if pc in labels:
                out.append(f'L{pc:x}:;'); reach = True
            if not reach: continue
            w = self.words[pc // 4]
            op = w >> 26
            rel = self.text_relocs.get(pc)
            if rel and rel[0] == 0:
                _, rtype, _, addend = rel
                if rtype == 10:  # R_PPC_REL24 into main.dol
                    if w & 1:
                        if addend in self.dol_funcs:
                            out.append(f'c->lr=g_rel_sec[{m}][1]+0x{pc+4:x}u; f_{addend:x}(c);')
                        else:
                            out.append(f'c->lr=g_rel_sec[{m}][1]+0x{pc+4:x}u; guest_call(c,0x{addend:x}u);')
                    else:
                        if addend in self.dol_funcs:
                            out.append(f'TAIL f_{addend:x}(c);')
                        else:
                            out.append(f'guest_call(c,0x{addend:x}u); return;')
                        reach = False
                    continue
                if rtype == 6:
                    w = (w & 0xffff0000) | (((addend + 0x8000) >> 16) & 0xffff)
                elif rtype == 4:
                    w = (w & 0xffff0000) | (addend & 0xffff)
                else:
                    raise Unknown(f'dol rel {rtype}')
                rel = None
            if rel and rel[0] == m:
                _, rtype, rsec, addend = rel
                out.append(rel_plain_self(w, pc, m, rtype, rsec, addend))
                continue
            if op == 18:
                t = self.target(pc, w)
                if w & 1:
                    if t == pc + 4: out.append(f'c->lr=g_rel_sec[{m}][1]+0x{t:x}u;')
                    elif t in self.entries: out.append(f'c->lr=g_rel_sec[{m}][1]+0x{pc+4:x}u; rel{m}_f_{t:x}(c);')
                    else: out.append(f'guest_trap(c,g_rel_sec[{m}][1]+0x{pc:x}u,"rel call to non-code");')
                else:
                    out.append(self.jump(t, f, e)); reach = False
            elif op == 16:
                t = self.target(pc, w)
                pre, cnd = cond(w >> 21 & 31, w >> 16 & 31)
                if w & 1:
                    body = f'c->lr=g_rel_sec[{m}][1]+0x{pc+4:x}u; rel{m}_f_{t:x}(c);' if t in self.entries else f'guest_trap(c,g_rel_sec[{m}][1]+0x{pc:x}u,"cond call");'
                else:
                    body = self.jump(t, f, e)
                out.append(f'{pre} if({cnd}) {{{body}}}')
                if cnd == '1' and not w & 1: reach = False
            elif op == 19 and (w >> 1 & 0x3ff) in (16, 528):
                x, lk = w >> 1 & 0x3ff, w & 1
                pre, cnd = cond(w >> 21 & 31, w >> 16 & 31)
                if x == 16 and not lk:
                    out.append(f'{pre} if({cnd}) return;')
                    if cnd == '1': reach = False
                elif x == 528 and not lk and self.tables.get(pc):
                    cases = ''.join(f'case 0x{t:x}u: {self.jump(t, f, e)} ' for t in sorted(set(self.tables[pc])))
                    out.append(f'{pre} if({cnd}) switch(c->ctr-g_rel_sec[{m}][1]) {{{cases} default: guest_call(c,c->ctr); return;}}')
                    if cnd == '1': reach = False
                elif x == 528:
                    act = f'c->lr=g_rel_sec[{m}][1]+0x{pc+4:x}u; guest_call(c,c->ctr);' if lk else 'guest_call(c,c->ctr); return;'
                    out.append(f'{pre} if({cnd}) {{{act}}}')
                    if cnd == '1' and not lk: reach = False
                else:
                    out.append(f'{pre} if({cnd}) {{u32 _t=c->lr; c->lr=g_rel_sec[{m}][1]+0x{pc+4:x}u; guest_call(c,_t);}}')
            elif w == 0x44000002:
                out.append(f'guest_syscall(c,g_rel_sec[{m}][1]+0x{pc:x}u);')
            elif w == 0x4c000064:
                out.append(f'guest_rfi(c,g_rel_sec[{m}][1]+0x{pc:x}u); return;'); reach = False
            else:
                try:
                    out.append(plain(w, pc))
                except Unknown as ex:
                    self.unknown.setdefault(f, []).append((pc, w, str(ex)))
                    out.append(f'guest_trap(c,g_rel_sec[{m}][1]+0x{pc:x}u,"{ex}");')
        if reach and e in self.entries:
            out.append(f'TAIL rel{m}_f_{e:x}(c);')
        out.append('}')
        return '\n'.join(out)

def main():
    dol_path, rel_dir, out_dir = sys.argv[1], sys.argv[2], sys.argv[3]
    dol_funcs = set()
    for line in open(os.path.join(out_dir, 'funcs.h')):
        if line.startswith('void f_'):
            dol_funcs.add(int(line.split('f_')[1].split('(')[0], 16))
    os.makedirs(out_dir, exist_ok=True)
    rels = sorted(glob.glob(os.path.join(rel_dir, '*.rel')))
    hdr = ['#pragma once', '#include "cpu.h"', 'typedef void (*RelFn)(Cpu *restrict);',
           'extern u32 g_rel_sec[16][16];',
           'extern const RelFn *const g_rel_tables[16];', 'extern const u32 g_rel_text_size[16];']
    tbl_inc = ['#include "funcs.h"', '#include "rel_table.h"', 'u32 g_rel_sec[16][16];']
    tables_arr = ['0'] * 16
    sizes_arr = ['0'] * 16
    total_funcs = 0
    total_unk = 0
    for p in rels:
        rel = parse_rel(p)
        rr = RelRecompiler(rel, dol_funcs)
        m = rr.mid
        total_funcs += len(rr.funcs)
        total_unk += sum(len(v) for v in rr.unknown.values())
        bodies = ['#include "funcs.h"', '#include "rel_table.h"']
        for f in rr.funcs:
            hdr.append(f'void rel{m}_f_{f:x}(Cpu *restrict c);')
            bodies.append(rr.func(f))
        open(os.path.join(out_dir, f'rel_{m:02d}.c'), 'w').write('\n'.join(bodies) + '\n')
        ent = ', '.join(f'[0x{f>>2:x}]=rel{m}_f_{f:x}' for f in rr.funcs)
        tbl_inc.append(f'static const RelFn rel{m}_table[{rr.text_sz >> 2}] = {{ {ent} }};')
        tables_arr[m] = f'rel{m}_table'
        sizes_arr[m] = f'0x{rr.text_sz:x}u'
        if rr.unknown:
            print(f'  {os.path.basename(p)} (id={m}): {len(rr.funcs)} funcs, {len(rr.unknown)} unknown')
    tbl_inc.append('const RelFn *const g_rel_tables[16] = { ' + ', '.join(tables_arr) + ' };')
    tbl_inc.append('const u32 g_rel_text_size[16] = { ' + ', '.join(sizes_arr) + ' };')
    open(os.path.join(out_dir, 'rel_table.h'), 'w').write('\n'.join(hdr) + '\n')
    open(os.path.join(out_dir, 'rel_table.c'), 'w').write('\n'.join(tbl_inc) + '\n')
    print(f'REL: {len(rels)} modules, {total_funcs} functions, {total_unk} unknown instructions')

if __name__ == '__main__':
    main()
