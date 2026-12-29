"""Join screenshots into one contact sheet: sheet.py OUT.png WIDTH_EACH COLUMNS FILE..."""
import sys
from PIL import Image
out, w, cols, files = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4:]
ims = [Image.open(f).convert("RGB") for f in files]
h = w * 3 // 4
sheet = Image.new("RGB", (w * cols, h * ((len(ims) + cols - 1) // cols)))
for i, im in enumerate(ims):
    sheet.paste(im.resize((w, h)), (i % cols * w, i // cols * h))
sheet.save(out)
