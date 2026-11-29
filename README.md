<div align=center>

<img src="app/icon.jpg" alt="FightingNX" width="25%">

# FightingNX

**Fight Night Champion (Xbox 360), running natively on the Nintendo Switch.**

A static recompilation: the game's code is translated to native ARM64 ahead of time, nothing is emulated.

</div>

> [!IMPORTANT]
> **No game files are included, and none are ever downloaded.** You need **your own copy** of Fight Night Champion
> for Xbox 360 (a disc you own, dumped yourself). The installer builds the Switch version from your copy, on your own
> PC. Keep what it makes private: don't share the built NRO or your game files.

## What works

- Boots, menus, cutscenes and full fights at **30 fps** on the Switch.
- Clean audio in menus and fights.
- Fights can run a little slow in heavy moments (the simulation needs more CPU than the Switch has; see
  [Performance](#performance)). Making them full speed is the main work in progress.

Known issues: the arena crowd in the stands is dark/missing, fighter shadows on the canvas are missing, and some
custom gear textures need work. Details and measurements: [`docs/fnc/stage3.md`](docs/fnc/stage3.md).

## Install

You need:

- A **Windows 10 or 11 PC** (64-bit) with about **40 GB** free and an internet connection for the first setup.
- **Your Fight Night Champion dump**: the extracted disc folder with `default.xex`, `data` and `databigs`
  (media ID `2DC50868`, executable version `0.0.0.3`).
- A **Switch with custom firmware** (Atmosphère) and an SD card with ~8 GB free.

Then:

1. **Download this repository** (green *Code* button → *Download ZIP*, then unzip it, or `git clone`).
2. **Double-click `Install FightingNX.cmd`.** The first time, it installs the build tools it needs (Python, Git,
   Visual Studio Build Tools, LLVM and devkitPro) from their official sources. Windows will ask for permission a
   few times; devkitPro's own installer opens once (keep its defaults and tick *Switch Development*).
3. In the window that opens, **choose your game folder** and click **Build**. The first build takes about
   30-60 minutes (it uses fewer parallel jobs on PCs with less memory). If it stops, run it again: it continues
   where it stopped. There is no shader capture step: the game's shaders (about 1,800) are taken straight from
   your copy's files.
4. Click **Open SD card folder** and copy the `switch` folder to the **root of your SD card**.
5. On the Switch, open the **Homebrew Menu through a game** (hold **R** while starting any game) and start
   **FightingNX**. Starting it from the album applet does not give it enough memory.

### Optional: more speed with a 4-core forwarder

Homebrew started from the Homebrew Menu gets 3 of the Switch's 4 CPU cores. A HOME menu forwarder made with
**Sphaira** can give FightingNX all 4, which makes fights noticeably smoother (audio dropouts and stutters
disappear, the fight simulation runs faster):

1. Open **Sphaira**, then *Menu (Y) → Advanced → Install options* and enable installing for the system you use.
2. Select FightingNX and press *Options (X) → Install forwarder* (tested with Sphaira 1.0.0, whose forwarders get
   all 4 cores).
3. Start FightingNX from its new icon on the HOME menu. Its log says
   `core layout (fnc-nx): every guest thread on cores 0-3` when it has all four.

> [!WARNING]
> Installing anything that isn't from Nintendo can get a console banned if it goes online with that system.
> Do this on **emuMMC** that you keep offline from Nintendo, not on the system you play online with.

## Performance

Fight Night Champion runs its fight simulation at a fixed 60 ticks per second. The log reports what the console
manages (`[FNC timing] ticks`): menus hold 60, fights currently drop to about 33-58 in heavy moments, which plays
as slow motion. Measured in a scripted Fight Now on a stock Switch:

| | 3 cores (Homebrew Menu) | 4 cores (forwarder) |
|---|---|---|
| Frame rate | 30 fps | 30 fps |
| Late frames / 10 s | 7-21 | 0-1 |
| Audio dropouts / 10 s | 5-17 | 0-1 |
| Fight speed | ~50 % | ~57 % |

## Troubleshooting

| Problem | What to do |
|---|---|
| Setup says **winget is missing** | Install *App Installer* from the Microsoft Store, then run `Install FightingNX.cmd` again. |
| The build stops | The window shows why; the full log is `out/installer/installer.log`. Run it again to continue. |
| **"lld: unable to find library -lkernel32"** while building the shader tools | Fixed in the current installer (it no longer uses MSYS2's clang64). Download FightingNX again and run `Install FightingNX.cmd`. |
| **"This build supports media 2DC50868"** | Your dump is a different version of the game. Only this one is supported for now. |
| The game closes or freezes on the Switch | Check you started it through a game (hold R), not the album. Logs: `sdmc:/switch/fnc-nx/logs/`. |
| Something else | Open an [issue](../../issues) with the log. Don't attach game files. |

## How it works

- [ReXGlue](https://github.com/rexglue/rexglue-sdk) translates every PowerPC function of the game's executable to
  C++ ahead of time; the C++ is compiled for ARM64 (Switch) or x86-64 (Windows). Nothing is emulated at run time.
- The ReXGlue runtime stands in for the Xbox 360's kernel services (files, threads, memory, input, audio).
- **Renut**, a Direct3D-level renderer, draws through deko3d on the Switch instead of emulating the Xbox 360's GPU.
- The game's shaders are taken from your copy's own archives (`tools/fnc_extract_shaders.py`) and translated for the
  Switch during the build.
- The game-specific fixes (the function list, the SDK patch and the frame-rate work) come from
  [FNC Reborn](https://github.com/whompay/FNCReborn), the Windows recompilation of the game; the Switch work builds on
  [sa2-nx](https://github.com/ChanseyIsTheBest/sa2-nx).

## For developers

- **Switch build:** `tools\win\build_switch.ps1 -NoNvk` (see [`docs/fnc/stage3.md`](docs/fnc/stage3.md)). The NRO goes
  to `sdmc:/switch/fnc-nx/` with your game files in `game_root/` next to it.
- **Console tests:** `tools\win\switch_auto_test.py` uploads a build, starts it (`--launch forwarder` for a 4-core
  forwarder), plays a scripted fight and pulls the logs and profile. [`docs/switch-testing.md`](docs/switch-testing.md).
- **PC bench:** [`docs/fnc/stage1.md`](docs/fnc/stage1.md); the Windows build is for diagnosing and validating the
  Switch port.
- **Renderer and shaders:** [`docs/fnc/stage2.md`](docs/fnc/stage2.md).

The general sa2-nx documents in [`docs/`](docs) describe the shared tools; where they name Sonic Adventure 2 files,
use your Fight Night Champion dump instead.

## Contributing

Contributions are welcome, especially CPU performance (the fight simulation), rendering (crowd, shadows), audio,
and testing on real consoles.

- Open an issue with the problem, your hardware or scene, and how to reproduce it. Attach the console log or profile.
- Keep changes focused; include before-and-after measurements for performance or audio changes, and the scene for
  renderer changes. Run the PC or Switch checks before opening a pull request.
- **Never** commit or upload game files, extracted assets, shaders, built NROs or save files.

## Credits and licences

- [sa2-nx](https://github.com/ChanseyIsTheBest/sa2-nx) by ChanseyIsTheBest: the Switch SDK fork, tools and the Renut
  integration this port is built on (GPL-3.0, see [`LICENSE`](LICENSE)).
- [FNC Reborn](https://github.com/whompay/FNCReborn): the game's function list, SDK patch and hooks (Apache-2.0, see
  [`NOTICE.fnc-reborn`](NOTICE.fnc-reborn)).
- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk), reNut by masterspike52 (through banjo-nx), plume,
  XenosRecomp, libmspack and the other libraries under `app/thirdparty` and `sdk/thirdparty`, each under its own
  licence.

Fight Night Champion is a trademark of Electronic Arts. This project is not affiliated with or endorsed by Electronic
Arts, Microsoft or Nintendo.
