#!/bin/bash
# docker_release.sh <version> [--push]: the room server's image for a release, ghcr.io/dalves408/mvc2-lobby:<version>
# and :latest. Run where Docker runs (WSL here: wsl -u root -- bash lobby/packaging/docker_release.sh 1.1.0).
# Without --push it only builds and checks the image. --push needs a login to ghcr.io first, with a token that may
# write packages; from Windows, without the token showing anywhere:
#   gh auth token | wsl -u root -- docker login ghcr.io -u dalves408 --password-stdin
# The package is private when first pushed: make it public once, in its settings on GitHub (Package settings, Danger
# Zone, Change visibility). Later pushes keep it public.
set -euo pipefail
V=${1:?usage: docker_release.sh <version> [--push]}
PUSH=${2:-}
case $V in [0-9]*.[0-9]*.[0-9]*) ;; *) echo "version: three numbers, as 1.1.0"; exit 1;; esac
IMG=ghcr.io/dalves408/mvc2-lobby
LOBBY=$(cd "$(dirname "$0")/.." && pwd)

docker build --pull -f "$LOBBY/packaging/Dockerfile" --build-arg VERSION="$V" -t "$IMG:$V" -t "$IMG:latest" "$LOBBY"
# the image starts, answers --help and says what version it is
docker run --rm --entrypoint /usr/local/bin/mvc2_lobby "$IMG:$V" --help 2>&1 | head -3 || true   # help exits 1
echo "label version: $(docker inspect -f '{{index .Config.Labels "org.opencontainers.image.version"}}' "$IMG:$V")"
docker image ls "$IMG" --format '{{.Repository}}:{{.Tag}} {{.Size}}'

if [ "$PUSH" = "--push" ]; then
    docker push "$IMG:$V"
    docker push "$IMG:latest"
    echo "pushed $IMG:$V and :latest"
else
    echo "built only; add --push to publish"
fi
