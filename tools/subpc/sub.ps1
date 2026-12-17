<#
  サブPC側の補助。sp.ps1 が ssh 経由で呼ぶ(人が直接呼ぶ必要は無い)。Windows PowerShell 5.1 で動く。
    sub.ps1 [-Ver <hash>] <action> <args...>
  -Ver: sp.ps1 が持つ runner.ps1 + sub.ps1 のハッシュ。ここと違えば終了コード 90(sp.ps1 が配り直して再実行する)。
  action: submit <base64 json> / wait <id> <秒> / log <id> <行数|all> / status <id> / pool-status / sync <pool> <sha> <branch> <bundle|none>
          / ensure / install-task / restart-runner / cancel <id> / list
#>
param(
    [string]$Ver = '',
    [Parameter(Position = 0)][string]$Action = '',
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$A
)
$ErrorActionPreference = 'Continue'   # Windows PowerShell 5.1 は git の stderr(進捗)を Stop で例外にするので Continue。成否は $LASTEXITCODE で見る
$IsMain = ($env:UNO_RUNNER_HOST -eq 'main')   # メインPCの夜間ランナー(sp.ps1 -Host main)。サブPC側では未設定
$Root = if ($env:UNO_RUNNER_ROOT) { $env:UNO_RUNNER_ROOT } elseif ($IsMain) { Join-Path $env:USERPROFILE '.uno-runner-main' } else { Join-Path $env:USERPROFILE '.uno-runner' }
$jobsDir = Join-Path $Root 'jobs'
$wtRoot = Join-Path $env:USERPROFILE 'dx12-wt'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$utf8 = New-Object System.Text.UTF8Encoding($false)

function Get-OwnVersion {
    $h1 = (Get-FileHash -LiteralPath (Join-Path $Root 'runner.ps1') -Algorithm SHA1).Hash
    $h2 = (Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA1).Hash
    $h3 = (Get-FileHash -LiteralPath (Join-Path $Root 'busy.ps1') -Algorithm SHA1).Hash
    if ($IsMain) { return $h1 + $h2 + $h3 + (Get-FileHash -LiteralPath (Join-Path $Root 'night.ps1') -Algorithm SHA1).Hash }
    return $h1 + $h2 + $h3
}
if ($IsMain -and (Test-Path -LiteralPath (Join-Path $Root 'night.ps1'))) { . (Join-Path $Root 'night.ps1') }
$lentFile = Join-Path $Root 'LENT'
# 貸し出し中(LENT)は、ジョブを出す・ランナーを動かす系を断る(終了コード 75)。読み取り系(list/status/log/pool-status)は通す。
if ((Test-Path -LiteralPath $lentFile) -and $Action -in 'submit', 'sync', 'ensure', 'install-task', 'restart-runner') {
    Write-Output 'サブPCは貸し出し中です(sp.ps1 lend-off で戻す)'; exit 75
}
if ($Action -ne 'install-task' -and $Ver -and ((Get-OwnVersion) -ne $Ver)) { Write-Output 'STALE'; exit 90 }

# ランナーが書く busy-status.json(5 秒ごと)。15 秒より古ければ ランナーが落ちているので $null
function Get-BusyStatus {
    $o = Read-Json (Join-Path $Root 'busy-status.json')
    if (-not $o) { return $null }
    try {
        $t = if ($o.at -is [DateTime]) { $o.at } else { [DateTime]::Parse([string]$o.at, $null, [Globalization.DateTimeStyles]::RoundtripKind) }   # pwsh 7 は ISO 文字列を DateTime にする
        if (((Get-Date).ToUniversalTime() - $t.ToUniversalTime()).TotalSeconds -gt 30) { return $null }
    } catch { return $null }
    return $o
}

function Read-Json([string]$path) { try { Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $null } }

function Test-RunnerAlive {
    $hb = Join-Path $Root 'heartbeat.txt'
    for ($i = 0; $i -lt 4; $i++) {
        try {
            $txt = [IO.File]::ReadAllText($hb).Trim()
            $t = [DateTime]::Parse($txt, $null, [Globalization.DateTimeStyles]::RoundtripKind)
            return (((Get-Date).ToUniversalTime() - $t.ToUniversalTime()).TotalSeconds -lt 15)
        } catch { Start-Sleep -Milliseconds 250 }   # ランナーが書き換え中
    }
    return $false
}

function Ensure-Runner {
    if (Test-RunnerAlive) { return $true }
    if (Test-Path -LiteralPath $lentFile) { Write-Output 'サブPCは貸し出し中です(sp.ps1 lend-off で戻す)'; return $false }
    if ($IsMain) {
        if ($Root -ne $script:NightDefaultRoot -or $env:UNO_RUNNER_NO_TASK) { Write-Output 'ランナーが動いていない(テスト用の置き場なのでタスクは起動しない)'; return $false }
        $task = Get-ScheduledTask -TaskName 'UnoNightRunner' -ErrorAction SilentlyContinue
        if (-not $task) { Write-Output 'ランナーのタスクが無い。sp.ps1 night-install を 1 回実行する'; return $false }
        Start-ScheduledTask -TaskName 'UnoNightRunner'
        for ($i = 0; $i -lt 20; $i++) { Start-Sleep -Milliseconds 750; if (Test-RunnerAlive) { return $true } }
        Write-Output 'ランナーを起動できない(ログオンのセッションが無いかもしれない)'
        return $false
    }
    $task = Get-ScheduledTask -TaskName 'UnoRunner' -ErrorAction SilentlyContinue
    if (-not $task) { Write-Output 'ランナーのタスクが無い。sp.ps1 runner-install を 1 回実行する'; return $false }
    Start-ScheduledTask -TaskName 'UnoRunner'
    for ($i = 0; $i -lt 20; $i++) { Start-Sleep -Milliseconds 750; if (Test-RunnerAlive) { return $true } }
    Write-Output 'ランナーを起動できない(サブPCに対話ログオンのセッションが無いかもしれない)'
    return $false
}

function JobDir([string]$id) { Join-Path $jobsDir $id }

function Get-Progress([string]$log) {
    if (-not (Test-Path -LiteralPath $log)) { return '' }
    $tail = Get-Content -LiteralPath $log -Tail 300 -Encoding UTF8 -ErrorAction SilentlyContinue
    $out = @()
    $ninja = $tail | Where-Object { $_ -match '^\[(\d+)/(\d+)\]' } | Select-Object -Last 1
    if ($ninja) { $m = [regex]::Match($ninja, '^\[(\d+)/(\d+)\]'); $out += ('ninja {0}/{1}' -f $m.Groups[1].Value, $m.Groups[2].Value) }
    $ct = $tail | Where-Object { $_ -match '^\s*(\d+)/(\d+) Test' } | Select-Object -Last 1
    if ($ct) { $m = [regex]::Match($ct, '^\s*(\d+)/(\d+) Test'); $out += ('ctest {0}/{1}' -f $m.Groups[1].Value, $m.Groups[2].Value) }
    return ($out -join ' / ')
}

function Show-Summary([string]$log) {
    if (-not (Test-Path -LiteralPath $log)) { return }
    $all = Get-Content -LiteralPath $log -Encoding UTF8 -ErrorAction SilentlyContinue
    $errs = @($all | Where-Object { $_ -match 'FAILED:|error C\d+|error LNK|: error |fatal error|\*\*\*Failed|\(Failed\)|\(SEGFAULT\)|\(Timeout\)|\*\*\*Exception|Exception:' } | Select-Object -First 8)
    if ($errs.Count) { Write-Output '--- 失敗・エラーの先頭'; $errs | ForEach-Object { Write-Output ('  ' + $_.Trim()) } }
    $idx = -1
    for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i] -match 'The following tests FAILED') { $idx = $i } }
    if ($idx -ge 0) {
        Write-Output '--- 失敗したテスト'
        for ($i = $idx + 1; $i -lt [Math]::Min($all.Count, $idx + 40); $i++) { if ($all[$i].Trim() -eq '') { break }; Write-Output ('  ' + $all[$i].Trim()) }
    }
    $pass = @($all | Where-Object { $_ -match 'tests passed' } | Select-Object -Last 1)
    if ($pass.Count) { Write-Output ('--- ' + $pass[0].Trim()) }
    Write-Output '--- 最後の行'
    $all | Select-Object -Last 8 | ForEach-Object { Write-Output ('  ' + $_) }
}

switch ($Action) {
    'ensure' { if (Ensure-Runner) { Write-Output 'ランナー: 動いている' } else { exit 1 } }

    'install-task' {
        $act = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument ('-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + (Join-Path $Root 'runner.ps1') + '"')
        $user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
        $trg = New-ScheduledTaskTrigger -AtLogOn -User $user
        $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -StartWhenAvailable
        $pri = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
        # ストア版 pwsh は WindowsApps の実体を直接起動できない(タスクや子プロセスで失敗する)ので、実体を写して使う。
        $pw7 = Join-Path $Root 'pwsh7\pwsh.exe'
        if (-not (Test-Path -LiteralPath $pw7)) {
            $pkg = Get-ChildItem 'C:\Program Files\WindowsApps' -Directory -Filter 'Microsoft.PowerShell_*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
            if ($pkg) { & robocopy.exe $pkg.FullName (Join-Path $Root 'pwsh7') /E /NFL /NDL /NJH /NJS /NP | Out-Null; Write-Output "pwsh を写した: $pw7" }
        }
        Register-ScheduledTask -TaskName 'UnoRunner' -Action $act -Trigger $trg -Settings $set -Principal $pri -Force | Out-Null
        Write-Output 'タスク UnoRunner を登録した(ログオン時・対話セッション)'
        if (Ensure-Runner) { Write-Output 'ランナー: 動いている' } else { exit 1 }
    }

    'restart-runner' {
        Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object { $_.CommandLine -match 'uno-runner.*runner\.ps1|\.uno-runner\\runner\.ps1' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
        Start-Sleep -Seconds 2
        Remove-Item -LiteralPath (Join-Path $Root 'heartbeat.txt') -Force -ErrorAction SilentlyContinue
        if (Ensure-Runner) { Write-Output 'ランナー: 再起動した' } else { exit 1 }
    }

    'submit' {
        $job = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($A[0])) | ConvertFrom-Json
        $id = (Get-Date).ToString('yyyyMMdd-HHmmss') + '-' + $job.kind + '-' + ($job.pool -replace '[^\w-]', '')
        $dir = JobDir $id
        $n = 1; while (Test-Path -LiteralPath $dir) { $n++; $id = $id + '-' + $n; $dir = JobDir $id }
        New-Item -ItemType Directory -Force -Path $dir | Out-Null
        $job | Add-Member -NotePropertyName id -NotePropertyValue $id -Force
        if (-not $job.wd) { $job | Add-Member -NotePropertyName wd -NotePropertyValue (Join-Path $wtRoot $job.pool) -Force }
        [IO.File]::WriteAllText((Join-Path $dir 'state.json'), '{"state":"queued"}', $utf8)
        [IO.File]::WriteAllText((Join-Path $dir 'job.json'), ($job | ConvertTo-Json -Compress -Depth 5), $utf8)
        if (-not (Ensure-Runner)) { exit 1 }
        Write-Output "JOB $id"
        if ($IsMain) {
            $ph = Get-NightPhase (Get-NightConfig $Root) $Root
            if ($ph.Phase -ne 'open') { Write-Output ('BUSY ' + (Get-NightWaitMessage $ph) + '。queued のまま夜まで待つ') }
        }
        $bs = Get-BusyStatus
        if ($bs -and $bs.busy) { Write-Output ("BUSY サブPC使用中のため待機中: " + $bs.reason) }
    }

    'status' {
        $st = Read-Json (Join-Path (JobDir $A[0]) 'state.json')
        if (-not $st) { Write-Output 'ジョブが無い'; exit 2 }
        $st | ConvertTo-Json -Compress
    }

    'cancel' { New-Item -ItemType File -Force -Path (Join-Path (JobDir $A[0]) 'cancel') | Out-Null; Write-Output 'キャンセルを依頼した' }

    'list' {
        Get-ChildItem $jobsDir -Directory | Sort-Object Name | Select-Object -Last 15 | ForEach-Object {
            $st = Read-Json (Join-Path $_.FullName 'state.json'); $s = if ($st) { $st.state } else { '?' }
            $e = if ($st -and $st.state -eq 'done') { " exit=$($st.exit)" } else { '' }
            Write-Output ("{0}  {1}{2}" -f $_.Name, $s, $e)
        }
    }

    'log' {
        $log = Join-Path (JobDir $A[0]) 'log.txt'
        if (-not (Test-Path -LiteralPath $log)) { Write-Output '(ログはまだ無い)'; exit 0 }
        if ($A.Count -gt 1 -and $A[1] -eq 'all') { Get-Content -LiteralPath $log -Encoding UTF8 }
        else { $n = 60; if ($A.Count -gt 1) { $n = [int]$A[1] }; Get-Content -LiteralPath $log -Tail $n -Encoding UTF8 }
    }

    'wait' {
        $id = $A[0]; $limit = 170; if ($A.Count -gt 1) { $limit = [Math]::Min(170, [int]$A[1]) }
        $maxWaitMin = 30; if ($A.Count -gt 2) { $maxWaitMin = [double]$A[2] }
        $dir = JobDir $id
        if (-not (Test-Path -LiteralPath $dir)) { Write-Output "ジョブが無い: $id"; exit 2 }
        $sw = [Diagnostics.Stopwatch]::StartNew()
        $lastProg = ''
        $busyNote = ''
        while ($true) {
            $st = Read-Json (Join-Path $dir 'state.json')
            if ($st -and $st.state -eq 'done') { break }
            # 待ち行列のまま(貸し出し・使用中で取られない)。上限を超えたらジョブを取り下げて 75 で終わる。
            if ($IsMain -and $st -and $st.state -eq 'queued') {
                # 夜の時間帯の外(昼)は、待たずに終了コード 4 で返す(エージェントが昼じゅう待ち続けないように)
                $ph = Get-NightPhase (Get-NightConfig $Root) $Root
                if ($ph.Phase -ne 'open') {
                    Write-Output ('{0}: {1}' -f (Get-NightWaitMessage $ph), $id)
                    Write-Output '昼はビルド・テストを回さない。ジョブは queued のまま夜の時間帯に流れる。結果は朝(night-reports)か、夜に wait / log で見る'
                    exit 4
                }
            }
            if ($st -and $st.state -eq 'queued') {
                $lent = Test-Path -LiteralPath $lentFile
                $bs = Get-BusyStatus
                if ($lent -or ($bs -and $bs.busy)) {
                    $busyNote = if ($lent) { 'サブPCは貸し出し中です' } else { 'サブPC使用中のため待機中: ' + $bs.reason }
                    $waited = ((Get-Date) - (Get-Item -LiteralPath (Join-Path $dir 'job.json')).CreationTime).TotalMinutes
                    if ($lent -or $waited -ge $maxWaitMin) {
                        New-Item -ItemType File -Force -Path (Join-Path $dir 'cancel') | Out-Null
                        Write-Output ('使用中のためビルドできません(' + $busyNote + ' / 待ち {0:N0} 分)。このPCでビルドせず、作業を止めて報告する' -f $waited)
                        exit 75
                    }
                } else { $busyNote = '' }
            }
            if ($sw.Elapsed.TotalSeconds -ge $limit) { break }
            if (-not (Test-RunnerAlive)) { [void](Ensure-Runner) }
            Start-Sleep -Milliseconds 1500
        }
        $log = Join-Path $dir 'log.txt'
        $job = Read-Json (Join-Path $dir 'job.json')
        if ($st -and $st.state -eq 'done') {
            $dur = ''
            try { $dur = [string][int](([DateTime]$st.finished) - ([DateTime]$st.started)).TotalSeconds + ' 秒' } catch { }
            Write-Output ("DONE {0} exit={1} ({2}) {3}" -f $id, $st.exit, $dur, $st.note)
            Show-Summary $log
            if ([int]$st.exit -eq 0) { exit 0 } else { exit 1 }
        }
        $state = if ($st) { $st.state } else { '?' }
        $prog = Get-Progress $log
        Write-Output ("まだ {0} state={1} {2}" -f $id, $state, $prog)
        if ($busyNote) { Write-Output $busyNote }
        elseif ($state -eq 'running') { $bs = Get-BusyStatus; if ($bs -and $bs.busy) { Write-Output ('サブPC使用中のためビルドを一時停止中: ' + $bs.reason) } }
        if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log -Tail 4 -Encoding UTF8 | ForEach-Object { Write-Output ('  ' + $_) } }
        exit 3
    }

    'pool-status' {
        $alive = Test-RunnerAlive
        Write-Output ("runner: {0}" -f $(if ($alive) { 'alive' } else { 'DOWN' }))
        foreach ($d in (Get-ChildItem $wtRoot -Directory -Filter 'pool-*' | Sort-Object Name)) {
            $p = $d.FullName
            $br = (& git -C $p rev-parse --abbrev-ref HEAD 2>&1) -join ''
            $sha = (& git -C $p rev-parse --short HEAD 2>&1) -join ''
            $dirty = @(& git -C $p status --porcelain 2>&1).Count
            $exe = Join-Path $p 'build\release\DX12Engine.exe'
            $b = if (Test-Path -LiteralPath $exe) { 'build=' + (Get-Item $exe).LastWriteTime.ToString('MM-dd HH:mm') } else { 'build=無し' }
            $bip = Join-Path $p 'build\release\.build-in-progress'
            $building = ''
            if (Test-Path -LiteralPath $bip) {
                try { $bp = [int](Get-Content -LiteralPath $bip -Raw).Trim(); if (Get-Process -Id $bp -ErrorAction SilentlyContinue) { $building = ' ビルド中' } } catch { }
            }
            $jobs = @()
            foreach ($j in (Get-ChildItem $jobsDir -Directory -ErrorAction SilentlyContinue)) {
                $jj = Read-Json (Join-Path $j.FullName 'job.json'); $ss = Read-Json (Join-Path $j.FullName 'state.json')
                if ($jj -and $jj.pool -eq $d.Name -and $ss -and $ss.state -ne 'done') { $jobs += ($j.Name + '(' + $ss.state + ')') }
            }
            Write-Output ("{0}: {1} {2} dirty={3} {4}{5} jobs=[{6}]" -f $d.Name, $br, $sha, $dirty, $b, $building, ($jobs -join ','))
        }
    }

    'sync' {
        $pool = $A[0]; $sha = $A[1]; $branch = $A[2]; $bundle = $A[3]
        $p = Join-Path $wtRoot $pool
        if (-not (Test-Path -LiteralPath $p)) { Write-Output "pool が無い: $pool"; exit 2 }
        $bip = Join-Path $p 'build\release\.build-in-progress'
        if (Test-Path -LiteralPath $bip) {
            try { $bp = [int](Get-Content -LiteralPath $bip -Raw).Trim(); if (Get-Process -Id $bp -ErrorAction SilentlyContinue) { Write-Output "$pool はビルド中。終わってから sync する"; exit 2 } } catch { }
        }
        $dirty = @(& git -C $p status --porcelain 2>&1)
        if ($dirty.Count) { Write-Output ("DIRTY: $pool に未コミットの変更がある(" + $dirty.Count + " 件)。消さずに止めた"); $dirty | Select-Object -First 5 | ForEach-Object { Write-Output "  $_" }; exit 2 }
        $have = (& git -C $p cat-file -t "$sha^{commit}" 2>&1) -join ''
        if ($have -ne 'commit') {
            if ($bundle -eq 'none') { Write-Output 'NEED_BUNDLE'; exit 4 }
            $out = & git -C $p fetch $bundle 'refs/uno/sync' 2>&1
            if ($LASTEXITCODE -ne 0) { Write-Output ($out -join "`n"); Write-Output 'NEED_FULL_BUNDLE'; exit 4 }
        }
        if ($IsMain) {
            # 本体リポジトリと object を共有する worktree。他の worktree が同じブランチを使っていれば pool-sync/<branch> を切る
            $sw = Switch-PoolBranch $p $branch $sha
            if (-not $sw.Ok) { Write-Output ('sync に失敗: ' + $sw.Note); exit 1 }
            if ($sw.Note) { Write-Output $sw.Note }
            Write-Output ("SYNC {0}: {1} @ {2}" -f $pool, $sw.Branch, $sha.Substring(0, 8))
            exit 0
        }
        $out = & git -C $p checkout -B $branch $sha 2>&1
        if ($LASTEXITCODE -ne 0) { Write-Output ($out -join "`n"); exit 1 }
        if ($bundle -ne 'none') { Remove-Item -LiteralPath $bundle -Force -ErrorAction SilentlyContinue }
        Write-Output ("SYNC {0}: {1} @ {2}" -f $pool, $branch, $sha.Substring(0, 8))
    }

    default { Write-Output "不明な action: $Action"; exit 2 }
}
