<#
  メインPC(このPC)の夜間ランナー用の関数集。runner.ps1 -Mode main / sub.ps1 / sp.ps1 が dot-source する(単体では何もしない)。
  Windows PowerShell 5.1 と pwsh 7 の両方で動く。UTF-8 BOM 付きで保存する。docs/AGENT_HARNESS.md の「メインPCの夜間ランナー」。

  置き場(既定 C:\Users\ryuto\.uno-runner-main\):
    night.json            設定(無ければ既定)。window / routine / briefs / toast / keepReportDays
    night-override.json   テスト用の時間帯の上書き { start, end, graceEnd }(sp.ps1 night-override -Minutes 10)。環境変数 UNO_NIGHT_WINDOW="start,end[,graceEnd]" も同じ
    night-state.json      ランナーが書く(今夜の窓・定例を入れたか・報告を書いたか)
    night-briefs\pending|running|done|failed\<名前>.md   夜間ブリーフ
    night-reports\YYYY-MM-DD.md   朝の報告   night-reports\data\buildtime-*.json  ビルド時間の解析
#>

$script:NightDefaultRoot = Join-Path $env:USERPROFILE '.uno-runner-main'

function Read-JsonFile([string]$path) {
    try { return (Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json) } catch { return $null }
}
function Write-TextFile([string]$path, [string]$text) {
    $dir = Split-Path -Parent $path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $tmp = "$path.tmp"
    [IO.File]::WriteAllText($tmp, $text, (New-Object System.Text.UTF8Encoding($false)))
    Move-Item -LiteralPath $tmp -Destination $path -Force
}
function ConvertTo-LocalTime($v) {
    # JSON から読んだ時刻(5.1 は文字列、7 は DateTime)を、ローカルの DateTime にする。Z 付き(UTC)なら変換する
    $d = $v
    if ($v -isnot [DateTime]) { $d = [DateTime]::Parse([string]$v, [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::RoundtripKind) }
    if ($d.Kind -eq 'Utc') { return $d.ToLocalTime() }
    return $d   # Z なし(Local / Unspecified)はそのままローカル時刻
}

# ---------------------------------------------------------------- 設定
function Get-NightConfig([string]$Root = $script:NightDefaultRoot) {
    $cfg = [pscustomobject]@{
        window = [pscustomobject]@{ start = '02:00'; end = '08:00'; graceEnd = '08:30' }
        routine = [pscustomobject]@{ enabled = $true; fetchBuild = $true; ctest = $true; golden = $true; buildTime = $true; pool = 'pool-1'; buildJobs = 10 }
        briefs = [pscustomobject]@{ enabled = $true; maxParallel = 2; maxMinutes = 90; weeklyLimitPercent = 95; usageStaleHours = 6; pools = @('pool-2', 'pool-1'); claude = (Join-Path $env:USERPROFILE '.local\bin\claude.exe'); usageFile = (Join-Path $env:USERPROFILE '.claude\state\usage-latest.json') }
        toast = $true
        keepReportDays = 14
    }
    $j = Read-JsonFile (Join-Path $Root 'night.json')
    if ($j) {
        foreach ($g in 'window', 'routine', 'briefs') {
            if ($j.$g) { foreach ($p in $j.$g.PSObject.Properties) { $cfg.$g | Add-Member -NotePropertyName $p.Name -NotePropertyValue $p.Value -Force } }
        }
        foreach ($n in 'toast', 'keepReportDays') { if ($null -ne $j.$n) { $cfg.$n = $j.$n } }
    }
    return $cfg
}

# ---------------------------------------------------------------- 時間帯
# Phase: open(ジョブを取る) / grace(新しいジョブは取らない・走っているものは続ける) / closed
function Get-NightPhase($cfg, [string]$Root = $script:NightDefaultRoot, [DateTime]$Now = (Get-Date)) {
    $graceMin = [Math]::Max(0.0, ([TimeSpan]::Parse([string]$cfg.window.graceEnd) - [TimeSpan]::Parse([string]$cfg.window.end)).TotalMinutes)
    $ov = $null
    if ($env:UNO_NIGHT_WINDOW) {
        $p = $env:UNO_NIGHT_WINDOW.Split(',')
        if ($p.Count -ge 2) { $ov = @{ start = [DateTime]::Parse($p[0].Trim()); end = [DateTime]::Parse($p[1].Trim()); grace = $null }; if ($p.Count -ge 3) { $ov.grace = [DateTime]::Parse($p[2].Trim()) } }
    } else {
        $o = Read-JsonFile (Join-Path $Root 'night-override.json')
        if ($o -and $o.start -and $o.end) {
            $ov = @{ start = (ConvertTo-LocalTime $o.start); end = (ConvertTo-LocalTime $o.end); grace = $null }
            if ($o.graceEnd) { $ov.grace = ConvertTo-LocalTime $o.graceEnd }
        }
    }
    $wins = @()
    if ($ov) {
        if (-not $ov.grace) { $ov.grace = $ov.end.AddMinutes($graceMin) }
        if ($Now -lt $ov.grace) { $wins += [pscustomobject]@{ Start = $ov.start; End = $ov.end; GraceEnd = $ov.grace; Key = $ov.start.ToString('yyyy-MM-ddTHHmm'); Overridden = $true } }
    }
    $sTs = [TimeSpan]::Parse([string]$cfg.window.start); $eTs = [TimeSpan]::Parse([string]$cfg.window.end)
    foreach ($off in -1, 0, 1, 2) {
        $b = $Now.Date.AddDays($off)
        $s = $b + $sTs; $e = $b + $eTs
        if ($e -le $s) { $e = $e.AddDays(1) }
        $wins += [pscustomobject]@{ Start = $s; End = $e; GraceEnd = $e.AddMinutes($graceMin); Key = $s.ToString('yyyy-MM-dd'); Overridden = $false }
    }
    $cur = $wins | Where-Object { $_.Start -le $Now -and $Now -lt $_.GraceEnd } | Sort-Object Overridden -Descending | Select-Object -First 1   # 上書きを優先
    $next = $wins | Where-Object { $_.Start -gt $Now } | Sort-Object Start | Select-Object -First 1
    if ($cur) {
        $ph = if ($Now -lt $cur.End) { 'open' } else { 'grace' }
        return [pscustomobject]@{ Phase = $ph; Start = $cur.Start; End = $cur.End; GraceEnd = $cur.GraceEnd; Key = $cur.Key; Overridden = $cur.Overridden; NextStart = $(if ($next) { $next.Start } else { $null }); NextKey = $(if ($next) { $next.Key } else { '' }) }
    }
    return [pscustomobject]@{ Phase = 'closed'; Start = $null; End = $null; GraceEnd = $null; Key = ''; Overridden = $false; NextStart = $(if ($next) { $next.Start } else { $null }); NextKey = $(if ($next) { $next.Key } else { '' }) }
}

function Format-NextStart($next, [DateTime]$Now = (Get-Date)) {
    if (-not $next) { return '?' }
    if ($next.Date -eq $Now.Date) { return $next.ToString('HH:mm') }
    return $next.ToString('M/d HH:mm')
}
function Get-NightWaitMessage($ph, [DateTime]$Now = (Get-Date)) {
    return ('夜間待ち(次は ' + (Format-NextStart $ph.NextStart $Now) + ' 開始)')
}

# ---------------------------------------------------------------- ジョブフォルダ(sub.ps1 submit と同じ形)
function New-NightJob([string]$Root, $job, [string]$idHint) {
    $jobsDir = Join-Path $Root 'jobs'
    $id = $idHint
    $dir = Join-Path $jobsDir $id
    $n = 1; while (Test-Path -LiteralPath $dir) { $n++; $id = "$idHint-$n"; $dir = Join-Path $jobsDir $id }
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $job | Add-Member -NotePropertyName id -NotePropertyValue $id -Force
    Write-TextFile (Join-Path $dir 'state.json') '{"state":"queued"}'
    Write-TextFile (Join-Path $dir 'job.json') ($job | ConvertTo-Json -Compress -Depth 6)
    return $id
}

# 定例メニュー。a: fetch+ビルド / b: ctest / c: ゴールデン / d: ビルド時間の解析。前が失敗したら後ろ(d 以外)は飛ばす
function Add-RoutineJobs([string]$Root, $cfg, [string]$Key) {
    $ids = @()
    $pool = [string]$cfg.routine.pool
    $wd = Join-Path (Join-Path $env:USERPROFILE 'dx12-wt') $pool
    $stamp = (Get-Date).ToString('yyyyMMdd-HHmmss')
    $envh = [ordered]@{ DX12_BUILD_SLOTS = '2'; DX12_BUILD_MIN_FREE_GB = '6'; CCACHE_DIR = (Join-Path $env:USERPROFILE '.cache\uno-ccache') }
    $nightPs1 = Join-Path $Root 'night.ps1'
    $stepLine = { param($step) "{PWSH} -NoProfile -ExecutionPolicy Bypass -Command `". '$nightPs1'; exit (Invoke-NightStep -Step $step -Root '$Root' -Key '$Key' -Pool '$pool' -Jobs $([int]$cfg.routine.buildJobs))`"" }
    $mk = { param($seq, $step, $line, $gpu, $after, $mode)
        $j = [ordered]@{ kind = 'routine'; step = $step; routine = $Key; pool = $pool; wd = $wd; cmd = $line; gpu = $gpu; env = $envh }
        if ($after) { $j.after = @($after); $j.afterMode = $mode }
        return (New-NightJob $Root ([pscustomobject]$j) "$stamp-r$seq-routine-$step-$pool")
    }
    $build = $null
    if ($cfg.routine.fetchBuild) { $build = & $mk 1 'reset' (& $stepLine 'reset') $false $null ''; $ids += $build }
    $prev = $build
    if ($cfg.routine.ctest) { $prev = & $mk 2 'ctest' ("{PWSH} -NoProfile -ExecutionPolicy Bypass -Command `"& 'tools\ctest.ps1' -All; exit `$LASTEXITCODE`"") $true $(if ($build) { $build } else { $null }) 'ok'; $ids += $prev }
    $gold = $null
    if ($cfg.routine.golden) { $gold = & $mk 3 'golden' 'node tools\bench\golden.mjs --no-ui' $true $(if ($build) { $build } else { $null }) 'ok'; $ids += $gold }
    if ($cfg.routine.buildTime) {
        $aft = @($ids | Where-Object { $_ })   # 解析は、前が失敗していても(部分的なログでも)取る。ただし全部終わってから
        $ids += (& $mk 4 'buildtime' (& $stepLine 'buildtime') $false $aft 'any')
    }
    return $ids
}

# その夜(Key)の定例を入れる。前の夜の queued の定例は取り下げる(cancel)。night-state.json の routineKey を更新して二重に入れない
function Add-NightRoutine([string]$Root, $cfg, [string]$Key) {
    $jobsDir = Join-Path $Root 'jobs'
    foreach ($d in (Get-ChildItem -LiteralPath $jobsDir -Directory -ErrorAction SilentlyContinue)) {
        $j = Read-JsonFile (Join-Path $d.FullName 'job.json'); $s = Read-JsonFile (Join-Path $d.FullName 'state.json')
        if ($j -and $j.routine -and $j.routine -ne $Key -and $s -and $s.state -eq 'queued') { New-Item -ItemType File -Force -Path (Join-Path $d.FullName 'cancel') | Out-Null }
    }
    $ids = Add-RoutineJobs $Root $cfg $Key
    $sp = Join-Path $Root 'night-state.json'
    $st = @{ windowKey = ''; windowStart = ''; windowGraceEnd = ''; routineKey = ''; reported = $true; briefNotes = @() }
    $o = Read-JsonFile $sp
    if ($o) { foreach ($p in $o.PSObject.Properties) { $st[$p.Name] = $p.Value } }
    $st.routineKey = $Key
    Write-TextFile $sp ($st | ConvertTo-Json -Depth 5)
    return $ids
}

# 夜の定例の 1 手順(定例のジョブから呼ばれる)。終了コードを返す
function Invoke-NightStep([string]$Step, [string]$Root, [string]$Key, [string]$Pool = 'pool-1', [int]$Jobs = 10) {
    $pwshExe = Join-Path $PSHOME 'pwsh.exe'; if (-not (Test-Path -LiteralPath $pwshExe)) { $pwshExe = 'pwsh.exe' }
    switch ($Step) {
        'reset' {
            $wd = (Get-Location).Path
            Write-Host "[night] fetch origin / $Pool を origin/master に合わせる"
            & git -C $wd fetch origin 2>&1 | ForEach-Object { Write-Host $_ }
            $dirty = @(& git -C $wd status --porcelain 2>&1)
            if ($dirty.Count) { Write-Host "[night] $Pool に未コミットの変更がある($($dirty.Count) 件)。消さずに止めた"; $dirty | Select-Object -First 5 | ForEach-Object { Write-Host "  $_" }; return 2 }
            $num = ($Pool -replace '\D', '')
            & git -C $wd checkout -B "pool/$num" origin/master 2>&1 | ForEach-Object { Write-Host $_ }
            if ($LASTEXITCODE -ne 0) { Write-Host '[night] checkout に失敗'; return 1 }
            Write-Host "[night] ビルド(-Tests -Jobs $Jobs)。増分"
            & $pwshExe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $wd 'tools\build.ps1') -Jobs $Jobs -Tests
            return $LASTEXITCODE
        }
        'buildtime' {
            $wd = (Get-Location).Path
            $log = Join-Path $wd 'build\release\.ninja_log'
            if (-not (Test-Path -LiteralPath $log)) { Write-Host "[night] .ninja_log が無い: $log"; return 1 }
            $rep = Get-NinjaReport $log 20
            $dataDir = Join-Path $Root 'night-reports\data'
            $prev = Get-PreviousBuildTime $dataDir $Key
            $text = Format-BuildTimeReport $rep $prev
            Write-Host $text
            $save = Get-NinjaReport $log 60
            $save | Add-Member -NotePropertyName key -NotePropertyValue $Key -Force
            Write-TextFile (Join-Path $dataDir "buildtime-$Key.json") ($save | ConvertTo-Json -Depth 5)
            return 0
        }
        default { Write-Host "[night] 不明な手順: $Step"; return 2 }
    }
}

# ---------------------------------------------------------------- ビルド時間(.ninja_log)
# 形式 v5: 1 行目 "# ninja log v5"、以降 "start_ms<TAB>end_ms<TAB>mtime<TAB>output<TAB>hash"。同じ output は後の行が新しい
function Get-NinjaReport([string]$logPath, [int]$Top = 20) {
    $map = @{}
    foreach ($line in [IO.File]::ReadLines($logPath)) {
        if ($line.StartsWith('#')) { continue }
        $f = $line.Split("`t")
        if ($f.Count -lt 4) { continue }
        $s = 0L; $e = 0L
        if (-not [long]::TryParse($f[0], [ref]$s) -or -not [long]::TryParse($f[1], [ref]$e)) { continue }
        $map[$f[3]] = [Math]::Max(0L, $e - $s)
    }
    $total = 0L; foreach ($v in $map.Values) { $total += $v }
    $topList = @($map.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First $Top | ForEach-Object { [pscustomobject]@{ name = [string]$_.Key; sec = [Math]::Round($_.Value / 1000.0, 1) } })
    return [pscustomobject]@{ count = $map.Count; totalSec = [Math]::Round($total / 1000.0, 1); top = $topList }
}
function Get-PreviousBuildTime([string]$dataDir, [string]$Key) {
    if (-not (Test-Path -LiteralPath $dataDir)) { return $null }
    $f = Get-ChildItem -LiteralPath $dataDir -Filter 'buildtime-*.json' -ErrorAction SilentlyContinue | Where-Object { $_.BaseName -ne "buildtime-$Key" } | Sort-Object Name -Descending | Select-Object -First 1
    if (-not $f) { return $null }
    $j = Read-JsonFile $f.FullName
    if ($j) { $j | Add-Member -NotePropertyName file -NotePropertyValue $f.Name -Force }
    return $j
}
function Format-BuildTimeReport($rep, $prev) {
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.AppendLine(('ビルド時間(.ninja_log。翻訳単位 {0} 件、CPU 時間の合計 {1:N0} 秒 = {2:N1} 分)' -f $rep.count, $rep.totalSec, ($rep.totalSec / 60.0)))
    if ($prev) {
        $d = $rep.totalSec - [double]$prev.totalSec
        [void]$sb.AppendLine(('前回({0})比: 合計 {1:+0;-0;0} 秒(前回 {2:N0} 秒、{3} 件)' -f $prev.file, $d, [double]$prev.totalSec, $prev.count))
    } else { [void]$sb.AppendLine('前回の記録は無い(今回が最初)') }
    $pm = @{}; if ($prev) { foreach ($t in $prev.top) { $pm[[string]$t.name] = [double]$t.sec } }
    $i = 0
    foreach ($t in $rep.top) {
        $i++
        $delta = ''
        if ($prev) { if ($pm.ContainsKey($t.name)) { $delta = ('  ({0:+0.0;-0.0;±0} 秒)' -f ($t.sec - $pm[$t.name])) } else { $delta = '  (前回の上位に無し)' } }
        [void]$sb.AppendLine(('{0,2}. {1,7:N1} 秒  {2}{3}' -f $i, $t.sec, $t.name, $delta))
    }
    return $sb.ToString().TrimEnd()
}

# ---------------------------------------------------------------- ログの要約(失敗したテスト名・コンパイルエラーの先頭)
function Get-LogSummary([string]$log, [int]$maxErr = 6) {
    $out = @()
    if (-not (Test-Path -LiteralPath $log)) { return $out }
    $all = @(Get-Content -LiteralPath $log -Encoding UTF8 -ErrorAction SilentlyContinue)
    $errs = @($all | Where-Object { $_ -match 'FAILED:|error C\d+|error LNK|: error |fatal error|\*\*\*Failed|\(Failed\)|\(SEGFAULT\)|\(Timeout\)|\*\*\*Exception' } | Select-Object -First $maxErr)
    foreach ($e in $errs) { $out += $e.Trim() }
    $idx = -1
    for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i] -match 'The following tests FAILED') { $idx = $i } }
    if ($idx -ge 0) { for ($i = $idx + 1; $i -lt [Math]::Min($all.Count, $idx + 25); $i++) { if ($all[$i].Trim() -eq '') { break }; $out += $all[$i].Trim() } }
    $pass = @($all | Where-Object { $_ -match 'tests passed' } | Select-Object -Last 1)
    if ($pass.Count) { $out += $pass[0].Trim() }
    if (-not $out.Count -and $all.Count) { $out += ($all | Select-Object -Last 3 | ForEach-Object { $_.Trim() }) }
    return $out
}

# ---------------------------------------------------------------- 使用率・API キーのガード
function Test-NightApiKey {
    foreach ($scope in 'Process', 'User', 'Machine') { if ([Environment]::GetEnvironmentVariable('ANTHROPIC_API_KEY', $scope)) { return $scope } }
    return $null
}
# 週間使用率が上限以上なら起動しない。updatedAt が古い(または読めない)なら値を当てにせず起動してよい
function Test-UsageOk([string]$usageFile, [double]$limit = 95, [double]$staleHours = 6, [DateTime]$Now = (Get-Date)) {
    $j = Read-JsonFile $usageFile
    if (-not $j) { return [pscustomobject]@{ Ok = $true; Reason = '使用率の記録が読めない(起動してよい)' } }
    $pct = $null; try { $pct = [double]$j.sevenDay.percentUsed } catch { }
    if ($null -eq $pct) { return [pscustomobject]@{ Ok = $true; Reason = '週間使用率が無い(起動してよい)' } }
    $upd = $null; try { $upd = ConvertTo-LocalTime $j.updatedAt } catch { }
    if (-not $upd -or ($Now - $upd).TotalHours -gt $staleHours) { return [pscustomobject]@{ Ok = $true; Reason = ('使用率の記録が古い(週間 {0}%)ので当てにしない' -f $pct) } }
    if ($pct -ge $limit) { return [pscustomobject]@{ Ok = $false; Reason = ('週間使用率 {0}% が上限 {1}% 以上' -f $pct, $limit) } }
    return [pscustomobject]@{ Ok = $true; Reason = ('週間使用率 {0}%' -f $pct) }
}

# ---------------------------------------------------------------- 夜間ブリーフ
function Read-Brief([string]$path) {
    $txt = [IO.File]::ReadAllText($path, [Text.Encoding]::UTF8)
    $meta = @{ branch = ''; pool = '' }
    $body = $txt
    $m = [regex]::Match($txt, '(?s)\A\s*---\r?\n(.*?)\r?\n---\r?\n?')
    if ($m.Success) {
        foreach ($l in ($m.Groups[1].Value -split "\r?\n")) {
            $kv = [regex]::Match($l, '^\s*(branch|pool)\s*:\s*(.*?)\s*(#.*)?$')
            if ($kv.Success) { $meta[$kv.Groups[1].Value] = $kv.Groups[2].Value.Trim().Trim('"').Trim("'") }
        }
        $body = $txt.Substring($m.Length)
    }
    return [pscustomobject]@{ Branch = $meta.branch; Pool = $meta.pool; Body = $body; Raw = $txt }
}

function Get-BranchCheckedOutElsewhere([string]$repoPath, [string]$branch, [string]$exceptPath) {
    $cur = ''
    foreach ($l in @(& git -C $repoPath worktree list --porcelain 2>$null)) {
        if ($l -like 'worktree *') { $cur = $l.Substring(9).Trim() -replace '/', '\' }
        elseif ($l -eq "branch refs/heads/$branch") { if ($cur -ne ($exceptPath -replace '/', '\')) { return $cur } }
    }
    return $null
}
# pool に対象ブランチを checkout する。他の worktree が同じブランチを使っていれば pool-sync/<branch> を切る。{ Ok; Branch; Sha; Note }
function Switch-PoolBranch([string]$poolPath, [string]$branch, [string]$sha = '') {
    $bip = Join-Path $poolPath 'build\release\.build-in-progress'
    if (Test-Path -LiteralPath $bip) {
        try { $bp = [int](Get-Content -LiteralPath $bip -Raw).Trim(); if (Get-Process -Id $bp -ErrorAction SilentlyContinue) { return [pscustomobject]@{ Ok = $false; Branch = ''; Sha = ''; Note = 'ビルド中' } } } catch { }
    }
    $dirty = @(& git -C $poolPath status --porcelain 2>&1)
    if ($dirty.Count) { return [pscustomobject]@{ Ok = $false; Branch = ''; Sha = ''; Note = ('未コミットの変更が ' + $dirty.Count + ' 件') } }
    $src = $sha
    if (-not $src) {
        foreach ($c in $branch, "origin/$branch") { & git -C $poolPath rev-parse --verify --quiet "$c^{commit}" 2>$null | Out-Null; if ($LASTEXITCODE -eq 0) { $src = $c; break } }
        if (-not $src) { return [pscustomobject]@{ Ok = $false; Branch = ''; Sha = ''; Note = "ブランチが無い: $branch" } }
    }
    $full = (& git -C $poolPath rev-parse "$src^{commit}" 2>&1 | Select-Object -First 1)
    $other = Get-BranchCheckedOutElsewhere $poolPath $branch $poolPath
    $target = $branch; $note = ''
    if ($other) { $target = "pool-sync/$branch"; $note = "ブランチ $branch は $other が使用中のため $target に切った" }
    $out = & git -C $poolPath checkout -B $target $full 2>&1
    if ($LASTEXITCODE -ne 0) { return [pscustomobject]@{ Ok = $false; Branch = ''; Sha = ''; Note = ('checkout に失敗: ' + ($out -join ' ')) } }
    return [pscustomobject]@{ Ok = $true; Branch = $target; Sha = [string]$full; Note = $note }
}

function New-BriefPrompt([string]$name, $brief, [string]$pool, [string]$poolPath, [string]$branchInPool, [string]$spPath, [int]$maxMinutes) {
@"
あなたは dx12(Uno Engine)の「夜間ブリーフ」を処理する Claude。ユーザーは寝ている。確認待ちで止まらず、妥当な方を自分で選んで最後まで進め、決めたことを最終報告に書く。

## 作業場所
- カレントディレクトリが作業用の pool そのもの($poolPath)。現在のブランチは $branchInPool(対象ブランチ: $($brief.Branch))。ここで直接編集・コミットする。sync は不要。
- ビルド・テスト・実機確認は、このPCの夜間ランナーにジョブを出す。直接 build.ps1 / ctest.ps1 / エンジンを前景で回さない:
    pwsh '$spPath' -Host main build -Pool $pool [-Target A,B] [-Tests]
    pwsh '$spPath' -Host main test  -Pool $pool [-Changed | -Target 名前]
    pwsh '$spPath' -Host main wait          # 最大 170 秒。終了コード 3 = まだ(呼び直す)、0 = 成功、1 = 失敗
    pwsh '$spPath' -Host main log [<job>] -Lines all
  Bash ツールの前景は既定 2 分で切れるので、wait には timeout を 200000 以上付ける。sleep でポーリングしない。
- 持ち時間は最大 $maxMinutes 分。時間帯(08:00)が終わると、新しいジョブは取られず、あなたも止められる。切りのいいところでコミットしておく。

## 決まり(docs/AGENT_HARNESS.md)
- pool の build/、dx12\build、ccache(C:\Users\ryuto\.cache\uno-ccache)は絶対に消さない。rm -rf build・cmake --fresh・ccache -C はしない。
- 検証は関連テストまで(-Changed / -Target)。全体の ctest は定例が回す。
- ウィンドウを出さない・マウスカーソルを奪わない・音を出さない(エンジンを起動するときは --background、setMasterVolume(0))。
- 確認待ちで止まらない。YES/NO を聞かない。
- 撮ったスクリーンショット・ログなどの証跡は、報告に数字を書いたら消す。
- 削除コマンド(rm など)に渡すパスは変数で始めない(リテラルの絶対パスか "`${VAR:?}"/...)。
- git: 対象ブランチ($branchInPool)にコミットする。push はブランチだけ可。master への merge・push はしない。他の worktree(lane-* / ml-integrate など)には触らない。
- ファイル編集は Edit ツール(新規・全面書き換えは Write)。python / sed などの文字列置換でソースを書き換えない。

## ブリーフ: $name
$($brief.Body)

## 最終報告(この形で、短く)
- やったこと(変更したファイル・要点)
- 最後のビルド/テストの結果(ジョブ id・終了コード・失敗したテスト名)
- コミット(短い sha と件名)
- 自分で決めたこと・できなかったこと
"@
}

# ---------------------------------------------------------------- 通知
function Show-NightToast([string]$title, [string]$text) {
    if ($env:UNO_NIGHT_NO_TOAST) { return }
    try {
        [void][Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime]
        [void][Windows.Data.Xml.Dom.XmlDocument, Windows.Data.Xml.Dom.XmlDocument, ContentType = WindowsRuntime]
        $esc = { param($s) [Security.SecurityElement]::Escape($s) }
        $xml = New-Object Windows.Data.Xml.Dom.XmlDocument
        $xml.LoadXml("<toast><visual><binding template='ToastGeneric'><text>$(& $esc $title)</text><text>$(& $esc $text)</text></binding></visual><audio silent='true'/></toast>")
        $toast = New-Object Windows.UI.Notifications.ToastNotification $xml
        $appId = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\WindowsPowerShell\v1.0\powershell.exe'
        [Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($appId).Show($toast)
    } catch { }
}

# ---------------------------------------------------------------- 朝の報告
function Read-JobState($dir) { Read-JsonFile (Join-Path $dir 'state.json') }
function New-NightReport([string]$Root, $cfg, [string]$Key, [DateTime]$winStart, [DateTime]$winEnd) {
    $jobsDir = Join-Path $Root 'jobs'
    $rows = @()
    foreach ($d in (Get-ChildItem -LiteralPath $jobsDir -Directory -ErrorAction SilentlyContinue | Sort-Object Name)) {
        $st = Read-JobState $d.FullName; $job = Read-JsonFile (Join-Path $d.FullName 'job.json')
        if (-not $st -or -not $job) { continue }
        $started = $null; if ($st.started) { try { $started = ConvertTo-LocalTime $st.started } catch { } }
        $inWin = ($started -and $started -ge $winStart.AddMinutes(-1) -and $started -le $winEnd.AddMinutes(5))
        if ($st.state -eq 'queued' -and $job.routine -and $job.routine -ne $Key) { continue }
        if ($st.state -eq 'queued') { $rows += [pscustomobject]@{ Id = $d.Name; Job = $job; St = $st; Dir = $d.FullName; Queued = $true; Dur = 0 }; continue }
        if (-not $inWin) { continue }
        $dur = 0; try { $dur = [int]((ConvertTo-LocalTime $st.finished) - $started).TotalSeconds } catch { }
        $rows += [pscustomobject]@{ Id = $d.Name; Job = $job; St = $st; Dir = $d.FullName; Queued = $false; Dur = $dur }
    }
    $sb = New-Object System.Text.StringBuilder
    $ap = { param($s) [void]$sb.AppendLine($s) }
    & $ap ('# 夜間ランナーの報告 {0}' -f $Key)
    & $ap ''
    & $ap ('時間帯 {0:M/d HH:mm} - {1:HH:mm}(作成 {2:M/d HH:mm})' -f $winStart, $winEnd, (Get-Date))
    & $ap ''
    $ran = @($rows | Where-Object { -not $_.Queued })
    $ok = @($ran | Where-Object { [int]$_.St.exit -eq 0 }).Count
    & $ap ('## 流したジョブ: {0} 件(成功 {1} / 失敗 {2})' -f $ran.Count, $ok, ($ran.Count - $ok))
    & $ap ''
    $routine = @($ran | Where-Object { $_.Job.routine })
    $others = @($ran | Where-Object { -not $_.Job.routine })
    foreach ($grp in @(@{ t = '### 定例'; r = $routine }, @{ t = '### 昼に出されたジョブ・夜間ブリーフのジョブ'; r = $others })) {
        if (-not $grp.r.Count) { continue }
        & $ap $grp.t
        foreach ($r in $grp.r) {
            $ex = [int]$r.St.exit
            $mark = if ($ex -eq 0) { 'OK ' } elseif ($ex -eq -3) { '--' } else { 'NG ' }
            $label = if ($r.Job.step) { $r.Job.step } else { $r.Job.kind }
            $note = if ($r.St.note) { ' / ' + $r.St.note } else { '' }
            & $ap ('- {0} {1} [{2}] 終了 {3} ({4} 分 {5} 秒){6}  `{7}`' -f $mark, $label, $r.Job.pool, $ex, [int][Math]::Floor($r.Dur / 60), ($r.Dur % 60), $note, $r.Id)
            if ($ex -ne 0 -and $ex -ne -3) {
                foreach ($l in (Get-LogSummary (Join-Path $r.Dir 'log.txt'))) { & $ap ('    ' + $l) }
            } elseif ($r.Job.step -eq 'ctest' -or $r.Job.kind -eq 'test') {
                foreach ($l in (Get-LogSummary (Join-Path $r.Dir 'log.txt') 0 | Select-Object -Last 1)) { & $ap ('    ' + $l) }
            }
        }
        & $ap ''
    }
    $left = @($rows | Where-Object { $_.Queued })
    if ($left.Count) {
        & $ap ('### 未実行(queued のまま次の夜へ): {0} 件' -f $left.Count)
        foreach ($r in $left) { & $ap ('- {0} [{1}] {2}' -f $r.Id, $r.Job.pool, $r.St.note) }
        & $ap ''
    }
    # ビルド時間
    & $ap '## ビルド時間の上位(pool-1 の .ninja_log)'
    $bt = Read-JsonFile (Join-Path $Root "night-reports\data\buildtime-$Key.json")
    if ($bt) {
        $prev = Get-PreviousBuildTime (Join-Path $Root 'night-reports\data') $Key
        $rep = [pscustomobject]@{ count = $bt.count; totalSec = $bt.totalSec; top = @($bt.top | Select-Object -First 20) }
        & $ap '```'; & $ap (Format-BuildTimeReport $rep $prev); & $ap '```'
    } else { & $ap '(今夜は取っていない)' }
    & $ap ''
    # 夜間ブリーフ
    & $ap '## 夜間ブリーフ'
    $bdir = Join-Path $Root 'night-briefs'
    $doneB = @(); foreach ($sub in 'done', 'failed') { foreach ($f in (Get-ChildItem -LiteralPath (Join-Path $bdir $sub) -Filter '*.md' -ErrorAction SilentlyContinue)) { if ($f.LastWriteTime -ge $winStart.AddMinutes(-1)) { $doneB += [pscustomobject]@{ Sub = $sub; F = $f } } } }
    $pend = @(Get-ChildItem -LiteralPath (Join-Path $bdir 'pending') -Filter '*.md' -ErrorAction SilentlyContinue)
    $runB = @(Get-ChildItem -LiteralPath (Join-Path $bdir 'running') -Filter '*.md' -ErrorAction SilentlyContinue)
    if (-not $doneB.Count -and -not $pend.Count -and -not $runB.Count) { & $ap '(無し)' }
    foreach ($b in $doneB) {
        $txt = [IO.File]::ReadAllText($b.F.FullName, [Text.Encoding]::UTF8)
        $m = [regex]::Match($txt, '(?s)<!-- night-result -->(.*)$')
        & $ap ('- {0}: {1}' -f $(if ($b.Sub -eq 'done') { '完了' } else { '失敗' }), $b.F.BaseName)
        if ($m.Success) { foreach ($l in (($m.Groups[1].Value.Trim() -split "\r?\n") | Select-Object -First 14)) { & $ap ('    ' + $l) } }
    }
    foreach ($b in $runB) { & $ap ('- 実行中のまま: ' + $b.BaseName) }
    foreach ($b in $pend) { & $ap ('- 未処理(pending): ' + $b.BaseName) }
    $stt = Read-JsonFile (Join-Path $Root 'night-state.json')
    if ($stt -and $stt.briefNotes) { foreach ($n in @($stt.briefNotes)) { & $ap ('- 注: ' + $n) } }
    & $ap ''
    $drv = Get-PSDrive -Name C -ErrorAction SilentlyContinue
    if ($drv) { & $ap ('## C ドライブの空き: {0:N0} GB' -f ($drv.Free / 1GB)) }
    return $sb.ToString()
}
function Remove-OldNightFiles([string]$Root, [int]$days) {
    $limit = (Get-Date).AddDays(-$days)
    foreach ($sub in 'night-reports', 'night-reports\data', 'night-briefs\done', 'night-briefs\failed', 'night-briefs\logs') {
        $p = Join-Path $Root $sub
        if (-not (Test-Path -LiteralPath $p)) { continue }
        foreach ($f in (Get-ChildItem -LiteralPath $p -File -ErrorAction SilentlyContinue)) { if ($f.LastWriteTime -lt $limit -and $f.FullName.StartsWith($Root)) { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction SilentlyContinue } }
    }
}

# ---------------------------------------------------------------- タスクスケジューラ
function Install-NightTask([string]$Root = $script:NightDefaultRoot) {
    $act = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument ('-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + (Join-Path $Root 'runner.ps1') + '" -Mode main -Root "' + $Root + '"')
    $user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
    $t1 = New-ScheduledTaskTrigger -AtLogOn -User $user
    $t2 = New-ScheduledTaskTrigger -Daily -At '01:55'
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -StartWhenAvailable -WakeToRun
    $pri = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
    Register-ScheduledTask -TaskName 'UnoNightRunner' -Action $act -Trigger @($t1, $t2) -Settings $set -Principal $pri -Force | Out-Null
}
function Uninstall-NightTask {
    Stop-ScheduledTask -TaskName 'UnoNightRunner' -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName 'UnoNightRunner' -Confirm:$false -ErrorAction SilentlyContinue
}
