<#
  tools/engine_instance.ps1 の -Snapshot / -FromSnapshot / -DryRun(-ExtraArgs の渡り方)と、tools/worktree_setup.ps1 の 9 レーンのポート表と、
  lane-D:p / lane-D:s のブロックのテスト(NB0。EXEC_W2 §2.11 / K28)。
  エンジンは起動しない(偽の exe とフォルダだけ。窓も GPU も使わない)。ビルドもしない。
    pwsh tools/tests/snapshot_test.ps1
#>
$ErrorActionPreference = 'Stop'
$toolsDir = Split-Path -Parent $PSScriptRoot
$repo = Split-Path -Parent $toolsDir
$inst = Join-Path $toolsDir 'engine_instance.ps1'
$wt = Join-Path $toolsDir 'worktree_setup.ps1'
$fail = 0
function Assert-That([bool]$c, [string]$m) { if ($c) { Write-Host "  PASS: $m" } else { Write-Host "  FAIL: $m"; $script:fail++ } }
function Invoke-Inst([string[]]$a) {
    $out = & pwsh -NoProfile -File $inst @a 2>&1 | ForEach-Object { "$_" }
    return [pscustomobject]@{ code = $LASTEXITCODE; text = ($out -join "`n"); last = ($out | Select-Object -Last 1) }
}

$tmp = Join-Path ([IO.Path]::GetTempPath()) ('dx12-snaptest-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force $tmp | Out-Null
try {
    # 偽のソース worktree(build\release と assets と shaders)
    $srcRoot = Join-Path $tmp 'src'
    $bd = Join-Path $srcRoot 'build\release'
    New-Item -ItemType Directory -Force (Join-Path $bd 'shaders'), (Join-Path $bd 'D3D12'), (Join-Path $srcRoot 'assets\editor'), (Join-Path $srcRoot 'shaders') | Out-Null
    Set-Content (Join-Path $bd 'DX12Engine.exe') 'exe-v1'
    Set-Content (Join-Path $bd 'GameRuntime.exe') 'game-v1'
    Set-Content (Join-Path $bd 'core.dll') 'dll-v1'
    Set-Content (Join-Path $bd 'shaders\a.cso') 'cso-v1'
    Set-Content (Join-Path $bd 'D3D12\D3D12Core.dll') 'agility'
    Set-Content (Join-Path $srcRoot 'assets\editor\a.txt') 'asset-v1'
    Set-Content (Join-Path $srcRoot 'shaders\a.hlsl') 'hlsl-v1'
    $snapRoot = Join-Path $tmp 'snap'
    $common = @('-SnapRoot', $snapRoot, '-SourceRoot', $srcRoot, '-Lane', 'lane-B')

    Write-Host '(a) -Snapshot'
    $r = Invoke-Inst (@('-Snapshot') + $common + @('-Sha', 'aaaa1111'))
    Assert-That ($r.code -eq 0) "snapshot ok (exit $($r.code)): $($r.text)"
    $j = $r.last | ConvertFrom-Json
    $d1 = Join-Path $snapRoot 'b\aaaa1111'
    Assert-That ($j.dir -eq $d1 -and -not $j.reused) 'placed under <snapRoot>\b\<sha> (lane- prefix stripped)'
    foreach ($f in 'DX12Engine.exe', 'GameRuntime.exe', 'core.dll', 'shaders\a.cso', 'D3D12\D3D12Core.dll', 'assets\editor\a.txt', 'shaders-src\a.hlsl', 'snapshot.json') {
        Assert-That (Test-Path (Join-Path $d1 $f)) "contains $f"
    }
    foreach ($f in 'DX12Engine.exe', 'core.dll', 'shaders\a.cso') {
        $it = Get-Item (Join-Path $d1 $f)
        Assert-That ($it.LinkType -ne 'HardLink') "$f is a real copy, not a hard link"
    }
    $r2 = Invoke-Inst (@('-Snapshot') + $common + @('-Sha', 'aaaa1111'))
    Assert-That ($r2.code -eq 0 -and (($r2.last | ConvertFrom-Json).reused -eq $true)) 'same sha is reused'

    Write-Host '(b) no lock: lane can relink while the snapshot is in use'
    # 対照: ビルド出力の exe を直接握ると、同じ場所への書き込み(= link)は失敗する(K28 の問題そのもの)
    $held = [IO.File]::Open((Join-Path $bd 'DX12Engine.exe'), 'Open', 'Read', 'Read')
    $directBlocked = $false
    try { $w = [IO.File]::Open((Join-Path $bd 'DX12Engine.exe'), 'Open', 'Write', 'None'); $w.Dispose() } catch [IO.IOException] { $directBlocked = $true }
    $held.Dispose()
    Assert-That $directBlocked 'control: running the build output directly locks it (link would fail)'
    # スナップショットの exe / dll を握っている間に、元のビルド出力を書き換え・差し替えられる
    $h1 = [IO.File]::Open((Join-Path $d1 'DX12Engine.exe'), 'Open', 'Read', 'Read')
    $h2 = [IO.File]::Open((Join-Path $d1 'core.dll'), 'Open', 'Read', 'Read')
    $relinkOk = $true
    try {
        Set-Content (Join-Path $bd 'DX12Engine.exe') 'exe-v2'
        Set-Content (Join-Path $bd 'core.dll') 'dll-v2'
        Remove-Item (Join-Path $bd 'GameRuntime.exe') -Force
        Set-Content (Join-Path $bd 'shaders\a.cso') 'cso-v2'
    } catch { $relinkOk = $false; Write-Host "    $_" }
    Assert-That $relinkOk 'incremental build output can be rewritten while snapshot files are open'
    Assert-That ((Get-Content (Join-Path $d1 'DX12Engine.exe') -Raw).Trim() -eq 'exe-v1' -and (Get-Content (Join-Path $d1 'core.dll') -Raw).Trim() -eq 'dll-v1') 'snapshot content stays pinned to its sha'
    # 起動(インスタンス用コピー)の元になるのはスナップショットだけ: -FromSnapshot -DryRun の buildDir
    $h1.Dispose(); $h2.Dispose()

    Write-Host '(c) -FromSnapshot / retention'
    $r = Invoke-Inst @('-Name', 'snaptest', '-Port', '8881', '-FromSnapshot', 'b/aaaa1111', '-DryRun', '-SnapRoot', $snapRoot)
    $j = $r.last | ConvertFrom-Json
    Assert-That ($r.code -eq 0 -and $j.buildDir -eq $d1 -and $j.fromSnapshot -and $j.buildExists) "-FromSnapshot b/<sha> points at the snapshot folder: $($r.last)"
    Start-Sleep -Milliseconds 50
    foreach ($s in 'bbbb2222', 'cccc3333', 'dddd4444') {
        Set-Content (Join-Path $bd 'DX12Engine.exe') "exe-$s"
        $x = Invoke-Inst (@('-Snapshot') + $common + @('-Sha', $s))
        Assert-That ($x.code -eq 0) "snapshot $s"
        Start-Sleep -Milliseconds 50
    }
    $left = @(Get-ChildItem (Join-Path $snapRoot 'b') -Directory | Where-Object { $_.Name -notlike '.tmp-*' } | ForEach-Object { $_.Name } | Sort-Object)
    Assert-That (($left -join ',') -eq 'bbbb2222,cccc3333,dddd4444') "keeps the newest 3 per lane, oldest removed: $($left -join ',')"
    $r = Invoke-Inst @('-Name', 'snaptest', '-Port', '8881', '-FromSnapshot', 'b/latest', '-DryRun', '-SnapRoot', $snapRoot)
    Assert-That (($r.last | ConvertFrom-Json).buildDir -eq (Join-Path $snapRoot 'b\dddd4444')) 'b/latest = newest'
    $r = Invoke-Inst @('-Name', 'snaptest', '-Port', '8881', '-FromSnapshot', 'b/aaaa1111', '-DryRun', '-SnapRoot', $snapRoot)
    Assert-That ($r.code -eq 4) "pruned/missing snapshot -> exit 4 (got $($r.code))"
    $r = Invoke-Inst @('-Name', 'snaptest', '-Port', '8881', '-FromSnapshot', '../b/dddd4444', '-DryRun', '-SnapRoot', $snapRoot)
    Assert-That ($r.code -eq 2) "path traversal in lane -> exit 2 (got $($r.code))"
    $r = Invoke-Inst @('-Name', 'snaptest', '-Port', '8881', '-FromSnapshot', 'b/..', '-DryRun', '-SnapRoot', $snapRoot)
    Assert-That ($r.code -eq 2) "path traversal in sha -> exit 2 (got $($r.code))"
    $r = Invoke-Inst @('-Name', 'snaptest', '-Port', '8881', '-FromSnapshot', 'b/dddd4444', '-BuildDir', $bd, '-DryRun', '-SnapRoot', $snapRoot)
    Assert-That ($r.code -eq 2) "-FromSnapshot with -BuildDir -> exit 2 (got $($r.code))"
    $r = Invoke-Inst @('-Snapshot', '-SnapRoot', $snapRoot, '-SourceRoot', $srcRoot, '-Sha', 'x')
    Assert-That ($r.code -eq 2) "-Snapshot without -Lane -> exit 2 (got $($r.code))"

    Write-Host '(d) -ExtraArgs "--a --b" arrives as 2 arguments (-File and -Command)'
    $r = Invoke-Inst @('-Name', 'argtest', '-Port', '8881', '-BuildDir', $bd, '-DryRun', '-ExtraArgs', '--a --b')
    $a = @(($r.last | ConvertFrom-Json).args)
    Assert-That ((($a | Select-Object -Last 2) -join '|') -eq '--a|--b' -and $a.Count -eq 7) "-File, one string with a space: $($a -join '|')"
    $r = Invoke-Inst @('-Name', 'argtest', '-Port', '8881', '-BuildDir', $bd, '-DryRun', '-ExtraArgs', '--splash-skip-at,300,800,1200,--splash-selftest')
    $a = @(($r.last | ConvertFrom-Json).args)
    Assert-That ((($a | Select-Object -Last 3) -join '|') -eq '--splash-skip-at|300,800,1200|--splash-selftest') "-File, comma-joined: $($a -join '|')"
    $out = & pwsh -NoProfile -Command "& '$inst' -Name argtest -Port 8881 -BuildDir '$bd' -DryRun -ExtraArgs '--a --b'" | Select-Object -Last 1
    $a = @(($out | ConvertFrom-Json).args)
    Assert-That ((($a | Select-Object -Last 2) -join '|') -eq '--a|--b' -and $a.Count -eq 7) "-Command, one string with a space: $($a -join '|')"
    $out = & pwsh -NoProfile -Command "& '$inst' -Name argtest -Port 8881 -BuildDir '$bd' -DryRun -ExtraArgs @('--a','--b')" | Select-Object -Last 1
    $a = @(($out | ConvertFrom-Json).args)
    Assert-That ((($a | Select-Object -Last 2) -join '|') -eq '--a|--b' -and $a.Count -eq 7) "-Command, real array: $($a -join '|')"
    $out = & pwsh -NoProfile -Command "& '$inst' -Name argtest -Port 8881 -BuildDir '$bd' -DryRun -ExtraArgs @('--splash-skip-at','300,800,1200')" | Select-Object -Last 1
    $a = @(($out | ConvertFrom-Json).args)
    Assert-That ((($a | Select-Object -Last 2) -join '|') -eq '--splash-skip-at|300,800,1200') "-Command, array with a comma value: $($a -join '|')"

    Write-Host '(e) worktree_setup.ps1 -WhatIf: 9 lanes, ports do not collide'
    $mcp = @{}; $ui = @{}; $branches = @{}; $cfg = @{}
    foreach ($l in 'A', 'B', 'C', 'D', 'E', 'B2', 'CF', 'F', 'G') {
        $o = @(& pwsh -NoProfile -File $wt -Lane $l -WhatIf 2>&1 | ForEach-Object { "$_" })
        $m = $o | Select-String -Pattern "lane $l`: engine MCP port (\d+), UI test port (\d+)" | Select-Object -First 1
        $b = $o | Select-String -Pattern 'branch=(\S+) configure=(\w+)' | Select-Object -First 1
        if ($m -and $b) { $mcp[$l] = [int]$m.Matches[0].Groups[1].Value; $ui[$l] = [int]$m.Matches[0].Groups[2].Value; $branches[$l] = $b.Matches[0].Groups[1].Value; $cfg[$l] = $b.Matches[0].Groups[2].Value }
    }
    Assert-That ($mcp.Count -eq 9) "all 9 lanes accepted by -Lane ($($mcp.Count))"
    Assert-That (@($mcp.Values | Select-Object -Unique).Count -eq 9) 'MCP ports unique'
    Assert-That (@($ui.Values | Select-Object -Unique).Count -eq 9) 'UI ports unique'
    $all = @($mcp.Values) + @($ui.Values)
    Assert-That (-not ($all | Where-Object { $_ -in 8856, 8915 })) '8856 / 8915 (dogfood) not used'
    Assert-That (-not ($all | Where-Object { $_ -ge 8860 -and $_ -le 8899 })) 'fleet / kit band 8860-8899 (incl. 8881-8889) not used'
    Assert-That (($mcp.A -eq 8851) -and ($mcp.B -eq 8852) -and ($mcp.C -eq 8853) -and ($mcp.D -eq 8855) -and ($ui.A -eq 8911) -and ($ui.B -eq 8912) -and ($ui.C -eq 8913) -and ($ui.D -eq 8914)) 'existing 4 lanes keep their ports'
    Assert-That (($branches.A -eq 'wave-lane-a') -and ($branches.B -eq 'wave-lane-b') -and ($branches.C -eq 'wave-lane-c') -and ($branches.D -eq 'wave-lane-d')) 'existing 4 lanes keep their default branches'
    Assert-That (($cfg.D -eq 'False') -and ($cfg.F -eq 'False') -and ($cfg.G -eq 'False') -and ($cfg.A -eq 'True') -and ($cfg.E -eq 'True') -and ($cfg.B2 -eq 'True') -and ($cfg.CF -eq 'True')) 'D / F / G are -NoBuild, the others configure'
    Assert-That (($branches.E -eq 'w2/av') -and ($branches.B2 -eq 'w2/bs') -and ($branches.CF -eq 'w2/cf') -and ($branches.F -eq 'w2/nbp') -and ($branches.G -eq 'w2/nbs')) 'new lanes default to w2/<name>'

    Write-Host '(f) anchors: lane-D:p / lane-D:s blocks'
    foreach ($f in 'tests\CMakeLists.txt', 'tools\mcp-server\scripts\tests.lane-d.txt') {
        $t = Get-Content (Join-Path $repo $f) -Raw
        Assert-That (($t -match '==== lane-D:p begin ====') -and ($t -match '==== lane-D:p end ====') -and ($t -match '==== lane-D:s begin ====') -and ($t -match '==== lane-D:s end ====')) "$f has lane-D:p and lane-D:s"
    }
    $cm = Get-Content (Join-Path $repo 'tests\CMakeLists.txt') -Raw
    Assert-That ($cm -match '==== lane-D end ====\r?\n\r?\n# ==== lane-D:p begin ====\r?\n# ==== lane-D:p end ====\r?\n\r?\n# ==== lane-D:s begin ====') 'tests/CMakeLists.txt: p and s are siblings right after lane-D end, one blank line between'
    if (Get-Command node -ErrorAction SilentlyContinue) {
        & node (Join-Path $toolsDir 'check_anchors.mjs') --quiet 2>&1 | Out-Null
        Assert-That ($LASTEXITCODE -eq 0) 'tools/check_anchors.mjs passes'
    }
}
finally { Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue }

if ($fail -gt 0) { Write-Host "FAILED: $fail"; exit 1 }
Write-Host 'ALL PASSED'
