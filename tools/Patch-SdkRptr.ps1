# Patch-SdkRptr.ps1 - TFU2's own change to its private ReXGlue SDK copy (.deps\rexglue-sdk). Idempotent.
# Adds cvar rptr_writeback_per_packet (default false): the GPU command processor publishes the primary ring read
# pointer before every packet instead of only when a whole kick has been executed.
# Why (docs\STATUS.md 2026-11-30): TFU2 calls InsertBlockOnAsyncResources (sub_8283C690). That parks the GPU in
# WAIT_REG_MEM until the game signals. Meanwhile the game's main thread waits for ring space by polling the read
# pointer (sub_8283CB00). The SDK only published the pointer after the whole kick, so the game saw a stale value and
# both sides waited forever. A console moves the pointer as it consumes packets.
# Exit code: 0 = already applied, 10 = applied now (SDK must be rebuilt), 1 = could not apply.
param([Parameter(Mandatory = $true)][string]$Sdk)
$f = Join-Path $Sdk 'src\graphics\command_processor.cpp'
if (-not (Test-Path $f)) { Write-Host "Patch-SdkRptr: $f not found" -ForegroundColor Red; exit 1 }
$s = [IO.File]::ReadAllText($f)
if ($s -match 'rptr_writeback_per_packet') { Write-Host 'Patch-SdkRptr: read-pointer edit already applied' } else {
$nl = if ($s -match "`r`n") { "`r`n" } else { "`n" }
$rx1 = [regex]'REXCVAR_DEFINE_BOOL\(vsync, true, "GPU", "Enable vertical sync"\);'
$rx2 = [regex]'(?s)(uint32_t CommandProcessor::ExecutePrimaryBuffer\(uint32_t read_index, uint32_t write_index\) \{.*?\r?\n  do \{\r?\n)(    if \(!ExecutePacket\(&reader\)\) \{)'
if (-not $rx1.IsMatch($s) -or -not $rx2.IsMatch($s)) { Write-Host 'Patch-SdkRptr: anchors not found (SDK source differs)' -ForegroundColor Red; exit 1 }
$add1 = 'REXCVAR_DEFINE_BOOL(vsync, true, "GPU", "Enable vertical sync");' + $nl +
        'REXCVAR_DEFINE_BOOL(rptr_writeback_per_packet, false, "GPU",' + $nl +
        '                    "Publish the primary ring read pointer before every packet (TFU2 async-resource block)");'
$add2 = '    if (REXCVAR_GET(rptr_writeback_per_packet) && read_ptr_writeback_ptr_) {' + $nl +
        '      // tfu2: a console advances RPTR as packets are consumed; a guest polling it for ring space must see that' + $nl +
        '      // even while this thread is parked inside the packet (WAIT_REG_MEM).' + $nl +
        '      memory::store_and_swap<uint32_t>(memory_->TranslatePhysical(read_ptr_writeback_ptr_),' + $nl +
        '                                       uint32_t(reader.read_offset() / sizeof(uint32_t)));' + $nl +
        '    }' + $nl
$s = $rx1.Replace($s, { param($m) $add1 }, 1)
$s = $rx2.Replace($s, { param($m) $m.Groups[1].Value + $add2 + $m.Groups[2].Value }, 1)
[IO.File]::WriteAllText($f, $s, (New-Object Text.UTF8Encoding $false))
Write-Host 'Patch-SdkRptr: read-pointer edit applied' -ForegroundColor Green
}

# --- edit 2 (2026-11-30): on device removal, write the D3D12 debug layer's stored messages to the log.
# Only has content when the game runs with --d3d12_debug=true (tools\run.ps1 -GpuDebug).
$f2 = Join-Path $Sdk 'src\graphics\d3d12\command_processor.cpp'
$t = [IO.File]::ReadAllText($f2)
if ($t -match 'D3D12 debug\[') { Write-Host 'Patch-SdkRptr: debug-message edit already applied' } else {
    $nl2 = if ($t -match "`r`n") { "`r`n" } else { "`n" }
    $rx3 = [regex]'(?s)(REXGPU_ERROR\("D3D12 device removed: HRESULT 0x\{:08X\} - \{\}", static_cast<unsigned>\(reason\),\s*reason_str\);\r?\n)'
    if (-not $rx3.IsMatch($t)) { Write-Host 'Patch-SdkRptr: device-removed anchor not found' -ForegroundColor Red; exit 1 }
    $add3 = @(
        '  {  // tfu2: last debug-layer messages (needs --d3d12_debug=true)',
        '    Microsoft::WRL::ComPtr<ID3D12InfoQueue> tfu2_iq;',
        '    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&tfu2_iq)))) {',
        '      UINT64 tfu2_n = tfu2_iq->GetNumStoredMessages();',
        '      REXGPU_ERROR("D3D12 debug: {} stored messages", tfu2_n);',
        '      for (UINT64 tfu2_i = tfu2_n > 40 ? tfu2_n - 40 : 0; tfu2_i < tfu2_n; ++tfu2_i) {',
        '        SIZE_T tfu2_len = 0;',
        '        tfu2_iq->GetMessage(tfu2_i, nullptr, &tfu2_len);',
        '        if (!tfu2_len) continue;',
        '        std::vector<char> tfu2_buf(tfu2_len);',
        '        D3D12_MESSAGE* tfu2_msg = reinterpret_cast<D3D12_MESSAGE*>(tfu2_buf.data());',
        '        if (SUCCEEDED(tfu2_iq->GetMessage(tfu2_i, tfu2_msg, &tfu2_len)) && tfu2_msg->pDescription) {',
        '          REXGPU_ERROR("D3D12 debug[{}]: {}", tfu2_i, tfu2_msg->pDescription);',
        '        }',
        '      }',
        '    }',
        '  }'
    ) -join $nl2
    $t = $rx3.Replace($t, { param($m) $m.Groups[1].Value + $add3 + $nl2 }, 1)
    [IO.File]::WriteAllText($f2, $t, (New-Object Text.UTF8Encoding $false))
    Write-Host 'Patch-SdkRptr: debug-message edit applied' -ForegroundColor Green
}
# --- edit 3 (2026-11-30): resolution_scale > 1 removed the D3D12 device on level load: a texture upload copied a
# 64x64 source into a 32x32 destination mip (R8G8B8A8). Clamp the copy to the destination mip and log the texture once.
$f3 = Join-Path $Sdk 'src\graphics\d3d12\texture_cache.cpp'
$u = [IO.File]::ReadAllText($f3)
if ($u -match 'tfu2 texture copy clamp') { Write-Host 'Patch-SdkRptr: copy-clamp edit already applied' } else {
    $nl3 = if ($u -match "`r`n") { "`r`n" } else { "`n" }
    $rx4 = [regex]'(    for \(uint32_t slice = 0; slice < array_size; \+\+slice\) \{\r?\n      command_list\.D3DCopyTextureRegion\(&location_dest, 0, 0, 0, &location_source, source_box_ptr\);)'
    if ($rx4.Matches($u).Count -ne 1) { Write-Host 'Patch-SdkRptr: texture copy anchor not found exactly once' -ForegroundColor Red; exit 1 }
    $add4 = @(
        '    {  // tfu2: never submit a copy larger than the destination mip (D3D12 removes the device)',
        '      D3D12_RESOURCE_DESC tfu2_desc = texture_resource->GetDesc();',
        '      uint32_t tfu2_dst_w = std::max(uint32_t(tfu2_desc.Width) >> level, uint32_t(1));',
        '      uint32_t tfu2_dst_h = std::max(uint32_t(tfu2_desc.Height) >> level, uint32_t(1));',
        '      uint32_t tfu2_src_w = source_box_ptr ? uint32_t(source_box.right - source_box.left)',
        '                                           : uint32_t(location_source.PlacedFootprint.Footprint.Width);',
        '      uint32_t tfu2_src_h = source_box_ptr ? uint32_t(source_box.bottom - source_box.top)',
        '                                           : uint32_t(location_source.PlacedFootprint.Footprint.Height);',
        '      if (!host_block_compressed && (tfu2_src_w > tfu2_dst_w || tfu2_src_h > tfu2_dst_h)) {',
        '        static int tfu2_logged = 0;',
        '        if (tfu2_logged < 8) {',
        '          ++tfu2_logged;',
        '          REXGPU_ERROR("tfu2 texture copy clamp: guest {}x{} fmt {} scaled {} tiled {} packed_mips {} mip_max {} "',
        '                       "level {} level_packed {} src {}x{} dst {}x{} box {}",',
        '                       width, height, uint32_t(guest_format), uint32_t(texture_key.scaled_resolve),',
        '                       uint32_t(texture_key.tiled), uint32_t(texture_key.packed_mips),',
        '                       uint32_t(texture_key.mip_max_level), level, level_packed, tfu2_src_w, tfu2_src_h,',
        '                       tfu2_dst_w, tfu2_dst_h, source_box_ptr ? 1 : 0);',
        '        }',
        '        if (!source_box_ptr) {',
        '          source_box.left = 0;',
        '          source_box.top = 0;',
        '          source_box.front = 0;',
        '          source_box.back = location_source.PlacedFootprint.Footprint.Depth;',
        '          source_box_ptr = &source_box;',
        '        }',
        '        source_box.right = source_box.left + std::min(tfu2_src_w, tfu2_dst_w);',
        '        source_box.bottom = source_box.top + std::min(tfu2_src_h, tfu2_dst_h);',
        '      }',
        '    }'
    ) -join $nl3
    $u = $rx4.Replace($u, { param($m) $add4 + $nl3 + $m.Groups[1].Value }, 1)
    [IO.File]::WriteAllText($f3, $u, (New-Object Text.UTF8Encoding $false))
    Write-Host 'Patch-SdkRptr: copy-clamp edit applied' -ForegroundColor Green
}
# --- edit 4 (2026-11-30): readback_resolve copies EVERY render-to-texture result back to guest memory, and a
# new address/size (the game uses dynamic resolution) forces a full GPU sync. TFU2 only needs its tiny luminance
# target. New cvar readback_resolve_max_bytes: resolves larger than this are not read back (0 = no limit).
$f4 = Join-Path $Sdk 'src\graphics\d3d12\command_processor.cpp'
$v = [IO.File]::ReadAllText($f4)
if ($v -match 'readback_resolve_max_bytes') { Write-Host 'Patch-SdkRptr: readback-limit edit already applied' } else {
    $nl4 = if ($v -match "`r`n") { "`r`n" } else { "`n" }
    $rx5 = [regex]'REXCVAR_DEFINE_BOOL\(d3d12_readback_resolve, false, "GPU/D3D12",'
    $rx6 = [regex]'(  bool is_scaled = texture_cache_->IsDrawResolutionScaled\(\);\r?\n  uint64_t resolve_key = MakeReadbackResolveKey)'
    if ($rx5.Matches($v).Count -ne 1 -or $rx6.Matches($v).Count -ne 1) { Write-Host 'Patch-SdkRptr: readback anchors not found exactly once' -ForegroundColor Red; exit 1 }
    $add5 = 'REXCVAR_DEFINE_INT32(readback_resolve_max_bytes, 0, "GPU/D3D12",' + $nl4 +
            '                     "tfu2: skip CPU readback of resolves larger than this many bytes (0 = no limit)");' + $nl4
    $add6 = '  {  // tfu2: only small resolves (the exposure luminance chain) are worth a readback' + $nl4 +
            '    int32_t tfu2_max = REXCVAR_GET(readback_resolve_max_bytes);' + $nl4 +
            '    if (tfu2_max > 0 && written_length > uint32_t(tfu2_max)) {' + $nl4 +
            '      return true;' + $nl4 +
            '    }' + $nl4 +
            '  }' + $nl4
    $v = $rx5.Replace($v, { param($m) $add5 + $m.Value }, 1)
    $v = $rx6.Replace($v, { param($m) $add6 + $m.Groups[1].Value }, 1)
    [IO.File]::WriteAllText($f4, $v, (New-Object Text.UTF8Encoding $false))
    Write-Host 'Patch-SdkRptr: readback-limit edit applied' -ForegroundColor Green
}
# --- edit 5 (2026-11-30): at resolution_scale > 1 the readback of small k_8_8_8_8 targets is what collapses the frame
# rate (scale 2 + readback none = 30 fps; scale 2 + readback = 1.3 fps). New cvar readback_resolve_format: only
# resolves whose destination format has this number are read back (-1 = any). 32 = k_16_16_16_16_FLOAT, the game's
# luminance chain. Each distinct readback is logged once ("tfu2 readback").
$f5 = Join-Path $Sdk 'src\graphics\d3d12\command_processor.cpp'
$w = [IO.File]::ReadAllText($f5)
if ($w -match 'readback_resolve_format') { Write-Host 'Patch-SdkRptr: readback-format edit already applied' } else {
    $nl5 = if ($w -match "`r`n") { "`r`n" } else { "`n" }
    $rx7 = [regex]'REXCVAR_DEFINE_INT32\(readback_resolve_max_bytes, 0, "GPU/D3D12",'
    $rx8 = [regex]'(    if \(tfu2_max > 0 && written_length > uint32_t\(tfu2_max\)\) \{\r?\n      return true;\r?\n    \}\r?\n)'
    if ($rx7.Matches($w).Count -ne 1 -or $rx8.Matches($w).Count -ne 1) { Write-Host 'Patch-SdkRptr: readback-format anchors not found exactly once' -ForegroundColor Red; exit 1 }
    $add7 = 'REXCVAR_DEFINE_INT32(readback_resolve_format, -1, "GPU/D3D12",' + $nl5 +
            '                     "tfu2: only read back resolves with this destination ColorFormat number (-1 = any)");' + $nl5
    $add8 = @(
        '    uint32_t tfu2_fmt = uint32_t(register_file_->Get<reg::RB_COPY_DEST_INFO>().copy_dest_format);',
        '    int32_t tfu2_want = REXCVAR_GET(readback_resolve_format);',
        '    if (tfu2_want >= 0 && tfu2_fmt != uint32_t(tfu2_want)) {',
        '      return true;',
        '    }',
        '    static uint64_t tfu2_seen[64];',
        '    static uint32_t tfu2_seen_count = 0;',
        '    uint64_t tfu2_key = (uint64_t(written_address) << 32) | written_length;',
        '    bool tfu2_known = false;',
        '    for (uint32_t tfu2_i = 0; tfu2_i < tfu2_seen_count; ++tfu2_i) tfu2_known |= (tfu2_seen[tfu2_i] == tfu2_key);',
        '    if (!tfu2_known && tfu2_seen_count < 64) {',
        '      tfu2_seen[tfu2_seen_count++] = tfu2_key;',
        '      REXGPU_INFO("tfu2 readback: 0x{:08X} {} bytes, dest format {}", written_address, written_length, tfu2_fmt);',
        '    }'
    ) -join $nl5
    $w = $rx7.Replace($w, { param($m) $add7 + $m.Value }, 1)
    $w = $rx8.Replace($w, { param($m) $m.Groups[1].Value + $add8 + $nl5 }, 1)
    [IO.File]::WriteAllText($f5, $w, (New-Object Text.UTF8Encoding $false))
    Write-Host 'Patch-SdkRptr: readback-format edit applied' -ForegroundColor Green
}
exit 0
