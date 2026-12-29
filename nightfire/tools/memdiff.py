"""Find floats that follow a control. Arguments: directories of dumps from NF_DUMP: still right left up down right_twice."""
import sys, math
import numpy as np
load = lambda d, f: np.fromfile(f'{d}/m{f}.bin', dtype='>f4').astype('f8')
still, right, left, up, down, right2 = sys.argv[1:7]
np.seterr(all='ignore')
a0, a1, a2 = load(still, 620), load(still, 640), load(still, 700)
r, l, u, d, r2 = (load(x, 700) for x in (right, left, up, down, right2))
sane = np.isfinite(a2) & (np.abs(a2) < 1000)
calm = sane & (np.abs(a0 - a2) < 1e-4) & (np.abs(a1 - a2) < 1e-4)
def show(name, p, q, extra, unaffected):
    x, y = p - a2, q - a2
    ok = calm & (x * y < 0) & (np.abs(x + y) < 0.15 * np.abs(x - y)) & (np.abs(x) > 1e-3) & (np.abs(x) < 400) & (np.abs(unaffected - a2) < 1e-4)
    if extra is not None: ok &= np.abs(extra - a2) > 1.3 * np.abs(x)
    at = np.nonzero(ok)[0]
    print(name, len(at))
    for i in at[:60]: print(f'  {0x80000000 + 4 * i:08x} still {a2[i]:.5f} first {p[i]:.5f} second {q[i]:.5f}', '' if extra is None else f'twice {extra[i]:.5f}')
show('yaw', r, l, r2, u)
show('pitch', u, d, None, r)
