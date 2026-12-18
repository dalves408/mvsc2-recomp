#!/bin/bash
# docker_release.sh <version> [--push]: the room server's image for a release, ghcr.io/dalves408/mvc2-lobby:<version>
# and :latest, for PCs and servers (linux/amd64) and the Raspberry Pi and other ARM boards (linux/arm64, and
# linux/arm/v7 for 32-bit Raspberry Pi OS). One name: docker pull takes the one for its machine.
# Run where Docker runs (WSL here: wsl -u root -- bash lobby/packaging/docker_release.sh 1.1.0). The ARM images build
# under QEMU emulation (qemu-user-static and binfmt-support), and Docker needs the containerd image store, which
# holds all three under one tag.
# Without --push it only builds and checks the images. --push needs a login to ghcr.io first, with a token that may
# write packages; from Windows, without the token showing anywhere:
#   gh auth token | wsl -u root -- docker login ghcr.io -u dalves408 --password-stdin
# The package is private when first pushed: make it public once, in its settings on GitHub (Package settings, Danger
# Zone, Change visibility). Later pushes keep it public.
set -euo pipefail
V=${1:?usage: docker_release.sh <version> [--push]}
PUSH=${2:-}
case $V in [0-9]*.[0-9]*.[0-9]*) ;; *) echo "version: three numbers, as 1.1.0"; exit 1;; esac
IMG=ghcr.io/dalves408/mvc2-lobby
PLATFORMS=${PLATFORMS:-linux/amd64,linux/arm64,linux/arm/v7}
LOBBY=$(cd "$(dirname "$0")/.." && pwd)

docker buildx build --pull --platform "$PLATFORMS" -f "$LOBBY/packaging/Dockerfile" --build-arg VERSION="$V" \
    -t "$IMG:$V" -t "$IMG:latest" --load "$LOBBY"
# each one starts, answers --help (it exits 1 after) and runs on the machine it is for
for p in ${PLATFORMS//,/ }; do
    echo "== $p: $(docker run --rm --platform "$p" --entrypoint /bin/sh "$IMG:$V" -c 'uname -m; /usr/local/bin/mvc2_lobby --help 2>&1 | head -1' | tr '\n' ' ')"
done
echo "label version: $(docker inspect -f '{{index .Config.Labels "org.opencontainers.image.version"}}' "$IMG:$V")"

if [ "$PUSH" = "--push" ]; then
    docker push --all-platforms "$IMG:$V" 2>/dev/null || docker push "$IMG:$V"
    docker push --all-platforms "$IMG:latest" 2>/dev/null || docker push "$IMG:latest"
    echo "pushed $IMG:$V and :latest ($PLATFORMS)"
else
    echo "built only; add --push to publish"
fi
