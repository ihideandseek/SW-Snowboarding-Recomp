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
| GPU command processor (PM4 ring, indirect buffers, predicated tiling, scratch write-back, fences, CPU callbacks, XPS kicks, vblank) | Done |
| Xenos renderer on Direct3D 11 (shader microcode → HLSL, vertex fetch, textures, EDRAM render targets, GPU resolves, front buffer) | **Working:** menus and cutscenes render at 60 fps; gameplay runs at 45-60 fps on a discrete GPU (about 28 on an integrated one). Textures load their full mip chain, including packed mip tails. Render scale (50-400%) works. The game uses no 3D/array textures, point sprites, gamma EDRAM formats or depth bias. The orange translucent walls near the start (VS `DD78812E8ACD8610` / PS `AC52CC356C44687F`) are the opening tutorial's area markers and match the console. |
| XMA audio decoding | **Working:** music and sound effects decode through FFmpeg's WMA Pro decoder (see the hardware notes); the game's own mix plays through XAudio2. |
| Online / system link | Out of scope (offline stubs) |

The game logic runs as recompiled native code. On boot the recompiled CRT and engine start 20 worker
threads, Direct3D initialises the GPU ring buffer, the Bink and audio threads start, and the render loop
submits frames at 60 Hz through the emulated command processor, which hands draws to the Direct3D 11 renderer.

**Current boot frontier.** The game is playable. Start loads the save, and the rider and inventory menus lead
into the first area. The world, the rider, tricks and scoring, and the HUD all render. Menus and videos run
at 60 fps; gameplay frame rate depends on the GPU.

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
  internal resolution, MSAA, anisotropic filtering, aspect ratio, brightness, FPS counter. Internal
  resolution scales every render target (200% renders 2560x1440). The MSAA option has no effect: the game
  already renders its scene with 2x MSAA, which the renderer reproduces as supersampling.
  The runtime asks Windows for the high-performance GPU, so hybrid laptops render on the discrete GPU.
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
- `SWSBR_CAPTURE=<frame>` writes every resolve and the render target after every draw of that frame as BMPs
  to `build\cmake\bin\capture\` and logs each draw's state (shaders, targets, viewport, vertex data).
  The frame number is in the periodic `Renderer: frame N` log line.
- `SWSBR_DUMP_SHADERS=1` writes each translated shader's microcode and HLSL to `shader_cache\`.
- `SWSBR_RLOG=1` logs every new texture, EDRAM target and resolve layout.
- `SWSBR_DEBUG_PS=<hash>:<n>` replaces one pixel shader (hex hash from `CAP draw` lines) with one that outputs
  interpolant n as an opaque colour, to see what the vertex shader passes on.
- `SWSBR_ZPD_SAMPLES=<n>` sets the sample count reported for occlusion queries (default 1000).
- Frame captures also log each vertex stream's first words in hex, the pixel shader's c0/c1, every texture
  fetch constant the pixel shader uses, and write each texture's raw base level to `capture/tex_*.bin`.
- `SWSBR_NO_MIPS=1` uploads only the base level of each texture, to compare against mipmapped rendering.
- `SWSBR_CPU_RESOLVE=1` resolves through the CPU into guest memory instead of keeping resolves on the GPU.
- `SWSBR_RENDER_SCALE=<percent>` overrides the internal-resolution setting (50-400).
- `SWSBR_DEFAULT_GPU=1` keeps Windows' default adapter instead of the high-performance GPU.
- `SWSBR_WATCH=<guest addr>:<len>@<seconds>` makes that guest range read-only after the delay and logs the
  recompiled call stack (and guest r3/r4/r5/lr) of each distinct writer, then lets the write through.
  Physical addresses are protected in all three views. Extras: `SWSBR_WATCH_VALUE=<4 hex dwords>` logs only
  writers of a 16-byte line with that value (and of the line 64 bytes after one); `SWSBR_WATCH_FOLLOW=<name>`
  starts watching the source (guest r4) of a large heap copy made by that function;
  `SWSBR_WATCH_PAGES=<addr>:<len>@<seconds>` records the first writers of every page in a range (file reads
  go through a bounce buffer while it is active).
- `SWSBR_CONSTLOG=1` logs which PM4 packet kind writes vertex shader constant c4.
- `SWSBR_PARAMLOG=1` hooks the engine's 12 shader-parameter handlers (dispatched by sub_826302A0) and logs each
  distinct handler/count/key with its data; `SWSBR_PARAMWATCH=1` additionally write-watches the first large
  bone palette to find the code that fills it.
- Frame captures also write each draw's vertex shader constants to `capture/vsc_NNNN_<vs hash>.bin` and search
  guest memory for the first draw's c4 row (and c0 row) to show where the CPU keeps them.
- `SWSBR_XMALOG=1` logs XMA kernel calls (with the caller's address) and every enabled context's registers
  every 10 s, and writes the first 64 packets of each context and their decoded samples to
  `build\cmake\bin\xma_<context>.bin/.pcm`.
- `SWSBR_FTRACE=<text>` logs opens and reads of files whose path contains `<text>` (for example `Streamed`).
- `SWSBR_XTRACE=1` logs XAM content/device/notification calls and file operations on save content (with a
  guest backtrace for reads).
- `SWSBR_INPUT_SCRIPT="28:start,40:a,48:start,70:a,104:lup:12"` presses virtual pad buttons (`a b x y start back
  up down left right lb rb`) or pushes the left stick (`lup ldown lleft lright`) at given times in seconds after
  launch. Each step lasts 0.2 s unless you add `:seconds`. It works without window focus, which makes test runs
  repeatable.
- Creating `build\cmake\bin\capture.now` while the game runs captures the next frame, the same way
  `SWSBR_CAPTURE` does. Captured draws also log Direct3D pipeline statistics, and draws that the clipper
  rejects entirely are replayed with stream output so their vertex positions are logged.
- `SWSBR_BINLOG=<seconds>` logs predicated-tiling bin selects, bin masks, packet histograms and interrupt
  callbacks, starting after the delay.
- Unhandled exceptions log the host call stack resolved to `sub_XXXXXXXX` names (the guest addresses).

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
- D3D clears a render target by drawing a rectangle with the surface reconfigured as 4x MSAA (a 1280x720
  surface is cleared as 640x360 pixels), and renders the scene at 2x MSAA. The renderer therefore keeps EDRAM
  in sample space: each host render target holds one texel per sample, keyed by EDRAM base, pitch in samples
  and format. Views of the same EDRAM with different MSAA modes share it, and resolves average the samples.
- Pixel shader float constants always start at `c256` of the 512-entry constant file.
- The texture fetch constant passed to `VdSwap` holds a CPU address (E0 view), not a GPU one.
- Files opened for overlapped I/O must report `STATUS_PENDING` from reads and writes even when the data is
  already there: the save loader calls `GetLastError()` after `ReadFile` and treats anything other than
  `ERROR_IO_PENDING` as "storage device removed".
- Content enumeration must filter by content type: the title enumerates marketplace content (type 2) at boot
  and would otherwise mount the save folder as DLC.
- `XamCreateEnumeratorHandle` returns its handle through its 8th argument and owns a private block (24-byte
  header plus the requested size) that `XamGetPrivateEnumStructureFromHandle` hands back. The level loader
  clears that block, so a null block crashes on level start.
- Occlusion queries (`EVENT_WRITE_ZPD`): D3D marks the end of a query with `0xFFFFFEED` in the sample-count block
  at `RB_SAMPLE_COUNT_ADDR` and spins in `GetData` until the GPU replaces it. The runtime reports a fixed number
  of visible samples.
- `PA_CL_VTE_CNTL.vtx_xy_fmt` / `vtx_z_fmt` = 1 mean the shader already divided XY / Z by W (normal clip-space
  output has both 0). Getting this backwards puts every 3D vertex off-screen while 2D quads still work.
- PM4 `0x59` is `EVENT_WRITE_CFL` and `0x5A` is `EVENT_WRITE_EXT`. D3D's predicated tiling reads the extents
  written by `EVENT_WRITE_EXT` (x/y in 8-pixel units, z 0..1) in a GPU interrupt callback and patches each draw's
  bin mask for the following tiles. Without extents, draws stay in the first tile only.
- The orange walls near the start are the opening tutorial's area markers (confirmed against the console), not
  a decoding error: their texture is a solid orange DXT1 (endpoints `B160`/`A940`, the HUD's orange), vertex colour is white with alpha 0 at the top and 0.75 at
  the ground, and the blend is ordinary source-alpha. Occlusion results don't affect them.
- XMA contexts are 64-byte hardware structures that the title's XAudio code reads and writes directly (the
  kernel only exports helpers such as `XMAIsInputBuffer0Valid`), so the runtime keeps Xenia's documented
  layout and updates fields with atomic read-modify-writes. Input buffers are 2 KB packets (header: frame
  count, bit offset of the first frame, metadata, packet skip); the output is a ring of 256-byte blocks of
  16-bit big-endian PCM.
- The title's XMA voice (`sub_82EC12C8`) stops submitting input while samples submitted minus samples played
  is 3840 or more. FFmpeg's `xma2` decoder holds 4096 samples back until end of stream, which deadlocks the
  music after two packets. XMA is WMA Pro with fixed parameters (decode flags `0x10D6`, 512-sample frames,
  15-bit frame length prefixes), so the runtime cuts the frames out of the XMA packets itself (joining
  frames that span packets) and sends each one to FFmpeg's plain `wmapro` decoder as its own packet. Output
  matches the `xma2` decoder's to within one LSB.
- The 6-bit field at the start of an XMA packet header is not the number of frames in the packet.
- VMX128 `vupkhsb128`/`vupklsb128` with vA = 0x60 are really `vupkhsh`/`vupklsh` (signed halfwords to words),
  as Xenia also notes. The game's animation code unpacks its 16-bit compressed bone translations with them;
  treating them as byte unpacks left every skinning matrix with a garbage translation, so the rider collapsed
  into a ball or disappeared while the rigid board still rendered.
- Texture mip levels: level 0 is at the fetch's base address, levels 1+ at its mip address. Each mip level's
  pitch and height come from the base size rounded up to a power of two (then shifted), aligned to 32x32-block
  tiles. With packed mips, every level whose shorter side is 16 texels or less shares one tile-aligned tail;
  each level sits at a fixed block offset inside it (ported from Xenia's `GetPackedMipOffset`).
- Depth resolves use a `k_8_8_8_8` destination but are sampled as `k_24_8(_FLOAT)`, so the runtime keeps them as
  float depth. Tiled resolves can fill a texture whose first tile's copy is shorter than the whole texture, so
  resolve targets grow when a texture fetch asks for more rows.

### Renderer

`runtime/src/gpu/shader.cpp` translates Xenos microcode to HLSL (Shader Model 5). Shaders without loops,
calls or jumps become straight-line code; the others are emitted as a control-flow state machine. Vertex
fetches read a raw buffer holding the fetch-constant ranges for the draw, with the format decoded in the shader.
`runtime/src/gpu/renderer.cpp` maps the register state onto Direct3D 11:

- **Render targets:** EDRAM is emulated in sample space (see above).
- **Render scale:** EDRAM targets, resolve targets and the front buffer are allocated at the scale; viewports,
  scissors, clears and resolve rectangles are converted from guest pixels with `hs()`. Shaders still see guest
  texture sizes, and the pixel position given to `ps_param_gen` is divided back to guest pixels. CPU resolves
  pick one host texel per guest sample.
- **Resolves:** these run on the GPU into "resolve targets", host textures that stand for the guest memory
  they cover. Later texture fetches of that memory and the front buffer sample them directly. Tiles resolved
  to base pointers offset by whole macro tiles land in the target that already covers that memory.
- **Textures:** other textures are untiled, endian-swapped and uploaded on the CPU. Their content is
  re-validated by hash once per frame.

### Audio

`runtime/src/kernel/kernel_audio.cpp` runs the XAudio render driver (the game mixes in software and submits
256-sample 5.1 frames, downmixed to stereo for XAudio2) and an XMA decoder thread that services enabled
contexts every 2 ms. Decoding uses FFmpeg (LGPL-2.1, shared build from
[BtbN/FFmpeg-Builds](https://github.com/BtbN/FFmpeg-Builds)). `build.ps1` downloads it into `build\ffmpeg`
through `tools\fetch_ffmpeg.ps1`; CMake copies `avcodec`, `avutil` and `swresample` next to `SWSBR.exe`,
together with FFmpeg's licence. The DLLs are delay-loaded, so the game runs without them, silently.

Compiled shaders are cached in `build\cmake\bin\shader_cache\`. The microcode encoding, register layouts
and tiling formulas follow the documentation in [Xenia](https://github.com/xenia-project/xenia)
(BSD-3-Clause); the code here is a separate implementation.

## Roadmap

1. **Renderer:** EDRAM targets are allocated at the full 2048-row EDRAM height although the game uses at most
   720; sizing them on demand would cut VRAM use at high render scales (1.9 GB at 400%).
2. **Audio polish:** XMA loop points inside a buffer are handled per packet, not per frame.
3. Function overrides for hot paths (memcpy/memset, critical sections) and frame pacing.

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
