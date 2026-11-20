# Shaun White Snowboarding — PC Static Recompilation

A static recompilation of the Xbox 360 release of *Shaun White Snowboarding* (Ubisoft Montreal, 2008,
title ID `5553081E`) to native x64 Windows. The game's PowerPC executable is translated to C++ ahead of
time and linked against a runtime that emulates the Xbox 360 kernel. The build also includes a custom launcher
and an in-game settings overlay.

You need your own copy of the game. No game data is included in this repository, and `.gitignore` keeps
disc images and extracted files out of git.

## Status

| Part | State |
|---|---|
| Disc extraction (XGD2 / XDVDFS) | Done: `tools/xiso_extract.py` and the launcher (C++) |
| XEX2 unpack (AES-128 retail key + basic compression) | Done: `tools/xex_extract.py`, `runtime/src/xex_loader.cpp` |
| PowerPC → C++ recompiler (integer, FPU, AltiVec, VMX128) | Done: all 252 mnemonics used by the title, 73,047 functions, 1,104 jump tables |
| Kernel / XAM emulation | 271/271 imports implemented (threads, sync, files, memory, input, saves, video, audio) |
| Window, D3D11 presenter, in-game settings overlay | Done |
| Launcher (setup, settings, play) | Done |
| GPU command processor (PM4 ring, indirect buffers, predicated tiling, scratch write-back, fences, CPU callbacks, XPS kicks, vblank) | Done (synchronisation only) |
| **Xenos renderer (draw calls, shader microcode translation, textures, EDRAM resolves)** | **Not started.** Frames are not drawn yet; a status screen shows the game's frame and draw counters. |
| **XMA audio decoding** | **Not started.** XMA contexts output silence; software-mixed audio is routed to XAudio2. |
| Online / system link | Out of scope (offline stubs) |

The game logic runs as recompiled native code. On boot the recompiled CRT and engine start 20 worker
threads, Direct3D initialises the GPU ring buffer, the Bink and audio threads start, and the render loop
submits frames at 60 Hz through the emulated command processor. Nothing is drawn yet: graphics output needs a
Xenos-to-D3D12/Vulkan renderer, which is the largest piece of remaining work (see *Roadmap*).

**Current boot frontier.** The game plays the publisher logo video, then keeps running its front end at 60 Hz
(about 40 draw calls per frame, with D3D's XPS worker threads servicing GPU callbacks). Pressing Start
(`Enter`) loads the profile and save content (`DEFAULT.SAV`), plays the next video and moves on to a
heavier scene of about 250 draw calls per frame. It runs without stalls or errors for as long as it has been
tested (90 s). Without a renderer you cannot see which menu it is on, so further boot progress has to be
checked through the log and the debug sampler.

## Requirements

- Windows 10/11 x64, CPU with AVX2
- Visual Studio 2022 or newer **Build Tools** with *Desktop development with C++* and *C++ CMake tools*
- Python 3.10+
- Your disc image of the game (`.iso`, redump XGD2 layout or trimmed XISO)

## Build

```powershell
.\build.ps1 -Iso "D:\path\to\Shaun White Snowboarding (USA).iso"
```

The script:

1. extracts the game partition into `game\`
2. unpacks `default.xex` into `build\xex\` (`image.bin` + `xex.json`)
3. recompiles the PowerPC code into `build\generated\` (about 200 MB of C++ in 67 files)
4. builds `SWSBR.exe` and `SWSBR Launcher.exe` into `build\cmake\bin\`

Later rebuilds of the runtime only: `.\build.ps1 -SkipRecomp`.

## Play

Run `build\cmake\bin\SWSBR Launcher.exe`. From there you can:

- **Extract from disc image…**, or point it at an existing extracted folder
- change display, audio, controls and game settings
- **PLAY**

In game:

| Key / button | Action |
|---|---|
| `F1` or Back+Start | Open or close the settings overlay |
| `Alt+Enter` | Switch between windowed and borderless |
| WASD / Space / Q E R / Ctrl Shift / Enter | Keyboard controls (when enabled) |

Settings are stored in `swsbr.ini` next to the executables. Saves go to `userdata\content\` and the log to
`swsbr.log`.

### Settings

- **Display:** display mode (windowed / borderless / fullscreen), resolution, V-Sync, frame-rate limit,
  internal resolution, MSAA, anisotropic filtering, aspect ratio, brightness, FPS counter. The internal
  resolution, MSAA, anisotropy and aspect options are saved but have no effect until the renderer exists.
- **Audio:** master volume, mute when unfocused
- **Controls:** vibration, stick dead zone, invert camera Y, keyboard controls
- **Game:** language (en/de/fr/es/it, read by the game through `XGetLanguage`), skip intro videos

## How it works

```
disc.iso ─xiso_extract─▶ game\default.xex ─xex_extract─▶ image.bin (PowerPC PE @ 0x82000000)
                                                              │
                                     tools\recomp\ (decoder · function discovery · jump tables · emitter)
                                                              ▼
                                               build\generated\ppc_recomp.*.cpp
                                                              │  MSVC
runtime\ (guest memory · kernel/XAM HLE · GPU front end · audio · UI) ──link──▶ SWSBR.exe
```

- **Decoder** (`tools/recomp/ppc.py`): PPC64 integer/branch/FPU, AltiVec and the Xbox-specific
  VMX128 encodings (128 vector registers, `vpkd3d128`, `vrlimi128`, `vpermwi128`, …).
- **Function discovery** (`tools/recomp/analyze.py`): `.pdata` unwind entries give 48,892 functions.
  Leaf functions in the gaps, `bl`/tail-branch targets, register save/restore helpers with several entry
  points, and code pointers in data bring the total to 73,047. MSVC switch tables (absolute and
  byte/halfword-offset forms) become C++ `switch` statements.
- **Emitter** (`tools/recomp/emit.py`): one C++ function per guest function, operating on a
  `PPCContext`. Memory is accessed big-endian through a 4 GB host reservation (`base + guest_address`).
  Vector registers are held byte-reversed so AltiVec maps directly onto SSE4.1/AVX2. Indirect calls
  go through a flat guest→host function table.
- **Runtime** (`runtime/src`): a guest memory map that mirrors the console's (64 KB virtual heap,
  physical memory aliased at `0xA0000000`/`0xC0000000`/`0xE0000000`, GPU MMIO at `0x7FC80000`); kernel
  objects mapped to Win32 objects; guest threads on host threads with their own PCR/KTHREAD/TLS; and a
  virtual file system that maps `game:`, `\Device\Cdrom0`, `cache:` and save-content roots to host folders.

### Analysis with REA

REA was used for target identification and inventory. Its Ghidra lane on Windows only accepts native
x86/x64 PE files: it rejected the Xbox 360 PE (`machine 0x1F2`) and the ELF wrapper made by
`tools/image_to_elf.py`. Rizin and objdump were not installed, so those REA lanes were unavailable too. The
decoder in `tools/recomp/ppc.py` therefore serves as both disassembler and front end.
`tools/image_to_elf.py` still produces `build/xex/default.elf` (PPC64 ELF with `.pdata` symbols) for REA's
Linux Ghidra lane or any other PowerPC disassembler.

## Debugging

- `SWSBR_SAMPLE=1` starts a sampler that every 4 s logs each guest thread's host call stack, resolved to
  `sub_XXXXXXXX` names through `SWSBR.map`, plus GPU counters.
- `SWSBR_PEEK=addr,*addr,addr:len` adds guest memory dumps to each sample (`*` dereferences once, `:len`
  dumps `len` bytes, in hex).
- `SWSBR_FIND=value` logs each physical-memory location holding that 32-bit value at every sample.
- `SWSBR_PM4=1` traces command-processor packets.
- `tools\run_test.ps1 -Seconds 20` runs the game with sampling and prints the log tail.
  `-Keys 13,32 -KeyAt 22` presses keys in the game window (here Enter, then Space) from 22 s on.
- `python tools\recomp\disasm.py build\xex 0x82XXXXXX` prints a guest function listing;
  `0x82XXXXXX-0x82YYYYYY` lists an address range.

Hardware details the runtime reproduces, found during bring-up:

- The 4 KB-page physical view (`0xE0000000`) sits 0x1000 above physical memory: virtual `E0000000+x` is
  physical `x+0x1000`. D3D converts E0 pointers to GPU addresses with that offset and reads them back
  through the `0xC0000000` view (its XPS command streams work this way). The runtime therefore maps the
  E0 view at a 4 KB section offset, which Windows 10 1803+ placeholders allow, so all three views alias the
  same bytes as on the console.
- D3D uses predicated tiling: it replays a command buffer once per EDRAM tile and flags per-tile packets
  with header bit 0. Packets whose bin select does not overlap the bin mask (`SET_BIN_MASK*` /
  `SET_BIN_SELECT*`) must be skipped. Running them anyway repeats GPU→CPU kicks and corrupts D3D's state.
- D3D's GPU→CPU callbacks rely on `SCRATCH_REG*` write-back to `SCRATCH_ADDR`, on `D1MODE_VBLANK_STATUS`
  (register `0x1951`) bit 0 in the vblank handler, and on the interrupt running as the CPU in the packet mask
  (`PCR+0x10C`).

## Roadmap

1. **Renderer.** Translate the PM4 draw stream (`DRAW_INDX*`), Xenos shader microcode
   (`EKshadersXenon.bin` plus inline shaders) to HLSL/SPIR-V, untile textures, and emulate EDRAM
   resolves. Then the render-scale, MSAA and aspect settings take effect.
2. **XMA decoding** for music and streamed sounds (`Data360_StreamedSounds*.forge`).
3. Bink video playback of the intro movies (the game's own Bink decoder is recompiled; it needs the renderer).
4. Function overrides for hot paths (memcpy/memset, critical sections) and frame pacing.

## Layout

```
tools/                 extraction, XEX unpack, recompiler, stub and icon generators
tools/recomp/          ppc.py (decoder) · analyze.py (discovery) · emit.py (codegen) · recomp.py (driver)
tools/exports/         xboxkrnl / xam ordinal tables
runtime/include/ppc/   PPCContext and helpers used by generated code
runtime/src/           runtime: memory, loader, kernel/, gpu/, ui/
launcher/src/          SWSBR Launcher
res/                   icon (generated by tools/make_icon.py)
```
