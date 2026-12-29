"""Print dump words as float and hex. Arguments: DUMP ADDR COUNT [ADDR COUNT ...]"""
import sys, struct
d = open(sys.argv[1], 'rb').read()
for a, n in zip(sys.argv[2::2], sys.argv[3::2]):
    a = int(a, 16)
    for i in range(0, int(n), 4):
        w = [d[a - 0x80000000 + 4 * (i + j):][:4] for j in range(4)]
        print(f'{a + 4 * i:08x}', ' '.join(f'{struct.unpack(">f", x)[0]:12.5g}' for x in w), ' ', ' '.join(x.hex() for x in w))
    print()
