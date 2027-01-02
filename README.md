<div align="center">

<img src="resources/readme/banner.jpg" alt="MvC2 Recomp: Marvel vs. Capcom 2, native on Windows, Linux and Android, with rollback online" width="100%">

**Marvel vs. Capcom 2 (Original Xbox, NTSC-U), recompiled to a native program for Windows, Linux and Android.** Not an emulator: the game's own code runs directly on your CPU.

[![Release](https://img.shields.io/github/v/release/dalves408/mvsc2-recomp?label=Download&color=E21C24&logo=github)](https://github.com/dalves408/mvsc2-recomp/releases/latest) [![Downloads](https://img.shields.io/github/downloads/dalves408/mvsc2-recomp/total?color=2747C7)](https://github.com/dalves408/mvsc2-recomp/releases) [![Join the Discord](https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?logo=discord&logoColor=white)](https://discord.gg/3PEbG27wYU) [![License: MIT](https://img.shields.io/badge/License-MIT-FFD91A)](LICENSE)

**[Get started](#get-started)** · **[Play online](#playing-online)** · **[Features](#features)** · **[Controls](#controls)** · **[Report a problem](#reporting-a-problem)** · **[Build it](#building)**

</div>

> [!TIP]
> **The public server is live.** Update to 1.1.7, press **F1** (**MENU** on a touch screen), open **ONLINE** and join **USA West Lobby**: 16 slots, shared by players and spectators.
>
> **¿Hablas español?** The game now has a Spanish mod of its own: voices, menus and pictures in Latin American Spanish. Press **F1**, open the **GAME** tab and choose **Spanish mod**. [More about it](#mods).

<table>
<tr>
<td width="50%"><img src="resources/readme/fight-ryu-wolverine.jpg" alt="Ryu fires a Hadoken at Wolverine on the carnival stage" width="100%"></td>
<td width="50%"><img src="resources/readme/fight-spiderman-venom.jpg" alt="Venom bites Spider-Man on the airship stage" width="100%"></td>
</tr>
</table>

<div align="center"><sub>High render scale, the ScaleFX sprite filter and the optional hi-res stages.</sub></div>

> [!IMPORTANT]
> **This repo has no game data.** You need your own copy of the game, serial CC-007. The repo does not contain the disc image, the game's files, `default.xbe`, the C code generated from the game, or a built game.

## Get started

1. **Download** `MvC2-Setup-<version>.exe` from the [latest release](https://github.com/dalves408/mvsc2-recomp/releases/latest).
2. **Run it and choose your disc image** (`.iso` or `.xiso`) or a folder with the game's files. Tick the hi-res texture pack if you want it, and the Windows Firewall task for online play.
3. **Play.** Press **F1**, or **Back + Start** on a controller, for the settings.

**On Linux** (x86-64, with Vulkan): download `MvC2-Recomp-<version>-x86_64.AppImage`, make it executable and start it. **On Android** (10 or later, 64-bit ARM): download `MvC2-Recomp-<version>-Android.apk`, open it and allow the install. Both ask for your disc image on the first start and copy the game files from it.

<details>
<summary><b>All downloads, updating, moving and removing the game</b></summary>

Everything is on the [Releases](https://github.com/dalves408/mvsc2-recomp/releases) page:

- **`MvC2-Setup-<version>.exe`** installs the game (to `C:\Games\Marvel vs. Capcom 2` by default) and copies the game files from your own disc image (`.iso` or `.xiso`) or folder. Pointed at a folder that already has the game, it updates or repairs the program files and keeps your game files, saves and settings. Its optional **hi-res texture pack** task downloads the pack (634 MB) and installs it. Its **Windows Firewall** task opens the firewall for online play.
- **`MvC2-HiRes-Textures-<n>-Setup.exe`**, on the `textures-<n>` release, adds the hi-res texture pack to an installed game.
- **`MvC2-v<version>-Windows-x64.zip`** is the portable game for RecompLauncher, Decomp Buddy, or unzipping yourself. RecompLauncher sets the game up from your disc itself; otherwise the game does it on its first start (see Decomp Buddy).
- **`MvC2-Recomp-<version>-x86_64.AppImage`** is the game for Linux. It keeps the game files, saves and settings in a folder `MvC2Recomp` beside it (or in `~/.local/share/MvC2Recomp` when it can't write there). To update, replace the AppImage.
- **`MvC2-Recomp-<version>-Android.apk`** is the game for Android phones, tablets and handhelds. Install a newer one over it to update. Uninstalling it deletes its game files, saves and settings.
- **`MvC2-Server-x86_64.AppImage`** and **`MvC2-Server-aarch64.AppImage`** are only the room server, for Linux PCs and the 64-bit Raspberry Pi. You need one only to host a room there (see the [dedicated server guide](docs/DEDICATED_SERVER.md)).

The game is **portable**: everything it needs and everything it saves stays in its own folder. Your saves, settings and logs are in `data` inside it (`recompdata` when RecompLauncher installed the game, which brings over what was in `data` the first time), and there is no uninstaller, no entry in Windows' Apps list and nothing in the registry. To move the game, move the folder; to remove it, delete the folder and its Start menu and desktop shortcuts. Choose a folder you can write to (Setup refuses Program Files). Saves from 1.0.0 to 1.0.2, kept in `%LOCALAPPDATA%\MvC2Recomp`, aren't carried over.

Both Setups use the pack's `.bin` file (`MvC2-Textures-2-PC-DDS.bin`) placed beside them instead of downloading it, resume an interrupted download, and check the file's size and SHA-256 before installing. After a successful install they delete the download unless you choose to keep it for repairs (`/KEEPTEXTUREBIN=1` when installing silently).

</details>

<details>
<summary><b>Installing with Decomp Buddy, or from the ZIP</b></summary>

[![Install With Decomp Buddy](https://decompbuddy.com/install-button.svg)](https://decompbuddy.com/games)

[Decomp Buddy](https://decompbuddy.com) installs the Windows ZIP, `MvC2-v<version>-Windows-x64.zip` from the newest release (not the Setup), and starts `mvc2_recomp.exe` in the folder it unpacked it to. The ZIP is the same one RecompLauncher uses.

The game needs one file from your own copy of the game: the Original Xbox disc image of Marvel vs. Capcom 2, NTSC-U, serial CC-007 (`.iso` or `.xiso`; a full Redump image or a plain XISO), or a folder with the disc's files (the one that holds `default.xbe`). No BIOS or other system file is needed.

1. Give the disc image to Decomp Buddy, which puts it in the `Game Files` folder beside the game. (Unzipping by hand, put it in `Game Files` or beside `mvc2_recomp.exe`.)
2. Start `mvc2_recomp.exe`. On the first start it finds the image there, or, with none, asks for it with a file picker (choose the image, or `default.xbe` in a folder with the game's files).
3. It copies and checks the game files, with a progress window, into `game_files`, then the game starts. Your image is not changed and is not needed again.

If the image is not the supported version or is damaged, the game says why and lets you choose another file. Settings, saves and logs are in `data` beside the game; F1 opens the settings menu.

</details>

## Features

<table>
<tr>
<td width="50%" valign="top">

### 🌐 Rollback online
Rooms with a line, spectators and chat, a public server, or a direct match with a friend. [More below.](#playing-online)

</td>
<td width="50%" valign="top">

### 🎮 Your controller, as it is
Xbox, PlayStation, Switch Pro and most other pads, with rumble and analog triggers. The menus show the buttons of the device in your hands. Up to 4 controllers.

</td>
</tr>
<tr>
<td valign="top">

### 🖼️ A sharper picture
Three render scales, an upscaler, sprite filters, and an optional hi-res texture pack for the stages and menus.

</td>
<td valign="top">

### 🎵 Your own music
Put `.ogg`, `.mp3`, `.wav` or `.adx` songs in place of any of the game's tracks. [How to.](#custom-music)

</td>
</tr>
<tr>
<td valign="top">

### 📱 Windows, Linux and Android
The same game on a PC, a tablet, a phone or a handheld, and they all play each other online. [On Android.](#on-android)

</td>
<td valign="top">

### 🤖 A room of your own
Host a room on Windows, Linux, a Raspberry Pi or Docker, and run it from its web page: usage, pings, bots and updates. [How to](#hosting-a-room), and the [full server guide](docs/DEDICATED_SERVER.md).

</td>
</tr>
</table>

### Sprite filters

The same frame, without a filter and with ScaleFX. xBR and OmniScale are there too, with optional smoothing and sharpening. Stages are left alone.

<img src="resources/readme/sprite-filter.jpg" alt="Storm and Akuma close up: the original pixels on the left, ScaleFX on the right" width="100%">

### Everything in one menu

Press **F1** in the game for the picture, the sound, the controls and online play. To change a button, pick a move and press the button you want.

<table>
<tr>
<td width="50%"><img src="resources/readme/menu-video.jpg" alt="The VIDEO tab: render scale, upscaling, sprite filter and more" width="100%"></td>
<td width="50%"><img src="resources/readme/menu-controls.jpg" alt="The CONTROLS tab: a button for each move" width="100%"></td>
</tr>
</table>

### On Android

Play with a controller or on the touch screen. **MENU** opens the settings.

<img src="resources/readme/android-fight.jpg" alt="A fight on an Android tablet: the stick on the left, the buttons on the right, MENU in the corner" width="100%">

<table>
<tr>
<td width="56%"><img src="resources/readme/android-touch-editor.jpg" alt="The touch control editor: Smaller, Bigger, Remove, Reset and Done, with LB and RB to add" width="100%"></td>
<td width="44%"><img src="resources/readme/android-menu.jpg" alt="The GAME tab on Android: on-screen controls, screen rotation, Edit touch controls, Report a problem and Open music folder" width="100%"></td>
</tr>
<tr>
<td align="center"><sub>Move, resize, add or remove any control</sub></td>
<td align="center"><sub>Screen rotation, problem reports and your music folder in the GAME tab</sub></td>
</tr>
</table>

The on-screen controls can be turned off in the GAME tab. **Open border folder**, for your own art beside the picture, is in the VIDEO tab.

**On an SD card:** the first start asks where the game files go. Later, **Move to SD card** in the GAME tab moves them there with the hi-res textures, and **Move to built-in storage** moves them back. Every file is checked before the original is deleted. The app itself, your saves and your settings stay in built-in storage, so taking the card out costs no save.

<details>
<summary><b>The full feature list</b></summary>

- Online play with rollback netcode: rooms with a line, spectators and chat, a public room, your own room server, or a direct match with a friend (see Playing online).
- Direct3D 11 rendering on Windows and Vulkan on Linux and Android, with three render scales: Original, Medium and High (and Screen on Linux and Android, which matches the display).
- On Android, on-screen controls you can move, resize, add, remove or turn off (see On Android).
- An upscaler (Lanczos resampling and contrast-adaptive sharpening) for when the picture is shown larger than it is drawn.
- Sprite filters for the characters: xBR, OmniScale or ScaleFX, with optional smoothing and sharpening. Stages are left alone.
- An optional hi-res texture pack for stages and menus, installed by Setup or by its own addon (see Installing). The game also reads DDS or PNG files named by hashes of their colors and transparency from `texture_pack` beside the game or in `data\texture_pack`.
- Custom music: your own `.ogg`, `.mp3`, `.wav` or `.adx` songs in place of any of the game's tracks (see Custom music).
- Mods made for the Xbox version: other voices, pictures and menu words, switched on and off in the menu (see Mods).
- Borderless fullscreen or windowed, and a 4:3 picture, with borders beside it if you like, or a stretched one.
- Game speed locked at 60 FPS, because MvC2's speed is tied to its frame rate.
- Controllers through SDL3: Xbox, PlayStation 3/4/5, Switch Pro and most other pads work natively, with no Steam Input or DS4Windows needed. Up to 4 controllers, hot-plug, rumble and analog triggers. The menus show the buttons of the device you are using.
- A settings menu in the game (F1) for the picture, the sound, the controls and online play.
- A Setup that copies the game files from your own disc image or folder, a settings program (`config.exe`) with Video, Controls, Add-ons and Extras tabs, [RecompLauncher](https://recomplauncher.com/sdk) support up to Level 3, and [Decomp Buddy](https://decompbuddy.com) support.

</details>

## Playing online

Everyone in a room, and both players of a direct match, need the same version of the game. Your own save is never used or changed online: every match starts with everything unlocked.

### Rooms

<img src="resources/readme/online-public-server.jpg" alt="The ONLINE tab, with USA West Lobby in the list of servers" width="100%">

Press F1 and open the **ONLINE** tab. Set **Your name**, choose a room under **Servers found**, or type its address in **Server address**, then choose **Join the server**. The public room is in the list. **Search for servers** also finds rooms on your own network and on a VPN you share with friends, such as Tailscale, ZeroTier, Hamachi or Radmin.

A room plays one match at a time. The winner stays on and the next person in line takes the other side; everyone else watches and chats.

<img src="resources/readme/room.jpg" alt="A match in a room: the fight with both names above it, and the line and the chat beside it" width="100%">

<table>
<tr>
<td width="50%"><img src="resources/readme/winner.jpg" alt="The winner screen: both teams, how the fight ended, and the top of the room" width="100%"></td>
<td width="50%"><img src="resources/readme/board.jpg" alt="Between matches: who is next, their record against each other, the leaderboard and the latest results" width="100%"></td>
</tr>
<tr>
<td align="center"><sub>Every match ends with how it was won</sub></td>
<td align="center"><sub>Ratings, head-to-head records and stats while the next one loads</sub></td>
</tr>
</table>

<div align="center"><sub>A demo room with bots.</sub></div>

Until a match starts, you can play the game by yourself in the same window.

| To | Controller | Keyboard |
|---|---|---|
| Get in line | Y (hold Back and press Y while you are playing by yourself) | Click **Ready** in the panel |
| Leave the line | X (hold Back and press X while you are playing by yourself) | Click it again |
| Chat | Tap Back, then point at letters with the stick | T |
| Hide the panel | | F2 |

- **After a win** you have 10 seconds to stay for the next match (Y) or leave the queue (X). If you choose nothing, you stay.
- **Chat on your phone:** choose it in the panel and scan the code. The phone has to be on the same Wi-Fi as your PC.
- **Matches** run at Turbo speed, and a team is three different characters. Both players may pick the same one.
- **Pausing:** the player who pauses can change their buttons. Play goes on after a 3-second count, or by itself when the room's time limit is up (30 seconds, unless the room changed it).
- **Leaving** a match before the fight, or in its first 30 seconds, counts for nobody. Leaving later is a loss.
- **Vibration** follows your own setting, whatever the pause menu's Button Config shows.
- **Input delay** is the frames between pressing a button and the move. **Auto**, in the ONLINE tab, sets it from the ping and keeps adjusting it during the match, and each player has their own. The panel shows the ping between the two players and both delays.
- **Chat during your own fight:** press any button on the controller to get the controls back. What you typed stays there.
- **A match that doesn't start:** if the two games can't connect, the chat tells both players the likely reason and what to try. It is usually a firewall or a VPN.
- **A steady 60 FPS** matters more online, because a slow PC slows both players down. If yours can't keep up, **Online 60 FPS** (VIDEO tab) lowers the picture settings during online matches only. A sign beside a player's name shows a slow PC or a weak connection.

### Direct match

For two players without a room: in the **DIRECT** tab, one hosts and the other joins with the host's address. The host has to let UDP port 7000 through their router and Windows Firewall, unless you are on the same network or VPN.

### Hosting a room

Setup and the ZIP include the room server. Start **Marvel vs. Capcom 2 Server** from the Start menu (`mvc2_server.exe`): it runs in the notification area, and its menu opens the web page with the room's settings, players and chat tools. For players outside your network, forward port **7400, TCP and UDP**, to that PC. Never forward 7401, the web page's port. The releases also have the server for Linux as an AppImage (x86-64, and ARM for a Raspberry Pi), and as a Docker image, `ghcr.io/dalves408/mvc2-lobby`.

**Setting up a dedicated server?** The **[dedicated server guide](docs/DEDICATED_SERVER.md)** goes step by step through Windows, Linux, Raspberry Pi, Docker and Unraid: running it as a service, the first password, bots, updating and backups.

<img src="resources/readme/server-page.jpg" alt="The web page of a room server: the match on, and everyone in the room" width="100%">

**Usage** shows how busy the room is, what it takes from the PC and the network, and every player's ping. Click a player for a graph of theirs. The list of matches says what made one lag, or why it didn't start; point at a match's ping for each player's loss, delay and speed.

<table>
<tr>
<td width="50%"><img src="resources/readme/server-usage.jpg" alt="The Usage page: players, matches, ping, traffic and memory, with charts" width="100%"></td>
<td width="50%"><img src="resources/readme/server-pings.jpg" alt="The Usage page's list of players: time, matches, wins, and their ping now, on average and at its highest" width="100%"></td>
</tr>
</table>

**Bots** adds computer players to the room. People always go first in the line, and the bots learn from every fight. A server on Linux can run them itself, with its own copy of the game and its game files; a server on Windows can use bots that run on a Linux PC. You choose when they line up (only while few people are there, at certain hours, or only when someone writes `!bot`; `!bot` can also be made to work at any time, and `!bot !bot` has the bots fight each other once), which characters they pick, and whether their level follows each player.

<img src="resources/readme/server-bots.jpg" alt="The Bots page: how many, when they play, their level, and their results" width="100%">

**Settings** has the room's rules, which stages matches are played on, the chat's limits and hidden words, and **Updates**, which tells you when a newer server is out.

<div align="center"><sub>Demo rooms, with bots and simulated players.</sub></div>

### What others can see

- When it can, a match connects the two players' PCs directly, so **your opponent's PC learns your IP address**. If a direct connection isn't possible, the room's server passes the match along instead. Spectators only ever connect to the server.
- A room's server logs who joins, their IP addresses, the results, the chat, each game's version and system (Windows, Linux or Android), how the connection was during a match (ping, loss, input delay and speed), and one line when a game crashes, freezes or goes out of sync (see Reporting a problem).

## Controls

| Key | In the game | | Key | In the game |
|---|---|---|---|---|
| Arrow keys | D-pad | | Q / E | White / Black |
| Enter | Start | | 1 / 3 | Left / Right trigger |
| Backspace | Back | | W A S D | Left stick |
| Z / X / C / V | A / B / X / Y | | Left Shift / Left Ctrl | Left / Right thumb click |

The keyboard always counts as player 1, alongside any controller. The keys above are the defaults. On Windows, the Controls tab of the settings program (`config.exe`, "Marvel vs. Capcom 2 Settings" in the Start menu) gives each Xbox control a key and an alternate key.

To choose which button does which move, open F1 and the **CONTROLS** tab: pick a move, then press the button you want for it. **Swap buttons** there trades A with B, X with Y, or both, for a controller that has them the other way round. In an online room these settings go with you, whichever side you play.

Controllers are read through SDL3, so Xbox, PlayStation, Switch and most other USB or Bluetooth pads work as they are. Up to 4 take players 1-4 in the order they are connected; one that is unplugged frees its slot for the next. Buttons go by position, as on an Xbox pad:

| Controller | In the game |
|---|---|
| Bottom / right / left / top face button (Xbox A B X Y, PlayStation Cross Circle Square Triangle, Switch B A Y X) | A / B / X / Y |
| Left / right bumper (L1 / R1, L / R) | Black / White |
| Left / right trigger (L2 / R2, ZL / ZR) | Left / right trigger, analog |
| Sticks, stick clicks, D-pad | The same; the left stick also works as the D-pad |
| Start / Back (Options / Share or Create, + / -) | Start / Back |

The PlayStation touchpad, the Guide or PS button and other extra buttons do nothing, and the mouse pointer is hidden over the game window.

| Key | What it does |
|---|---|
| F1, or Back + Start on controller 1 | Settings menu: GAME, VIDEO, CONTROLS, ONLINE and DIRECT |
| Esc | "Do you want to quit?" |
| F11 or Alt+Enter | Switch fullscreen; the choice is remembered |

The game pauses while a menu is open, except in an online match. In a menu, Up/Down chooses, Left/Right changes, Enter or A confirms, and Esc or B closes. Render scale and hi-res textures apply when the menu closes.

Settings are saved in `data\settings.ini` in the game's folder: the video options and the hi-res texture switch in `[display]`, your keys in `[keys]`, Unlock everything and Fight rules in `[game]`. Saves are in `SaveData` beside it. `RECOMPLAUNCHER_MODE=bigpicture` starts fullscreen without changing the saved setting; `desktop` uses the saved setting.

## Unlock everything

Normally 24 characters are playable at first, and the other 32, the extra colors, the stages and the gallery artworks are bought with points in the Secret Factor shop. **Unlock everything** makes all of them available at once, including the three-of-the-same-character teams that open up once every character and color is unlocked (not in online matches, where a team is three different characters). Switch it on in the Extras tab of `config.exe`, the F1 menu, or RecompLauncher's settings. It takes effect the next time the game starts; the F1 menu says when a restart is needed.

Your save isn't changed. The game still records only what you've bought yourself, and switching the option off brings back exactly your own unlocks and points.

## Fight rules

The Xbox version changed a few things in the fight. **Fight rules** chooses the version fights play like:

- **US Dreamcast** (the default): the disc tournaments were generally played on.
- **Xbox**: as this version was made.
- **Arcade**: the original arcade game.

**US Dreamcast and Arcade** both undo these Xbox changes:

- Juggernaut keeps the extra damage of Cyttorak Power-Up after he tags out and back in.
- When a hyper combo freezes the screen, hits and the clock stay stopped for one frame longer, until the freeze is over.
- When a launched fighter is sent flying and the camera follows, the attacker left behind can be 16 units nearer the end of the stage.
- Servbot's buttons count during the pause of a hit while King Kobun's armor is on.

**US Dreamcast** only:

- Captain Commando's kick throw counts your button presses for 120 frames instead of 60. (Arcade keeps the Xbox limit. The arcade game had none, so the throw could drain a whole life bar.)

**Arcade** only, because the Dreamcast discs had already changed them:

- Cable's Hyper Viper Beam, Psimitar, Viper Beam and Crackdown, and Omega Red's Omega Destroyer on the ground, start with the attack before them still on record. Their damage is the same.
- Guile's Somersault Strike as a delayed or team hyper throws slower or faster blades, depending on the strength of the attack before it, and Sakura's delayed and team hypers keep the strength of her last attack.
- A projectile or helper that is hit doesn't stop for the pause of the hit.

It is US Dreamcast unless you change it, in the Extras tab of `config.exe`, the F1 menu, or RecompLauncher's settings, and takes effect the next time the game starts. For a direct online match both players need the same choice. In a room, the server decides (`arcade_rules` in its settings: 0 Xbox, 1 Arcade, 2 US Dreamcast, the default).

## Custom music

Put songs in the `music` folder beside the game (on Android, choose **Open music folder** in the menu's GAME tab), each named after the track it replaces (`menu.ogg`, `select.mp3`, `stage_01.wav` and so on); `music\README.txt` lists the names. To find a track's name, open the F1 menu while it plays: the red strip at the top shows it (for example `MUSIC: STAGE_05`).

Songs can be any sample rate, mono or stereo. At start the game converts them to ADX, the format of its own tracks, and plays them in place of the originals; your game files are not changed. A song loops when the track it replaces loops, from its start or from `loop_start` in `music\music.ini` (or an `.ogg` file's `LOOPSTART` tag). The converted songs are kept in `data\music_cache`, so only the first start after you add or change a song takes longer.

## Mods

**Spanish:** the fighters, the announcer and the menus in Latin American Spanish, as a mod of this project. Open the menu (F1, or **MENU** on a touch screen), and on the GAME tab choose **Spanish mod**: the game downloads it (about 40 MB), installs it and switches it on. Choose the same line twice to start the game again with it. On Windows, the Settings program has the same button on its ADD-ONS tab. **Mod** switches it off.

The game can also use other mods made for the Xbox version (NTSC) that replace voices, pictures or menu words. Unpack a mod into the `mods` folder beside the game, so that it has a folder of its own there (on Android, unpack it in the Files app, then choose **Open mods folder** in the menu's GAME tab and copy its folder there). Start the game: it uses the first mod it finds. To choose another or none, set **Mod** in the F1 menu's GAME tab and start the game again.

Your game files are not changed. You can play online with anyone, whether they use the mod, another one or none; online, the menus and the words of a fight stay the game's own. Other mods are not part of this project: get them from the people who made them. `mods\README.txt` lists what a mod can contain.

## Reporting a problem

Each run writes a log to `data\logs` in the game's folder (the last 20 runs are kept, 60 MB at most; online, every match is a run of its own). If the game freezes for 10 seconds or crashes, the log also records where each part of the game was at that moment, which is usually enough to find the cause. Logging runs in the background and doesn't affect the game's speed. Your Windows user name is blanked out in the log.

- **RecompLauncher:** its report button sends the newest log for you.
- **Android:** choose **Report a problem** in the menu's GAME tab. It gathers the logs, with names and addresses taken out, into one file to share or attach to the issue.
- **Linux:** attach the newest file from `MvC2Recomp/data/logs` to a new [GitHub issue](https://github.com/dalves408/mvsc2-recomp/issues), and say what happened.
- **Windows:** click **Report a problem** in the settings program (`config.exe`). It opens the logs folder with the newest log selected, and a new [GitHub issue](https://github.com/dalves408/mvsc2-recomp/issues) already filled in with the game version and your PC details. Say what happened, drag the log onto the page and submit it. GitHub needs a free account.

Report soon after the problem: after about 20 more matches or starts, the log will be gone.

In an online room, the server's log also gets one line when your game crashes, freezes or goes out of sync with the other player's: the time, the match, the game's version and where in the program it happened. The log itself stays on your PC unless you send it.

## Known issues

- **Not fully tested:** a full Arcade run, two players on one PC, saves across sessions, memory units, and Intel GPUs on the current build.
- **Linux and Android are new.** Tested on one Linux laptop and five Android devices. Not yet tested: Steam Deck.
- **Online play is new,** and has been tested between a few PCs so far. Please report a match that goes wrong (see Reporting a problem).
- **Watching on a slow PC:** if the PC is badly overloaded, a spectator's game can close as the next match loads. Join the room again.
- **Slow PCs:** an i7-2860QM with a GTX 560M runs fights at about 58 FPS at Original. Higher render scales may drop below 60, and the game then runs slower, because its speed is tied to its frame rate.
- **Renderer gaps:** no register combiners, and texture stages 1-3 are missing.
- **Crashes:** rare crashes and freezes stopped reproducing in repeated scripted runs after the threading fixes, but their exact cause was not proven.
- **Windows N** may need the Media Feature Pack.

## Building

<details>
<summary><b>Build the game from your own copy, the installer, and the room server</b></summary>

You need Windows 10 or 11 x64, Visual Studio 2022 C++ Build Tools, CMake, Python 3.12 with `capstone`, [SDL3](https://github.com/libsdl-org/SDL/releases) (the `SDL3-devel-<version>-VC.zip` package, 3.4.20 or later), and your own copy of the game. To build the installer you also need Inno Setup 6 and Pillow.

The scripts assume this layout. If yours differs, edit the paths in `scripts/regen.ps1`.

```
C:\Recomp\mvc2_pc              this repo
C:\Recomp\tools\xboxrecomp     the toolkit
C:\Recomp\tools\SDL3-3.4.20    SDL3-devel-3.4.20-VC.zip unpacked (or pass -DSDL3_DIR=<its cmake folder>)
C:\Recomp\MvsC2\extracted      your extracted game files (default.xbe and data)
```

1. **Toolkit.** Clone [sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp), check out commit `f0f8a46`, and apply every file in `patches/` in order. There is no 0006.

   ```powershell
   git -C C:\Recomp\tools\xboxrecomp checkout f0f8a46
   Get-ChildItem C:\Recomp\mvc2_pc\patches\*.patch | Sort-Object Name | ForEach-Object { git -C C:\Recomp\tools\xboxrecomp apply --ignore-whitespace --whitespace=nowarn $_.FullName }
   ```

2. **Game files.** Extract your own copy of the game to `C:\Recomp\MvsC2\extracted`.
3. **Generate the code.** Run `.\scripts\regen.ps1`, which takes about 15 minutes. It translates the game into `src/recomp/gen/`, which stays out of git, and stops with `FATAL` if a step fails.
4. **Build.**

   ```powershell
   cmake -S . -B build -G "Visual Studio 17 2022" -A x64
   cmake --build build --config Release -j 12
   ```

5. **Run.** Put a folder or junction named `game` next to `build\Release\mvc2_recomp.exe`, pointing at your extracted files. This developer build needs the Visual C++ runtime and shows FPS in the title bar.

### Installer

```powershell
python installer\gen_manifest.py C:\Recomp\MvsC2\extracted
python scripts\build_texture_pack.py --pc <folder of BC7 files> --android <folder of ASTC files> --revision 2
python scripts\build_installer.py --version 1.1.7
```

This builds the player version in `build_release`, with the C runtime linked in and developer switches ignored. It also keeps that build's `mvc2_recomp.exe` and `.pdb` in `out\symbols\<version>`. They are never shipped, but `python scripts\symbolize_log.py <log>` uses them to turn the code offsets in a player's freeze or crash report into function names. `build_texture_pack.py` packs the hi-res textures into two 7z `.bin` files, BC7 for PCs and ASTC for Android, and writes their sizes, SHA-256 and download links to `installer\texture_payload.iss`. `build_mod_pack.py` does the same for the Spanish mod (`installer\mod_payload.iss`; its two files go on a `spanish-<n>` release). `build_installer.py` then writes `MvC2-Setup-<version>.exe`, the texture addon `MvC2-HiRes-Textures-<n>-Setup.exe`, the portable ZIP (RecompLauncher and Decomp Buddy) and the `.bin` parts to `installer\Output`. They contain code or art from the game, so they must not be committed: the `.bin` parts go on a `textures-<n>` release, the rest on the game's release.

Keep the ZIP named `MvC2-v<version>-Windows-x64.zip`: RecompLauncher reads its `recomplauncher.json`, and Decomp Buddy picks the download for Windows by the `windows` in its name (it does not run installers, so it must not pick the Setup). `.decompbuddy.json` holds the game's Decomp Buddy page text and art. After publishing a release, tell Decomp Buddy so it checks now instead of within a day (it sends only the project link):

```powershell
curl.exe -fsS -X POST https://tanookistudios.com/api/decomp-ping -d "repo=https://github.com/dalves408/mvsc2-recomp"
```

### Room server

The server needs no game files and none of the toolkit. On Windows or Linux, with CMake 3.21 or later:

```
cmake -S lobby -B build_lobby -DCMAKE_BUILD_TYPE=Release
cmake --build build_lobby --config Release
```

`python lobby/tests/test_lobby.py <path to mvc2_lobby>` checks it. The AppImage and Docker scripts are in `lobby/packaging`. The game's Linux and Android packages are built with `port/linux/build_appimage.sh` and `port/android/build_apk.sh`.

</details>

## How it works

<details>
<summary><b>How the recompilation runs, and what is where in this repo</b></summary>

The Xbox executable is disassembled and translated to C, then built against a small runtime that stands in for the Xbox kernel, the NV2A GPU, the sound hardware and the USB pads.

1. The [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) toolkit parses the XBE, finds its functions and translates them to C.
2. The game writes NV2A pushbuffers directly. The toolkit's executor decodes them on its own thread and runs the game's vertex programs, and `src/gpu_backend.c` draws the result with Direct3D 11 on Windows. Linux and Android use Vulkan.
3. The window presents each frame on its own thread, so the display cannot hold up the game.
4. Input is an emulated Xbox USB gamepad, fed from SDL3 controllers and the keyboard.
5. Online, both PCs run the same game from the same inputs. When the other player's arrive late, the game goes back a few frames and runs them again with the right ones (rollback). Spectators run it too, from the inputs the server passes on.
6. Guest threads share one host core, like the console's one CPU, and code that relied on that is handled explicitly: raised IRQL exclusion, thread priorities, and read-modify-write instructions as one atomic step.

| Path | Contents |
|---|---|
| `src/` | Entry point, renderer, menus, netplay and the room's window, hand-written overrides |
| `port/` | The Linux and Android versions: window, sound, touch controls and packaging |
| `lobby/` | The room server, its web page, its tests, and the Linux and Docker packaging |
| `patches/` | Changes to the xboxrecomp toolkit, applied in order |
| `config/` | Extra function entry points for the recompiler |
| `installer/` | Setup scripts, disc importer, texture downloader, settings program |
| `scripts/` | Code generation and release build |
| `resources/` | Icon and version information |

</details>

## Credits and legal

- [sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp) provides the recompilation toolkit, under the MIT license.
- [SDL3](https://libsdl.org/) reads the controllers; `SDL3.dll` ships beside the game, under the zlib license.
- The sprite filters are ports of OmniScale by Lior Halphon, ScaleFX by Sp00kyFox and xBR by Hyllian, from [libretro/slang-shaders](https://github.com/libretro/slang-shaders), each under MIT; their notices are in `src/sprite_filter.c`.
- Custom music reads `.wav` and `.mp3` with [dr_wav and dr_mp3](https://github.com/mackron/dr_libs) by David Reid and `.ogg` with [stb_vorbis](https://github.com/nothings/stb) by Sean Barrett, both public domain (or MIT No Attribution); versions in `third_party/AUDIO_DECODERS.txt`.
- This project's own code is under the [MIT license](LICENSE). That license does not cover the game or anything generated from it.
- Marvel vs. Capcom 2 is the property of Capcom and Marvel. This project is unofficial and is not affiliated with either company.
