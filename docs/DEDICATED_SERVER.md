# Running a dedicated server

A server is one **room**: players join it, wait in a line and play, and everyone else watches and chats. It is a small program that needs no game files and very little of the PC, so it can run on the PC you play on, a home server or NAS, a Raspberry Pi, or a rented Linux machine.

**Contents:** [Quick start](#quick-start) · [Ports](#ports) · [Windows](#windows) · [Linux and Raspberry Pi](#linux-and-raspberry-pi) · [Docker](#docker) · [Unraid](#unraid) · [Signing in to the web page](#signing-in-to-the-web-page) · [Joining the room](#joining-the-room) · [VPNs](#vpns) · [Bots](#bots) · [Updating](#updating) · [Backing up and moving](#backing-up-and-moving) · [Console commands](#console-commands) · [Problems](#problems)

## Quick start

1. **Get the server.** Everything is on the [Releases](https://github.com/dalves408/mvsc2-recomp/releases) page.

   | Where it runs | What to use |
   |---|---|
   | Windows | It comes with the game: `mvc2_server.exe`, from the Setup or the ZIP |
   | Linux PC or server (x86-64) | `MvC2-Server-x86_64.AppImage` |
   | Raspberry Pi 3, 4 or 5 with a 64-bit system | `MvC2-Server-aarch64.AppImage` |
   | Docker (x86-64, ARM64 and 32-bit ARM) | `ghcr.io/dalves408/mvc2-lobby` |

2. **Start it**, as described for your system below.
3. **Open its web page**, `http://localhost:7401` on the same PC, and sign in as `operator` ([the first password](#signing-in-to-the-web-page)). Set the room's name and size in **Settings**.
4. **For players outside your network**, forward port **7400**, both **TCP and UDP**, on your router to the server's PC.
5. **Tell players the address**: your public IP address or host name. On your own network the game's search finds the room by itself.

## Ports

| Port | Protocol | What it is for | Who should reach it |
|---|---|---|---|
| 7400 | TCP **and** UDP | The room. Over UDP the server also helps the two players of a match connect, and passes their match along when they can't connect directly | Players: forward both |
| 7401 | TCP | The web page that runs the room | You and your moderators. **Never forward it** |

The web page answers only the server's own PC, your local network or your VPN, depending on its `web_access` setting. To run the room from elsewhere, use a VPN such as Tailscale.

Players don't need to forward anything to join. A match goes directly between the two players' PCs when it can (UDP port 7000 on theirs), so each learns the other's IP address. When it can't, the server relays it, at about 20 KB/s each way.

## Windows

The Setup and the ZIP put the server beside the game.

- **With an icon:** start **Marvel vs. Capcom 2 Server** from the Start menu, or `mvc2_server.exe`. It runs in the notification area. Its menu opens the console and the web page, copies the address to join, and has **Start with Windows** and **Quit**.
- **In a terminal:** run `mvc2_server_cli.exe`, or `mvc2_server.exe -cli`.

When Windows asks about the firewall, allow the server on both private and public networks.

### As a Windows service

A service runs without anyone signed in. In a terminal opened **as administrator**, in the game's folder:

```
mvc2_server_cli.exe --install-service
```

`--data <folder>` and `--port <number>` are optional. The service is called `MvC2Lobby`, starts with Windows, and starts again if it stops by itself. Installing it also adds the firewall rules: the room's port from anywhere, the web page from the local network and VPNs only. To remove the service and its rules, and keep the room's data:

```
mvc2_server_cli.exe --uninstall-service
```

### Where its data is

`server` beside the program (`data` if a server older than 1.1.0 already kept it there), or `%ProgramData%\MvC2 Lobby` for the service. The log is `lobby.log` in the same folder.

## Linux and Raspberry Pi

The AppImage needs glibc 2.34 or later: Ubuntu 22.04, Debian 12, Fedora 35, 64-bit Raspberry Pi OS Bookworm, or newer. Use the `aarch64` file on a Raspberry Pi.

```sh
chmod +x MvC2-Server-x86_64.AppImage
./MvC2-Server-x86_64.AppImage
```

On a desktop this puts an icon in the panel's tray (it needs GTK 3 and libayatana-appindicator3, and on GNOME the AppIndicator extension). Without a desktop it runs in the terminal; `-cli` always does.

If the system says it can't mount the AppImage because FUSE is missing, put `APPIMAGE_EXTRACT_AND_RUN=1` in front of the command.

### As a service

This is the way for a dedicated machine. It works with systemd and SysVinit:

```sh
sudo ./MvC2-Server-x86_64.AppImage --install-service
```

It copies the program to `/usr/local/bin/mvc2_lobby`, makes a system user `mvc2-lobby`, and starts the server now and at every boot. You can add:

| Option | What it does |
|---|---|
| `--data <folder>` | Keeps the data somewhere other than `/var/lib/mvc2-lobby` |
| `--port <number>` | Uses another port than 7400 |
| `--web-access <who>` | Who can open the web page at first: `local`, `lan`, `vpn` or `lan+vpn` (the service's default) |

Its log, with the first password in it:

```sh
journalctl -u mvc2-lobby
```

(with SysVinit, `/var/log/mvc2-lobby.log`). If the machine has a firewall, open the room's port. With `ufw`:

```sh
sudo ufw allow 7400/tcp
sudo ufw allow 7400/udp
```

A rented machine often has a second firewall in its provider's control panel: open 7400 TCP and UDP there too, and leave 7401 closed. To remove the service and keep the data:

```sh
sudo mvc2_lobby --uninstall-service
```

### Where its data is

`/var/lib/mvc2-lobby` for the service, `~/.local/share/mvc2-server` otherwise.

## Docker

```sh
docker run -d --name mvc2-lobby --restart unless-stopped --network host \
  -e TZ=America/Los_Angeles -e MVC2_LOBBY_NAME="My room" \
  -v mvc2-lobby:/data ghcr.io/dalves408/mvc2-lobby:latest
```

The first password is in `docker logs mvc2-lobby`.

- **Use host networking**, as here. The web page decides who may open it by where a connection comes from, and behind Docker's port mapping that can be the wrong address. Host networking needs Docker on Linux; on Windows, use the Windows server.
- The data is in the volume `mvc2-lobby`. To use a folder instead, let the container's user (1000) write to it: `sudo mkdir -p /srv/mvc2-lobby && sudo chown 1000 /srv/mvc2-lobby`, then `-v /srv/mvc2-lobby:/data`.

With Docker Compose:

```yaml
services:
  mvc2-lobby:
    image: ghcr.io/dalves408/mvc2-lobby:latest
    container_name: mvc2-lobby
    network_mode: host
    restart: unless-stopped
    volumes:
      - mvc2-lobby:/data
    environment:
      TZ: "America/Los_Angeles"
      MVC2_LOBBY_NAME: "My room"
volumes:
  mvc2-lobby:
```

These settings are read on the **first run only**. After that, change them on the web page. They work without Docker too.

| Variable | What it sets |
|---|---|
| `MVC2_LOBBY_NAME` | The room's name |
| `MVC2_LOBBY_MAX` | How many people fit, players and spectators together |
| `MVC2_LOBBY_PORT` | The room's port (7400) |
| `MVC2_LOBBY_STREAKCAP` | Wins in a row after which the winner goes to the back of the line (0: no limit) |
| `MVC2_LOBBY_SELECT` | Seconds to choose characters |
| `MVC2_LOBBY_MOTD` | The message people see when they join |
| `MVC2_LOBBY_WEB_PORT` | The web page's port (7401) |
| `MVC2_LOBBY_WEB_ACCESS` | Who can open the web page: `local`, `lan`, `vpn` or `lan+vpn` |
| `MVC2_LOBBY_ADMIN_PASSWORD` | The operator's first password, instead of a random one in the log |
| `MVC2_LOBBY_BIND` | Answer on this one address of the computer only (from the version after 1.1.3) |

**Fight rules:** a room plays by the US Dreamcast rules unless you choose Xbox or Arcade on the web page's settings (from the version after 1.1.3). A room set up before keeps what its settings say.

To build the image yourself, from a copy of this repository:

```sh
cd lobby
docker build -f packaging/Dockerfile -t mvc2-lobby .
```

## Unraid

Copy [`mvc2-lobby.xml`](../lobby/packaging/unraid/mvc2-lobby.xml) to `/boot/config/plugins/dockerMan/templates-user/my-mvc2-lobby.xml` on the server. Then open **Docker > Add Container**, choose the template **mvc2-lobby**, and apply. The data goes to `/mnt/user/appdata/mvc2-lobby`.

## Signing in to the web page

Open `http://localhost:7401` on the server's PC, or `http://<the server's address>:7401` from your network or VPN if `web_access` allows it. The account is `operator`.

- **Started with an icon** (Windows, or a Linux desktop): choose **Open the web page** in the icon's menu. The first time, it asks you to create the password.
- **Started any other way:** the first run makes a random password and writes it in the log. Change it on the **Team** page.
- **Forgotten:** use the console command `passwd operator <new password>`.

On the **Team** page you can add moderators, who look after the chat and the players without being able to change the room's settings.

<img src="../resources/readme/server-page.jpg" alt="The web page of a room server: the match on, and everyone in the room" width="100%">

## Joining the room

In the game press **F1** (**MENU** on a touch screen) and open **ONLINE**. Rooms on your own network are listed under **Servers found**. Otherwise players type the address in **Server address** and choose **Join the server**.

Players in a room need the same version of the game. The room takes on the version of whoever joins it first when it's empty, or the one in its settings.

## VPNs

Players can join through a VPN the server is on, with no port forwarded: Tailscale, ZeroTier, LogMeIn Hamachi, SoftEther VPN, NetBird or Radmin VPN. Nothing needs setting: when it starts, the server's log names each VPN it finds and the address to join at there.

For the web page, `vpn` covers Tailscale, NetBird, Hamachi and Radmin VPN. ZeroTier and SoftEther use local network addresses, so they count as `lan`.

## Bots

Bots are computer players for when there aren't enough people. They're off at first, and people always go first in the line. The web page's **Bots** page has all their settings.

A bot is a copy of the game, so unlike the server it needs the game files from your own disc.

### Run by the server itself (x86-64 Linux)

1. Put the game, `MvC2-Recomp-<version>-x86_64.AppImage`, in a folder the server's user can write to, and make it executable.
2. Beside it, make the folder `MvC2Recomp/game_files` and copy the disc's files into it, so that `MvC2Recomp/game_files/default.xbe` is there. A `game_files` folder from an installed game is the same thing.
3. Stop the server and set the game's full path in `lobby.ini`, in the server's data folder:

   ```
   bot_program=/home/me/mvc2/MvC2-Recomp-1.1.3-x86_64.AppImage
   ```

4. Start the server, and choose how many bots you want on the **Bots** page.

This is for a server you start yourself from its AppImage. With Docker or the installed service, use bots on another PC instead: those can't see your folders. Each bot runs the whole game: count on about one processor core for each while it plays. If the PC can't keep up, the server's log says it is too slow for 60 frames a second: use fewer bots, or a faster PC.

### On another PC

This works with any server, Windows and Docker included. The other PC runs Linux and has the game set up as above.

1. On the **Bots** page, under **Bots on other PCs**, choose **Add one**, then **Set up**. It shows three lines, with the bot's ID and key.
2. On the other PC, start the game with those lines and the room's address:

   ```sh
   MVC2_LOBBY_ID=<id> MVC2_BOT_KEY=<key> RECOMP_HEADLESS=1 \
     ./MvC2-Recomp-1.1.3-x86_64.AppImage --lobby <the server's address>:7400
   ```

Keep the key to yourself: whoever has it can play as that bot.

Bots must be the same version of the game as the players, so update them when you update the server.

## Updating

The server looks on GitHub once a day for a newer version, and tells you on the web page under **Settings > Updates**. It never updates by itself. Your settings, accounts, bans and history are kept.

| How it runs | How to update |
|---|---|
| Windows, from the release | The button under **Updates** |
| Linux, started from the AppImage | The button under **Updates** (it also updates a bot's AppImage) |
| Linux service | Download the new AppImage and run it with `--install-service` again, with the same options as the first time |
| Docker | Get the new image and make the container again, as below |
| Unraid | **Docker > Check for Updates**, then **apply update** |

For Docker, then the same `docker run` command as before:

```sh
docker pull ghcr.io/dalves408/mvc2-lobby:latest
docker rm -f mvc2-lobby
```

With Compose: `docker compose pull && docker compose up -d`.

An update ends the match that is on, so pick a quiet moment. Players' games connect again by themselves.

## Backing up and moving

Everything is in the data folder: `lobby.ini` (settings), `accounts.txt`, bans, results and what the bots learned. Stop the server and copy the folder. To move the room, put that folder in place on the new machine before starting the server there. Keep it private: it has the players' IP addresses and the accounts.

## Console commands

Type them in the server's own window, or, on Linux, send them to a running server:

```sh
sudo mvc2_lobby console --data /var/lib/mvc2-lobby status      # the service
./MvC2-Server-x86_64.AppImage console status                   # started from the AppImage
docker exec -it mvc2-lobby mvc2_lobby console --data /data     # Docker
```

With no command after it, `console` stays open for several (Ctrl+D leaves it).

| Command | What it does |
|---|---|
| `help` | Lists the commands |
| `status` | Who is in the room, with their numbers, and the line |
| `say <text>` | Writes in the chat as the server |
| `kick <n> [reason]` | Removes someone (`<n>` is their number in `status`) |
| `ban <n> <minutes> [reason]` | Bans someone; 0 minutes is for good |
| `bans`, `unban <install ID or IP>` | Lists the bans, lifts one |
| `mute <n>`, `unmute <n>` | Stops someone's chat, or allows it again |
| `move <n> <place>`, `out <n>` | Moves someone in the line, or takes them out of it |
| `pause`, `resume` | Holds the line, or lets it go on |
| `void` | Ends the match with no result |
| `set <setting> <value>` | Changes a setting |
| `accounts`, `passwd <account> <new password>` | The web page's accounts |
| `quit` | Stops the server |

## Problems

- **Players outside can't join.** Check that 7400 is forwarded as TCP and as UDP, to the right PC, and allowed in its firewall. Try from another network, such as a phone's: many routers can't reach their own public address from inside. If your provider shares one public address between customers (CGNAT), forwarding can't work: use a VPN, or a rented machine.
- **People join, but matches don't start or lag.** Check UDP 7400 as well as TCP. **Usage** on the web page says for each match what made it lag, or why it didn't start.
- **The web page doesn't open.** It answers only where `web_access` allows. On the server's own PC, `http://localhost:7401` always works.
- **"Another version" when joining.** The player's game and the room's differ: update the older one.
- **The bots don't start.** The **Bots** page says why at the top.

Building the server from source is in the [README](../README.md#building), and what a server records about its players is under [What others can see](../README.md#what-others-can-see).
