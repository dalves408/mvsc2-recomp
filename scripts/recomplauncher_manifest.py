"""The RecompLauncher manifest (recomplauncher.json) for the Marvel vs. Capcom 2 Windows release, and the SDK ZIP that carries it.

    python scripts/recomplauncher_manifest.py --version 1.0.0 [--build build_release/Release] [--out installer/Output]

writes MvC2-v<version>-Windows-x64.zip (player, importer, settings program, recomplauncher.json) and its .sha256.
Level 3 of the RecompLauncher guide: prepare (headless mvc2_import --prepare) and game.dumps (Redump).
The Inno Setup installer stays the choice for players who do not use the launcher.
"""
import argparse
import hashlib
import json
import sys
import zipfile
from pathlib import Path

# Redump, Microsoft Xbox, Marvel vs. Capcom 2, serial CC-007 (http://redump.org/disc/54506/): the image this build was made
# from, checked by CRC-32. Discs 21820 and 33860 have the same serial and size but another CRC-32; their default.xbe has
# not been checked, so they are not listed.
DUMPS = [{'name': 'Marvel vs. Capcom 2: New Age of Heroes', 'size': 7825162240, 'crc32': '8caa7541'}]

DATA = '{install}/data'        # data beside the game: settings.ini, SaveData, logs (the install is portable)

sys.path.insert(0, str(Path(__file__).resolve().parent))
from borders_art import BORDERS, DEFAULT as DEFAULT_BORDER, make_all  # noqa: E402


def manifest():
    def setting(identifier, label, key, choices, default, help_text=None):
        row = {
            'id': identifier, 'label': label,
            'choices': [{'label': name, 'set': {key: str(value)}} for name, value in choices],
            'defaults': {key: str(default)},
        }
        if help_text:
            row['help'] = help_text
        return row

    toggle = [('Off', 0), ('On', 1)]
    settings = [
        setting('scale', 'Render scale', 'display/resolution_scale', [('Original', 1), ('Medium', 2), ('High', 3)], 1,
                'Original is the game as it was; Medium and High draw it sharper but need a faster graphics card.'),
        setting('upscaling', 'Upscaling', 'display/upscaling', toggle, 0,
                'Sharper resampling and sharpening when the picture is shown larger than it is drawn.'),
        setting('sprite-filter', 'Sprite filter', 'display/sprite_filter',
                [('Off', 0), ('xBR', 1), ('OmniScale', 2), ('ScaleFX', 3)], 0,
                'Smooths character sprites only. Works best at render scale Medium or High.'),
        setting('sprite-smoothing', 'Sprite smoothing', 'display/sprite_smoothing', [('Off', 0), ('Low', 1), ('High', 2)], 0),
        setting('sprite-sharpen', 'Sprite sharpen', 'display/sprite_sharpen', [('Off', 0), ('Low', 1), ('High', 2)], 0),
        setting('fullscreen', 'Fullscreen', 'display/fullscreen', toggle, 1,
                'Big Picture mode always starts fullscreen.'),
        setting('window-size', 'Window size', 'display/window_scale',
                [('1x 640x480', 1), ('2x 1280x960', 2), ('3x 1920x1440', 3), ('4x 2560x1920', 4)], 2,
                'A size too large for your screen is reduced to fit.'),
        setting('stretch', 'Stretch image', 'display/stretch', [('Off (4:3)', 0), ('On (fills window)', 1)], 0),
        setting('border', 'Border', 'display/border',
                [('None', 'none')] + [(n[:-4], n) for n in BORDERS], DEFAULT_BORDER,
                'A picture beside the 4:3 game on a wide screen. Your own pictures in the borders folder can be chosen '
                "in the game's F1 menu or in config.exe."),
        setting('vsync', 'VSync', 'display/vsync', toggle, 1),
        setting('hires-textures', 'Hi-res textures', 'display/hires_textures', toggle, 1,
                'Only has an effect when a texture pack is installed.'),
        setting('rumble-strong', 'Strong rumble', 'input/rumble_strong', toggle, 1,
                'Runs both controller motors. Rumble itself is the game\'s VIBRATE switch in Button Config.'),
        setting('unlock-all', 'Unlock everything', 'game/unlock_all', toggle, 0,
                'All 56 characters, every extra color, all stages and gallery artworks, without spending points. '
                'Your save is not changed: switching it off brings back your own progress.'),
    ]
    return {
        '$schema': 'https://recomplauncher.com/schema/recomplauncher.json',
        'format': 1,
        'name': 'Marvel vs. Capcom 2',
        'repo': 'dalves408/mvsc2-recomp',
        'game': {
            'kind': 'iso_or_folder',
            'label': 'Your Marvel vs. Capcom 2 Xbox disc image (serial CC-007) or the folder with its files (the one that holds default.xbe).',
            'check': {'file': 'default.xbe', 'xdvdfs': 'default.xbe'},
            'dumps': DUMPS,
        },
        'start': {'program': ['mvc2_recomp.exe']},
        'prepare': {
            'program': ['mvc2_import.exe'],
            'args': ['--prepare', '{game}', '{install}/game_files'],
            'label': 'Game files from your disc',
            'timeout': 900,
        },
        'config': [{
            'format': 'ini',
            'file': [{'path': DATA + '/settings.ini'}],
            'new': {key: value for row in settings for key, value in row['defaults'].items()},
        }],
        'settings': settings,
        'saves': [DATA + '/SaveData'],
        # Named places for the buttons below. 'saves' is the launcher's own name for the save folder.
        'folders': {
            'saves': [{'path': DATA + '/SaveData'}],
            'data': [{'path': DATA}],
            'textures': [{'path': '{install}/texture_pack'}],
            # The game's own log, one file per run, the last three kept (src/mvc2_diag.c). The launcher puts the newest
            # .log from here in the crash report a player sends.
            'logs': [{'path': DATA + '/logs'}],
        },
        'actions': [
            {'id': 'open-saves', 'label': 'Open the save folder', 'open': 'saves'},
            {'id': 'open-data', 'label': 'Open the settings folder', 'open': 'data',
             'help': 'settings.ini: the video options and your keyboard keys ([keys]), also set by config.exe.'},
            {'id': 'open-textures', 'label': 'Open the hi-res texture folder', 'open': 'textures',
             'help': 'Where the hi-res textures go. To install them, open the Textures tab in config.exe, or press F1 in '
                     'the game and choose Hi-res textures.'},
            {'id': 'open-logs', 'label': 'Open the logs folder', 'open': 'logs',
             'help': 'One log per run, the last three kept. Attach the newest to a problem report.'},
            {'id': 'clear-downloads', 'label': 'Delete saved texture downloads', 'clear': 'data/Downloads',
             'help': 'Texture pack downloads you chose to keep for repairs (Setup deletes them by default). The installed textures stay.'},
        ],
        'exit_codes': {
            '2': 'The disc image or folder could not be found.',
            '3': 'That file is not an Xbox disc image.',
            '4': 'That is not the supported version of Marvel vs. Capcom 2.',
            '5': 'The disc image is damaged or incomplete.',
            '6': 'The game files could not be written to the install folder.',
        },
        'looks': {'graphics': 'd3d11', 'lines': 480},
    }


def main():
    here = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--version', required=True, help='release version, e.g. 1.0.0')
    parser.add_argument('--build', type=Path, default=here / 'build_release' / 'Release')
    parser.add_argument('--out', type=Path, default=here / 'installer' / 'Output')
    parser.add_argument('--json-only', action='store_true', help='print recomplauncher.json and exit')
    args = parser.parse_args()
    text = json.dumps(manifest(), indent=2) + '\n'
    if args.json_only:
        sys.stdout.write(text)
        return
    args.out.mkdir(parents=True, exist_ok=True)
    archive = args.out / f'MvC2-v{args.version}-Windows-x64.zip'
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as package:
        for name in ('mvc2_recomp.exe', 'SDL3.dll', 'mvc2_import.exe', 'config.exe', 'mvc2_texture_download.exe',
                     'mvc2_server.exe', 'mvc2_server_cli.exe'):   # the room server: tray and terminal (lobby/)
            package.write(args.build / name, name)
        for picture in make_all(here / 'installer' / 'borders') + [here / 'installer' / 'borders' / 'README.txt']:
            package.write(picture, f'borders/{picture.name}')
        package.write(here / 'installer' / 'music' / 'README.txt', 'music/README.txt')   # custom music: how to add songs
        package.writestr('recomplauncher.json', text)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    archive.with_suffix('.zip.sha256').write_text(f'{digest}  {archive.name}\n')
    print(f'RecompLauncher ZIP: {archive}\nSHA-256: {digest}')


if __name__ == '__main__':
    main()
