<#
  サブPCの常駐ランナー(対話セッションで動く)。tools/subpc/sp.ps1 が置いたジョブを順に実行し、ログと終了コードを書く。
  ログオン時のタスク UnoRunner(/it)で起動する。インストールは sp.ps1 runner-install(1 回だけ)。

  ジョブ: <root>\jobs\<id>\job.json(sp.ps1 が sub.ps1 経由で作る)
    { id, kind(build|test|run|...), pool, wd(作業フォルダ), cmd(cmd.exe に渡す 1 行。{PWSH} は pwsh の実パスに置き換える), gpu(bool), env{名前:値} }
  ランナーが書くもの: state.json {state: queued|running|done, started, finished, exit, pid} / log.txt(UTF-8) / job.cmd
  並列: gpu:true は 1 本ずつ(窓や GPU を使う run / test)。それ以外(build)は build.ps1 のスロットに任せて同時に流す。
  cancel: ジョブフォルダに cancel ファイルを置くとプロセスツリーごと止める。
  ランナーが落ちても子プロセスは続く。再起動したランナーは state.json の pid が生きているジョブを引き継いで追跡する。

  これは Windows PowerShell 5.1 でも pwsh 7 でも動くように書く(ストア版 pwsh はタスク内で EPERM になることがあるため、ランナー自身は powershell.exe で動かす)。
#>
param([string]$Root = (Join-Path $env:USERPROFILE '.uno-runner'))
$ErrorActionPreference = 'Continue'
$jobsDir = Join-Path $Root 'jobs'
New-Item -ItemType Directory -Force -Path $jobsDir | Out-Null

$mutex = New-Object System.Threading.Mutex($false, 'Global\UnoRunner')
if (-not $mutex.WaitOne(0)) { exit 0 }   # 既に動いている

$utf8 = New-Object System.Text.UTF8Encoding($false)
. (Join-Path $PSScriptRoot 'busy.ps1')   # 使用中の判定・プロセス木の一時停止
$lentFile = Join-Path $Root 'LENT'       # 貸し出し中の印(sp.ps1 lend-on が置く)。ある間はジョブを取らない
function Write-Text([string]$path, [string]$text) {
    $tmp = "$path.tmp"
    [IO.File]::WriteAllText($tmp, $text, $utf8)
    Move-Item -LiteralPath $tmp -Destination $path -Force
}
function Read-Json([string]$path) {
    try { return (Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json) } catch { return $null }
}
function Set-State([string]$dir, $obj) { Write-Text (Join-Path $dir 'state.json') ($obj | ConvertTo-Json -Compress) }
function Now { (Get-Date).ToString('yyyy-MM-ddTHH:mm:ss') }

# pwsh の実パス(ストア版の WindowsApps\pwsh.exe は別名で EPERM になり得る)。パッケージの実体を先に探す。
function Find-Pwsh {
    # ストア版は WindowsApps の実体を直接起動できない(「指定されたプログラムを実行できません」)ので、install-task が写した <root>\pwsh7 を先に使う。
    $cands = @((Join-Path $Root 'pwsh7\pwsh.exe'))
    foreach ($d in (Get-ChildItem 'C:\Program Files\WindowsApps' -Directory -Filter 'Microsoft.PowerShell_*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending)) {
        $cands += (Join-Path $d.FullName 'pwsh.exe')
    }
    $cands += 'C:\Program Files\PowerShell\7\pwsh.exe'
    foreach ($c in $cands) { if (Test-Path -LiteralPath $c) { return $c } }
    return 'pwsh.exe'
}
$pwsh = Find-Pwsh
Write-Text (Join-Path $Root 'pwsh-path.txt') $pwsh

$running = @{}   # id -> @{ proc; dir; gpu }

function Test-Alive([int]$procId) { return [bool](Get-Process -Id $procId -ErrorAction SilentlyContinue) }

# 引き継ぎ(ランナー再起動)
foreach ($d in (Get-ChildItem $jobsDir -Directory -ErrorAction SilentlyContinue)) {
    $st = Read-Json (Join-Path $d.FullName 'state.json')
    if ($st -and $st.state -eq 'running') {
        $job = Read-Json (Join-Path $d.FullName 'job.json')
        if ($st.pid -and (Test-Alive $st.pid)) {
            $running[$d.Name] = @{ proc = (Get-Process -Id $st.pid); dir = $d.FullName; gpu = [bool]$job.gpu; adopted = $true; started = $st.started; frozen = @{} }
        } else {
            Set-State $d.FullName @{ state = 'done'; started = $st.started; finished = (Now); exit = -1; pid = $st.pid; note = 'ランナーが落ちている間に終わった(終了コード不明)' }
        }
    }
}

function Start-Job-Process($dir, $job) {
    $logPath = Join-Path $dir 'log.txt'
    $cmdPath = Join-Path $dir 'job.cmd'
    $line = [string]$job.cmd
    $line = $line.Replace('{PWSH}', '"' + $pwsh + '"')
    $wd = [string]$job.wd
    if (-not $wd) { $wd = $env:USERPROFILE }
    # 終了コードは exit.txt にも書く(ランナーを再起動して引き継いだジョブの終了コードを読むため)
    $exitFile = Join-Path $dir 'exit.txt'
    $body = "@echo off`r`nchcp 65001 >nul`r`ncd /d `"$wd`"`r`n$line`r`nset UNORC=%errorlevel%`r`n>`"$exitFile`" echo %UNORC%`r`nexit /b %UNORC%`r`n"
    Write-Text $cmdPath $body
    # 環境変数は子に継承される。ランナー自身の環境は汚さないよう、起動の前後で入れ替える。
    $saved = @{}
    # node の spawnSync("pwsh") などが、ストア版の別名(EPERM)ではなく実体を引けるよう、PATH の先頭に pwsh の置き場を足す。
    $saved['PATH'] = [Environment]::GetEnvironmentVariable('PATH', 'Process')
    [Environment]::SetEnvironmentVariable('PATH', ((Split-Path -Parent $pwsh) + ';' + $saved['PATH']), 'Process')
    if ($job.env) {
        foreach ($p in $job.env.PSObject.Properties) { $saved[$p.Name] = [Environment]::GetEnvironmentVariable($p.Name, 'Process'); [Environment]::SetEnvironmentVariable($p.Name, [string]$p.Value, 'Process') }
    }
    try {
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = 'cmd.exe'
        $psi.Arguments = '/d /s /c ""' + $cmdPath + '" > "' + $logPath + '" 2>&1"'
        $psi.WorkingDirectory = $wd
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $proc = [System.Diagnostics.Process]::Start($psi)
        try { $proc.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::BelowNormal } catch { }   # 子は継承する。人の作業を邪魔しない
    } finally {
        foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') }
    }
    return $proc
}

# 古いジョブフォルダ(ログ・証跡)を消す: 終わってから 3 日より古いものだけ。実行中・待ちは消さない。1 時間ごと。
$lastPrune = [DateTime]::MinValue
function Remove-OldJobs {
    $limit = (Get-Date).AddDays(-3)
    foreach ($d in (Get-ChildItem $jobsDir -Directory -ErrorAction SilentlyContinue)) {
        if ($running.ContainsKey($d.Name)) { continue }
        $st = Read-Json (Join-Path $d.FullName 'state.json')
        if ($st -and $st.state -eq 'done' -and $d.LastWriteTime -lt $limit -and $d.FullName.StartsWith($jobsDir)) {
            Remove-Item -LiteralPath $d.FullName -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

$busyCfg = Get-BusyConfig $Root
$busy = [pscustomobject]@{ Busy = $false; Reason = '' }
$lastBusyCheck = [DateTime]::MinValue
$lastPrio = [DateTime]::MinValue

# 使用中の判定を 5 秒ごとに更新し、sub.ps1 が読む busy-status.json に書く(待機中の表示用)
function Update-Busy {
    $script:busyCfg = Get-BusyConfig $Root
    $lent = Test-Path -LiteralPath $lentFile
    try { $script:busy = Get-BusyState $script:busyCfg } catch { $script:busy = [pscustomobject]@{ Busy = $false; Reason = ''; IdleSec = -1 } }
    $o = [ordered]@{ at = (Get-Date).ToUniversalTime().ToString('o'); busy = [bool]$script:busy.Busy; reason = [string]$script:busy.Reason; lent = $lent; idleSec = $script:busy.IdleSec }
    try { Write-Text (Join-Path $Root 'busy-status.json') ($o | ConvertTo-Json -Compress) } catch { }
}

try {
while ($true) {
    if (((Get-Date) - $lastPrune).TotalMinutes -ge 60) { $lastPrune = Get-Date; Remove-OldJobs }
    try { [IO.File]::WriteAllText((Join-Path $Root 'heartbeat.txt'), (Get-Date).ToUniversalTime().ToString('o'), $utf8) } catch { }
    if (((Get-Date) - $lastBusyCheck).TotalSeconds -ge 5) { $lastBusyCheck = Get-Date; Update-Busy }

    # 人が使っている間は、走っているジョブの計算プロセスを止める。無入力が しきい値 続いたら再開する(Busy が false に戻った時)。
    foreach ($id in @($running.Keys)) {
        $r = $running[$id]
        if (-not $r.frozen) { $r.frozen = @{} }
        try {
            if ($busy.Busy -and -not $r.proc.HasExited) { Suspend-JobTree $r.proc.Id $r.frozen; $r.paused = $true }
            elseif (-not $busy.Busy -and $r.frozen.Count) { Resume-JobTree $r.frozen; $r.paused = $false }
            elseif (((Get-Date) - $lastPrio).TotalSeconds -ge 30 -and -not $r.proc.HasExited) { Set-TreeLowPriority $r.proc.Id }
        } catch { }
    }
    if (((Get-Date) - $lastPrio).TotalSeconds -ge 30) { $lastPrio = Get-Date }

    # 終わったジョブの回収・キャンセル
    foreach ($id in @($running.Keys)) {
        $r = $running[$id]
        if (Test-Path -LiteralPath (Join-Path $r.dir 'cancel')) {
            & taskkill.exe /T /F /PID $r.proc.Id 2>&1 | Out-Null
        }
        $r.proc.Refresh()
        if ($r.proc.HasExited) {
            if ($r.frozen) { Resume-JobTree $r.frozen }
            $code = -1
            if (-not $r.adopted) { try { $code = $r.proc.ExitCode } catch { } }
            else {
                $ef = Join-Path $r.dir 'exit.txt'
                if (Test-Path -LiteralPath $ef) { try { $code = [int](Get-Content -LiteralPath $ef -Raw).Trim() } catch { } }
            }
            $cancelled = Test-Path -LiteralPath (Join-Path $r.dir 'cancel')
            $st = @{ state = 'done'; started = $r.started; finished = (Now); exit = $code; pid = $r.proc.Id }
            if ($cancelled) { $st.note = 'キャンセルした' }
            Set-State $r.dir $st
            $running.Remove($id)
        }
    }

    # 待ちのジョブを古い順に開始
    $queued = @()
    foreach ($d in (Get-ChildItem $jobsDir -Directory -ErrorAction SilentlyContinue | Sort-Object Name)) {
        if ($running.ContainsKey($d.Name)) { continue }
        if (-not (Test-Path -LiteralPath (Join-Path $d.FullName 'job.json'))) { continue }
        $st = Read-Json (Join-Path $d.FullName 'state.json')
        if ($st -and $st.state -ne 'queued') { continue }
        $queued += $d
    }
    # 貸し出し中(LENT)・人が使っている間は、待ちのジョブを取らない(待ち行列に残す)
    if ((Test-Path -LiteralPath $lentFile) -or $busy.Busy) { $queued = @() }
    foreach ($d in $queued) {
        $job = Read-Json (Join-Path $d.FullName 'job.json')
        if (-not $job) { continue }
        if (Test-Path -LiteralPath (Join-Path $d.FullName 'cancel')) {
            Set-State $d.FullName @{ state = 'done'; started = (Now); finished = (Now); exit = -1; note = '開始前にキャンセルした' }
            continue
        }
        $gpuBusy = @($running.Values | Where-Object { $_.gpu }).Count -gt 0
        if ([bool]$job.gpu -and $gpuBusy) { continue }
        try {
            $proc = Start-Job-Process $d.FullName $job
            $started = Now
            Set-State $d.FullName @{ state = 'running'; started = $started; pid = $proc.Id }
            $running[$d.Name] = @{ proc = $proc; dir = $d.FullName; gpu = [bool]$job.gpu; adopted = $false; started = $started; frozen = @{} }
        } catch {
            Write-Text (Join-Path $d.FullName 'log.txt') ("ランナー: 起動に失敗: " + $_.Exception.Message)
            Set-State $d.FullName @{ state = 'done'; started = (Now); finished = (Now); exit = -2; note = '起動に失敗' }
        }
    }
    Start-Sleep -Milliseconds 1000
}
} finally {
    # ランナーが終わるときに止めたままのプロセスを残さない
    foreach ($id in @($running.Keys)) { if ($running[$id].frozen) { Resume-JobTree $running[$id].frozen } }
}
