from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter, ImageFont
import math

ROOT = Path(__file__).resolve().parents[1]
ASSET_DIR = ROOT / "assets"
ASSET_DIR.mkdir(exist_ok=True)

SIZE = 1024
INSET = 42
RADIUS = 220
TOP = (54, 132, 84)
BOTTOM = (20, 70, 46)
WHITE = (255, 255, 255, 255)
FONT_PATH = Path(r"C:\Windows\Fonts\msyhbd.ttc")


def lerp(a, b, t):
    return tuple(round(a[i] * (1.0 - t) + b[i] * t) for i in range(3))


def rounded_mask(size, inset, radius):
    mask = Image.new("L", (size, size), 0)
    draw = ImageDraw.Draw(mask)
    draw.rounded_rectangle((inset, inset, size - inset - 1, size - inset - 1),
                           radius=radius, fill=255)
    return mask


def make_icon_png(path):
    canvas = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    mask = rounded_mask(SIZE, INSET, RADIUS)

    gradient = Image.new("RGBA", (SIZE, SIZE))
    pixels = gradient.load()
    range_px = SIZE - INSET * 2
    for y in range(SIZE):
        for x in range(SIZE):
            nx = max(0.0, min(1.0, (x - INSET) / range_px))
            ny = max(0.0, min(1.0, (y - INSET) / range_px))
            t = max(0.0, min(1.0, nx * 0.58 + ny * 0.42))
            base = lerp(TOP, BOTTOM, t)
            pixels[x, y] = (*base, 255)

    glow = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    glow_draw = ImageDraw.Draw(glow)
    glow_draw.ellipse((-230, -330, 1040, 690), fill=(255, 255, 255, 26))
    glow = glow.filter(ImageFilter.GaussianBlur(95))
    gradient.alpha_composite(glow)

    canvas.paste(gradient, (0, 0), mask)

    draw = ImageDraw.Draw(canvas)
    draw.rounded_rectangle((INSET + 4, INSET + 4, SIZE - INSET - 5, SIZE - INSET - 5),
                           radius=RADIUS - 3, outline=(255, 255, 255, 56), width=5)

    font = ImageFont.truetype(str(FONT_PATH), 610, index=0)
    bbox = draw.textbbox((0, 0), "拼", font=font, stroke_width=4)
    text_w = bbox[2] - bbox[0]
    text_h = bbox[3] - bbox[1]
    x = (SIZE - text_w) / 2 - bbox[0]
    y = (SIZE - text_h) / 2 - bbox[1] - 12
    draw.text((x, y), "拼", font=font, fill=WHITE, stroke_width=4,
              stroke_fill=(255, 255, 255, 255))

    canvas.save(path, "PNG", optimize=True)
    return canvas


def main():
    png_path = ASSET_DIR / "PinyinIME.png"
    ico_path = ASSET_DIR / "PinyinIME.ico"
    image = make_icon_png(png_path)
    image.save(ico_path, format="ICO", sizes=[
        (16, 16), (20, 20), (24, 24), (32, 32), (40, 40),
        (48, 48), (64, 64), (128, 128), (256, 256)
    ])
    print(png_path)
    print(ico_path)


if __name__ == "__main__":
    main()
