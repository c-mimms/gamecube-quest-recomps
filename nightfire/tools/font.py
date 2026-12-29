"""Write a C header with a small text atlas made from Pillow's built-in font (Aileron, public domain). Usage: font.py OUT"""
import sys
from PIL import Image, ImageDraw, ImageFont
W, CELL = 1024, 56
font = ImageFont.load_default(40)
im = Image.new('L', (W, 512)); d = ImageDraw.Draw(im)
glyphs, x, y = [], 2, 0
for ch in map(chr, range(32, 127)):
    w = d.textlength(ch, font)
    if x + w + 6 > W: x, y = 2, y + CELL
    d.text((x + 2, y + 2), ch, 255, font)
    glyphs.append((x, y, round(w) + 4, round(w * 64))); x += round(w) + 8
im = im.crop((0, 0, W, y + CELL))
with open(sys.argv[1], 'w') as f:
    f.write(f'#define FONT_W {W}\n#define FONT_H {im.height}\n#define FONT_CELL {CELL}\n#define FONT_SIZE 40\n')
    f.write('static const unsigned short font_glyph[95][4] = {' + ','.join('{%d,%d,%d,%d}' % g for g in glyphs) + '};\n')
    f.write('static const unsigned char font_bits[] = {' + ','.join(map(str, im.tobytes())) + '};\n')
