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
  per-draw render targets go to `capture\*.bmp`, and the log gets `CAP draw` lines with pipeline stats.
- Other aids: `SWSBR_RLOG`, `SWSBR_XTRACE`, `SWSBR_BINLOG=<s>`, `SWSBR_DUMP_SHADERS`, `SWSBR_SAMPLE`
  (thread stacks), `SWSBR_CPU_RESOLVE`, `SWSBR_NO_MIPS`. Crashes log a resolved host stack of `sub_XXXXXXXX` names, and
  `python tools/recomp/disasm.py build/xex 0xADDR` disassembles one of those functions.

## Status (end of last session)
- Playable: menus and cutscenes at 60 fps, gameplay at 30 fps (the game's own rate), saves load and write.
- Texture mips (with packed tails) are done; `SWSBR_NO_MIPS=1` turns them off for comparison.
- Next steps: a salmon tint on translucent volumes near the start area
  (alpha-blended draws with VS DD78812E8ACD8610 and PS AC52CC356C44687F), 3D/array textures, point sprites,
  XMA audio decoding.
- Reference for Xenos behaviour: the Xenia source (BSD-3). Fetch raw files from
  raw.githubusercontent.com/xenia-project/xenia/master/src/xenia/gpu/... with curl instead of reading the
  whole tree.
- Key files: runtime/src/gpu/{renderer,shader,command_processor}.cpp, runtime/src/kernel/{xam,kernel_io}.cpp.
