#!/bin/bash
# build_appimage.sh [build dir] [out dir]: pack the Linux server as MvC2-Server-<arch>.AppImage (after the Halo 2
# server's linux-server/appimage). Build first with jammy_build.sh, with the same ARCH (x86_64, or aarch64 for 64-bit
# ARM). Needs appimagetool and the runtime for that ARCH in /root/tools (or APPIMAGETOOL / APPIMAGE_RUNTIME).
#
# Inside: usr/bin/mvc2_lobby and the tray's icon beside it, AppRun (the app menu's entries, then the server),
# mvc2-server.desktop, mvc2-server.png. No libraries: the server needs only glibc.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
PKG=$(cd "$HERE/.." && pwd)                         # lobby/packaging
J=${J:-/root/jammy}
ARCH=${ARCH:-x86_64}
case $ARCH in
    x86_64)  B=${1:-$J/root/mvc2-lobby-jbuild};         STRIP="chroot $J strip" ;;
    aarch64) B=${1:-$J/root/mvc2-lobby-jbuild-aarch64}; STRIP="chroot $J aarch64-linux-gnu-strip" ;;
    *) echo "ARCH: x86_64 or aarch64"; exit 1 ;;
esac
OUT=${2:-$(cd "$PKG/../.." && pwd)/installer/Output}
TOOL=${APPIMAGETOOL:-/root/tools/appimagetool-x86_64.AppImage}
RUNTIME=${APPIMAGE_RUNTIME:-/root/tools/runtime-$ARCH}
NAME=MvC2-Server-$ARCH.AppImage
for f in "$B/mvc2_lobby" "$TOOL" "$RUNTIME"; do [ -e "$f" ] || { echo "missing: $f"; exit 1; }; done

A=$(mktemp -d)/MvC2-Server.AppDir
trap 'rm -rf "$(dirname "$A")"' EXIT
mkdir -p "$A/usr/bin"
cp "$B/mvc2_lobby" "$J/tmp/mvc2_lobby.strip"           # strip in the chroot: its strip knows the ARCH
$STRIP /tmp/mvc2_lobby.strip
mv "$J/tmp/mvc2_lobby.strip" "$A/usr/bin/mvc2_lobby"
cp "$PKG/mvc2-server.png" "$A/usr/bin/mvc2-server.png"      # the tray's icon (lobby_tray_linux.c: beside the program)
cp "$PKG/mvc2-server.png" "$A/mvc2-server.png"
cp "$HERE/AppRun" "$A/AppRun"
sed -i 's/\r$//' "$A/AppRun"
chmod 755 "$A/AppRun" "$A/usr/bin/mvc2_lobby"
cat > "$A/mvc2-server.desktop" <<'DESK'
[Desktop Entry]
Type=Application
Name=MvC2 Server
Comment=Runs an MvC2 Recomp room for other players
Exec=AppRun
Icon=mvc2-server
Terminal=false
Categories=Game;Network;
DESK

mkdir -p "$OUT"
ARCH=$ARCH "$TOOL" --appimage-extract-and-run --no-appstream --runtime-file "$RUNTIME" "$A" "$OUT/$NAME" >/dev/null
( cd "$OUT" && sha256sum "$NAME" > "$NAME.sha256" )
ls -la "$OUT/$NAME"
