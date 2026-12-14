#!/bin/bash
# jammy_build.sh [build dir]: build the Linux server in an Ubuntu 22.04 chroot (glibc 2.35), so the AppImage runs on
# distros from 2022 on. As root in WSL; the chroot is J (default /root/jammy, the one the Halo 2 server builds in), with
# clang-15, cmake and ninja. The binary needs only glibc: the tray's GTK and AppIndicator are loaded when it starts.
set -e
J=${J:-/root/jammy}
SRC=$(cd "$(dirname "$0")/../.." && pwd)            # lobby/
B=${1:-/root/mvc2-lobby-jbuild}
mountpoint -q $J/mnt/c || mount --bind /mnt/c $J/mnt/c
mountpoint -q $J/proc || mount -t proc proc $J/proc
mountpoint -q $J/dev || mount --bind /dev $J/dev
chroot $J bash -c "
set -e
export CC=clang-15
mkdir -p $B
[ -f $B/build.ninja ] || cmake -S $SRC -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release > $B.config.log 2>&1 || { tail -30 $B.config.log; exit 1; }
cmake --build $B 2>&1 | grep -E 'warning|error' || true
ls -la $B/mvc2_lobby
"
