# OrigamiRecomp

[![release](https://img.shields.io/github/v/release/gminustwo/origamirecomp?filter=v%2A&sort=semver&display_name=tag&label=release&color=orange)](https://github.com/gminustwo/origamirecomp/releases/latest)
[![downloads](https://img.shields.io/github/downloads/gminustwo/origamirecomp/total?label=downloads&color=brightgreen)](https://github.com/gminustwo/origamirecomp/releases)
[![Discord](https://img.shields.io/discord/1576040809227227343?label=Discord&logo=discord&logoColor=white&color=5865F2)](https://discord.gg/AxmxK2dmRR)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/rengar)

**OrigamiRecomp** runs *Paper Mario: The Origami King* (Nintendo Switch, 2020) natively on Windows, macOS
(Apple Silicon) and Linux, including the Steam Deck. The game's code is statically recompiled.

Chat and news: the project's Discord server, https://discord.gg/AxmxK2dmRR (also **DISCORD** on the start screen; bug
reports go on [Issues](https://github.com/gminustwo/origamirecomp/issues), below, and feature requests on
[Discussions](https://github.com/gminustwo/origamirecomp/discussions/categories/feature-requests)).
To support the project: [Buy Me a Coffee](https://buymeacoffee.com/rengar) (also **BUY ME A COFFEE** on the start
screen).

> [!NOTE]
> **No game files are included.** You need your own copy of Paper Mario: The Origami King for Nintendo Switch with
> its version 1.0.1 update. Nothing from the game is in this repository or in the release downloads; the game is
> recompiled on your PC from your files the first time you set it up.

> [!IMPORTANT]
> **Bug reports:**
>
> Use the **Bug report** form on [Issues](https://github.com/gminustwo/origamirecomp/issues/new/choose) and attach the
> log of the play session where the problem happened. Every start writes a new log, named by its date and time;
> [Reporting a problem](#reporting-a-problem) says where they are.

## Features

- 30 (the original), 60, 90, 120 or 144 frames per second, with the game's timers, battle rings and scripted events
  running at their own speed at every rate, and at full speed when your PC can't keep up with 30 or 60; V-Sync on or
  off
- Ultrawide and any aspect ratio: the world drawn as wide as the window, the HUD out at the screen's sides (or a 21:9
  frame's, or the 16:9 middle), and the menus and battles laid out for it (21:9 and 32:9)
- Any resolution up to 4K and beyond (Match display draws the game at your screen's own resolution; 4K, 5K or 8K on a
  smaller screen is supersampled), its 3D at full size instead of the Switch's stretched 1600 x 900, finer lighting
  (Fine lighting: 2x, or 3x for 4K and up), sharper shadows (Shadow detail: High, about 500-750 MB more graphics card
  memory), AMD FSR 1 upscaling, SMAA anti-aliasing, anisotropic texture filtering
- Handheld mode (Video tab): the game draws what a Switch draws away from its dock, its 3D at 1152 x 648 and the
  picture at 1280 x 720. Much lighter for the graphics card, and sharper than the docked picture scaled down on a
  720p or 800p screen
- Steam Deck presets (Video tab): **Performance**, 60 fps in Handheld mode at the screen's resolution (what a Deck
  starts with), and **Quality**, the full docked picture with SMAA at 30 fps
- Compact textures (Advanced tab): the game's ASTC textures, which most PC graphics cards can't read, kept as BC7 - a
  quarter of the memory of unpacking them. On by default for integrated graphics such as the Steam Deck's, whose
  memory is shared with the system, and for graphics cards with less than 5 GB of their own
- HDR, on a display with HDR turned on: flames, lamps and paper in bright sun go past white, up to the display's peak,
  with settings for peak brightness, paper white, HUD brightness and wider colors (F1 menu, Video tab)
- The game's button prompts drawn for your controller - Xbox, PlayStation, Switch, or keyboard and mouse - following
  your bindings, in the game's own style (F1 menu, Controls tab: Button icons; Auto follows what you used last)
- Full keyboard, mouse and controller rebinding; stick dead zones
- Motion controls: the 1,000-Fold Arms move as you tilt a controller with a gyro (DualSense, Switch Pro, Steam Deck,
  Steam Controller), as on the Switch. On a controller without one (Xbox), turn Motion controls off to move them with
  the stick: the Motion tab (Settings on the start screen, or the F1 menu in game), which also shows where the game's
  own setting is
- Fast-forward: hold the right stick in (or the key left of 1) and the game runs 4 times as fast - scenes, text and
  play alike; holding A meanwhile turns the pages of the game's text by itself. Speed (2x to 8x, or as fast as your
  computer goes) and hold or press-to-toggle on the Gameplay tab; the buttons on the Controls tab
- Skippable movies: Start or A ends the game's movies (the few scenes it plays as video), which the game itself never
  lets you skip (Gameplay tab: Skip movies). Its other scenes are played out as they go, with no end to jump to:
  fast-forward through those. The game's own Skip (B) on repeat trips such as the ropeway and the boat works as always
- Cheats (F1 menu, Cheats tab): infinite HP, max coins, infinite confetti, infinite battle ring time and ring moves
- Mods (F1 menu, Mods tab): game file (RomFS) mods made for emulators or a modded Switch - GameBanana's, however
  their archives are laid out - in the `mods` folder, switched on and off and put in order
- Saves from an emulator or a Switch: **Settings > Prelaunch > Import a save** on the start screen lists the saves
  your emulators keep on this computer
- Shader pre-load: the shaders you've seen built on the start screen, so nothing hitches the first time it's drawn
- Discord status: your Discord profile shows that you're playing, the place Mario is in, battles, and how long you've
  played, when the Discord app is running on the same computer (Gameplay tab: Discord status; on by default)
- Report bugs from inside OrigamiRecomp (F1 menu, or Settings on the start screen: Report a bug)

## Requirements

- **Windows:** Windows 10 or 11, 64-bit
- **macOS:** a Mac with Apple Silicon (M1 or newer) and macOS 15 or newer
- **Linux:** a 64-bit x86 distribution with glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36, Arch, SteamOS
  on the Steam Deck, ...)
- A graphics card with a Vulkan 1.1 driver or newer
- Your own Paper Mario: The Origami King game files with the **version 1.0.1 update**, **extracted**: a folder holding
  `exefs` and `romfs`. Most Switch emulators can extract them (with the update installed, use the game's
  "Extract Data" option, or your usual Switch tools), or the same files packed as a `.nup` package. OrigamiRecomp never
  asks for keys.

## Getting started

### Windows

1. Download `OrigamiRecomp-<version>-windows.zip` from
   [Releases](https://github.com/gminustwo/origamirecomp/releases) and extract it somewhere you can write to (e.g.
   Documents or a games folder - not Program Files).
2. Run `origamirecomp.exe`. The start screen asks for your game files: choose the folder that holds `exefs` and
   `romfs` (or your `.nup` package), then **Set up**. You can also type its path, or drag the folder or package onto
   the window. It recompiles the game on your PC. This happens once and takes a few minutes.
   **Use all processor cores**, above **Set up** (on by default), recompiles on every core of your CPU. If setup
   fails, or your PC freezes or restarts during it, turn it off: setup then uses half of the cores, which takes longer
   but is easier on the processor. It's also in Settings > Prelaunch.
3. Press **Play**.

Everything OrigamiRecomp writes - your saves, settings and logs (in `user`), the game files it set up - stays in its
own folder.

### macOS (Apple Silicon)

1. Download `OrigamiRecomp-<version>-macOS.dmg` from
   [Releases](https://github.com/gminustwo/origamirecomp/releases), open it and drag **OrigamiRecomp** onto
   **Applications**.
2. OrigamiRecomp isn't notarized by Apple, so macOS won't open it as downloaded. Open Terminal once and run
   `xattr -dr com.apple.quarantine /Applications/OrigamiRecomp.app` (again after each update): it clears
   the "downloaded from the internet" mark from the app and from the tools inside it that recompile the game.
3. Open it. The start screen works as on Windows: choose the folder that holds `exefs` and `romfs`, **Set up**, then
   **Play**.

Everything it writes goes to `~/Library/Application Support/io.github.origamirecomp`. More in
[docs/macos.md](docs/macos.md).

### Linux and Steam Deck

1. Download `OrigamiRecomp-<version>-linux-x86_64.AppImage` from
   [Releases](https://github.com/gminustwo/origamirecomp/releases) and make it executable (`chmod +x`, or in your file
   manager: Properties -> Permissions -> executable).
2. Run it. The start screen works as on Windows: choose the folder that holds `exefs` and `romfs`, **Set up**, then
   **Play**. On a Steam Deck, do this in Desktop Mode, then add the AppImage to Steam (Games -> Add a Non-Steam Game
   to My Library) to start it from Game Mode.

Everything it writes goes to `~/.local/share/origamirecomp`. If the AppImage won't start with a FUSE error, install
your distribution's `fuse3` package. If choosing the folder opens nothing, your desktop has no file chooser
OrigamiRecomp can use (it needs `xdg-desktop-portal` with a backend for your desktop, or `zenity`): type the folder's
path in **Or type its path** instead, or drag the folder onto the window. More in [docs/linux.md](docs/linux.md).

### Updating

The start screen checks for a new version and offers it: **UPDATE TO ...** next to PLAY installs it in place, keeping
your game files, saves and settings (on macOS it opens the download page). Turn the check off in Settings >
Prelaunch.

### Starting from a launcher (Steam, Playnite, ...)

- `--play` goes straight into the game, without the start screen.
- `--preload-shaders` builds the game's shaders first, with a progress bar, then starts the game.

Until the game files are set up, both open the start screen as usual.

**OrigamiRecomp's own menu** (graphics, controls, audio, cheats, quitting): **F1**, or on a controller both sticks
pressed in (or Back + Start). Fullscreen: F11 or Alt+Enter.

## Reporting a problem

The quickest way is from OrigamiRecomp itself: **Report a bug** in the F1 menu (or in Settings on the start screen)
asks the form's questions, fills in your setup and sends the report to
[Issues](https://github.com/gminustwo/origamirecomp/issues) with the log of the session you pick. You sign in with your
GitHub account (a code to enter at github.com/login/device), so the report is yours: GitHub tells you of replies, and
you can add screenshots there.

Or open an issue on the [Issues](https://github.com/gminustwo/origamirecomp/issues/new/choose) page and pick **Bug
report**: the form asks for what helps. Please check the open issues first, and report one problem per issue. What to
have at hand:

- **The version**: in the lower right corner of the start screen, e.g. "Version 0.0.3", and on the log's first line.
  A newer version may already fix it: the start screen offers it (**UPDATE TO ...**).
- **What happened and where**: the area (the banner names it when you enter) or the menu, battle, cutscene or start
  screen, and the moment; whether it happens every time, and how to get there.
- **The log (required)**: a bug report needs the log of the play session where the problem happened. Every start of
  OrigamiRecomp writes a new log, named by the date and time it started (`origamirecomp_2026-12-04_09-56-39.log`), and
  the newest 10 are kept - so a later start never overwrites the one you need, but if you started OrigamiRecomp again
  after the problem, pick the log from the session where it happened by its date and time. Drag it into the issue.
  The logs are in the `user/logs` folder:
  - Windows: next to `origamirecomp.exe`
  - macOS: `~/Library/Application Support/io.github.origamirecomp/user/logs`
  - Linux and Steam Deck: `~/.local/share/origamirecomp/user/logs`

  It notes your build, your PC and graphics card, your settings and what you change, each area you enter, the frame
  rate, and how the session ended. Your home folder is written as `~` (`%USERPROFILE%` on Windows), so you can attach
  it as it is.
- **Your setup**: the controller (and whether you start OrigamiRecomp through Steam or another launcher), your
  display, aspect ratio and frame rate, HDR and the upscaler, mods or a texture pack, your CPU and graphics card.
- **A screenshot or a short video** for anything you can see. For a graphics problem, press **F9** at the spot: it
  saves a capture of that frame in OrigamiRecomp's folder (zip it up).

Ideas and feature requests go on
[Discussions > Feature Requests](https://github.com/gminustwo/origamirecomp/discussions/categories/feature-requests)
instead, where others can upvote them; if someone asked already, upvote theirs.

## Credits

OrigamiRecomp started from TTYDRecomp (*Paper Mario: The Thousand-Year Door*), which is built on
[PrimeRecomp](https://github.com/gminustwo/primerecomp), a fork of [LAS Recomp](https://github.com/peiikai/LASRecomp)
by Peiikai (MIT). Fixes for packaged textures, depth clamping and audio draining come from
[OrigamiKingRecomp](https://github.com/WenVil/OrigamiKingRecomp) (MIT).

## Legal

OrigamiRecomp is a fan project. It is not affiliated with, endorsed by or sponsored by Nintendo or Intelligent
Systems. *Paper Mario* is a trademark of Nintendo. No game files, game code, assets or fonts are included - not in this
repository and not in release builds. You must provide your own legally obtained copy of the game.

## License

OrigamiRecomp's code is open source under the [MIT License](LICENSE) (copyright Peiikai, and the PrimeRecomp,
TTYDRecomp, OrigamiKingRecomp and OrigamiRecomp contributors for their changes). Third-party components keep their own
licenses: Dear ImGui (MIT), Vulkan Memory Allocator (MIT), SMAA (MIT), AMD FSR 1 (MIT), AMD's FSR API headers (MIT),
AMD's FSR 3 / 4 runtime in the Windows release (AMD's license, binary form only), bcdec (MIT), miniz (MIT), zstd's
decompressor (BSD), code ported from Ryujinx (MIT), the Baloo 2 font (SIL OFL 1.1), SDL 3 (zlib), FFmpeg (LGPL 2.1+,
linked dynamically), shaderc (Apache 2.0) and the game code generator's bundled tools (Python, Capstone, Unicorn,
lz4: their own licenses; Unicorn is under the GPL, run by the setup as a separate program). The license covers
OrigamiRecomp's code only - it grants nothing for Nintendo's game, which you must supply yourself.
