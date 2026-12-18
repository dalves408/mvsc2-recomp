#!/bin/bash
# jammy_build.sh [build dir]: build the Linux server in an Ubuntu 22.04 chroot (glibc 2.35), so the AppImage runs on
# distros from 2022 on. As root in WSL; the chroot is J (default /root/jammy, the one the Halo 2 server builds in), with
# clang-15, cmake and ninja. The binary needs only glibc: the tray's GTK and AppIndicator are loaded when it starts.
# ARCH=aarch64 (64-bit ARM: a Raspberry Pi 3, 4 or 5 on a 64-bit OS) cross-compiles with the chroot's
# gcc-aarch64-linux-gnu (apt-get install -y gcc-aarch64-linux-gnu in it once), against its glibc 2.35 for ARM.
set -e
J=${J:-/root/jammy}
ARCH=${ARCH:-x86_64}
SRC=$(cd "$(dirname "$0")/../.." && pwd)            # lobby/
case $ARCH in
    x86_64)  B=${1:-/root/mvc2-lobby-jbuild};         CROSS="export CC=clang-15" ;;
    aarch64) B=${1:-/root/mvc2-lobby-jbuild-aarch64}
             CROSS="export CC=aarch64-linux-gnu-gcc; X='-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64'"
             chroot $J sh -c 'command -v aarch64-linux-gnu-gcc' >/dev/null || { echo "in $J: apt-get install -y gcc-aarch64-linux-gnu"; exit 1; } ;;
    *) echo "ARCH: x86_64 or aarch64"; exit 1 ;;
esac
mountpoint -q $J/mnt/c || mount --bind /mnt/c $J/mnt/c
mountpoint -q $J/proc || mount -t proc proc $J/proc
mountpoint -q $J/dev || mount --bind /dev $J/dev
chroot $J bash -c "
set -e
X=
$CROSS
mkdir -p $B
[ -f $B/build.ninja ] || cmake -S $SRC -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release \$X > $B.config.log 2>&1 || { tail -30 $B.config.log; exit 1; }
cmake --build $B 2>&1 | grep -E 'warning|error' || true
ls -la $B/mvc2_lobby
"
