# Patch-SdkShaderStatus.ps1 - sws's edit to its own ReXGlue SDK copy (.deps\rexglue-sdk). Idempotent.
# Lets the game's in-game overlay show when shaders are being built: the D3D12 pipeline cache records itself and
# counts every pipeline it creates (from the shader cache at start, and new ones while playing), and the GPU plugin
# (rexgpu-xenos.dll) exports
#     extern "C" int sws_pipeline_status(uint64_t* created)
# which returns 1 while pipelines are being created in the background (PipelineCache::IsCreatingPipelines) and writes
# the running total to *created. app\src\sws_cheats.cpp finds it with GetProcAddress, so a game built against an SDK
# without this edit still runs (the overlay then says the status isn't available).
# Exit code: 0 = already applied, 10 = applied now (SDK must be rebuilt), 1 = could not apply.
param([Parameter(Mandatory = $true)][string]$Sdk)
$f = Join-Path $Sdk 'src\graphics\d3d12\pipeline_cache.cpp'
if (-not (Test-Path $f)) { Write-Host "Patch-SdkShaderStatus: $f not found" -ForegroundColor Red; exit 1 }
$s = [IO.File]::ReadAllText($f)
if ($s -match 'sws_pipeline_status') { Write-Host 'Patch-SdkShaderStatus: already applied'; exit 0 }
$nl = if ($s -match "`r`n") { "`r`n" } else { "`n" }

$rxNs     = [regex]'(?m)^namespace rex::graphics::d3d12 \{\r?\n'
$rxInit   = [regex]'(?m)^(  creation_threads_busy_ = 0;\r?\n)'
$rxShut   = [regex]'(?m)^(void PipelineCache::Shutdown\(\) \{\r?\n)'
$rxCreate = [regex]'(?s)(ID3D12PipelineState\* PipelineCache::CreateD3D12Pipeline\([^)]*\)\s*\{\r?\n)'
foreach ($rx in @($rxNs, $rxInit, $rxShut, $rxCreate)) {
    if ($rx.Matches($s).Count -ne 1) { Write-Host "Patch-SdkShaderStatus: anchor not found once: $rx (SDK source differs)" -ForegroundColor Red; exit 1 }
}

$decl = 'namespace rex::graphics::d3d12 {' + $nl +
        '// sws (tools\Patch-SdkShaderStatus.ps1): shader build status for the game''s overlay, defined at the end of this file.' + $nl +
        'extern std::atomic<PipelineCache*> sws_pipeline_cache;' + $nl +
        'extern std::atomic<uint64_t> sws_pipelines_created;' + $nl
$s = $rxNs.Replace($s, { param($m) $decl }, 1)
$s = $rxInit.Replace($s, { param($m) $m.Groups[1].Value + '  sws_pipeline_cache.store(this);' + $nl }, 1)
$s = $rxShut.Replace($s, { param($m) $m.Groups[1].Value + '  sws_pipeline_cache.store(nullptr);' + $nl }, 1)
$s = $rxCreate.Replace($s, { param($m) $m.Groups[1].Value + '  sws_pipelines_created.fetch_add(1, std::memory_order_relaxed);' + $nl }, 1)
$tail = @(
    '',
    '// sws (tools\Patch-SdkShaderStatus.ps1)',
    'namespace rex::graphics::d3d12 {',
    'std::atomic<PipelineCache*> sws_pipeline_cache{nullptr};',
    'std::atomic<uint64_t> sws_pipelines_created{0};',
    '}  // namespace rex::graphics::d3d12',
    '',
    'extern "C" __declspec(dllexport) int sws_pipeline_status(uint64_t* created) {',
    '  if (created) *created = rex::graphics::d3d12::sws_pipelines_created.load(std::memory_order_relaxed);',
    '  rex::graphics::d3d12::PipelineCache* cache = rex::graphics::d3d12::sws_pipeline_cache.load();',
    '  return cache && cache->IsCreatingPipelines() ? 1 : 0;',
    '}',
    ''
) -join $nl
$s = $s.TrimEnd() + $nl + $tail
[IO.File]::WriteAllText($f, $s, (New-Object Text.UTF8Encoding $false))
Write-Host 'Patch-SdkShaderStatus: applied' -ForegroundColor Green
exit 10
