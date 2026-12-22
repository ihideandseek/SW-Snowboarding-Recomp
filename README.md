# Shaun White Snowboarding (Xbox 360) - PC recompilation

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Shaun White Snowboarding's Xbox 360 program (title ID 5553081E), recompiled from PowerPC to native x86-64 with
the ReXGlue SDK, so it runs on Windows without an emulator.

**This repository holds no game code and no game data.** The game program is generated and compiled on your
own PC from your own disc. You need your own Shaun White Snowboarding Xbox 360 disc as an `.iso`, no title update.
Two discs are supported:

| Disc | `default.xex` SHA-1 | XEX version |
|---|---|---|
| Retail | 7C8D0274C61702246B099F4B4415FEF7FB9AE488 | 0.0.0.6 |
| Target Limited Edition | 7C2692FE8AEA7268793D7DA60F5C38CE50A84294 | 0.0.0.7 |

Downloaded disc images are not supported.

> **Fork note.** This is a fork of [DuckyNerdball/sws-recomp-release](https://github.com/DuckyNerdball/sws-recomp-release)
> that adds the Target Limited Edition disc. Both discs carry the same program (same build timestamp,
> 2008-10-21 16:01:14), and every guest address this repo relies on was checked against the Target build
> with `tools/check_build.py`: the manifest's functions and switch table, setjmp/longjmp, and the cheat menu's code
> and data addresses. The Target disc has not been played through on this fork yet; its extra content
> (`Data360_05_TARGET.forge`) is loaded by the same code. Please report problems with logs from `src\logs`.

## Install
**RecompLauncher (easiest):** add the game, give it your `.iso`, tick "Build tools", press Set Up. The launcher
downloads this repository's latest release, builds the game from your disc and keeps it updated. The first build
took 9 minutes on the test PC (16 threads); a slower PC takes longer. Keep about 15 GB free, plus about 10 GB if the
build tools have to be installed. Until this fork is listed in the launcher's catalog, a release zip can be added
with Settings > Developers > Developer tools > "Add a build".

**Setup tool (no launcher):** download `SWSBR-<version>-setup-tool-Windows-x64.exe` from Releases, run it, pick your
disc image and press Install. It makes a desktop shortcut when it's done.

**By hand:** download `SWSBR-<version>-Windows-x64.zip` from Releases, unzip it, then

    Prepare.cmd -Iso:D:\path\shaunwhite.iso -AcceptVsLicense
    Play.cmd

`-AcceptVsLicense` lets setup install Visual Studio Build Tools and LLVM when they are missing (one Windows
administrator prompt) and means you accept Microsoft's Visual Studio licence terms.

Windows 10/11 x64 only. Linux, Steam Deck and Proton are untested; the setup step needs Visual Studio's build tools.

## What you get
- The whole disc game: front end, board shop and all four mountains, at 2560x1440 with FXAA and 16x anisotropic
  filtering (Fast preset: the console's 1280x720). About 60 updates a second on the test PC (Ryzen 5800X3D, RTX 4070).
- Cheat menu (F9, or click both sticks). Everything in it is off until you use it: money, unlock all items,
  all four focus powers, focus always full, a Speed Boost that also carries you uphill, Force Push (knocks nearby
  riders away), two or three times as many other riders, and an on-screen list of the focus controls.

## Known limits
- Early release, tested on one PC for a few hours of play.
- Music and other streamed sounds have short dropouts (about a quarter of a second, roughly once a minute per
  sound), and a few sounds stutter for their first second.
- A crash when an avalanche started was fixed but not seen again since; it is unconfirmed.
- Only the disc version above is supported. No title update, no online. Downloadable content is not covered.
- If setup fails, the reason is in `install.log` beside the setup package.
- Saves are backed up before and after every session to `%LOCALAPPDATA%\SWSBR\save-backups` (the last 40), so updating,
  uninstalling or reinstalling keeps them: a new install starts from the newest backup. The SAVES button restores any.
- Everything the setup makes stays in the game's folder (`src`, `tools`, `userdata`). The one thing outside it is
  Visual Studio Build Tools and LLVM, when you let setup install them: they are ordinary system installs and stay
  when the game is removed.

## How it is built
`tools\Setup-SWSRecomp.ps1` reads the disc image (`tools\xiso.py`), checks `default.xex`, downloads the ReXGlue SDK
at the commit in `sdk\BASE_COMMIT.txt`, applies `sdk\rexglue-tfu.patch` and the `tools\Patch-Sdk*.ps1` edits, lets
the SDK generate C++ from the game program on your PC and compiles it together with `app\src` (crash reporter,
audio fix, cheat menu). `app\sws_manifest.toml` lists the function addresses the SDK's analysis needs to be told.

## Releases
Push a tag like `v1.0.0` and `.github/workflows/release.yml` publishes the release: `tools/Package-Release.sh` packs
`launcher\*` with `recomplauncher.json` at the top of the zip and this commit's source as `sws-bundle.zip`, so every
release builds exactly its own source (nothing is fetched from this repository at setup time), and `setup/build.sh`
builds the setup tool.

## Credits
Recompilation, fixes and cheat menu: Hayden (DuckyNerdball). Target Limited Edition support: this fork.
ReXGlue SDK by Tom Clay and contributors (derived from Xenia). Shaun White Snowboarding belongs to its rights
holders; this project is not affiliated with or endorsed by them.
