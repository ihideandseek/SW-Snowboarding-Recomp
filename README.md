<p align="center"><img src="docs/img/banner.svg" alt="Shaun White Snowboarding - PC recomp, retail and Target edition" width="100%"></p>

<p align="center">
  <a href="#install"><img src="docs/img/b-install.svg" alt="Install" height="54"></a>&nbsp;
  <a href="#menu"><img src="docs/img/b-menu.svg" alt="Menu" height="54"></a>&nbsp;
  <a href="#picture"><img src="docs/img/b-picture.svg" alt="Graphics" height="54"></a>&nbsp;
  <a href="#help"><img src="docs/img/b-help.svg" alt="Help" height="54"></a>
</p>

Play the Xbox 360 version of Shaun White Snowboarding on Windows, built on your own PC from your own disc. It runs as a
normal PC program, not in an emulator, and it works with both the **retail** disc and the **Target Limited Edition**,
including the Target mountain.

**No game files are included.** You need your own disc as an `.iso`.

<a name="install"></a>
<img src="docs/img/h-install.svg" alt="How to install" width="100%">

1. Download **`SW-Snowboarding-Recomp-<version>-setup-tool-Windows-x64.exe`** from [Releases](../../releases/latest) and run it.
2. Pick your disc image and an install folder. Keep the folder's path short, like `D:\SWS Recomp`.
3. Press **Install**. If the build tools are missing, setup offers to install them. The first build can take 10 minutes or more.
4. Choose **Base game** or **Base game +**, and play.

**You need:** Windows 10 or 11 (64-bit), a processor with AVX2, and about 15 GB free, plus about 10 GB if the build tools have
to be installed.

**Updating:** download the new setup tool, run it and press **Rebuild**. Your saves stay.

<details>
<summary><b>Other ways to install</b></summary>

**RecompLauncher:** this project isn't in the launcher's catalog yet. Download `SW-Snowboarding-Recomp-<version>-Windows-x64.zip` from Releases and
add it with Settings > Developers > Developer tools > "Add a build".

**By hand:** unzip `SW-Snowboarding-Recomp-<version>-Windows-x64.zip`, then run

    Prepare.cmd -Iso:D:\path\shaunwhite.iso -AcceptVsLicense
    Play.cmd

`-AcceptVsLicense` lets setup install Visual Studio Build Tools and LLVM if they are missing, and means you accept Microsoft's
Visual Studio license terms.

</details>

<details>
<summary><b>Is my disc supported?</b></summary>

Setup checks this for you. No title update is needed.

| Disc | XEX version | `default.xex` SHA-1 |
|---|---|---|
| Retail | 0.0.0.6 | `7C8D0274C61702246B099F4B4415FEF7FB9AE488` |
| Target Limited Edition | 0.0.0.7 | `7C2692FE8AEA7268793D7DA60F5C38CE50A84294` |

</details>

<a name="menu"></a>
<img src="docs/img/h-menu.svg" alt="The recomp menu" width="100%">

Press **Start + Back**, click both sticks, or press **F9** while playing.

<p align="center"><img src="docs/img/menu.png" alt="The recomp menu on its VIDEO tab" width="85%"></p>

| Tab | What's in it |
|---|---|
| **Game** | Base game +, open the saves and logs folders, quit |
| **Video** | Graphics presets, resolution up to 5K, anti-aliasing, upscaling, frame rate limit, V-sync, FPS counter |
| **Audio** | Mute, and mute while the game is in the background |
| **Controls** | Button layouts and remapping, with Xbox, PlayStation or Switch button names; keyboard and mouse |
| **Cheats** | Money, respect, unlocks, focus powers, more riders and other extras |

<a name="picture"></a>
<img src="docs/img/h-picture.svg" alt="Picture and graphics cards" width="100%">

| Setting | Resolution | Suggested card or better |
|---|---|---|
| **Fast** | 1280x720, the console's own | GTX 1060 / RX 580 |
| **Sharp** (default) | 2560x1440 | RTX 2060 / RX 6600 |
| **Ultra** | 3840x2160 | RTX 4070 / RX 7800 XT |
| **Extreme** | 5120x2880, shrunk to your screen | RTX 5070 Ti / RX 9070 XT |

These are suggestions, mostly estimated. Measured so far: about 60 fps at 1440p on an RTX 4070, and 50 to 80 fps at 4K on an RTX 5070.

<a name="modes"></a>
<img src="docs/img/h-modes.svg" alt="Base game or Base game +" width="100%">

- **Base game** is the normal game: earn money, unlock gear and work your way up.
- **Base game +** puts all boards and gear in the shops, gives you the money to buy them, all focus powers and 1,000,000 respect,
  and opens the Target mountain if you have that disc. Get there through Alaska.

You can switch at any time in the setup tool or the Game tab. It takes effect the next time you start the game.

<a name="saves"></a>
<img src="docs/img/h-saves.svg" alt="Your saves" width="100%">

Your save is backed up before and after every session, if it changed, and the last 40 backups are kept outside the game folder.
Updating, uninstalling or reinstalling doesn't lose them: a new install starts from the newest backup. The **Saves** button in the
setup tool brings back any older one.

<a name="help"></a>
<img src="docs/img/h-help.svg" alt="Known issues and help" width="100%">

- Early release, tested on only a couple of PCs.
- There can be some stutter while riding, and shadow edges can flicker. A higher resolution may steady them.
- Music and some sounds can drop out for a moment.
- Online play, challenges that need other players, and downloadable content don't work.
- Linux, Steam Deck and Proton are untested.

**Something went wrong?** [Open an issue](../../issues) and attach `install.log` from the game folder if setup failed, or the
newest `run_*.log` from the **Logs** button if it happened while playing.

**Removing it:** delete the game folder. Save backups stay in `%LOCALAPPDATA%\SWSBR`. Visual Studio Build Tools and LLVM are
separate programs, and you can uninstall them in Windows settings.

<a name="build"></a>
<img src="docs/img/h-build.svg" alt="For developers" width="100%">

<details>
<summary><b>How it is built</b></summary>

`tools\Setup-SWSRecomp.ps1` reads the disc image (`tools\xiso.py`), checks `default.xex`, downloads the ReXGlue SDK at the commit in
`sdk\BASE_COMMIT.txt`, applies `sdk\rexglue-tfu.patch` and the `tools\Patch-Sdk*.ps1` edits, lets the SDK generate C++ from the
game program on your PC, and compiles it together with `app\src`. `app\sws_manifest.toml` lists the function addresses the SDK's
analysis needs to be told.

Both discs carry the same program (build timestamp 2008-10-21 16:01:14). `tools/check_build.py` checks every address this project
relies on against a disc's `default.xex`.

</details>

<details>
<summary><b>Making a release</b></summary>

Push a tag like `v1.0.0`. `.github/workflows/release.yml` runs `tools/Package-Release.sh`, which packs `launcher\*` and this commit's
source into the zip and builds the setup tool. Every release builds exactly its own source.

This page's graphics come from `docs/make_images.py`.

</details>

<a name="credits"></a>
<img src="docs/img/h-credits.svg" alt="Credits" width="100%">

- **Original recompilation, fixes and cheat menu:** Hayden (DuckyNerdball). This project is built on
  [sws-recomp-release](https://github.com/DuckyNerdball/sws-recomp-release), used under the MIT license.
- **Target edition support, setup tool, recomp menu, graphics options and save backups:** iHAS.
- **ReXGlue SDK:** Tom Clay and contributors, derived from the Xenia project.
- **Lettering on this page:** Anton, SIL Open Font License.

The code is under the [MIT license](LICENSE). Shaun White Snowboarding belongs to its rights holders. This is a fan project, not
affiliated with or endorsed by them.
