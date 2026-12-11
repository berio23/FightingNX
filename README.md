<div align=center>

<img src="app/icon.jpg" alt="FightingNX" width="22%">

# FightingNX

### Fight Night Champion, recompiled for the Nintendo Switch.

**A Switch port by [berio23](https://github.com/berio23).**

Fights at up to 60 fps, the full arena crowd, clean audio, and a mod menu of its own.

Not an emulator: the Xbox 360 game's code is translated to native ARM64 ahead of time, on your own PC, from your own
copy.

<br>

<img src="docs/images/installer.png" alt="The FightingNX installer: a boxing ring with the build's stages as rounds" width="78%">

<sub>The installer. Every stage of the build is a round; the bell rings when your Switch build is ready.</sub>

</div>

<br>

> [!IMPORTANT]
> **No game files are included, and none are ever downloaded.** You need **your own copy** of Fight Night Champion
> for Xbox 360 (a disc you own, dumped yourself). The installer builds the Switch version from it on your PC. Keep
> what it makes private: don't share the built NRO or your game files.

## What you get

| | |
|---|---|
| **60 fps fights** | Twice the retail frame rate, with the game running at its correct speed (the round clock matches the PC version). |
| **The full crowd** | Every seat filled, as on the Xbox 360. |
| **Clean audio** | In menus and in fights. |
| **Overclock, built in** | One tick in the installer. The game raises the Switch's clocks itself while it runs: no sys-clk, nothing else to install. |
| **Unlock all** | Every fighter and every arena in Fight Now, including the one the game hides. Your save is never touched. |
| **Mod menu** | Hold **−** for 3 seconds, in menus or mid-fight. |

Still in the works: fighter shadows on the canvas are missing, some trunks render see-through now and then (it
depends on the pair the game picks for the fight), and a few heavy scenes drop to 30 fps. Details:
[`docs/fnc/stage3.md`](docs/fnc/stage3.md).

## Install

### Video guide

The whole install in 4 minutes, from the download to the HOME menu icon for all 4 CPU cores, with chapters for
every step.

<table>
<tr>
<td align="center" width="50%">
<a href="https://youtu.be/_yU0iAix2l4"><img src="https://img.youtube.com/vi/_yU0iAix2l4/maxresdefault.jpg" alt="FightingNX install guide in English (YouTube)"></a>
<br><b><a href="https://youtu.be/_yU0iAix2l4">▶ English</a></b>
</td>
<td align="center" width="50%">
<a href="https://youtu.be/DEzJ1DqQqhU"><img src="https://img.youtube.com/vi/DEzJ1DqQqhU/maxresdefault.jpg" alt="Гайд по установке FightingNX на русском (YouTube)"></a>
<br><b><a href="https://youtu.be/DEzJ1DqQqhU">▶ Русский</a></b>
</td>
</tr>
</table>

### Step by step

**You need** a Windows 10 or 11 PC (64-bit, about 40 GB free), your Fight Night Champion dump (the extracted disc
folder with `default.xex`, `data` and `databigs`: media ID `2DC50868`, version `0.0.0.3`), and a Switch with
Atmosphère and about 8 GB free on its SD card.

1. **Download this repository**: the green *Code* button, then *Download ZIP*, and unzip it.
2. **Double-click `Install FightingNX.cmd`.** The first time, it sets up what the build needs and checks every
   download: the **FightingNX tools pack** (one download of about 170 MB, the prebuilt Windows tools, made by this
   repository's GitHub Actions; nothing of the game in it), **Python**, and **devkitPro** (the Switch compiler, from
   devkitPro's own servers). No administrator rights, no Visual Studio.
   Each time, it first checks that this copy is the latest version and, if not, updates itself and starts again
   (so a copy downloaded weeks ago is fine).
3. **Choose your game folder, leave Overclock ticked, and start the build.** The first one takes 30 to 60 minutes;
   if it stops, start it again and it continues from there.
4. **Copy the `switch` folder to the root of your SD card** (*Open the SD card folder* in the installer).
5. **On the Switch, hold R while starting any game** to open the Homebrew Menu, and start **FightingNX**. (The
   album doesn't give it enough memory.)

When updating, run the latest installer in your existing PC checkout to reuse its build cache. Connect the SD
card and click **Update from SD…**. Select the SD card or its `switch/fnc-nx` folder. This uses the game already
on the card and replaces `fnc-nx.nro` and `fnc-nx.toml` there. Saves, DLC and mod menu settings stay on the card.
If you deleted the PC checkout or build cache, the installer rebuilds the missing files locally. If you moved or
copied the checkout to another folder, the installer sets up the Switch app's build there again and compiles it
from the start once.

### Then: the HOME menu icon, for all 4 CPU cores

From the Homebrew Menu the game gets 3 of the Switch's 4 CPU cores. From its own icon on the HOME menu (a
"forwarder") it gets all 4: fewer stutters and audio dropouts in fights. You make the icon once, with **Sphaira**,
which the installer already put on your SD card (`switch/sphaira-1.0.0`, the version known to give all 4 cores):

1. In the Homebrew Menu, open **Sphaira**. Press **Y** (Menu), go to *Advanced*, then *Install options*, and turn
   installing on for the system you use.
2. Select **FightingNX**, press **X** (Options) and choose *Install forwarder*.
3. Start FightingNX from its new HOME menu icon from now on.

The game walks you through it too: mod menu, **4-core guide**, with the buttons to press drawn on every page. When
the game runs on only 3 cores, the mod menu says so in orange.

> [!WARNING]
> The icon needs a setup that accepts installed homebrew (signature patches); without it, keep using the Homebrew
> Menu: the game works the same, with 3 cores. Installing anything that isn't from Nintendo can get a console banned
> if that system goes online: do this on an **emuMMC** you keep offline.

## Mod menu

Hold **−** for 3 seconds. The game pauses while the menu is open: D-pad to choose, **A** to change, **B** to close.
Your choices are kept after a restart.

| | |
|---|---|
| **Frame rate** | 60 or 30 fps, switched on the spot. The game's speed is the same at both. |
| **Crowd** | The arena crowd on or off. |
| **Unlock all** | Every fighter and arena selectable in Fight Now while it is on. Your save is never changed. |
| **Overclock** | CPU 1785, GPU 768 and memory 1600 MHz while the game runs. |
| **4-core guide** | The HOME menu icon, step by step (D-pad left and right to turn the pages). |
| **Credits** | Who made FightingNX and what it is built on. |

Mod menu by [berio23](https://github.com/berio23).

The game can import your own Xbox 360 Fight Night Champion marketplace packages at startup. Put the original
package files in `switch/fnc-nx/dlc/` on the SD card.

<details>
<summary><b>Performance, measured on a Switch</b></summary>

<br>

The 60 fps mode runs the fight simulation at 30 ticks a second. At 30 fps with four CPU cores and the built-in
overclock enabled, the simulation uses the original 60 ticks a second for more frequent movement and input updates.

**Overclock.** The Switch's GPU alone is too slow for 60 fps in fights. With the overclock on, FightingNX raises the
clocks while it runs: CPU 1785 MHz (the CPU's boost mode), GPU 768 MHz (the docked GPU) and memory 1600 MHz, all
speeds from Nintendo's own clock tables. It works however the game is started, the normal clocks come back when it
closes, and it costs more heat and battery while you play. Measured in a scripted Fight Now:

| | Without overclock | With overclock |
|---|---|---|
| GPU time per fight frame | 16.6-20.2 ms | 11.4-14.5 ms |
| Fight frame rate | 30 fps | up to 60 fps (60.0 at North Philly Gym) |

Some heavy scenes still run at 30 fps with it, for example the opening of a fight at Boardwalk Hall.

**4 CPU cores.** The HOME menu icon gives the game the Switch's fourth core. Measured in a scripted fight
(2026-11-28, at 30 fps):

| | 3 cores (Homebrew Menu) | 4 cores (HOME menu icon) |
|---|---|---|
| Late frames / 10 s | 7-21 | 0-1 |
| Audio dropouts / 10 s | 5-17 | 0-1 |

</details>

<details>
<summary><b>Troubleshooting</b></summary>

<br>

| Problem | What to do |
|---|---|
| The build stops | The installer says in which round and opens the build log; the full log is `out/installer/installer.log`. Start the build again to continue. |
| "This build supports media 2DC50868" | Your dump is a different version of the game. Only this one is supported for now. |
| The HOME menu icon doesn't start | Your setup doesn't accept installed homebrew (signature patches). Start FightingNX from the Homebrew Menu instead (hold R on a game). |
| Fights stutter or run at 30 fps | Turn **Overclock** on in the mod menu. If the menu shows the orange 3-core note, make the HOME menu icon. |
| The game closes or freezes on the Switch | Start it through a game (hold R), not the album. Logs: `sdmc:/switch/fnc-nx/logs/`. |
| Something else | Open an [issue](../../issues) with the log. Don't attach game files. |

</details>

<details>
<summary><b>How it works</b></summary>

<br>

- [ReXGlue](https://github.com/rexglue/rexglue-sdk) translates every PowerPC function of the game's executable to
  C++ ahead of time; the C++ is compiled for the Switch's ARM64 CPU. Nothing is emulated at run time.
- The ReXGlue runtime stands in for the Xbox 360's kernel services: files, threads, memory, input, audio.
- **Renut**, a Direct3D-level renderer, draws through deko3d instead of emulating the Xbox 360's GPU.
- The game's shaders come from your copy's own archives (`tools/fnc_extract_shaders.py`) and are translated for the
  Switch during the build.
- The tools pack holds the Windows tools of the build, prebuilt by this repository's
  [Tools pack workflow](.github/workflows/tools-pack.yml) from its own source (`tools/win/tools_pack.py`), with
  every file's checksum in its `manifest.json` and a scan for personal information before it is published.
- The game-specific groundwork (the function list, the SDK patch, the frame-rate work) comes from
  [FNC Reborn](https://github.com/whompay/FNCReborn), the Windows recompilation of the game; the Switch side builds on
  [sa2-nx](https://github.com/ChanseyIsTheBest/sa2-nx).

</details>

<details>
<summary><b>For developers</b></summary>

<br>

- **Switch build:** `tools\win\build_switch.ps1 -NoNvk` ([`docs/fnc/stage3.md`](docs/fnc/stage3.md)). The NRO goes
  to `sdmc:/switch/fnc-nx/` with your game files in `game_root/` next to it.
- **The tools from source:** `Install FightingNX.cmd` runs `tools\win\bootstrap.ps1`; with `-FromSource` it sets up
  LLVM, Microsoft's C++ headers and Git and builds every tool itself instead of using the tools pack.
- **Clean-machine test:** `tools\win\sandbox\run_sandbox_test.ps1 -Game <dump> [-ToolsPack <zip>]` runs the whole
  install in a fresh Windows Sandbox.
- **Console tests:** `tools\win\switch_auto_test.py` uploads a build, starts it (`--launch forwarder` for the 4-core
  icon), plays a scripted fight and pulls the logs and profile ([`docs/switch-testing.md`](docs/switch-testing.md)).
- **PC bench and renderer:** [`docs/fnc/stage1.md`](docs/fnc/stage1.md), [`docs/fnc/stage2.md`](docs/fnc/stage2.md).

The general sa2-nx documents in [`docs/`](docs) describe the shared tools; where they name Sonic Adventure 2 files,
use your Fight Night Champion dump instead.

</details>

## Contributing

Contributions are welcome, especially CPU performance (the fight simulation), rendering (shadows, gear textures)
and testing on real consoles. Open an issue with the problem, your hardware or scene and how to reproduce it, and
attach the console log. Keep changes focused, with before-and-after measurements for performance or audio. **Never**
commit or upload game files, extracted assets, shaders, built NROs or save files.

## Credits and licences

**FightingNX is a port by [berio23](https://github.com/berio23)**: Fight Night Champion brought to the Switch, its
fixes, the performance and audio work, the mod menu and the Windows installer. The game opens with berio23's intro
(a few seconds with its own music and this page's address, before EA's logos), names berio23 in the mod menu and on
its Credits page, and the installer puts a `CREDITS.txt` next to it on the SD card.

Sharing FightingNX, a video or a build of it? Please credit berio23 and link this page:
<https://github.com/berio23/FightingNX>. Forks and rebuilds are welcome under the GPL-3.0, which requires them to keep
the copyright and licence notices and to mark their changes; please keep these credits too.

FightingNX, Copyright © 2026 berio23. Free software under the GNU GPL-3.0 (see [`LICENSE`](LICENSE)).

Built on:

- [sa2-nx](https://github.com/ChanseyIsTheBest/sa2-nx) by ChanseyIsTheBest: the Switch SDK fork, tools and the Renut
  integration this port is built on (GPL-3.0, see [`LICENSE`](LICENSE)).
- [FNC Reborn](https://github.com/whompay/FNCReborn): the game's function list, SDK patch and hooks (Apache-2.0, see
  [`NOTICE.fnc-reborn`](NOTICE.fnc-reborn)).
- [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk), reNut by masterspike52 (through banjo-nx), plume,
  XenosRecomp, libmspack and the other libraries under `app/thirdparty` and `sdk/thirdparty`, each under its own
  licence. [Sphaira](https://github.com/ITotalJustice/sphaira) (GPL-3.0) makes the HOME menu icon.

Fight Night Champion is a trademark of Electronic Arts. This project is not affiliated with or endorsed by Electronic
Arts, Microsoft or Nintendo.
