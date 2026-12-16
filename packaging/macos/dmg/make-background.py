#!/usr/bin/env python3
"""Draws the macOS DMG window background (build 1077).

Writes background.png (600x460) and background@2x.png (1200x920) next to this
script. The positions match the create-dmg call in
.github/workflows/macos-app.yml: AetherSDR.app at (150, 140), the Applications
link at (450, 140), "Install AetherSDR.command" at (180, 350) and
"READ ME FIRST.txt" at (420, 350), 100 px icons. A light background, because
Finder draws the icon labels in dark text.

Usage: python3 make-background.py [font.ttf] [bold-font.ttf]
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFont

W, H = 600, 460
HERE = os.path.dirname(os.path.abspath(__file__))
FONT = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
BOLD = sys.argv[2] if len(sys.argv) > 2 else "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"

TEXT = (43, 47, 54)
HINT = (96, 104, 116)
ACCENT = (30, 120, 210)
LINE = (214, 219, 226)


def draw(scale):
    s = lambda v: int(round(v * scale))
    img = Image.new("RGB", (s(W), s(H)), (246, 247, 249))
    d = ImageDraw.Draw(img)
    # a soft band behind the drag row
    d.rounded_rectangle([s(40), s(62), s(W - 40), s(222)], radius=s(14), fill=(236, 241, 248))

    title = ImageFont.truetype(BOLD, s(17))
    body = ImageFont.truetype(FONT, s(13))
    small = ImageFont.truetype(FONT, s(11.5))

    def centered(y, text, font, fill):
        w = d.textlength(text, font=font)
        d.text(((s(W) - w) / 2, s(y)), text, font=font, fill=fill)

    centered(24, "Drag AetherSDR to Applications", title, TEXT)

    # arrow between the app (150, 140) and Applications (450, 140)
    y = s(140)
    x0, x1 = s(222), s(372)
    d.line([x0, y, x1, y], fill=ACCENT, width=s(7))
    d.polygon([(x1 + s(18), y), (x1 - s(4), y - s(15)), (x1 - s(4), y + s(15))], fill=ACCENT)

    d.line([s(60), s(238), s(W - 60), s(238)], fill=LINE, width=max(1, s(1)))
    centered(248, "Or double-click Install AetherSDR: it copies the app to Applications", body, HINT)
    centered(266, "and lets macOS open it. First time? See READ ME FIRST.", body, HINT)
    centered(H - 24, "Apple silicon (M1 ... M5), macOS 14.4 or newer", small, HINT)
    return img


draw(1).save(os.path.join(HERE, "background.png"))
draw(2).save(os.path.join(HERE, "background@2x.png"))
print("written: background.png, background@2x.png")
