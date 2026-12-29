"""Disassemble guest functions into short readable lines. Usage: dis.py ELF ADDR [COUNT]"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from recomp import *
def dis(im, f, n=None, ends=None):
    e = im.end(f)
    if n: e = f + 4*n
    refs = {}
    for pc, v, k in im.refs(max(x for x in im.funcs if x <= f)): refs.setdefault(pc, (v, k))
    ws = dict(im.words())
    for pc in range(f, e, 4):
        w = ws[pc]; t = Recompiler.target(pc, w); op = w >> 26
        if t is not None:
            s = ('call' if w & 1 else 'goto') + f' {t:x}' + (' if %s' % (cond(w>>21&31, w>>16&31),) if op == 16 else '')
        elif w == 0x4e800020: s = 'return'
        elif op == 19 and (w>>1&0x3ff) in (16,528): s = f'branch {"lr" if (w>>1&0x3ff)==16 else "ctr"} link={w&1} {cond(w>>21&31,w>>16&31)}'
        elif op == 19 and (w>>1&0x3ff) == 50: s = 'rfi'
        elif op == 17: s = 'sc'
        else:
            try: s = plain(w, pc)
            except Unknown as u: s = f'?? {u}'
        x = ''
        if pc in refs and refs[pc][1] != 'call':
            v = refs[pc][0]; c = im.cstr(v); x = f'   ; {v:08x} {c[:60]!r}' if c else f'   ; {v:08x}'
        print(f'{pc:08x} {w:08x} {s}{x}')
if __name__ == '__main__':
    im = Image(sys.argv[1]); dis(im, int(sys.argv[2], 16), int(sys.argv[3]) if len(sys.argv) > 3 else None)
