"""The Spanish mod as downloads: one 7z archive (LZMA2, .bin) per system, and installer/mod_payload.iss with the pins the programs compile in.

    python scripts/build_mod_pack.py --pc <PC folder> --android <Android folder> --revision 1 --out out/mod-release/spanish-1

Each archive holds Latino/ with a manifest.txt ("<sha256> <bytes> <path>" for every file) that the finished folder is checked
against. Has pictures made from the game's own art: the archives never go into the repository."""
import argparse, hashlib, json, re, shutil, subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
REPO = 'dalves408/mvsc2-recomp'; DIR = 'Latino'
OLD = ''                     # the manifest of the revision before: that folder may be deleted when a new one is in
SEVENZIP = r'C:\Program Files\7-Zip\7z.exe'
def sha(p): return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def make(kind, src, out, rev):
    stage = out / ('stage-' + kind); root = stage / DIR; shutil.rmtree(stage, ignore_errors=True); shutil.copytree(src, root)
    ini = root / 'mod.ini'; t = ini.read_text(encoding='ascii'); t = re.sub(r'(?m)^name = .*$', 'name = Spanish', t); assert 'name = Spanish' in t; ini.write_text(t, encoding='ascii', newline='\n')
    system = 'Windows and Linux' if kind == 'pc' else 'Android'
    (root / 'README.txt').write_text(f'Marvel vs. Capcom 2, Spanish mod, revision {rev}, for {system}.\nVoices, pictures and menu words in Latin American Spanish.\n'
        "The game installs it by itself (F1 or MENU, GAME, Spanish mod). By hand: this Latino folder goes into the game's mods folder.\n", encoding='ascii', newline='\n')
    F = sorted(p for p in root.rglob('*') if p.is_file()); E = [(sha(p), p.stat().st_size, p.relative_to(root).as_posix()) for p in F]
    assert all(r.isascii() for _, _, r in E)
    man = ''.join(f'{h} {n} {r}\n' for h, n, r in E); (root / 'manifest.txt').write_text(man, encoding='ascii', newline='\n')
    dst = out / f'MvC2-Spanish-{rev}-{"PC" if kind == "pc" else "Android"}.bin'; tmp = dst.with_suffix('.7z'); tmp.unlink(missing_ok=True); dst.unlink(missing_ok=True)
    subprocess.run([SEVENZIP, 'a', '-t7z', '-m0=LZMA2', '-mx=9', '-md=32m', '-mfb=273', '-ms=on', '-mmt=2', '-mf=off', '-mtc=off', '-mta=off', '-mtm=off', '-bsp0', '-bso0', str(tmp), DIR], cwd=stage, check=True); tmp.rename(dst)
    how = {l.split('=', 1)[1].split(':')[0].strip() for l in subprocess.run([SEVENZIP, 'l', '-slt', '-t7z', str(dst)], capture_output=True, text=True, check=True).stdout.splitlines() if l.startswith('Method = ') and len(l) > 9}
    assert how == {'LZMA2'}, how          # all the game's unpacker reads (-mf=off: 7-Zip gives .wav files a filter of its own)
    chk = out / ('check-' + kind); shutil.rmtree(chk, ignore_errors=True); subprocess.run([SEVENZIP, 'x', '-t7z', '-y', '-bsp0', '-bso0', f'-o{chk}', str(dst)], check=True)
    for h, n, r in E: assert sha(chk / DIR / r) == h, r
    assert (chk / DIR / 'manifest.txt').read_text(encoding='ascii') == man; shutil.rmtree(chk); shutil.rmtree(stage)
    return dict(name=dst.name, bytes=dst.stat().st_size, sha256=sha(dst), files=len(E), extracted=sum(e[1] for e in E) + len(man), manifest=hashlib.sha256(man.encode()).hexdigest())
if __name__ == '__main__':
    a = argparse.ArgumentParser(); a.add_argument('--pc', type=Path); a.add_argument('--android', type=Path); a.add_argument('--revision', default='1'); a.add_argument('--out', type=Path); a = a.parse_args()
    a.out = a.out.resolve(); a.out.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(2) as ex: P, A = ex.map(lambda j: make(*j), [('pc', a.pc, a.out, a.revision), ('android', a.android, a.out, a.revision)])
    L = ['; The Spanish mod that the game and config.exe download and check. Written by scripts/build_mod_pack.py.']
    def d(n, v): L.append(f'#define {n} {v}')
    d('ModVersion', f'"{a.revision}"'); d('ModFolder', f'"{DIR}"'); d('ModOldManifestSHA256', f'"{OLD}"')
    for s, x in (('', P), ('Android', A)):
        d(f'Mod{s}URL', f'"https://github.com/{REPO}/releases/download/spanish-{a.revision}/{x["name"]}"'); d(f'Mod{s}SHA256', f'"{x["sha256"]}"'); d(f'Mod{s}DownloadBytes', x['bytes']); d(f'Mod{s}ExtractedBytes', x['extracted']); d(f'Mod{s}ManifestSHA256', f'"{x["manifest"]}"')
    Path('installer/mod_payload.iss').write_text('\n'.join(L) + '\n', encoding='ascii', newline='\n')
    (a.out / 'SHA256SUMS.txt').write_text(''.join(f'{x["sha256"]}  {x["name"]}\n' for x in (P, A)), encoding='ascii', newline='\n'); print(json.dumps([P, A], indent=1))
