"""Render Prechii's icon and wordmark into the files the Lichii build already references."""
import base64, io, sys
import resvg_py
from PIL import Image

repo = sys.argv[1]

def render(svg, w, h):
    data = resvg_py.svg_to_bytes(svg_string=svg, width=w, height=h)
    if isinstance(data, str):
        data = base64.b64decode(data)
    return Image.open(io.BytesIO(bytes(data))).convert("RGBA")

icon_svg = open(f"{repo}/dist/branding/prechii_icon.svg", encoding="utf-8").read()
render(icon_svg, 256, 256).save(f"{repo}/dist/lichii.png")
render(icon_svg, 1024, 1024).save(f"{repo}/dist/branding/prechii_icon.png")
sizes = [16, 24, 32, 48, 64, 128, 256]
big = render(icon_svg, 256, 256)
big.save(f"{repo}/dist/lichii.ico", format="ICO", sizes=[(s, s) for s in sizes],
         append_images=[render(icon_svg, s, s) for s in sizes[:-1]])

word_svg = open(f"{repo}/dist/branding/prechii_wordmark.svg", encoding="utf-8").read()
hi = render(word_svg, 1800, 768)
hi = hi.crop(hi.getbbox())
for name, (w, h) in {"lichii_wordmark.png": (113, 48), "lichii_wordmark@2x.png": (225, 96)}.items():
    fit = hi.copy()
    fit.thumbnail((w, h), Image.LANCZOS)
    canvas = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    canvas.paste(fit, ((w - fit.width) // 2, (h - fit.height) // 2), fit)
    canvas.save(f"{repo}/dist/{name}")
print("ok")
