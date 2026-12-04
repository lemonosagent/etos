#!/usr/bin/env python3
"""Render Orbit Hop's original isometric sprites and watch-font captions with Pillow."""
from pathlib import Path
from struct import pack, unpack_from

from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
RES = ROOT / "apps/jump/res"
FONTS = ROOT / "firmware/littlefs/system/fonts"
SCALE = 3
PLATFORM_CANVAS = (186, 124)
PLATFORM_ANCHOR = (108, 34)
PLATFORM_WIDTHS = {"wide": 128, "mid": 112, "small": 94}
PLATFORM_HALF_DEPTH_RATIO = 0.255


def canvas(width, height):
    return Image.new("RGBA", (width * SCALE, height * SCALE))


def points(vertices):
    return [(round(x * SCALE), round(y * SCALE)) for x, y in vertices]


def polygon(draw, vertices, color):
    draw.polygon(points(vertices), fill=color)


def stroke(draw, vertices, color, width=1):
    draw.line(points(vertices), fill=color, width=round(width * SCALE), joint="curve")


def ellipse(draw, bounds, color):
    draw.ellipse(points((bounds[:2], bounds[2:])), fill=color)


def render_size(image):
    return image.resize((image.width // SCALE, image.height // SCALE), Image.Resampling.LANCZOS)


def save_lvgl(image, name):
    width, height = image.size
    header = pack("<BBHHHHH", 0x19, 0x10, 0, width, height, width * 4, 0)
    (RES / name).write_bytes(header + image.tobytes("raw", "BGRA"))


def platform(width, target):
    """Draw the playable diamond around the same anchor for every platform."""
    art = canvas(*PLATFORM_CANVAS)
    cx, cy = PLATFORM_ANCHOR
    half_width = width / 2
    half_depth = width * PLATFORM_HALF_DEPTH_RATIO
    left, back, right, front = (
        (cx - half_width, cy), (cx, cy - half_depth),
        (cx + half_width, cy), (cx, cy + half_depth),
    )

    shadow = canvas(*PLATFORM_CANVAS)
    polygon(ImageDraw.Draw(shadow), [(x - 30, y + 46) for x, y in (left, back, right, front)], "#395B5365")
    art.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(2.8 * SCALE)))
    draw = ImageDraw.Draw(art)
    top, rim, near, far, inset = (
        ("#B6A8D9", "#D2C8ED", "#8373AA", "#625385", "#8575B0") if target else
        ("#77A88D", "#A3C6AE", "#508674", "#3A6B5A", "#638F79")
    )

    def side(a, b, begin, end, color):
        polygon(draw, [(a[0], a[1] + begin), (b[0], b[1] + begin),
                       (b[0], b[1] + end), (a[0], a[1] + end)], color)

    side(left, front, 0, 35, near)
    side(front, right, 0, 35, far)
    side(left, front, 15, 26, "#E2EAE0")
    side(front, right, 15, 26, "#BAC9C3")
    polygon(draw, [left, back, right, front], top)
    stroke(draw, [left, back, right], rim, 1.3)
    stroke(draw, [left, front, right], near, 1.2)

    deck = [(cx + (x - cx) * 0.79, cy + (y - cy) * 0.79) for x, y in (left, back, right, front)]
    stroke(draw, deck + [deck[0]], inset, 1.05)
    if target:
        polygon(draw, [(cx, cy - 7), (cx + 12, cy), (cx, cy + 7), (cx - 12, cy)], "#9583C6")
        polygon(draw, [(cx, cy - 4), (cx + 7, cy), (cx, cy + 4), (cx - 7, cy)], "#F3EDF9")
    return render_size(art)


def hopper():
    art = canvas(46, 64)
    draw = ImageDraw.Draw(art)
    # The base ellipse matches the landing footprint used by app.lua.
    ellipse(draw, (7, 51, 39, 63), "#34415D")
    polygon(draw, [(14, 34), (32, 34), (39, 57), (29, 62), (14, 61), (7, 57)], "#34415D")
    polygon(draw, [(15, 34), (23, 34), (24, 61), (13, 60), (9, 57)], "#505E7D")
    ellipse(draw, (13, 29, 33, 41), "#536282")
    ellipse(draw, (15, 30, 29, 37), "#697B9B")
    ellipse(draw, (10, 1, 36, 24), "#3E4C6D")
    ellipse(draw, (11, 1, 33, 21), "#637397")
    ellipse(draw, (14, 3, 29, 16), "#7789AB")
    ellipse(draw, (16, 5, 23, 9), "#A8B7CD")
    return render_size(art)


def shadow():
    art = canvas(40, 15)
    ellipse(ImageDraw.Draw(art), (3, 3, 37, 12), "#243F3C55")
    return render_size(art.filter(ImageFilter.GaussianBlur(1.2 * SCALE)))


def caption(text, color):
    font = (FONTS / "watch_zh_20.wfnt").read_bytes()
    magic, _, height, descent, depth, _, count = unpack_from("<4sHHhBBI", font)
    assert magic == b"WFNT" and depth == 2
    entries = (unpack_from("<IIHBBBbbB", font, 16 + i * 16) for i in range(count))
    glyphs = {entry[0]: entry for entry in entries}
    letters = [glyphs[ord(char)] if char != " " else None for char in text]
    width = sum(glyph[3] if glyph else 7 for glyph in letters)
    image = Image.new("RGBA", (width, height))
    x = 0
    for glyph in letters:
        if glyph is None:
            x += 7
            continue
        _, offset, _, advance, glyph_width, glyph_height, left, bottom, _ = glyph
        top = height - descent - glyph_height - bottom
        for row in range(glyph_height):
            for col in range(glyph_width):
                bit = row * glyph_width + col
                alpha = ((font[offset + bit // 4] >> (6 - (bit % 4) * 2)) & 3) * 85
                image.putpixel((x + left + col, top + row), (*color, alpha))
        x += advance
    return image


def main():
    (RES / "art").mkdir(exist_ok=True)
    (RES / "zh").mkdir(exist_ok=True)
    for size, width in PLATFORM_WIDTHS.items():
        save_lvgl(platform(width, False), f"art/deck_{size}.bin")
        save_lvgl(platform(width, True), f"art/target_{size}.bin")
    player = hopper()
    save_lvgl(player, "art/hopper.bin")
    save_lvgl(shadow(), "art/shadow.bin")
    for name, text, color in (
        ("best", "最高", (64, 100, 86)),
        ("ready", "按住蓄力  松手跳", (60, 94, 81)),
        ("charging", "松手起跳", (52, 111, 87)),
        ("retry", "轻点重来", (60, 94, 81)),
        ("short", "跳短了", (131, 70, 65)),
        ("far", "跳远了", (131, 70, 65)),
    ):
        save_lvgl(caption(text, color), f"zh/{name}.bin")

    icon = Image.new("RGBA", (64, 64))
    icon.alpha_composite(player, (9, 0))
    icon.save(RES / "launcher.png", optimize=True)


if __name__ == "__main__":
    main()
