"""Extract the filesystem of a GameCube disc image (.iso, .gcm or .rvz). Usage: extract.py IMAGE OUTDIR"""
import ctypes, ctypes.util, hashlib, struct, sys, os, json
z = ctypes.CDLL(ctypes.util.find_library("zstd") or "/opt/homebrew/lib/libzstd.dylib")
z.ZSTD_decompress.restype = ctypes.c_size_t
z.ZSTD_decompress.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
z.ZSTD_isError.argtypes = [ctypes.c_size_t]
z.ZSTD_isError.restype = ctypes.c_uint

def unzstd(data, cap):
    buf = ctypes.create_string_buffer(cap)
    n = z.ZSTD_decompress(buf, cap, data, len(data))
    if z.ZSTD_isError(n):
        raise ValueError("zstd error")
    return buf.raw[:n]

class Iso:
    junk = []

    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(0x440)
        assert h[0x1c:0x20] == b"\xc2\x33\x9f\x3d", "not a GameCube disc image"
        self.head = h[:0x80]
        self.iso_size, self.chunk = os.path.getsize(path), 0

    def read(self, off, size):
        self.f.seek(off)
        b = self.f.read(size)
        assert len(b) == size, "disc image is truncated"
        return b

class Rvz:
    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(0x48)
        assert h[:4] == b"RVZ\x01", h[:4]
        h2size, = struct.unpack(">I", h[12:16])
        self.iso_size, = struct.unpack(">Q", h[0x24:0x2c])
        h2 = self.f.read(h2size)
        self.disc_type, self.comp, _, self.chunk = struct.unpack(">IIiI", h2[:16])
        assert self.disc_type == 1 and self.comp == 5, (self.disc_type, self.comp)
        self.head = h2[16:144]
        p = 144 + 4 + 4 + 8 + 20
        n_raw, raw_off, raw_size, n_grp, grp_off, grp_size = struct.unpack(">IQIIQI", h2[p:p+32])
        raw = self.table(raw_off, raw_size, n_raw * 24)
        self.raws = [struct.unpack(">QQII", raw[i*24:i*24+24]) for i in range(n_raw)]
        grp = self.table(grp_off, grp_size, n_grp * 12)
        self.groups = [struct.unpack(">III", grp[i*12:i*12+12]) for i in range(n_grp)]
        self.junk = []
        self.cache = {}

    def table(self, off, size, cap):
        self.f.seek(off)
        return unzstd(self.f.read(size), cap)

    def group(self, idx, base, size):
        if idx in self.cache:
            return self.cache[idx]
        off4, dsize, packed = self.groups[idx]
        n = dsize & 0x7fffffff
        if n == 0:
            out = bytes(size)
        else:
            self.f.seek(off4 * 4)
            d = self.f.read(n)
            if dsize >> 31:
                d = unzstd(d, max(packed, self.chunk) + 4096)
            if packed:
                o, p = bytearray(), 0
                while p < packed and len(o) < size:
                    s, = struct.unpack(">I", d[p:p+4]); p += 4
                    if s >> 31:
                        s &= 0x7fffffff
                        self.junk.append((base + len(o), s))
                        o += bytes(s); p += 68
                    else:
                        o += d[p:p+s]; p += s
                d = bytes(o)
            out = d[:size].ljust(size, b"\0")
        if len(self.cache) > 64:
            self.cache.clear()
        self.cache[idx] = out
        return out

    def read(self, off, size):
        out = bytearray()
        while size:
            if off < 0x80:
                b = self.head[off:off+size]
            else:
                for ro, rs, gi, gn in self.raws:
                    start = ro & ~0x7fff
                    if start <= off < ro + rs:
                        break
                else:
                    raise ValueError(hex(off))
                g = (off - start) // self.chunk
                gb = start + g * self.chunk
                d = self.group(gi + g, gb, min(self.chunk, ro + rs - gb))
                b = d[off-gb:off-gb+size]
            out += b; off += len(b); size -= len(b)
        return bytes(out)

def main(img, out):
    r = Rvz(img) if open(img, "rb").read(4) == b"RVZ\x01" else Iso(img)
    print("game id", r.head[:6].decode(), "revision", r.head[7])
    boot = r.read(0, 0x440)
    dol_off, fst_off, fst_size = struct.unpack(">III", boot[0x420:0x42c])
    os.makedirs(out + "/sys", exist_ok=True)
    dh = r.read(dol_off, 0x100)
    o = struct.unpack(">18I", dh[:72]); s = struct.unpack(">18I", dh[0x90:0x90+72])
    dol = r.read(dol_off, max(a + b for a, b in zip(o, s)))
    al = struct.unpack(">I", r.read(0x2440 + 0x14, 4))[0] + struct.unpack(">I", r.read(0x2440 + 0x18, 4))[0]
    fst = r.read(fst_off, fst_size)
    for n, d in (("boot.bin", boot), ("bi2.bin", r.read(0x440, 0x2000)), ("apploader.img", r.read(0x2440, al + 0x20)), ("main.dol", dol), ("fst.bin", fst)):
        open(f"{out}/sys/{n}", "wb").write(d)
    print("main.dol sha1", hashlib.sha1(dol).hexdigest())
    cnt, = struct.unpack(">I", fst[8:12])
    names = fst[cnt*12:]
    stack, files = [(cnt, "")], []
    root = os.path.realpath(out + "/files")
    for i in range(1, cnt):
        while i >= stack[-1][0]:
            stack.pop()
        a, b, c = struct.unpack(">III", fst[i*12:i*12+12])
        nm = names[a & 0xffffff:].split(b"\0", 1)[0].decode("shift-jis")
        path = stack[-1][1] + "/" + nm
        full = os.path.realpath(root + path)
        assert full.startswith(root + os.sep), path
        if a >> 24:
            stack.append((c, path)); os.makedirs(full, exist_ok=True)
        else:
            files.append((path, b, c))
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, "wb") as f:
                p = 0
                while p < c:
                    n = min(4 << 20, c - p); f.write(r.read(b + p, n)); p += n
    print(len(files), "files", sum(f[2] for f in files), "bytes")
    if any(b < j + n and j < b + c for _, b, c in files for j, n in r.junk):
        print("note: some files contain disc filler that is written as zeros. This is expected.")
    json.dump(files, open(out + "/sys/files.json", "w"))

main(*sys.argv[1:])
