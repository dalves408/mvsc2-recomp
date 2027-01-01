#!/bin/bash
# The Linux player package: MvC2-Recomp-<VER>-x86_64.AppImage (+ .zsync, .sha256). Run as root in WSL or on Linux.
# The game is built inside an Ubuntu 22.04 chroot (glibc 2.35: distros from 2022 on, SteamOS 3), from copies of this
# folder and of the toolkit. No "linux" in the file name and nothing newer than glibc 2.35: the AppImage catalog's rules.
#   VER  1.1.2          TOOLKIT  xboxrecomp         OUT  where it goes        JAMMY  the chroot (clang-15, cmake, ninja,
#   patchelf, zsync; SDL3 built in it: SDL3_BUILD)      APPIMAGETOOL, APPIMAGE_RUNTIME
#   SYNC_ID  the Windows release's sync ID (build_installer.py prints it): a package with another one is refused
# Not inside: the Vulkan loader and drivers, X11, Wayland, PipeWire (SDL3 opens the system's), and the game's files.
set -e
SRC=$(cd "$(dirname "$0")/../.." && pwd)
VER=${VER:?the version, as 1.1.2}; TOOLKIT=${TOOLKIT:?the xboxrecomp folder}; OUT=${OUT:-/root/mvc2out}
J=${JAMMY:-/root/jammy}; SB=${SDL3_BUILD:-/root/b/SDL3-3.4.20/build}; W=$J/root/mvc2
TOOL=${APPIMAGETOOL:-/root/tools/appimagetool-x86_64.AppImage}; RT=${APPIMAGE_RUNTIME:-/root/tools/runtime-x86_64}
NAME=MvC2-Recomp-$VER-x86_64.AppImage
mkdir -p "$W/game" "$W/tk" "$OUT"
rsync -a --delete "$SRC"/{port,src,cmake,resources,lobby,installer,third_party} "$W/game/" --exclude Output --exclude build
rsync -a --delete "$TOOLKIT"/{CMakeLists.txt,src,include} "$W/tk/"
if [ -f "$SRC/private/public_server.txt" ]; then install -Dm600 "$SRC/private/public_server.txt" "$W/game/private/public_server.txt"; fi
trap 'rm -rf "$W/game/private" "$(dirname "${A:-/nonexistent/x}")"' EXIT
chroot "$J" bash -c "cd /root/mvc2 && CC=clang-15 CXX=clang++-15 cmake -S game/port -B b -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DXBOXRECOMP_DIR=/root/mvc2/tk -DSDL3_DIR=$SB -DMVC2_RELEASE=ON -DMVC2_VERSION=$VER > cfg.log 2>&1 && cmake --build b > bld.log 2>&1" \
    || { tail -5 "$W/cfg.log"; grep -m20 "error:\|undefined" "$W/bld.log"; exit 1; }

A=$(mktemp -d)/MvC2-Recomp.AppDir; S=$A/usr/share/mvc2-recomp; D=$A/usr/share/doc/mvc2-recomp
mkdir -p "$A/usr/bin" "$A/usr/lib" "$S" "$D" "$A/usr/share/fonts"
cp "$W/b/mvc2_recomp" "$A/usr/bin/"; cp -L "$J$SB/libSDL3.so.0" "$A/usr/lib/"
strip --strip-debug "$A/usr/bin/mvc2_recomp"; strip --strip-unneeded "$A/usr/lib/libSDL3.so.0"
chroot "$J" patchelf --version > /dev/null
P=${PATCHELF:-$(command -v patchelf || echo "$J/usr/bin/patchelf")}; "$P" --set-rpath '$ORIGIN/../lib' "$A/usr/bin/mvc2_recomp"
cp -r "$SRC/installer/borders" "$SRC/installer/music" "$SRC/installer/mods" "$S/"
cp /usr/share/fonts/truetype/dejavu/DejaVuSans{,-Bold}.ttf "$A/usr/share/fonts/"      # for a system without fonts
cp "$SRC/LICENSE" "$D/"; cp "$J${SB%/build}/LICENSE.txt" "$D/SDL3-LICENSE.txt"
[ -f /usr/share/doc/fonts-dejavu-core/copyright ] && cp -L /usr/share/doc/fonts-dejavu-core/copyright "$D/DejaVu-LICENSE.txt"
cat > "$A/AppRun" <<'R'
#!/bin/sh
APPDIR=${APPDIR:-$(dirname "$(readlink -f "$0")")}; export APPDIR
exec "$APPDIR/usr/bin/mvc2_recomp" "$@"
R
cat > "$A/mvc2-recomp.desktop" <<'R'
[Desktop Entry]
Type=Application
Name=Marvel vs. Capcom 2 Recomp
Comment=Marvel vs. Capcom 2, from your own disc
Exec=AppRun
Icon=mvc2-recomp
Terminal=false
Categories=Game;
StartupWMClass=mvc2_recomp
R
convert "$SRC/resources/mvc2.ico" -delete 1--1 -resize 256x256 "$A/mvc2-recomp.png" 2>/dev/null || true
python3 - "$SRC/resources/mvc2.ico" "$A/mvc2-recomp.png" <<'PY' || true
import struct, sys                      # the icon's largest picture, when it is a PNG already
d = open(sys.argv[1], 'rb').read(); n = struct.unpack_from('<H', d, 4)[0]
e = max((struct.unpack_from('<BBBBHHII', d, 6 + 16 * i) for i in range(n)), key=lambda x: x[0] or 256)
p = d[e[7]:e[7] + e[6]]
if p[:4] == b'\x89PNG': open(sys.argv[2], 'wb').write(p)
PY
# the public server's address must not be readable in what goes out
if [ -f "$SRC/private/public_server.txt" ] && grep -a -q -F "$(tr -d '\r\n ' < "$SRC/private/public_server.txt")" "$A/usr/bin/mvc2_recomp"; then echo "the public server's address is readable in the program"; exit 1; fi
SYNC=$(python3 "$SRC/scripts/build_id.py" --shared "$A/usr/bin/mvc2_recomp")
[ "${SYNC_ID:-$SYNC}" = "$SYNC" ] || { echo "this game's sync ID is $SYNC, not $SYNC_ID: it could not play the other systems' games"; exit 1; }
python3 "$SRC/scripts/recomplauncher_manifest.py" --version "$VER" --json-only --linux > "$A/recomplauncher.json"      # RecompLauncher reads it there
chmod 755 "$A/AppRun" "$A/usr/bin/mvc2_recomp"
bad=$(for f in "$A/usr/bin/mvc2_recomp" "$A/usr/lib/libSDL3.so.0"; do readelf --version-info -W "$f" | grep -o "GLIBC_2\.[0-9]*" | sort -t. -k2 -n -u | tail -1; done | awk -F. '$2 > 35')
[ -z "$bad" ] || { echo "needs a glibc newer than 2.35: $bad"; exit 1; }
command -v zsyncmake > /dev/null || { Z=$(mktemp -d); ln -s "$J/usr/bin/zsyncmake" "$Z/"; PATH=$PATH:$Z; }
cd "$OUT"; rm -f "$NAME" "$NAME.zsync"
ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream --runtime-file "$RT" \
    -u 'gh-releases-zsync|dalves408|mvsc2-recomp|latest|MvC2-Recomp-*-x86_64.AppImage.zsync' "$A" "$NAME" > "$OUT/tool.log" 2>&1 || { tail "$OUT/tool.log"; exit 1; }
sha256sum "$NAME" > "$NAME.sha256"; ls -la "$NAME"*; echo "Sync ID $SYNC"
