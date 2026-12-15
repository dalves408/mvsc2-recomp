# The MvC2 lobby server in a container. Build from the lobby folder:
#   docker build -f packaging/Dockerfile -t mvc2-lobby .
# Run (host networking, so the web UI sees who is really asking; see packaging/README.md):
#   docker run -d --name mvc2-lobby --network host -v /srv/mvc2-lobby:/data mvc2-lobby
FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends cmake gcc libc6-dev make \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt embed.cmake mvc2_lobby.c lobby_crypto.c lobby_web.c lobby_stats.c lobby_tray_linux.c lobby_qr.c webui.html ./
COPY packaging/mvc2-server.png packaging/
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j && strip build/mvc2_lobby

FROM debian:bookworm-slim
# tzdata: the log's times in the TZ given to the container (Unraid passes its own)
RUN apt-get update && apt-get install -y --no-install-recommends tzdata && rm -rf /var/lib/apt/lists/*
RUN useradd --system --uid 1000 --home-dir /data lobby && mkdir -p /data && chown lobby /data
COPY --from=build /src/build/mvc2_lobby /usr/local/bin/mvc2_lobby
USER lobby
VOLUME /data
# 7400: the game (TCP and UDP; let both in through the router for players outside). 7401: the web UI (never forward it).
EXPOSE 7400/tcp 7400/udp 7401/tcp
ENV MVC2_LOBBY_DATA=/data \
    MVC2_LOBBY_WEB_ACCESS=lan+tailscale
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/mvc2_lobby", "--data", "/data"]
