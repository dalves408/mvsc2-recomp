# The MvC2 lobby server in a container. Released as ghcr.io/dalves408/mvc2-lobby (packaging/docker_release.sh).
# Run (host networking, so the web UI sees who is really asking; see docs/DEDICATED_SERVER.md):
#   docker run -d --name mvc2-lobby --network host -v /srv/mvc2-lobby:/data ghcr.io/dalves408/mvc2-lobby
# Build it yourself from the lobby folder:
#   docker build -f packaging/Dockerfile -t mvc2-lobby .
FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends cmake gcc libc6-dev make \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt embed.cmake mvc2_lobby.c lobby_crypto.c lobby_web.c lobby_stats.c lobby_net.c lobby_usage.c lobby_bots.c lobby_update.c lobby_version.h lobby_tray_linux.c lobby_qr.c lcd_mvc2.c webui.html chat_words.txt ./
COPY lcdserverhub/ lcdserverhub/
COPY packaging/mvc2-server.png packaging/
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j && strip build/mvc2_lobby

FROM debian:bookworm-slim
ARG VERSION=dev
# source: GitHub links the registry's package to the repository with it
LABEL org.opencontainers.image.title="MvC2 room server" \
      org.opencontainers.image.description="The lobby room for the Marvel vs. Capcom 2 recomp: a line where the winner stays, spectators, chat, and a web page to run it. No game code." \
      org.opencontainers.image.source="https://github.com/dalves408/mvsc2-recomp" \
      org.opencontainers.image.licenses="MIT" \
      org.opencontainers.image.version="${VERSION}"
# tzdata: the log's times in the TZ given to the container (Unraid passes its own)
# curl, ca-certificates: looking on GitHub for a newer version (lobby_update.c)
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl tzdata && rm -rf /var/lib/apt/lists/*
RUN useradd --system --uid 1000 --home-dir /data lobby && mkdir -p /data && chown lobby /data
COPY --from=build /src/build/mvc2_lobby /usr/local/bin/mvc2_lobby
USER lobby
VOLUME /data
# 7400: the game (TCP and UDP; let both in through the router for players outside). 7401: the web UI (never forward it).
EXPOSE 7400/tcp 7400/udp 7401/tcp
ENV MVC2_LOBBY_DATA=/data \
    MVC2_LOBBY_DOCKER=1 \
    MVC2_LOBBY_WEB_ACCESS=lan+tailscale
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/mvc2_lobby", "--data", "/data"]
