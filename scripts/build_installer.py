"""Builds the Marvel vs. Capcom 2 player release: the exe, importer and settings program, then the Setup and the launcher ZIP.

    python scripts/build_installer.py --version 1.0.0

Output in installer/Output: MvC2-Setup-<version>.exe, MvC2-v<version>-Windows-x64.zip and
MvC2-HiRes-Textures-<revision>-Setup.exe, each with a .sha256, and the texture pack's .bin files.
Both contain code translated from the game, so they stay out of git.
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

import build_id

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / 'build_release'
INSTALLER = ROOT / 'installer'
OUTPUT = INSTALLER / 'Output'
WIZARD_SIZES = (55, 64, 80, 96, 128)


def find_iscc():
    """Inno Setup 6's compiler: --iscc or ISCC_EXE if given, else a per-user install (the default for a non-admin
    install), else a machine-wide one, else ISCC on the PATH."""
    places = [os.environ.get('ISCC_EXE', '')]
    if os.environ.get('LOCALAPPDATA'):
        places.append(str(Path(os.environ['LOCALAPPDATA']) / 'Programs' / 'Inno Setup 6' / 'ISCC.exe'))
    places.append(str(Path.home() / 'AppData' / 'Local' / 'Programs' / 'Inno Setup 6' / 'ISCC.exe'))
    for env in ('ProgramFiles(x86)', 'ProgramFiles'):
        if os.environ.get(env):
            places.append(str(Path(os.environ[env]) / 'Inno Setup 6' / 'ISCC.exe'))
    places.append(shutil.which('ISCC') or '')
    for place in places:
        if place and Path(place).is_file():
            return Path(place)
    sys.exit('Inno Setup 6 (ISCC.exe) was not found. Install Inno Setup 6.4 or newer, or pass --iscc <path to ISCC.exe> '
             '(or set ISCC_EXE). Looked in:\n  ' + '\n  '.join(p for p in places if p))


def run(*command):
    print('>', ' '.join(str(c) for c in command), flush=True)
    subprocess.run([str(c) for c in command], check=True, cwd=ROOT)


def set_rc_version(path, version):
    """Keep a .rc file's version resource equal to the release number."""
    parts = version.split('.')
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        sys.exit('version must look like 1.0.0')
    commas, dots = ','.join(parts + ['0']), '.'.join(parts + ['0'])
    text = path.read_text(encoding='utf-8')
    new = re.sub(r'(FILEVERSION|PRODUCTVERSION) [\d,]+', rf'\1 {commas}', text)
    new = re.sub(r'("(?:FileVersion|ProductVersion)", ")[\d.]+', rf'\g<1>{dots}', new)
    if new != text:
        path.write_text(new, encoding='utf-8')


# ---- the wizard's pictures, in the look of config.exe and the F1 menu (src/mvc2_ui.c) --------------------------------
BG_TOP, BG_MID, BG_BOT = (20, 32, 96), (9, 15, 52), (3, 4, 16)
WHITE, YELLOW, RED, TEXT = (246, 246, 252), (252, 228, 32), (222, 30, 36), (214, 222, 246)
PANELS = ((250, 206, 24), (46, 150, 58), (206, 28, 120), (32, 96, 214), (226, 36, 40))


def font(size, impact=False, bold=True):
    names = ('impact.ttf', 'ariblk.ttf') if impact else ('bahnschrift.ttf', 'segoeuib.ttf' if bold else 'segoeui.ttf')
    for name in names:
        path = Path(os.environ.get('WINDIR', 'C:/Windows')) / 'Fonts' / name
        if path.is_file():
            f = ImageFont.truetype(str(path), size)
            if name == 'bahnschrift.ttf':
                try:
                    f.set_variation_by_name('Bold' if bold else 'Regular')
                except Exception:
                    pass
            return f
    return ImageFont.load_default()


def mix(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def gradient(w, h):
    img = Image.new('RGB', (w, h))
    d = ImageDraw.Draw(img)
    mid = h * 2 // 5
    for y in range(h):
        d.line([(0, y), (w, y)], fill=mix(BG_TOP, BG_MID, y / mid) if y < mid else mix(BG_MID, BG_BOT, (y - mid) / (h - mid)))
    return img


def halftone(d, box, color, cell, right=True, down=True):
    x0, y0, x1, y1 = box
    for row, y in enumerate(range(y0, y1, cell)):
        for x in range(x0 + (cell // 2 if row % 2 else 0), x1, cell):
            tx = (x - x0) / max(1, x1 - x0) if right else (x1 - x) / max(1, x1 - x0)
            ty = (y - y0) / max(1, y1 - y0) if down else (y1 - y) / max(1, y1 - y0)
            r = min(cell / 2, cell * (tx + ty) / 4)
            if r >= 1:
                d.ellipse([x - r, y - r, x + r, y + r], fill=color)


def page_art(w, h):
    """The page: gradient, the back cover's rings, speed lines, halftone corners (ui_background)."""
    img = gradient(w, h)
    d = ImageDraw.Draw(img)
    big = max(w, h)
    cx, cy = w - w // 8, h - h // 6
    for i in range(1, 11):
        r = big * i // 12
        d.ellipse([cx - r, cy - r, cx + r, cy + r], outline=mix((44, 40, 140), BG_MID, i / 15), width=big // 160 + 2)
    for i in range(7):
        x0 = w * (8 + i * 13) // 100
        d.line([(x0, 0), (x0 - h * 6 // 10, h)], fill=mix((52, 70, 170), BG_MID, (i % 4) / 6), width=big // 300 + 1 + i % 3)
    halftone(d, (w - w * 30 // 100, 0, w, h * 30 // 100), (34, 48, 128), big // 70 + 4, True, False)
    halftone(d, (0, h - h * 28 // 100, w * 28 // 100, h), (22, 30, 86), big // 80 + 4, False, True)
    return img


def comic_text(d, xy, text, f, fill, outline):
    x, y = xy
    d.text((x + outline * 1.5, y + outline * 1.5), text, font=f, fill=RED, stroke_width=outline, stroke_fill=(8, 6, 14))
    d.text((x, y), text, font=f, fill=fill, stroke_width=outline, stroke_fill=(8, 6, 14))


def cover_art(w, h, icon, name, lines):
    """The art column (ui_art_panel): the cover's colour panels with halftone dots, the dark diamond with rings, the VS
    badge, and the name on a dark plate."""
    img = Image.new('RGB', (w, h), BG_MID)
    slant = w // 3
    for i, color in enumerate(PANELS):
        y0 = -slant + (h + slant * 2) * i // 5
        y1 = -slant + (h + slant * 2) * (i + 1) // 5
        band = Image.new('RGB', (w, h), color)
        bd = ImageDraw.Draw(band)
        halftone(bd, (0, 0, w, h), mix(color, (0, 0, 0), 0.3), max(6, w // 45), i % 2 == 1, True)
        mask = Image.new('L', (w, h), 0)
        ImageDraw.Draw(mask).polygon([(-w, y0 + slant * 2), (2 * w, y0 - slant * 2), (2 * w, y1 - slant * 2),
                                      (-w, y1 + slant * 2)], fill=255)
        img.paste(band, (0, 0), mask)
        ImageDraw.Draw(img).line([(-w, y0 + slant * 2), (2 * w, y0 - slant * 2)], fill=WHITE, width=max(3, w // 80))
    d = ImageDraw.Draw(img)
    cx, cy, dd = w // 2, h * 36 // 100, w * 62 // 100
    diamond = [(cx, cy - dd), (cx + dd, cy), (cx, cy + dd), (cx - dd, cy)]
    layer = Image.new('RGB', (w, h), (40, 22, 110))
    ld = ImageDraw.Draw(layer)
    for k in range(1, 8):
        r = dd * k // 6
        ld.ellipse([cx - r, cy - r, cx + r, cy + r], outline=mix((84, 56, 190), (40, 22, 110), k / 9), width=max(3, w // 90))
    mask = Image.new('L', (w, h), 0)
    ImageDraw.Draw(mask).polygon(diamond, fill=255)
    img.paste(layer, (0, 0), mask)
    d.line(diamond + [diamond[0]], fill=WHITE, width=max(4, w // 60), joint='curve')
    size = w * 58 // 100
    badge = icon.resize((size, size), Image.LANCZOS)
    img.paste(badge, (cx - size // 2, cy - size // 2), badge)
    # the name plate
    top = h * 68 // 100
    plate = [w // 14, top, w - w // 14, top + h * 9 // 100 + len(lines) * h // 30 + h // 50]
    d.rounded_rectangle(plate, radius=w // 20, fill=(8, 8, 24), outline=WHITE, width=max(3, w // 90))
    f = font(w // 9, impact=True)
    tw = d.textlength(name, font=f)
    comic_text(d, ((w - tw) / 2, top + h // 90), name, f, YELLOW, max(2, w // 130))
    small = font(w // 18, bold=False)
    for i, line in enumerate(lines):
        lw = d.textlength(line, font=small)
        d.text(((w - lw) / 2, top + h * 9 // 100 + i * h // 30), line, font=small, fill=TEXT)
    return img


def wizard_images():
    """Setup's pictures (WizardStyle modern dark): behind every page, the Welcome and Finished pages' side picture, and
    the icon at the top right of the inner pages. Generated, never committed."""
    icon = Image.open(ROOT / 'resources' / 'mvc2.png').convert('RGBA')
    page_art(1491, 1080).save(INSTALLER / 'wizard_back.png')
    cover_art(410, 785, icon, 'MvC2 RECOMP', ('Recompiled for Windows', 'from the original Xbox game')).save(
        INSTALLER / 'wizard_image.png')
    for size in WIZARD_SIZES:
        canvas = Image.new('RGBA', (size, size), (0, 0, 0, 0))
        canvas.alpha_composite(icon.resize((size, size), Image.LANCZOS))
        canvas.save(INSTALLER / f'wizard_small_{size}.png')


def keep_symbols(version, sync):
    """The exe and its .pdb, kept on this PC and never shipped: scripts/symbolize_log.py names the code offsets in a
    player's [FREEZE] or [CRASH] report with them. out/ is git-ignored."""
    release = BUILD / 'Release'
    pdb = release / 'mvc2_recomp.pdb'
    if not pdb.is_file():
        sys.exit(f'{pdb} is missing: the release build makes it (CMakeLists.txt, MVC2_RELEASE)')
    keep = ROOT / 'out' / 'symbols' / version
    keep.mkdir(parents=True, exist_ok=True)
    for name in ('mvc2_recomp.exe', 'mvc2_recomp.pdb'):
        shutil.copyfile(release / name, keep / name)
    (keep / 'sync_id.txt').write_text(sync + '\n')
    print(f'Symbols kept in {keep}', flush=True)


def write_sha256(path):
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    path.with_name(path.name + '.sha256').write_text(f'{digest}  {path.name}\n')
    return digest


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--version', required=True)
    parser.add_argument('--skip-build', action='store_true', help='use the programs already in build_release')
    parser.add_argument('--iscc', help="Inno Setup 6's ISCC.exe, if it is not found by itself")
    args = parser.parse_args()
    if args.iscc:
        os.environ['ISCC_EXE'] = args.iscc
    ISCC = find_iscc()
    print(f'Inno Setup: {ISCC}', flush=True)

    for rc in ('mvc2.rc', 'config.rc'):
        set_rc_version(ROOT / 'resources' / rc, args.version)
    set_rc_version(ROOT / 'lobby' / 'server.rc', args.version)   # mvc2_server.exe, mvc2_server_cli.exe
    vh = ROOT / 'lobby' / 'lobby_version.h'                      # what the server compares with GitHub's release
    vh.write_text(re.sub(r'(LOBBY_VERSION ")[^"]*', rf'\g<1>{args.version}', vh.read_text(encoding='utf-8')), encoding='utf-8')
    if not args.skip_build:
        # The public room server the game lists first comes from private/public_server.txt (CMakeLists.txt), which
        # git ignores; a release without it has none, so say so (never the address itself).
        if not (ROOT / 'private' / 'public_server.txt').exists():
            print('WARNING: private/public_server.txt is missing: this build has no public server', flush=True)
        run('cmake', '-S', ROOT, '-B', BUILD, '-DMVC2_RELEASE=ON')
        run('cmake', '--build', BUILD, '--config', 'Release', '-j', '12', '--target', 'mvc2_recomp', 'mvc2_import', 'mvc2_config',
            'mvc2_texture_download', 'mvc2_server', 'mvc2_server_cli')
    try:                                     # what a room compares, the same for the Linux and Android packages
        sync = build_id.build_id(BUILD / 'Release' / 'mvc2_recomp.exe', shared=True)
    except (OSError, ValueError) as e:
        sys.exit(f'{e}\nBuild it again without --skip-build.')
    keep_symbols(args.version, sync)
    wizard_images()
    import borders_art                        # the built-in borders, installed as <game>\borders
    borders_art.make_all(INSTALLER / 'borders')
    OUTPUT.mkdir(exist_ok=True)
    run(ISCC, f'/DAppVersion={args.version}', INSTALLER / 'mvc2.iss')
    setup = OUTPUT / f'MvC2-Setup-{args.version}.exe'
    print(f'Setup: {setup}\nSHA-256: {write_sha256(setup)}')
    run(sys.executable, ROOT / 'scripts' / 'recomplauncher_manifest.py', '--version', args.version)

    # The hi-res texture addon and the pack's .bin parts (made by scripts/build_texture_pack.py), so a copy of
    # this folder installs offline: both Setups use the parts beside them before downloading.
    payload = (INSTALLER / 'texture_payload.iss').read_text(encoding='ascii')
    revision = re.search(r'#define TextureVersion "(\d+)"', payload).group(1)
    run(ISCC, INSTALLER / 'mvc2_textures.iss')
    addon = OUTPUT / f'MvC2-HiRes-Textures-{revision}-Setup.exe'
    print(f'Texture addon: {addon}')
    print(f'SHA-256: {write_sha256(addon)}')
    names = re.findall(r'#define Texture(?:URL\d|AndroidURL) "[^"]*/([^"/]+)"', payload)
    parts = [p for p in (ROOT / 'out' / 'texture-release' / f'revision-{revision}' / n for n in names) if p.is_file()]
    if len(parts) != len(names):
        sys.exit(f'not every .bin of {names} for revision {revision}: run scripts/build_texture_pack.py first')
    for part in parts:
        shutil.copyfile(part, OUTPUT / part.name)
        print(f'{part.name}: {part.stat().st_size:,} bytes')
    print(f'Sync ID {sync}: build the Linux and Android packages with SYNC_ID={sync}, and set build={sync} in the public '
          "room's lobby.ini when this release goes out.")


if __name__ == '__main__':
    main()
