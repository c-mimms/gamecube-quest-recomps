"""Load a big-endian PowerPC ELF or DOL and discover functions and global references."""
import struct, bisect, collections
from elfinfo import load

def sx(v, b):
    return v - (1 << b) if v >> (b - 1) & 1 else v

def load_dol(path):
    d = open(path, 'rb').read()
    offs = struct.unpack('>18I', d[:0x48])
    addrs = struct.unpack('>18I', d[0x48:0x90])
    sizes = struct.unpack('>18I', d[0x90:0xd8])
    _, _, entry = struct.unpack('>3I', d[0xd8:0xe4])
    data, text = {}, []
    for i in range(18):
        if not sizes[i]: continue
        name = f'.text{i}' if i < 7 else f'.data{i-7}'
        chunk = d[offs[i]:offs[i]+sizes[i]]
        data[name] = (addrs[i], chunk)
        if i < 7:
            text.append((addrs[i], struct.unpack('>%dI' % (len(chunk)//4), chunk[:len(chunk)//4*4])))
    return entry, data, text

class Image:
    def __init__(self, path):
        if path.lower().endswith('.dol'):
            self.entry, self.data, self.text = load_dol(path)
            self.secs = {k: (v[0], len(v[1]), 1) for k, v in self.data.items()}
        else:
            d, secs, _ = load(path)
            self.entry, = struct.unpack('>I', d[24:28])
            self.secs = {s[0]: (s[3], s[5], s[1]) for s in secs if s[3]}
            self.data = {}
            for s in secs:
                if s[3] and s[1] == 1:
                    self.data[s[0]] = (s[3], d[s[4]:s[4]+s[5]])
            self.text = []
            for n in ('.init', '.text'):
                a, b = self.data[n]
                self.text.append((a, struct.unpack('>%dI' % (len(b)//4), b[:len(b)//4*4])))
        self.find_sda()
        self.find_functions()

    def word(self, a):
        b = self.bytes(a, 4)
        return struct.unpack('>I', b)[0] if b and len(b) == 4 else None

    def bytes(self, a, n):
        for base, b in self.data.values():
            if base <= a < base + len(b):
                return b[a-base:a-base+n]

    def is_code(self, a):
        return any(b <= a < b + 4*len(w) for b, w in self.text) and a % 4 == 0

    def cstr(self, a, cap=200):
        b = self.bytes(a, cap)
        if not b: return None
        s = b.split(b'\0', 1)[0]
        return s.decode('latin1') if len(s) >= 3 and all(32 <= c < 127 or c in (9, 10, 13) for c in s) else None

    def words(self):
        for b, w in self.text:
            for i, x in enumerate(w):
                yield b + 4*i, x

    def find_sda(self):
        """r13 and r2 are set once by lis/addi or lis/ori in startup code."""
        hi = {}
        self.r = {}
        for a, w in self.words():
            op, d, s, imm = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xffff
            if op == 15 and s == 0: hi[d] = imm << 16
            elif op == 24 and d == s and s in (2, 13) and s in hi: self.r.setdefault(s, hi[s] | imm)
            elif op == 14 and d == s and s in (2, 13) and s in hi: self.r.setdefault(s, (hi[s] + sx(imm, 16)) & 0xffffffff)
            if len(self.r) == 2: break

    def find_functions(self):
        starts = {self.entry, self.text[1][0]}
        for a, w in self.words():
            if w >> 26 == 18 and w & 1:
                t = (a if not w & 2 else 0) + sx(w & 0x3fffffc, 26)
                if self.is_code(t): starts.add(t)
        self.called = set(starts)
        for base, b in self.data.values():
            if base in (x[0] for x in self.text): continue
            for i in range(0, len(b)//4*4, 4):
                v, = struct.unpack_from('>I', b, i)
                if self.is_code(v): self._ptr(starts, v)
        for base, w in self.text:
            prev_end = True
            for i, x in enumerate(w):
                if x == 0 or x == 0x60000000: continue
                if prev_end and (x >> 16 == 0x9421 or x == 0x7c0802a6): starts.add(base + 4*i)
                prev_end = x in (0x4e800020, 0x4c000064)
        self.funcs = sorted(starts)
        for f in self.funcs:
            for _, v, k in self.refs(f):
                if k != 'call' and self.is_code(v): self._ptr(starts, v)
        self.funcs = sorted(starts)

    def _ptr(self, starts, v):
        for base, w in self.text:
            i = (v - base) // 4
            if 0 <= i < len(w):
                p = i - 1
                while p >= 0 and w[p] in (0, 0x60000000): p -= 1
                if p < 0 or w[p] in (0x4e800020, 0x4c000064) or w[p] >> 26 == 18 and not w[p] & 1: starts.add(v)

    def end(self, f):
        i = bisect.bisect_right(self.funcs, f)
        for b, w in self.text:
            if b <= f < b + 4*len(w):
                lim = b + 4*len(w)
        return min(self.funcs[i], lim) if i < len(self.funcs) else lim

    def func_words(self, f):
        for b, w in self.text:
            if b <= f < b + 4*len(w):
                return w[(f-b)//4:(self.end(f)-b)//4]

    def refs(self, f):
        """Yield (pc, address, kind) for calls and data addresses a function forms."""
        reg = {2: self.r.get(2), 13: self.r.get(13)}
        for i, w in enumerate(self.func_words(f)):
            pc = f + 4*i
            op, d, s, imm = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xffff
            if op == 18 and w & 1:
                yield pc, (0 if w & 2 else pc) + sx(w & 0x3fffffc, 26), 'call'
                for r in range(3, 13): reg.pop(r, None)
                reg.pop(0, None); continue
            if op == 15 and s == 0: reg[d] = imm << 16; continue
            if op in (12, 13, 14) and s and reg.get(s) is not None:
                v = (reg[s] + sx(imm, 16)) & 0xffffffff
                yield pc, v, 'addr'
                if d not in (2, 13): reg[d] = v
                continue
            if 32 <= op <= 55 and reg.get(s) is not None and s:
                yield pc, (reg[s] + sx(imm, 16)) & 0xffffffff, 'store' if op in (36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55) else 'load'
            if op in (7, 8, 12, 13, 14, 15) or 32 <= op <= 35 or 40 <= op <= 43:
                if d not in (2, 13): reg.pop(d, None)
            elif op in (20, 21, 23, 24, 25, 26, 27, 28, 29, 31) and s not in (2, 13): 
                reg.pop(s, None)
                if op == 31: reg.pop(d, None)
