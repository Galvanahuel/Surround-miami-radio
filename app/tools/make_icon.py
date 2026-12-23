"""Genera app/homebrew/SurroundTest/sce_sys/icon0.png (512x512, RGBA).

Los homebrew de websrv usan icon0.png de tamanos variados (256 a 640 px); el
sample install_app del SDK usa 512x512, que es lo que se genera aca.
Uso: python tools/make_icon.py   (requiere Pillow)
"""
import math
import os

from PIL import Image, ImageDraw, ImageFont

S = 512
OUT = os.path.join(os.path.dirname(__file__), "..", "homebrew", "SurroundTest", "sce_sys", "icon0.png")

img = Image.new("RGBA", (S, S), (16, 20, 24, 255))
d = ImageDraw.Draw(img)

# fondo con degradado radial suave
for r in range(S // 2, 0, -4):
    t = r / (S / 2)
    c = (int(16 + 20 * (1 - t)), int(30 + 40 * (1 - t)), int(44 + 60 * (1 - t)), 255)
    d.ellipse([S / 2 - r, S / 2 - r + 20, S / 2 + r, S / 2 + r + 20], fill=c)

cx, cy = S / 2, S / 2 + 20
# oyente
d.ellipse([cx - 26, cy - 26, cx + 26, cy + 26], fill=(230, 230, 230, 255))
# 7 parlantes alrededor (posiciones ITU aproximadas) + subwoofer
angles = [-30, 30, 0, -90, 90, -150, 150]
for a in angles:
    rad = math.radians(a - 90)
    x, y = cx + 170 * math.cos(rad), cy + 170 * math.sin(rad)
    d.rounded_rectangle([x - 26, y - 26, x + 26, y + 26], radius=10, fill=(79, 195, 247, 255))
    d.ellipse([x - 12, y - 12, x + 12, y + 12], fill=(16, 20, 24, 255))
d.rounded_rectangle([cx - 28, cy + 122, cx + 28, cy + 178], radius=8, fill=(255, 202, 40, 255))
# ondas
for r in (60, 90):
    d.arc([cx - r, cy - r, cx + r, cy + r], 0, 360, fill=(79, 195, 247, 160), width=4)

try:
    font = ImageFont.truetype("arialbd.ttf", 54)
except OSError:
    font = ImageFont.load_default()
title = "SURROUND"
w = d.textlength(title, font=font)
d.text(((S - w) / 2, 22), title, font=font, fill=(255, 255, 255, 255))

img.save(OUT)
print("icono escrito en", os.path.abspath(OUT))
