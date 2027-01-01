"""The hi-res pack as downloads: one 7z archive (LZMA2, .bin) per system, and installer/texture_payload.iss with the pins the programs and Setup compile in.

    python scripts/build_texture_pack.py --pc out/texture-work/dds --android out/texture-work/astc --revision 2 --out out/texture-release/revision-2

Each archive holds texture_pack/ with a manifest.txt ("<sha256> <bytes> <path>" for every file) that the finished folder is
checked against. PC is BC7 for Windows and Linux, Android is ASTC. Made from the game's own art: the archives never go into the repository."""
import argparse, hashlib, json, os, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
REPO = 'dalves408/mvsc2-recomp'
GUID = '5C8E2F41-9B37-4D6A-A1E0-7F3B8C42D915'
OLD = 'bad54f7c32e3946cdbdb592a055311f6e2733d8d60d78588a82a2e0c0804c3d6'          # revision 1's manifest: that pack may be deleted when a new one is in
SEVENZIP = r'C:\Program Files\7-Zip\7z.exe'
def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()
def make(kind, src, dic, out, rev):
    F = sorted(p for p in src.rglob('*') if p.suffix.lower() in ('.dds', '.png')); assert F, src
    stage = out / ('stage-' + kind); root = stage / 'texture_pack'; assert not stage.exists(), f'{stage} is left over'
    E = []
    for p in F:
        rel = p.relative_to(src).as_posix(); (root / rel).parent.mkdir(parents=True, exist_ok=True); shutil.copyfile(p, root / rel); E.append((sha(p), p.stat().st_size, rel))
    man = ''.join(f'{h} {n} {r}\n' for h, n, r in E); (root / 'manifest.txt').write_text(man, encoding='ascii', newline='\n')
    readme = (f'Marvel vs. Capcom 2 hi-res texture pack, revision {rev}, for ' + ('Windows and Linux' if kind == 'pc' else 'Android') + f'.\n{len(E)} pictures: menus, portraits, stages, effects.\n'
              'The game installs it by itself (F1, VIDEO, Hi-res textures). By hand: this texture_pack folder goes into the game\'s folder.\n')
    (root / 'README.txt').write_text(readme, encoding='ascii', newline='\n')
    dst = out / f'MvC2-Textures-{rev}-{"PC-DDS" if kind == "pc" else "Android-ASTC"}.bin'
    tmp = dst.with_suffix('.7z')
    if not dst.exists():          # packed in an earlier run: only checked. Two threads: every pair more takes 1.5 GB of memory
        tmp.unlink(missing_ok=True); subprocess.run([SEVENZIP, 'a', '-t7z', '-m0=LZMA2', '-mx=9', f'-md={dic}', '-mfb=273', '-ms=on', '-mmt=2', '-mtc=off', '-mta=off', '-mtm=off', '-bsp0', '-bso0', str(tmp.resolve()), 'texture_pack'], cwd=stage, check=True)
        tmp.rename(dst)
    chk = out / ('check-' + kind)
    subprocess.run([SEVENZIP, 'x', '-t7z', '-y', '-bsp0', '-bso0', f'-o{chk}', str(dst)], check=True)          # and it must give back exactly the same
    assert (chk / 'texture_pack/manifest.txt').read_text(encoding='ascii') == man
    for h, n, r in E: assert sha(chk / 'texture_pack' / r) == h, r
    return dict(kind=kind, name=dst.name, bytes=dst.stat().st_size, sha256=sha(dst), files=len(E), extracted=sum(e[1] for e in E) + len(man) + len(readme), manifest=hashlib.sha256(man.encode()).hexdigest())
if __name__ == '__main__':
    a = argparse.ArgumentParser(); a.add_argument('--pc', type=Path); a.add_argument('--android', type=Path); a.add_argument('--revision', default='1'); a.add_argument('--out', type=Path); a = a.parse_args()
    a.out.mkdir(parents=True, exist_ok=True); a.out = a.out.resolve()
    with ThreadPoolExecutor(2) as ex:                                          # a phone holds the dictionary in memory while it unpacks: 32 MB
        P, A = ex.map(lambda j: make(*j), [('pc', a.pc, '128m', a.out, a.revision), ('android', a.android, '32m', a.out, a.revision)])
    L = ['; The hi-res texture packs that Setup and the game download and check. Written by scripts/build_texture_pack.py; each can be overridden for tests.']
    def d(n, v): L.extend([f'#ifndef {n}', f'#define {n} {v}', '#endif'])
    d('TextureVersion', f'"{a.revision}"'); d('TextureDisplayVersion', f'"Revision {a.revision}"'); d('TextureOldManifestSHA256', f'"{OLD}"'); d('PackGuid', f'"{GUID}"'); d('TextureCacheRoot', '"{app}\\data\\Downloads"'); d('TexturePartCount', 1)
    for x, s, one in ((P, '', '1'), (A, 'Android', '')):
        d(f'Texture{s}ExtractedBytes', x['extracted']); d(f'Texture{s}ManifestSHA256', f'"{x["manifest"]}"'); d(f'Texture{s}FileCount', x['files']); d(f'Texture{s}DownloadBytes', x['bytes'])
        d(f'Texture{s}URL{one}', f'"https://github.com/{REPO}/releases/download/textures-{a.revision}/{x["name"]}"'); d(f'Texture{s}SHA256{one}', f'"{x["sha256"]}"')
        if one: d('TextureBytes1', x['bytes'])
    (a.out / 'texture_payload.iss').write_text('\n'.join(L) + '\n', encoding='ascii', newline='\n')
    (a.out / 'SHA256SUMS.txt').write_text(''.join(f'{x["sha256"]}  {x["name"]}\n' for x in (P, A)), encoding='ascii', newline='\n'); print(json.dumps([P, A], indent=1))
