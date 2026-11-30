"""The built-in borders: pictures behind the game's 4:3 picture, in the look of the menus (src/mvc2_ui.c) and Setup
(build_installer.py), after the game's manual and Prima's strategy guide. 1920x1080: at 16:9 the outer 240 pixels on each
side show beside the game; a wider screen shows more of the middle, a taller one crops the top and bottom.

    python scripts/borders_art.py <folder>      writes the borders and README.txt there

build_installer.py writes them to installer/borders (git-ignored); Setup installs that folder as <game>\\borders and the
ZIP carries it too. Players add their own pictures to the same folder."""
import math
import sys
from pathlib import Path

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_installer import (BG_MID, PANELS, RED, TEXT, WHITE, YELLOW, comic_text, font, halftone, mix,  # noqa: E402
                             page_art)

W, H = 1920, 1080
SIDE = 240                          # what 16:9 shows on each side
ROOT = Path(__file__).resolve().parent.parent

# file name -> what it is; the order is the menus' order
BORDERS = {
    'Cover Panels.png': "the front cover's colour panels and the VS badge",
    'Back Cover Rings.png': "the back cover's purple rings",
    'Strategy Guide.png': "the strategy guide's navy pages, striped bars and type",
    'Hyper Combo.png': 'a comic-book burst of hyper-combo light',
    'Arcade Night.png': 'a dark arcade cabinet with neon edges',
}
DEFAULT = 'Cover Panels.png'

README = """BORDERS
=======

Pictures shown beside the game when your screen is wider than the game's 4:3 picture (a 16:9 TV or monitor in
fullscreen, or a wide window). Choose one in the game's F1 menu (Border), in config.exe (Video), or in RecompLauncher.

Add your own: put a PNG, JPG or BMP in this folder and it appears in the list next time you open the menu.

  - Make it 1920x1080 (16:9). It is scaled to cover the screen and centred.
  - The game covers the middle 1440x1080, so put the art in the left and right 240 pixels.
    On an ultrawide screen more of the middle shows, so fill the whole picture.
  - Transparent parts of a PNG show as black.

The built-in borders are put back when the game is updated; your own pictures are left alone. To change a built-in one,
save it under a new name.
"""


def badge(size):
    icon = Image.open(ROOT / 'resources' / 'mvc2.png').convert('RGBA')
    return icon.resize((size, size), Image.LANCZOS)


def vertical_title(text, height, fill=YELLOW):
    """The name set sideways in outlined comic type, as a transparent picture."""
    f = font(int(height * 0.09), impact=True)
    probe = ImageDraw.Draw(Image.new('RGBA', (10, 10)))
    box = probe.textbbox((0, 0), text, font=f, stroke_width=6)
    img = Image.new('RGBA', (box[2] + 30, box[3] + 30), (0, 0, 0, 0))
    comic_text(ImageDraw.Draw(img), (12, 8), text, f, fill, 6)
    return img.rotate(90, expand=True)


def paste_center(base, img, cx, cy):
    base.paste(img, (int(cx - img.width / 2), int(cy - img.height / 2)), img)


def side_plates(img, title='MARVEL VS. CAPCOM 2'):
    """The VS badge on the left strip, the name sideways on the right one."""
    paste_center(img, badge(190), SIDE / 2, H / 2)
    paste_center(img, vertical_title(title, H), W - SIDE / 2, H / 2)


def cover_panels():
    img = Image.new('RGB', (W, H), BG_MID)
    slant = 520
    for i, color in enumerate(PANELS * 2):
        x0 = -slant + (W + slant * 2) * i // 10
        x1 = -slant + (W + slant * 2) * (i + 1) // 10
        band = Image.new('RGB', (W, H), color)
        halftone(ImageDraw.Draw(band), (0, 0, W, H), mix(color, (0, 0, 0), 0.3), 18, i % 2 == 0, True)
        mask = Image.new('L', (W, H), 0)
        ImageDraw.Draw(mask).polygon([(x0 + slant, 0), (x1 + slant, 0), (x1 - slant, H), (x0 - slant, H)], fill=255)
        img.paste(band, (0, 0), mask)
        ImageDraw.Draw(img).line([(x0 + slant, 0), (x0 - slant, H)], fill=WHITE, width=9)
    d = ImageDraw.Draw(img)
    for cx in (SIDE / 2, W - SIDE / 2):            # a dark diamond on each strip, with the back cover's rings
        dd = 200
        diamond = [(cx, H / 2 - dd * 1.6), (cx + dd, H / 2), (cx, H / 2 + dd * 1.6), (cx - dd, H / 2)]
        layer = Image.new('RGB', (W, H), (40, 22, 110))
        ld = ImageDraw.Draw(layer)
        for k in range(1, 9):
            r = dd * k / 4
            ld.ellipse([cx - r, H / 2 - r, cx + r, H / 2 + r], outline=mix((84, 56, 190), (40, 22, 110), k / 10), width=6)
        mask = Image.new('L', (W, H), 0)
        ImageDraw.Draw(mask).polygon(diamond, fill=255)
        img.paste(layer, (0, 0), mask)
        d.line(diamond + [diamond[0]], fill=WHITE, width=10, joint='curve')
    side_plates(img)
    return img


def back_cover_rings():
    img = Image.new('RGB', (W, H), (52, 30, 150))
    d = ImageDraw.Draw(img)
    for y in range(H):                              # the back cover's purple, darker at the edges
        t = abs(y - H / 2) / (H / 2)
        d.line([(0, y), (W, y)], fill=mix((70, 44, 180), (26, 14, 86), t))
    for k in range(1, 30):
        r = k * 64
        d.ellipse([W / 2 - r, H / 2 - r, W / 2 + r, H / 2 + r],
                  outline=mix((110, 80, 225), (44, 24, 130), (k % 3) / 3), width=22 if k % 2 else 10)
    halftone(d, (0, 0, SIDE + 60, H), (34, 18, 100), 16, False, True)
    halftone(d, (W - SIDE - 60, 0, W, H), (34, 18, 100), 16, True, False)
    paste_center(img, badge(170), SIDE / 2, H * 0.3)
    paste_center(img, badge(170), W - SIDE / 2, H * 0.7)
    return img


def strategy_guide():
    img = page_art(W, H)
    d = ImageDraw.Draw(img)
    for x0, x1 in ((0, SIDE), (W - SIDE, W)):
        d.rectangle([x0, 0, x1, 44], fill=(244, 244, 248))       # the guide's white strip, red slashes
        for i in range(3):
            sx = x0 + 18 + i * 34
            d.polygon([(sx + 18, 0), (sx + 38, 0), (sx + 20, 44), (sx, 44)], fill=RED if i != 1 else (40, 64, 178))
        for i in range(7):                                       # striped bars
            y = 150 + i * 22
            d.rectangle([x0 + 24, y, x1 - 24, y + 11], fill=(60, 80, 190))
        cx = (x0 + x1) / 2                                       # the guide's circle-and-line motif
        d.line([(cx, 360), (cx, 880)], fill=(156, 172, 240), width=4)
        for k, y in enumerate((380, 520, 660, 800)):
            r = 26 if k % 2 else 18
            d.ellipse([cx - r, y - r, cx + r, y + r], fill=WHITE, outline=(156, 172, 240), width=4)
        d.rectangle([x0, H - 60, x1, H], fill=(40, 64, 178))
    paste_center(img, vertical_title('MARVEL VS.', H, YELLOW), SIDE / 2 + 30, H * 0.62)
    paste_center(img, vertical_title('CAPCOM 2', H, YELLOW), W - SIDE / 2 - 30, H * 0.62)
    f = font(24)
    for x0 in (0, W - SIDE):
        label = 'HYPER COMBO'
        tw = d.textlength(label, font=f)
        d.text((x0 + (SIDE - tw) / 2, H - 46), label, font=f, fill=YELLOW)
    return img


def hyper_combo():
    img = Image.new('RGB', (W, H), (30, 6, 8))
    d = ImageDraw.Draw(img)
    rays = 48
    for i in range(rays):                           # a burst from the middle
        a0 = 2 * math.pi * i / rays
        a1 = 2 * math.pi * (i + 0.5) / rays
        r = W * 1.2
        color = (YELLOW, (247, 148, 29), RED)[i % 3]
        d.polygon([(W / 2, H / 2), (W / 2 + r * math.cos(a0), H / 2 + r * math.sin(a0)),
                   (W / 2 + r * math.cos(a1), H / 2 + r * math.sin(a1))], fill=color)
    halftone(d, (0, 0, W, H), (120, 20, 10), 20, True, True)
    for x0, x1 in ((0, SIDE), (W - SIDE, W)):       # speed lines toward the game
        for i in range(14):
            y = 60 + i * 72
            sx = x0 if x0 == 0 else x1
            d.line([(sx, y), ((x0 + x1) / 2, y + 18)], fill=WHITE, width=5)
    paste_center(img, badge(200), SIDE / 2, H / 2)
    paste_center(img, vertical_title('HYPER COMBO!', H, YELLOW), W - SIDE / 2, H / 2)
    return img


def arcade_night():
    img = Image.new('RGB', (W, H), (6, 6, 14))
    d = ImageDraw.Draw(img)
    for x0, x1, glow in ((0, SIDE, (60, 110, 255)), (W - SIDE, W, (255, 50, 70))):
        d.rectangle([x0, 0, x1, H], fill=(12, 12, 26))
        halftone(d, (x0, 0, x1, H), (22, 22, 44), 14, x0 == 0, True)
        edge = x1 - 10 if x0 == 0 else x0 + 10       # the neon tube along the game's edge
        for k, wdt in enumerate((26, 14, 6)):
            d.line([(edge, 30), (edge, H - 30)], fill=mix((6, 6, 14), glow, (k + 1) / 3), width=wdt)
        d.line([(edge, 30), (edge, H - 30)], fill=WHITE, width=2)
        cx = (x0 + x1) / 2
        for j, y in enumerate(range(160, H - 120, 90)):   # cabinet buttons
            c = (PANELS[j % 5])
            d.ellipse([cx - 34, y - 34, cx + 34, y + 34], fill=mix(c, (0, 0, 0), 0.25), outline=c, width=5)
            d.ellipse([cx - 18, y - 22, cx + 6, y - 6], fill=mix(c, WHITE, 0.6))
    return img


MAKERS = {
    'Cover Panels.png': cover_panels,
    'Back Cover Rings.png': back_cover_rings,
    'Strategy Guide.png': strategy_guide,
    'Hyper Combo.png': hyper_combo,
    'Arcade Night.png': arcade_night,
}


def make_all(folder):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    for name in BORDERS:
        MAKERS[name]().save(folder / name, optimize=True)
    (folder / 'README.txt').write_text(README.replace('\n', '\r\n'), encoding='utf-8', newline='')
    return [folder / n for n in BORDERS]


if __name__ == '__main__':
    for p in make_all(sys.argv[1] if len(sys.argv) > 1 else ROOT / 'installer' / 'borders'):
        print(p)
