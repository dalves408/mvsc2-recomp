"""The build ID a room compares (mvc2_net_build_id in src/mvc2_netplay.c), read from the finished game.

    python scripts/build_id.py [--shared] <mvc2_recomp.exe | mvc2_recomp | libmain.so | .apk> ...

Prints it once; several files must all have the same one. It is the sync ID that Windows, Linux and Android share, from
the tag cmake/sync_id.cmake compiles in. A game from before that (1.1.0 and older) has no tag: its ID comes from the
exe's header, as that game works it out itself. --shared refuses such a game. (Not for an AppImage, which is packed:
port/linux/build_appimage.sh reads the program before it packs it.)
"""
import re
import struct
import sys
import zipfile

TAG = re.compile(rb'MVC2-SYNC-ID:([0-9a-f]{8})\0')


def header_id(data):
    """A Windows game without the tag: link time, image size and checksum."""
    try:
        pe = struct.unpack_from('<I', data, 0x3C)[0]
        if data[:2] != b'MZ' or data[pe:pe + 4] != b'PE\0\0':
            return None
        stamp = struct.unpack_from('<I', data, pe + 8)[0]
        size, checksum = (struct.unpack_from('<I', data, pe + 24 + at)[0] for at in (56, 64))
    except struct.error:
        return None
    return '%08x' % ((stamp ^ (size * 2654435761) ^ checksum) & 0xffffffff)


def build_id(path, shared=False):
    if zipfile.is_zipfile(path) and str(path).lower().endswith('.apk'):
        with zipfile.ZipFile(path) as z:
            data = b'\0'.join(z.read(n) for n in z.namelist() if n.endswith('/libmain.so'))
    else:
        with open(path, 'rb') as f:
            data = f.read()
    found = {m.decode() for m in TAG.findall(data)}
    if len(found) > 1:
        raise ValueError(f'{path}: more than one sync ID: {", ".join(sorted(found))}')
    if found:
        return found.pop()
    old = None if shared else header_id(data)
    if not old:
        raise ValueError(f'{path}: no sync ID in it')
    return old


def main():
    files = [a for a in sys.argv[1:] if a != '--shared']
    if not files:
        sys.exit(__doc__)
    try:
        ids = {f: build_id(f, '--shared' in sys.argv) for f in files}
    except (OSError, ValueError) as e:
        sys.exit(str(e))
    if len(set(ids.values())) > 1:
        sys.exit('these games cannot play each other:\n' + '\n'.join(f'  {i}  {f}' for f, i in ids.items()))
    print(ids[files[0]])


if __name__ == '__main__':
    main()
