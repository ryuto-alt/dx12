<#
  サブPC(ssh subpc)でビルド・テスト・実機の確認を回す、このPCからの 1 本の入口。docs/AGENT_HARNESS.md。

    pwsh tools/subpc/sp.ps1 sync   -Pool pool-3                       今の worktree のブランチを bundle→scp→pool へ(未コミットがあれば止める)
    pwsh tools/subpc/sp.ps1 build  -Pool pool-3 [-Target A,B] [-Tests] ビルドをジョブとして開始し、job id を返す
    pwsh tools/subpc/sp.ps1 test   -Pool pool-3 [-Changed | -Target 名前 | -All] [-Gpu]   ctest.ps1 をジョブとして
    pwsh tools/subpc/sp.ps1 run    -Pool pool-3 -- node tools\bench\foo.mjs   任意のコマンドを対話セッションのジョブで
    pwsh tools/subpc/sp.ps1 golden -Pool pool-3 [追加の引数]            3D ゴールデン(golden.mjs --no-ui)
    pwsh tools/subpc/sp.ps1 e2e    -Pool pool-3 tools\bench\x_e2e.mjs   node でスクリプトを実行
    pwsh tools/subpc/sp.ps1 wait   [<job>]                            最大 170 秒待って進捗か結果。終了コード 0=成功 1=失敗 3=まだ(sleep せず呼び直す)
    pwsh tools/subpc/sp.ps1 log    [<job>] [-Lines 60 | -Lines all]
    pwsh tools/subpc/sp.ps1 cancel [<job>]
    pwsh tools/subpc/sp.ps1 jobs / pool-status
    pwsh tools/subpc/sp.ps1 pool-reset -Pool pool-3 [-Ref origin/master]   その版へ checkout して -Tests でビルドし温める(ジョブ)
    pwsh tools/subpc/sp.ps1 pool-add -Pool pool-4                      プールを足す(worktree_pool.ps1 の Init)
    pwsh tools/subpc/sp.ps1 runner-install                             常駐ランナーを入れる(1 回だけ)
    pwsh tools/subpc/sp.ps1 lend-on / lend-off / lend-status           サブPCの貸し出し(人が使う間はビルドしない)。LENT がある間、上のジョブ系は全部 終了コード 75 で断る
    pwsh tools/subpc/sp.ps1 deploy-scripts                             サブPCへスクリプトを配るだけ(ジョブも起動もしない)

  ★終了コード 75 = サブPCが使えない(貸し出し中 / 人が使用中で待ちの上限 -MaxWait 分(既定 30)を超えた)。このPCでビルドしない。作業を止めて報告する。

  ★レーンは pool を使い回す。pool の build/・ccache は絶対に消さない(消すと次がフルビルド 15〜28 分)。撮った証跡は報告に数字を書いたら消す。
  job id を省略した wait / log / cancel は、このPCで最後に作ったジョブを指す。
  ジョブはサブPCの常駐ランナー(対話セッション。ssh が切れても続く)が流す。ランナーが落ちていれば自動で起動し直す。
  スクリプトを更新したら次の呼び出しで自動的にサブPCへ配り直す。
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)][string]$Cmd = '',
    [string]$Pool = '',
    [string[]]$Target = @(),
    [switch]$Tests,
    [switch]$Changed,
    [switch]$All,
    [switch]$Gpu,
    [string]$Lines = '',
    [string]$Ref = 'origin/master',
    [string]$Job = '',
    [int]$MaxWait = 30,   # wait: 「サブPC使用中」で待ち行列のまま、この分数を超えたら「使用中のためビルドできません」(終了コード 75)
    [string]$Line = '',   # run: 実行するコマンド行 / golden・e2e: 追加の引数(--foo 付きの引数は pwsh が食うのでここに 1 本の文字列で渡す)
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Rest
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$here = $PSScriptRoot
$repo = (git -C $here rev-parse --show-toplevel).Trim()
$remoteRoot = 'C:\Users\ryuto\.uno-runner'
$lastJobFile = Join-Path $env:TEMP 'sp-last-job.txt'
$sshOpts = @('-q', '-o', 'ConnectTimeout=10', '-o', 'ServerAliveInterval=15', '-o', 'BatchMode=yes')

$Rest = @($Rest | Where-Object { $_ -and $_ -ne '--' })
if ($Cmd -in @('wait', 'log', 'cancel') -and -not $Job -and $Rest.Count) { $Job = $Rest[0]; $Rest = @($Rest | Select-Object -Skip 1) }

function Get-Version {
    (Get-FileHash -LiteralPath (Join-Path $here 'runner.ps1') -Algorithm SHA1).Hash + (Get-FileHash -LiteralPath (Join-Path $here 'sub.ps1') -Algorithm SHA1).Hash + (Get-FileHash -LiteralPath (Join-Path $here 'busy.ps1') -Algorithm SHA1).Hash
}
$lentMsg = 'サブPCは貸し出し中です(sp.ps1 lend-off で戻す)'
# サブPCに LENT(貸し出し中の印)があるか。ssh が繋がらなければ $false(後続の通常のエラー処理に任せる)
function Test-Lent {
    $o = & ssh @sshOpts subpc "if exist $remoteRoot\LENT (echo LENT) else (echo FREE)" 2>&1
    return (($o | Out-String) -match 'LENT')
}
function Assert-NotLent { if (Test-Lent) { Write-Host $lentMsg; exit 75 } }
function Deploy-Scripts {
    & ssh @sshOpts subpc "if not exist $remoteRoot\jobs mkdir $remoteRoot\jobs" 2>&1 | Out-Null
    foreach ($f in 'runner.ps1', 'sub.ps1', 'busy.ps1') {
        & scp -q -o ConnectTimeout=10 (Join-Path $here $f) "subpc:C:/Users/ryuto/.uno-runner/$f"
        if ($LASTEXITCODE -ne 0) { throw "scp $f に失敗" }
    }
}

# サブPCの sub.ps1 を呼ぶ。出力はそのまま流し、終了コードを返す。ssh が繋がらなければ 3 回まで試す。
function Invoke-Sub([string]$subArgs, [switch]$Quiet, [ref]$Captured) {
    $ver = Get-Version
    $remote = "powershell -NoProfile -ExecutionPolicy Bypass -File $remoteRoot\sub.ps1 -Ver $ver $subArgs"
    for ($try = 1; $try -le 3; $try++) {
        $out = & ssh @sshOpts subpc $remote 2>&1
        $code = $LASTEXITCODE
        if ($code -eq 255) { if ($try -lt 3) { Start-Sleep -Seconds 2; continue } else { Write-Host 'ssh subpc に 3 回続けて繋がらない。サブPCが持ち出されている可能性。ここまでをコミット・push して報告する'; return 255 } }
        if ($code -eq 90) {
            Deploy-Scripts
            if ($subArgs -notmatch '^install-task') { [void](& ssh @sshOpts subpc "powershell -NoProfile -ExecutionPolicy Bypass -File $remoteRoot\sub.ps1 restart-runner" 2>&1) }
            $out = & ssh @sshOpts subpc $remote 2>&1
            $code = $LASTEXITCODE
        }
        break
    }
    if ($Captured) { $Captured.Value = @($out) }
    if (-not $Quiet) { $out | ForEach-Object { Write-Host $_ } }
    return $code
}

function Resolve-Pool {
    if (-not $Pool) { throw '-Pool が要る(例: -Pool pool-3)' }
    if ($Pool -match '^\d+$') { return "pool-$Pool" }
    return $Pool
}
function ConvertTo-B64([object]$o) { [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes(($o | ConvertTo-Json -Compress -Depth 5))) }

$baseEnv = [ordered]@{
    DX12_BUILD_SLOTS       = '3'
    DX12_BUILD_MIN_FREE_GB = '4'
    CCACHE_DIR             = 'C:\Users\ryuto\.cache\uno-ccache'
    DX12_SLOTS_DISABLE     = ''
}
$baseEnv.Remove('DX12_SLOTS_DISABLE')

function Submit-Job([string]$kind, [string]$line, [bool]$gpu, [string]$wd = '') {
    $p = Resolve-Pool
    $j = [ordered]@{ kind = $kind; pool = $p; cmd = $line; gpu = $gpu; env = $baseEnv }
    if ($wd) { $j.wd = $wd }
    $cap = [ref]$null
    $code = Invoke-Sub ("submit " + (ConvertTo-B64 $j)) -Quiet -Captured $cap
    $m = $cap.Value | Where-Object { $_ -match '^JOB ' } | Select-Object -First 1
    if ($code -eq 75) { $cap.Value | ForEach-Object { Write-Host $_ }; exit 75 }
    if ($code -ne 0 -or -not $m) { $cap.Value | ForEach-Object { Write-Host $_ }; throw "ジョブを出せなかった(終了コード $code)" }
    $id = ([string]$m).Substring(4).Trim()
    $cap.Value | Where-Object { $_ -match '^BUSY ' } | ForEach-Object { Write-Host (([string]$_).Substring(5)) }
    Set-Content -LiteralPath $lastJobFile -Value $id -Encoding ascii
    Write-Host "job: $id   (pwsh tools/subpc/sp.ps1 wait $id)"
    return $id
}
function Get-JobId { if ($Job) { return $Job }; if (Test-Path $lastJobFile) { return (Get-Content $lastJobFile -Raw).Trim() }; throw 'job id が要る' }

# pwsh を -Command で呼ぶ(-File だと string[] の引数がカンマ連結の 1 本になるため)
function Ps-Line([string]$script) { return "{PWSH} -NoProfile -ExecutionPolicy Bypass -Command `"$script; exit `$LASTEXITCODE`"" }

function Sync-Pool([string]$sha, [string]$branch) {
    $p = Resolve-Pool
    $c = Invoke-Sub "sync $p $sha $branch none" -Quiet -Captured ($cap = [ref]$null)
    if ($c -eq 4) {
        git -C $repo update-ref refs/uno/sync $sha
        $bundleName = "sync-$([guid]::NewGuid().ToString('N').Substring(0,8)).bundle"
        $local = Join-Path $env:TEMP $bundleName
        try {
            foreach ($mode in 'thin', 'full') {
                Remove-Item -LiteralPath $local -Force -ErrorAction SilentlyContinue
                $made = $false
                if ($mode -eq 'thin') {
                    $base = (git -C $repo merge-base $sha origin/master 2>$null)
                    if ($base -and $base.Trim() -ne $sha) { git -C $repo bundle create $local refs/uno/sync "^$($base.Trim())" 2>&1 | Out-Null; $made = ($LASTEXITCODE -eq 0) }
                }
                if (-not $made) { git -C $repo bundle create $local refs/uno/sync 2>&1 | Out-Null; if ($LASTEXITCODE -ne 0) { throw 'bundle の作成に失敗' } }
                & scp -q -o ConnectTimeout=10 $local "subpc:C:/Users/ryuto/.uno-runner/$bundleName"
                if ($LASTEXITCODE -ne 0) { throw 'bundle の scp に失敗' }
                $c = Invoke-Sub "sync $p $sha $branch $remoteRoot\$bundleName" -Quiet -Captured ($cap = [ref]$null)
                if ($c -ne 4) { break }
            }
        } finally {
            Remove-Item -LiteralPath $local -Force -ErrorAction SilentlyContinue
            git -C $repo update-ref -d refs/uno/sync 2>$null
            & ssh @sshOpts subpc "del /q $remoteRoot\$bundleName 2>nul" 2>&1 | Out-Null
        }
    }
    $cap.Value | ForEach-Object { Write-Host $_ }
    if ($c -ne 0) { throw "sync に失敗(終了コード $c)" }
}

function Lend-Remote([string]$ps) {
    # サブPCの LENT とタスク UnoRunner を直接操作する(sub.ps1 を通さない=スクリプト版の食い違いに左右されない)。引用符の事故を避け -EncodedCommand で渡す
    $enc = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes("`$ProgressPreference='SilentlyContinue'; [Console]::OutputEncoding=[Text.Encoding]::UTF8; $ps"))
    $o = & ssh @sshOpts subpc "powershell -NoProfile -ExecutionPolicy Bypass -EncodedCommand $enc" 2>&1
    $script:lendCode = $LASTEXITCODE
    return ($o | Out-String)
}
$lendQuery = @'
$t = Get-ScheduledTask -TaskName UnoRunner -ErrorAction SilentlyContinue; if ($t) { Write-Output ('UnoRunner: ' + $t.State) } else { Write-Output 'UnoRunner: none' }
'@

# ジョブ・ランナーに触る系は、貸し出し中(LENT)なら ssh の先へ何も送らずに断る
if ($Cmd -notin @('', 'lend-on', 'lend-off', 'lend-status', 'deploy-scripts')) { Assert-NotLent }

$sw = [Diagnostics.Stopwatch]::StartNew()
switch ($Cmd) {
    'lend-on' {
        $ps = @"
New-Item -ItemType Directory -Force -Path '$remoteRoot' | Out-Null
Set-Content -LiteralPath '$remoteRoot\LENT' -Value (Get-Date -Format s) -Encoding ascii
Stop-ScheduledTask -TaskName UnoRunner -ErrorAction SilentlyContinue
Disable-ScheduledTask -TaskName UnoRunner -ErrorAction SilentlyContinue | Out-Null
Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object { `$_.CommandLine -match 'runner\.ps1' } | ForEach-Object { Stop-Process -Id `$_.ProcessId -Force -ErrorAction SilentlyContinue }
$lendQuery
"@
        Write-Host ((Lend-Remote $ps).Trim())
        Write-Host '貸し出し中にした(LENT を置き、UnoRunner を停止・無効化)'
        exit 0
    }
    'lend-off' {
        $ps = @"
Remove-Item -LiteralPath '$remoteRoot\LENT' -Force -ErrorAction SilentlyContinue
Enable-ScheduledTask -TaskName UnoRunner -ErrorAction SilentlyContinue | Out-Null
Start-ScheduledTask -TaskName UnoRunner -ErrorAction SilentlyContinue
$lendQuery
"@
        Write-Host ((Lend-Remote $ps).Trim())
        Write-Host '貸し出しを終えた(LENT を消し、UnoRunner を有効化・起動)'
        exit 0
    }
    'lend-status' {
        $ps = "if (Test-Path -LiteralPath '$remoteRoot\LENT') { Write-Output 'LENT' } else { Write-Output 'FREE' }`n$lendQuery"
        $txt = Lend-Remote $ps
        if ($script:lendCode -eq 255) { Write-Host 'ssh subpc に繋がらない'; exit 255 }
        $lent = $txt -match '(?m)^LENT'
        $disabled = $txt -match 'UnoRunner: Disabled'
        Write-Host ($(if ($lent) { '貸し出し中' } else { '貸し出しなし' }) + ' / ' + $(if ($disabled) { 'ランナー無効' } elseif ($txt -match 'UnoRunner: (\w+)') { 'ランナー ' + $Matches[1] } else { 'ランナー不明' }))
        exit 0
    }
    'deploy-scripts' { Deploy-Scripts; Write-Host 'サブPCへスクリプトを配った(ジョブ・起動はしていない)'; exit 0 }
    'sync' {
        $dirty = @(git -C $repo status --porcelain)
        if ($dirty.Count) { Write-Host "未コミットの変更が $($dirty.Count) 件ある。コミットしてから sync する"; $dirty | Select-Object -First 5 | ForEach-Object { Write-Host "  $_" }; exit 2 }
        $branch = (git -C $repo rev-parse --abbrev-ref HEAD).Trim()
        if ($branch -eq 'HEAD') { throw 'detached HEAD。ブランチ上で実行する' }
        Sync-Pool (git -C $repo rev-parse HEAD).Trim() $branch
    }
    'build' {
        $l = ' -Jobs 4'
        if ($Target.Count) { $l += " -Target " + (($Target | ForEach-Object { $_ -split ',' } | Where-Object { $_ }) -join ',') }
        if ($Tests) { $l += ' -Tests' }
        [void](Submit-Job 'build' (Ps-Line "& 'tools\build.ps1'$l") $false)
    }
    'test' {
        $l = ''
        if ($All) { $l += ' -All' }
        elseif ($Target.Count) { $l += " -R '" + (($Target | ForEach-Object { $_ -split ',' } | Where-Object { $_ }) -join '|') + "'" }
        else { $l += ' -Changed' }
        if ($Gpu) { $l += ' -Gpu' }
        [void](Submit-Job 'test' (Ps-Line "& 'tools\ctest.ps1'$l") $true)
    }
    'run' {
        $cl = if ($Line) { $Line } else { $Rest -join ' ' }
        if (-not $cl) { throw "run -Pool p -Line 'コマンド 引数...' の形で書く" }
        [void](Submit-Job 'run' $cl $true)
    }
    'golden' {
        $extra = if ($Line) { " $Line" } elseif ($Rest.Count) { ' ' + ($Rest -join ' ') } else { ' --no-ui' }
        [void](Submit-Job 'golden' ("node tools\bench\golden.mjs$extra") $true)
    }
    'e2e' {
        if (-not $Rest.Count) { throw "e2e -Pool p <script.mjs> [-Line '追加の引数']" }
        [void](Submit-Job 'e2e' ("node " + ($Rest -join ' ') + $(if ($Line) { " $Line" } else { '' })) $true)
    }
    'wait' {
        $id = Get-JobId
        $code = Invoke-Sub "wait $id 170 $MaxWait"
        exit $code
    }
    'log' {
        $id = Get-JobId
        $n = if ($Lines) { $Lines } else { '60' }
        exit (Invoke-Sub "log $id $n")
    }
    'cancel' { exit (Invoke-Sub "cancel $(Get-JobId)") }
    'jobs' { exit (Invoke-Sub 'list') }
    'pool-status' { exit (Invoke-Sub 'pool-status') }
    'runner-install' {
        Deploy-Scripts
        $c = Invoke-Sub 'install-task'
        exit $c
    }
    'pool-add' {
        $p = Resolve-Pool
        $n = [int]($p -replace '\D', '')
        # Init は npm を入れない(-NoNpm)ので、golden.mjs / lookdev の pngjs 用に tools\mcp-server の npm ci もここで行う
        $line = (Ps-Line "& 'tools\worktree_pool.ps1' -Action Init -Count $n") + " & cd /d C:\Users\ryuto\dx12-wt\$p\tools\mcp-server & call npm ci --no-audit --no-fund"
        [void](Submit-Job 'pool-add' $line $false 'C:\Users\ryuto\dx12-wt\pool-1')
    }
    'pool-reset' {
        git -C $repo fetch origin 2>&1 | Out-Null
        $sha = (git -C $repo rev-parse "$Ref^{commit}").Trim()
        $p = Resolve-Pool
        Sync-Pool $sha ("pool/" + ($p -replace '\D', ''))
        [void](Submit-Job 'build' (Ps-Line "& 'tools\build.ps1' -Jobs 4 -Tests") $false)
    }
    default {
        Get-Content -LiteralPath $PSCommandPath -TotalCount 24 | ForEach-Object { Write-Host $_ }
        exit 2
    }
}
Write-Host ("({0:N1} 秒)" -f $sw.Elapsed.TotalSeconds)
