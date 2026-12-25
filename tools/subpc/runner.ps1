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
param(
    [string]$Root = '',
    [ValidateSet('sub', 'main')][string]$Mode = 'sub'   # main = メインPCの夜間ランナー(夜の時間帯だけジョブを取る。docs/AGENT_HARNESS.md)
)
$isMain = ($Mode -eq 'main')
if (-not $Root) { $Root = Join-Path $env:USERPROFILE $(if ($isMain) { '.uno-runner-main' } else { '.uno-runner' }) }
$ErrorActionPreference = 'Continue'
$jobsDir = Join-Path $Root 'jobs'
New-Item -ItemType Directory -Force -Path $jobsDir | Out-Null

$mutexName = 'Global\UnoRunner'
if ($isMain) {
    $sha1 = [Security.Cryptography.SHA1]::Create()
    $mutexName = 'Global\UnoRunnerMain-' + (([BitConverter]::ToString($sha1.ComputeHash([Text.Encoding]::UTF8.GetBytes($Root.ToLowerInvariant()))) -replace '-', '').Substring(0, 12))   # 置き場ごと(テスト用の置き場と本番を分ける)
}
$mutex = New-Object System.Threading.Mutex($false, $mutexName)
if (-not $mutex.WaitOne(0)) { exit 0 }   # 既に動いている

$utf8 = New-Object System.Text.UTF8Encoding($false)
. (Join-Path $PSScriptRoot 'busy.ps1')   # 使用中の判定・プロセス木の一時停止
if ($isMain) { . (Join-Path $PSScriptRoot 'night.ps1') }   # 夜の時間帯・定例・夜間ブリーフ・報告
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
    $cands = @((Join-Path $Root 'pwsh7\pwsh.exe'), (Join-Path $env:USERPROFILE '.uno-runner-main\pwsh7\pwsh.exe'))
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
            $running[$d.Name] = @{ proc = (Get-Process -Id $st.pid); dir = $d.FullName; gpu = [bool]$job.gpu; pool = [string]$job.pool; adopted = $true; started = $st.started; frozen = @{} }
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
    $pwshDir = Split-Path -Parent $pwsh
    if ($pwshDir) { [Environment]::SetEnvironmentVariable('PATH', ($pwshDir + ';' + $saved['PATH']), 'Process') }   # 実体が見つからず 'pwsh.exe' のとき、先頭が空の ; になって cmd が chcp を引けなくなるのを避ける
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

# ======================================================================
# メインPC(-Mode main)専用: 夜の時間帯・定例・夜間ブリーフ・朝の報告
# ======================================================================
$nightCfg = $null; $nightPhase = $null; $nightState = @{}
$briefs = @{}      # 名前 -> @{ proc; started; pool; branch; startSha; dir; killed }
$poolHold = @{}    # pool -> 夜間ブリーフ名(その pool のジョブは、持ち主のブリーフのものしか取らない)
$lastNight = [DateTime]::MinValue
$lastReportPrune = [DateTime]::MinValue
$nightStatePath = Join-Path $Root 'night-state.json'
$briefDir = Join-Path $Root 'night-briefs'

function Read-NightState {
    $o = Read-Json $nightStatePath
    $h = @{ windowKey = ''; windowStart = ''; windowGraceEnd = ''; routineKey = ''; reported = $true; briefNotes = @() }
    if ($o) { foreach ($p in $o.PSObject.Properties) { $h[$p.Name] = $p.Value } }
    return $h
}
function Save-NightState { Write-Text $nightStatePath ($script:nightState | ConvertTo-Json -Depth 5) }
function Add-BriefNote([string]$msg) {
    $notes = @($script:nightState.briefNotes)
    if ($notes -notcontains $msg) { $script:nightState.briefNotes = @($notes + $msg); Save-NightState }
}

function Remove-CancelledQueued($qs) {
    foreach ($d in $qs) {
        if (Test-Path -LiteralPath (Join-Path $d.FullName 'cancel')) {
            Set-State $d.FullName @{ state = 'done'; started = (Now); finished = (Now); exit = -1; note = '開始前にキャンセルした' }
        }
    }
}
# 昼に出されたジョブを先に、定例(routine)はその後。同じ区分の中は古い順
function Sort-NightQueue($qs) {
    $rows = @()
    foreach ($d in $qs) { $j = Read-Json (Join-Path $d.FullName 'job.json'); $rows += [pscustomobject]@{ D = $d; R = [int]([bool]($j -and $j.routine)); N = $d.Name } }
    return @($rows | Sort-Object R, N | ForEach-Object { $_.D })
}
# go / wait / skip。同じ pool は 1 本ずつ・古い順(待たされたジョブがあれば後ろは追い越さない)・ブリーフが持っている pool は持ち主だけ・after(前のジョブ)が終わってから
function Test-NightCanStart($d, $job, $blocked) {
    $pool = [string]$job.pool
    if ($pool -and $blocked.ContainsKey($pool)) { return 'wait' }
    $hold = $script:poolHold[$pool]
    if ($pool -and $hold -and [string]$job.holder -ne $hold) { return 'wait' }
    if ($pool -and @($running.Values | Where-Object { $_.pool -eq $pool }).Count) { return 'wait' }
    if ($job.after) {
        foreach ($aid in @($job.after)) {
            $ast = Read-Json (Join-Path (Join-Path $jobsDir $aid) 'state.json')
            if (-not $ast -or $ast.state -ne 'done') { return 'wait' }
            if ([string]$job.afterMode -eq 'ok' -and [int]$ast.exit -ne 0) {
                Set-State $d.FullName @{ state = 'done'; started = (Now); finished = (Now); exit = -3; note = '前のジョブが失敗したためスキップ' }
                return 'skip'
            }
        }
    }
    return 'go'
}
# 時間帯(猶予を含む)が終わったら、走っているジョブを止めて queued に戻す。ビルドの中間物は消さない(次の夜に増分で続く)
function Restore-RunningToQueue {
    foreach ($id in @($running.Keys)) {
        $r = $running[$id]
        & taskkill.exe /T /F /PID $r.proc.Id 2>&1 | Out-Null
        try { [void]$r.proc.WaitForExit(8000) } catch { }
        $log = Join-Path $r.dir 'log.txt'
        if (Test-Path -LiteralPath $log) { Copy-Item -LiteralPath $log -Destination (Join-Path $r.dir 'log.prev.txt') -Force -ErrorAction SilentlyContinue }
        Remove-Item -LiteralPath (Join-Path $r.dir 'exit.txt') -Force -ErrorAction SilentlyContinue
        Set-State $r.dir @{ state = 'queued'; note = ('時間帯の終了で止めた(' + (Now) + ')。次の夜に増分で続く') }
        $running.Remove($id)
    }
}

function Update-Night {
    $script:nightState = Read-NightState
    $script:nightCfg = Get-NightConfig $Root
    $script:nightPhase = Get-NightPhase $script:nightCfg $Root
    $ph = $script:nightPhase
    if ($ph.Phase -eq 'open' -and $script:nightState.windowKey -ne $ph.Key) {
        $script:nightState.windowKey = $ph.Key
        $script:nightState.windowStart = $ph.Start.ToString('s'); $script:nightState.windowGraceEnd = $ph.GraceEnd.ToString('s')
        $script:nightState.reported = $false; $script:nightState.briefNotes = @()
        Save-NightState
    }
    if ($ph.Phase -eq 'open' -and $script:nightCfg.routine.enabled -and $script:nightState.routineKey -ne $ph.Key) {
        [void](Add-NightRoutine $Root $script:nightCfg $ph.Key)
        $script:nightState = Read-NightState
    }
}

function Test-RoutinePending([string]$key) {
    foreach ($d in (Get-ChildItem $jobsDir -Directory -ErrorAction SilentlyContinue)) {
        $j = Read-Json (Join-Path $d.FullName 'job.json')
        if ($j -and $j.routine -eq $key) { $s = Read-Json (Join-Path $d.FullName 'state.json'); if ($s -and $s.state -ne 'done') { return $true } }
    }
    return $false
}
function Move-Brief([string]$name, [string]$toDir, [string]$fromDir, [string]$resultText) {
    $src = Join-Path (Join-Path $briefDir $fromDir) "$name.md"
    $dstDir = Join-Path $briefDir $toDir
    New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
    $txt = ''
    if (Test-Path -LiteralPath $src) { $txt = [IO.File]::ReadAllText($src, [Text.Encoding]::UTF8) }
    Write-Text (Join-Path $dstDir "$name.md") ($txt.TrimEnd() + "`r`n`r`n<!-- night-result -->`r`n" + $resultText + "`r`n")
    Remove-Item -LiteralPath $src -Force -ErrorAction SilentlyContinue
}

function Complete-Brief([string]$name, $b) {
    $code = -1; try { $code = $b.proc.ExitCode } catch { }
    $okRun = ($code -eq 0 -and -not $b.killed)
    $mins = [Math]::Round(((Get-Date) - [DateTime]$b.started).TotalMinutes, 1)
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.AppendLine('## 結果')
    [void]$sb.AppendLine(('- 状態: ' + $(if ($okRun) { '完了' } elseif ($b.killed) { '失敗(' + $b.killed + ')' } else { "失敗(claude の終了コード $code)" })))
    [void]$sb.AppendLine("- 所要: $mins 分 / pool: $($b.pool) / ブランチ: $($b.branch)")
    $commits = @(& git -C $b.poolPath log --oneline "$($b.startSha)..HEAD" 2>$null)
    [void]$sb.AppendLine('- コミット: ' + $(if ($commits.Count) { '' } else { '(無し)' }))
    foreach ($c in ($commits | Select-Object -First 10)) { [void]$sb.AppendLine("    $c") }
    $js = @()
    foreach ($d in (Get-ChildItem $jobsDir -Directory -ErrorAction SilentlyContinue | Sort-Object Name)) {
        $j = Read-Json (Join-Path $d.FullName 'job.json')
        if ($j -and $j.holder -eq $name) { $s = Read-Json (Join-Path $d.FullName 'state.json'); $js += ('{0} [{1}] {2}' -f $d.Name, $j.kind, $(if ($s -and $s.state -eq 'done') { "exit=$($s.exit)" } elseif ($s) { $s.state } else { '?' })) }
    }
    [void]$sb.AppendLine('- ビルド/テストのジョブ(最後の 5 件):'); if (-not $js.Count) { [void]$sb.AppendLine('    (無し)') }
    foreach ($x in ($js | Select-Object -Last 5)) { [void]$sb.AppendLine("    $x") }
    $outFile = Join-Path $briefDir "logs\$name.out.txt"
    [void]$sb.AppendLine('- Claude の最後の出力:')
    if (Test-Path -LiteralPath $outFile) { foreach ($l in (Get-Content -LiteralPath $outFile -Tail 25 -Encoding UTF8 -ErrorAction SilentlyContinue)) { [void]$sb.AppendLine('    ' + $l) } }
    Move-Brief $name $(if ($okRun) { 'done' } else { 'failed' }) 'running' $sb.ToString()
    Remove-Item -LiteralPath (Join-Path $briefDir "running\$name.json") -Force -ErrorAction SilentlyContinue
    if ($script:poolHold[$b.pool] -eq $name) { $script:poolHold.Remove($b.pool) }
}

function Start-BriefProcess([string]$name, $meta, [string]$pool, [string]$poolPath, [string]$branchInPool) {
    $cfg = $script:nightCfg
    $logs = Join-Path $briefDir 'logs'; New-Item -ItemType Directory -Force -Path $logs | Out-Null
    $promptFile = Join-Path $logs "$name.prompt.txt"; $outFile = Join-Path $logs "$name.out.txt"; $cmdFile = Join-Path $logs "$name.cmd"
    $spPath = Join-Path $Root 'sp.ps1'
    Write-Text $promptFile (New-BriefPrompt $name $meta $pool $poolPath $branchInPool $spPath ([int]$cfg.briefs.maxMinutes))
    $claude = [string]$cfg.briefs.claude
    Write-Text $cmdFile ("@echo off`r`nchcp 65001 >nul`r`ncd /d `"$poolPath`"`r`n`"$claude`" -p --permission-mode bypassPermissions < `"$promptFile`" > `"$outFile`" 2>&1`r`nexit /b %errorlevel%`r`n")
    $envs = @{ UNO_RUNNER_HOST = 'main'; DX12_RUNNER_HOST = 'main'; UNO_RUNNER_ROOT = $Root; UNO_NIGHT_BRIEF = $name; PATH = ($(if (Split-Path -Parent $pwsh) { (Split-Path -Parent $pwsh) + ';' } else { '' }) + [Environment]::GetEnvironmentVariable('PATH', 'Process')) }
    $saved = @{}
    foreach ($k in $envs.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $envs[$k], 'Process') }
    try {
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = 'cmd.exe'; $psi.Arguments = '/d /s /c ""' + $cmdFile + '""'
        $psi.WorkingDirectory = $poolPath; $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
        $proc = [System.Diagnostics.Process]::Start($psi)
        try { $proc.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::BelowNormal } catch { }
    } finally { foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') } }
    return $proc
}

function Update-Briefs {
    $cfg = $script:nightCfg; $ph = $script:nightPhase
    foreach ($sub in 'pending', 'running', 'done', 'failed', 'logs') { New-Item -ItemType Directory -Force -Path (Join-Path $briefDir $sub) | Out-Null }
    # 終わったもの・時間切れのものを回収
    foreach ($name in @($briefs.Keys)) {
        $b = $briefs[$name]
        $b.proc.Refresh()
        if (-not $b.proc.HasExited) {
            $why = ''
            if (((Get-Date) - [DateTime]$b.started).TotalMinutes -ge [double]$cfg.briefs.maxMinutes) { $why = ('1 本あたりの上限 ' + $cfg.briefs.maxMinutes + ' 分') }
            elseif ($ph.Phase -eq 'closed') { $why = '時間帯の終了' }
            if ($why) { & taskkill.exe /T /F /PID $b.proc.Id 2>&1 | Out-Null; try { [void]$b.proc.WaitForExit(8000) } catch { }; $b.killed = $why }
        }
        if ($b.proc.HasExited) { Complete-Brief $name $b; $briefs.Remove($name) }
    }
    if ($ph.Phase -ne 'open' -or -not $cfg.briefs.enabled -or $busy.Busy) { return }
    $pending = @(Get-ChildItem -LiteralPath (Join-Path $briefDir 'pending') -Filter '*.md' -ErrorAction SilentlyContinue | Sort-Object Name)
    if (-not $pending.Count) { return }
    $key = Test-NightApiKey
    if ($key) { Add-BriefNote "ANTHROPIC_API_KEY が $key にあるため夜間ブリーフを起動しない"; return }
    $u = Test-UsageOk ([string]$cfg.briefs.usageFile) ([double]$cfg.briefs.weeklyLimitPercent) ([double]$cfg.briefs.usageStaleHours)
    if (-not $u.Ok) { Add-BriefNote ('夜間ブリーフを起動しない: ' + $u.Reason); return }
    foreach ($f in $pending) {
        if ($briefs.Count -ge [int]$cfg.briefs.maxParallel) { break }
        $name = $f.BaseName
        $meta = Read-Brief $f.FullName
        if (-not $meta.Branch) { Move-Brief $name 'failed' 'pending' "## 結果`r`n- 状態: 失敗(front matter に branch: が無い)"; continue }
        $cands = if ($meta.Pool) { @($meta.Pool) } else { @($cfg.briefs.pools) }
        $pool = ''
        foreach ($c in $cands) {
            if ($poolHold.ContainsKey($c)) { continue }
            if (@($running.Values | Where-Object { $_.pool -eq $c }).Count) { continue }
            if ($c -eq [string]$cfg.routine.pool -and $cfg.routine.enabled -and (Test-RoutinePending $ph.Key)) { continue }   # 定例が使う pool は、定例が済むまで取らない
            $pool = $c; break
        }
        if (-not $pool) { continue }   # 空くまで pending のまま
        $poolPath = Join-Path (Join-Path $env:USERPROFILE 'dx12-wt') $pool
        if (-not (Test-Path -LiteralPath $poolPath)) { Move-Brief $name 'failed' 'pending' "## 結果`r`n- 状態: 失敗(pool が無い: $poolPath)"; continue }
        $sw = Switch-PoolBranch $poolPath $meta.Branch
        if (-not $sw.Ok) {
            if ($sw.Note -eq 'ビルド中') { continue }
            Move-Brief $name 'failed' 'pending' ("## 結果`r`n- 状態: 失敗(pool $pool にブランチを入れられない: " + $sw.Note + ')'); continue
        }
        Move-Item -LiteralPath $f.FullName -Destination (Join-Path $briefDir "running\$name.md") -Force
        $poolHold[$pool] = $name
        try {
            $proc = Start-BriefProcess $name $meta $pool $poolPath $sw.Branch
            $b = @{ proc = $proc; started = (Get-Date).ToString('s'); pool = $pool; poolPath = $poolPath; branch = $sw.Branch; startSha = $sw.Sha; killed = '' }
            $briefs[$name] = $b
            Write-Text (Join-Path $briefDir "running\$name.json") (@{ pid = $proc.Id; started = $b.started; pool = $pool; poolPath = $poolPath; branch = $sw.Branch; startSha = $sw.Sha } | ConvertTo-Json -Compress)
            if ($sw.Note) { Add-BriefNote "${name}: $($sw.Note)" }
        } catch {
            $poolHold.Remove($pool)
            Move-Brief $name 'failed' 'running' ('## 結果' + "`r`n- 状態: 失敗(claude を起動できない: " + $_.Exception.Message + ')')
        }
    }
}

function Update-Report {
    $ph = $script:nightPhase; $st = $script:nightState
    if ($ph.Phase -eq 'open' -or -not $st.windowKey -or $st.reported) { return }
    if ($running.Count -or $briefs.Count) { return }   # 走っている間は待つ(猶予の終わりで止まる)
    $cfg = $script:nightCfg
    $start = [DateTime]::Parse([string]$st.windowStart); $end = [DateTime]::Parse([string]$st.windowGraceEnd)
    $text = New-NightReport $Root $cfg ([string]$st.windowKey) $start $end
    $path = Join-Path $Root ('night-reports\' + $st.windowKey + '.md')
    Write-TextFile $path $text   # フォルダが無ければ作る(night.ps1)
    $st.reported = $true; $script:nightState = $st; Save-NightState
    $ran = 0; $ng = 0
    foreach ($m in [regex]::Matches($text, '(?m)^## 流したジョブ: (\d+) 件\(成功 (\d+) / 失敗 (\d+)\)')) { $ran = [int]$m.Groups[1].Value; $ng = [int]$m.Groups[3].Value }
    if ($cfg.toast) { Show-NightToast '夜間ランナーの報告' ("流した $ran 件 / 失敗 $ng 件。night-reports\" + $st.windowKey + '.md') }
}

function Invoke-NightTick {
    if ($nightPhase -and $nightPhase.Phase -eq 'closed' -and $running.Count) { Restore-RunningToQueue }
    if (((Get-Date) - $script:lastNight).TotalSeconds -lt 5) { return }
    $script:lastNight = Get-Date
    Update-Night
    Update-Briefs
    Update-Report
    if (((Get-Date) - $script:lastReportPrune).TotalMinutes -ge 60) { $script:lastReportPrune = Get-Date; Remove-OldNightFiles $Root ([int]$script:nightCfg.keepReportDays) }
}

if ($isMain) {
    $nightState = Read-NightState
    Update-Night
    # 再起動前に走っていたブリーフを引き継ぐ(プロセスが生きていれば追跡。死んでいれば失敗として片づける)
    foreach ($sub in 'pending', 'running', 'done', 'failed', 'logs') { New-Item -ItemType Directory -Force -Path (Join-Path $briefDir $sub) | Out-Null }
    foreach ($mf in (Get-ChildItem -LiteralPath (Join-Path $briefDir 'running') -Filter '*.json' -ErrorAction SilentlyContinue)) {
        $name = $mf.BaseName; $m = Read-Json $mf.FullName
        $proc = $null; if ($m -and $m.pid) { $proc = Get-Process -Id ([int]$m.pid) -ErrorAction SilentlyContinue }
        if ($proc) { $briefs[$name] = @{ proc = $proc; started = [string]$m.started; pool = [string]$m.pool; poolPath = [string]$m.poolPath; branch = [string]$m.branch; startSha = [string]$m.startSha; killed = '' }; $poolHold[[string]$m.pool] = $name }
        else { Move-Brief $name 'failed' 'running' "## 結果`r`n- 状態: 失敗(ランナーが落ちている間に終わった。終了コード不明)"; Remove-Item -LiteralPath $mf.FullName -Force -ErrorAction SilentlyContinue }
    }
}

# 終わったと確かめたジョブの名前。done は待ちに戻らないので、毎秒 state.json を読み直さない（1,151 件で CPU 1 コアの約 6 割を使い続け、ファンが鳴り続けた。2026-12-26）
$doneJobs = @{}
try {
while ($true) {
    if (((Get-Date) - $lastPrune).TotalMinutes -ge 60) { $lastPrune = Get-Date; Remove-OldJobs; $doneJobs = @{} }
    try { [IO.File]::WriteAllText((Join-Path $Root 'heartbeat.txt'), (Get-Date).ToUniversalTime().ToString('o'), $utf8) } catch { }
    if (((Get-Date) - $lastBusyCheck).TotalSeconds -ge 5) { $lastBusyCheck = Get-Date; Update-Busy }
    if ($isMain) { try { Invoke-NightTick } catch { Write-Text (Join-Path $Root 'night-error.txt') ((Get-Date).ToString('s') + ' ' + $_.Exception.Message + "`n" + $_.ScriptStackTrace) } }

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
        if ($doneJobs.ContainsKey($d.Name) -or $running.ContainsKey($d.Name)) { continue }
        if (-not (Test-Path -LiteralPath (Join-Path $d.FullName 'job.json'))) { continue }
        $st = Read-Json (Join-Path $d.FullName 'state.json')
        if ($st -and $st.state -eq 'done') { $doneJobs[$d.Name] = $true }
        if ($st -and $st.state -ne 'queued') { continue }
        $queued += $d
    }
    # 貸し出し中(LENT)・人が使っている間は、待ちのジョブを取らない(待ち行列に残す)
    if ($isMain) {
        Remove-CancelledQueued $queued
        if ($busy.Busy -or $nightPhase.Phase -ne 'open') { $queued = @() } else { $queued = @(Sort-NightQueue $queued) }
    } elseif ((Test-Path -LiteralPath $lentFile) -or $busy.Busy) { $queued = @() }
    $blockedPools = @{}
    foreach ($d in $queued) {
        $job = Read-Json (Join-Path $d.FullName 'job.json')
        if (-not $job) { continue }
        if (Test-Path -LiteralPath (Join-Path $d.FullName 'cancel')) {
            Set-State $d.FullName @{ state = 'done'; started = (Now); finished = (Now); exit = -1; note = '開始前にキャンセルした' }
            continue
        }
        $gpuBusy = @($running.Values | Where-Object { $_.gpu }).Count -gt 0
        if ([bool]$job.gpu -and $gpuBusy) { if ($isMain) { $blockedPools[[string]$job.pool] = $true }; continue }
        if ($isMain) {
            $verdict = Test-NightCanStart $d $job $blockedPools
            if ($verdict -ne 'go') { if ($verdict -eq 'wait') { $blockedPools[[string]$job.pool] = $true }; continue }
        }
        try {
            $proc = Start-Job-Process $d.FullName $job
            $started = Now
            Set-State $d.FullName @{ state = 'running'; started = $started; pid = $proc.Id }
            $running[$d.Name] = @{ proc = $proc; dir = $d.FullName; gpu = [bool]$job.gpu; pool = [string]$job.pool; adopted = $false; started = $started; frozen = @{} }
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
