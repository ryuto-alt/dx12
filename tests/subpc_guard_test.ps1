<#
  サブPC「使用中・貸し出し中はビルドしない」守りの単体テスト。サブPCへは一切繋がない(ssh はモック、sub.ps1 は一時フォルダで動かす)。
    pwsh tests/subpc_guard_test.ps1
#>
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$repo = (git -C $PSScriptRoot rev-parse --show-toplevel).Trim()
$subpc = Join-Path $repo 'tools\subpc'
$pwshExe = (Get-Process -Id $PID).Path
$fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = '') {
    if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name  $detail"; $script:fail++ }
}
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('subpc-guard-test-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

try {
    # ---- 1. 判定の関数(このPCで実際に値を出す) ----
    . (Join-Path $subpc 'busy.ps1')
    $cfg = Get-BusyConfig $tmp
    Check 'config 既定' ($cfg.idleMinutes -eq 10 -and $cfg.maxWaitMinutes -eq 30)
    Set-Content -LiteralPath (Join-Path $tmp 'busy.json') -Value '{"idleMinutes": 3}' -Encoding UTF8
    Check 'config 上書き' ((Get-BusyConfig $tmp).idleMinutes -eq 3)
    Remove-Item -LiteralPath (Join-Path $tmp 'busy.json') -Force
    $idle = Get-IdleSeconds
    Write-Host "  idleSec=$idle"
    Check '入力からの経過が数値' ($idle -is [double] -and $idle -ge -1)
    $fs = Get-FullscreenApp
    Write-Host "  fullscreenApp=$(if ($fs) { $fs } else { '(なし)' })"
    $ou = @(Get-OtherLogonUsers)
    Write-Host "  otherUsers=[$($ou -join ',')]"
    $st = Get-BusyState $cfg
    Write-Host "  busy=$($st.Busy) reason=$($st.Reason)"
    Check 'Get-BusyState が値を返す' ($null -ne $st -and $st.Busy -is [bool])
    $big = [pscustomobject]@{ idleMinutes = 100000.0; fullscreen = $false; otherUsers = $false; maxWaitMinutes = 30 }
    if ($idle -ge 0) { Check 'しきい値が大きければ使用中' ((Get-BusyState $big).Busy) }
    $zero = [pscustomobject]@{ idleMinutes = 0.0; fullscreen = $false; otherUsers = $false; maxWaitMinutes = 30 }
    Check 'しきい値 0・他判定オフなら空き' (-not (Get-BusyState $zero).Busy)

    # 一時停止・再開(子プロセスの node ではなく pwsh 自身の子 ping を使う代わりに、対象外の名前は止めないことだけ確認)
    Check 'freeze 対象名' ((Test-FreezeName 'ninja.exe') -and (Test-FreezeName 'cl') -and (Test-FreezeName 'DX12Engine.exe') -and -not (Test-FreezeName 'cmd.exe'))

    # ---- 2. sp.ps1 の分岐(ssh をモック) ----
    $mock = Join-Path $tmp 'mock'; New-Item -ItemType Directory -Force -Path $mock | Out-Null
    $log = Join-Path $tmp 'ssh.log'
    # PowerShell は PATH 上の ssh.ps1 を ssh.exe より先に拾う(先頭に置くため)
    Set-Content -LiteralPath (Join-Path $mock 'ssh.ps1') -Encoding UTF8 -Value @'
$line = ($args -join ' ')
Add-Content -LiteralPath $env:MOCK_LOG -Value $line
if ($line -match 'if exist .*LENT') { if ($env:MOCK_LENT -eq '1') { 'LENT' } else { 'FREE' }; $global:LASTEXITCODE = 0; return }
if ($line -match ' submit ') { 'JOB mock-job-1'; if ($env:MOCK_BUSY -eq '1') { 'BUSY サブPC使用中のため待機中: 最後の入力から 12 秒(しきい値 10 分)' }; $global:LASTEXITCODE = 0; return }
if ($line -match ' wait ') { if ($env:MOCK_BUSY -eq '1') { '使用中のためビルドできません(モック)'; $global:LASTEXITCODE = 75 } else { 'DONE mock exit=0'; $global:LASTEXITCODE = 0 }; return }
$global:LASTEXITCODE = 0
'@
    function Run-Sp([hashtable]$envs, [string[]]$spArgs) {
        $old = @{}
        $envs['MOCK_LOG'] = $log; $envs['TEMP'] = $tmp
        $envs['PATH'] = $mock + ';' + $env:PATH
        foreach ($k in $envs.Keys) { $old[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $envs[$k]) }
        try {
            Remove-Item -LiteralPath $log -Force -ErrorAction SilentlyContinue
            $out = & $pwshExe -NoProfile -File (Join-Path $subpc 'sp.ps1') @spArgs 2>&1 | Out-String
            return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $out; Calls = @(if (Test-Path $log) { Get-Content $log }) }
        } finally { foreach ($k in $old.Keys) { [Environment]::SetEnvironmentVariable($k, $old[$k]) } }
    }

    # LENT あり: 全部 75、ssh は LENT 確認の 1 回だけ(ジョブも sync も送らない)
    foreach ($c in @(@('build', '-Pool', 'pool-1'), @('test', '-Pool', 'pool-1'), @('sync', '-Pool', 'pool-1'), @('pool-reset', '-Pool', 'pool-1'), @('pool-add', '-Pool', 'pool-4'), @('golden', '-Pool', 'pool-1'), @('wait'))) {
        $r = Run-Sp @{ MOCK_LENT = '1'; MOCK_BUSY = '0' } $c
        Check "LENT: $($c[0]) -> 75" ($r.Code -eq 75 -and $r.Out -match '貸し出し中' -and $r.Calls.Count -eq 1) "code=$($r.Code) calls=$($r.Calls.Count) out=$($r.Out)"
    }
    # 空き: build がジョブを出して 0
    $r = Run-Sp @{ MOCK_LENT = '0'; MOCK_BUSY = '0' } @('build', '-Pool', 'pool-1')
    Check '空き: build -> job を出す' ($r.Code -eq 0 -and $r.Out -match 'job: mock-job-1' -and $r.Out -notmatch '待機中') "code=$($r.Code) out=$($r.Out)"
    # 使用中: 待機中の表示、wait は 75
    $r = Run-Sp @{ MOCK_LENT = '0'; MOCK_BUSY = '1' } @('build', '-Pool', 'pool-1')
    Check '使用中: build -> 待機中を表示' ($r.Code -eq 0 -and $r.Out -match 'サブPC使用中のため待機中') "code=$($r.Code) out=$($r.Out)"
    $r = Run-Sp @{ MOCK_LENT = '0'; MOCK_BUSY = '1' } @('wait', 'mock-job-1', '-MaxWait', '5')
    Check '使用中: wait -> 75' ($r.Code -eq 75 -and $r.Out -match '使用中のためビルドできません') "code=$($r.Code) out=$($r.Out)"
    Check 'wait に -MaxWait が渡る' (($r.Calls -join "`n") -match 'wait mock-job-1 170 5')

    # ---- 3. sub.ps1(サブPC側)を一時フォルダで動かす ----
    $home2 = Join-Path $tmp 'home'; $root = Join-Path $home2 '.uno-runner'
    New-Item -ItemType Directory -Force -Path (Join-Path $root 'jobs\j1') | Out-Null
    Set-Content -LiteralPath (Join-Path $root 'jobs\j1\state.json') -Value '{"state":"queued"}' -Encoding UTF8
    Set-Content -LiteralPath (Join-Path $root 'jobs\j1\job.json') -Value '{"id":"j1"}' -Encoding UTF8
    function Write-Fresh {
        Set-Content -LiteralPath (Join-Path $root 'heartbeat.txt') -Value (Get-Date).ToUniversalTime().ToString('o') -Encoding ascii
        $bs = @{ at = (Get-Date).ToUniversalTime().ToString('o'); busy = $true; reason = 'テスト'; lent = $false; idleSec = 5 } | ConvertTo-Json -Compress
        Set-Content -LiteralPath (Join-Path $root 'busy-status.json') -Value $bs -Encoding UTF8
    }
    function Run-Sub([string[]]$subArgs) {
        $old = $env:USERPROFILE; $env:USERPROFILE = $home2
        try { $o = & $pwshExe -NoProfile -File (Join-Path $subpc 'sub.ps1') @subArgs 2>&1 | Out-String; return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $o } }
        finally { $env:USERPROFILE = $old }
    }
    Write-Fresh
    (Get-Item (Join-Path $root 'jobs\j1\job.json')).CreationTime = (Get-Date).AddMinutes(-40)
    $r = Run-Sub @('wait', 'j1', '1', '30')
    Check 'sub wait: 使用中で 40 分待ち(上限 30) -> 75 + 取り下げ' ($r.Code -eq 75 -and (Test-Path (Join-Path $root 'jobs\j1\cancel'))) "code=$($r.Code) out=$($r.Out)"
    Remove-Item -LiteralPath (Join-Path $root 'jobs\j1\cancel') -Force
    (Get-Item (Join-Path $root 'jobs\j1\job.json')).CreationTime = (Get-Date).AddMinutes(-2)
    Write-Fresh
    $r = Run-Sub @('wait', 'j1', '1', '30')
    Check 'sub wait: 使用中で 2 分待ち -> 3(まだ)+ 待機中表示' ($r.Code -eq 3 -and $r.Out -match 'サブPC使用中のため待機中') "code=$($r.Code) out=$($r.Out)"
    Set-Content -LiteralPath (Join-Path $root 'LENT') -Value 'x' -Encoding ascii
    Write-Fresh
    $r = Run-Sub @('wait', 'j1', '1', '30')
    Check 'sub wait: LENT -> 75' ($r.Code -eq 75) "code=$($r.Code) out=$($r.Out)"
    foreach ($a in 'submit', 'sync', 'ensure', 'restart-runner', 'install-task') {
        $r = Run-Sub @($a, 'x')
        Check "sub $a : LENT -> 75" ($r.Code -eq 75) "code=$($r.Code) out=$($r.Out)"
    }
    $r = Run-Sub @('list')
    Check 'sub list: LENT でも読み取りは通る' ($r.Code -eq 0)
} finally {
    if ($tmp -and $tmp.StartsWith([IO.Path]::GetTempPath()) -and $tmp -match 'subpc-guard-test-') { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
}
if ($fail) { Write-Host "$fail 件失敗"; exit 1 }
Write-Host 'すべて成功'
