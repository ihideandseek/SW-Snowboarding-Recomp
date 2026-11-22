# Working notes for Claude

Static recompilation of Shaun White Snowboarding (Xbox 360) to Windows x64. README.md covers the
architecture, hardware findings and debugging aids. Read only the parts you need.

## Workflow
- Branch `recomp-runtime`, open PR ihideandseek/SWSBR#1 into `main`. Commit and push only when the user asks.
  End commit messages with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
- Never commit game data or generated code. `game/` and `build/` are gitignored and must stay that way.
- Build the runtime with `cmd //c "tools\build_runtime.cmd"` from Bash (keep the quotes; about 30 s). Rerun the recompiler
  (`build.ps1`) only when tools/recomp changes.
- Kill the game before rebuilding, otherwise linking fails with LNK1104: `taskkill /F /IM SWSBR.exe`.
- In inline Python run from Bash, `\n` inside heredocs can become real newlines in C++ string literals.
  For larger edits, write a .py file and run it, or use the Edit tool.

## Running and testing (exe and log in build\cmake\bin)
- Scripted input that reaches gameplay without needing window focus:
  `SWSBR_INPUT_SCRIPT="28:start,40:a,48:start,70:a,92:a,100:y,104:lup:12"`. That path is Start → load save →
  rider (A) → inventory (Start = start riding) → loading → Continue (A) → welcome dialog (A) → riding.
- Screenshot: `tools\screenshot.ps1 -Title "PC Recomp" -Out file.png`.
- Read `swsbr.log` with a shared-read FileStream (the game keeps it open). It logs `Renderer: frame N` and
  `Renderer time` every 4 s.
- Frame capture: create `build\cmake\bin\capture.now` while the game runs. The next frame's resolves and
  per-draw render targets go to `capture\*.bmp`, and the log gets `CAP draw` lines with pipeline stats,
  vertex words in hex, texture fetch constants and raw texture dumps (`capture/tex_*.bin`).
- Other aids: `SWSBR_RLOG`, `SWSBR_XTRACE`, `SWSBR_BINLOG=<s>`, `SWSBR_DUMP_SHADERS`, `SWSBR_SAMPLE`
  (thread stacks), `SWSBR_CPU_RESOLVE`, `SWSBR_NO_MIPS`, `SWSBR_DEBUG_PS`, `SWSBR_ZPD_SAMPLES`, `SWSBR_XMALOG`, `SWSBR_RENDER_SCALE`,
  `SWSBR_FTRACE=<path text>`. Crashes log a resolved host stack of `sub_XXXXXXXX` names, and
  `python tools/recomp/disasm.py build/xex 0xADDR` disassembles one of those functions.

## Status (end of last session)
- Playable: menus and cutscenes at 60 fps, gameplay 45-60 fps on the discrete GPU (about 28 on the Intel iGPU,
  which the runtime used before it asked for the high-performance adapter), saves load and write.
- Texture mips (with packed tails) are done; `SWSBR_NO_MIPS=1` turns them off for comparison.
- The orange/salmon walls near the start area (VS DD78812E8ACD8610, PS AC52CC356C44687F) are the opening
  tutorial's area markers: game data (solid orange texture, white vertex colour with an alpha gradient), confirmed
  by the user against the console. Not a bug; README has details.
- XMA audio works (FFmpeg wmapro, frames cut out of XMA packets; README has the details). FFmpeg lives in
  build\ffmpeg (tools\fetch_ffmpeg.ps1). The game uses no 3D/array textures or point sprites.
- Render scale works (launcher setting or `SWSBR_RENDER_SCALE`). The game uses no gamma EDRAM formats and no
  depth bias (surveyed boot to gameplay); host MSAA is pointless because the game already renders at 2x MSAA.
- The missing/ball rider is fixed: VMX128 `vupkhsb128`/`vupklsb128` with vA = 0x60 are the halfword unpacks
  (tools/recomp/ppc.py), which the animation code uses for compressed bone translations. After any decoder change,
  rerun the recompiler (build.ps1), then toolsuild_runtime.cmd.
- Unverified: whether the background flashing the user reported is gone too (the menu background changed with
  the fix). `SWSBR_PARAMLOG=1` logs the engine's shader-parameter handlers (bone palettes go through
  sub_82638668 at c4); the write-watch tools are in README.
- Screenshots of the window are stale while the Remote Desktop session is disconnected; use frame captures.
- Next: background flashing check, on-demand EDRAM target height, XMA per-frame loops, hot-path overrides.
- `SWSBR_DEFAULT_GPU=1` keeps Windows' default adapter. Timings over Remote Desktop are unreliable.
- Reference for Xenos behaviour: the Xenia source (BSD-3). Fetch raw files from
  raw.githubusercontent.com/xenia-project/xenia/master/src/xenia/gpu/... with curl instead of reading the
  whole tree.
- Key files: runtime/src/gpu/{renderer,shader,command_processor}.cpp, runtime/src/kernel/{xam,kernel_io}.cpp.
