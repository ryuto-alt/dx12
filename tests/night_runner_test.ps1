<#
  メインPCの夜間ランナー(tools/subpc/night.ps1 / sub.ps1 -Host main / runner.ps1 -Mode main)のテスト。
    pwsh tests/night_runner_test.ps1                 # 単体(一時フォルダだけ。C++ のビルド・エンジン起動・サブPCへの接続は無い)
    pwsh tests/night_runner_test.ps1 -Integration    # + 一時フォルダの常駐ランナーを実際に動かす(軽い cmd / node のジョブ。pool-1 / pool-2 が要る)
                                                       -Brief を付けると、何もしない夜間ブリーフを claude -p で 1 回処理する
#>
param([switch]$Integration, [switch]$Brief)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$repo = (git -C $PSScriptRoot rev-parse --show-toplevel).Trim()
$subpc = Join-Path $repo 'tools\subpc'
$pwshExe = (Get-Process -Id $PID).Path
$fail = 0
function Check([string]$name, [bool]$ok, [string]$detail = '') {
    if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name  $detail"; $script:fail++ }
}
function Write-Utf8([string]$p, [string]$t) { $d = Split-Path -Parent $p; if ($d) { New-Item -ItemType Directory -Force -Path $d | Out-Null }; [IO.File]::WriteAllText($p, $t, (New-Object System.Text.UTF8Encoding($false))) }
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('night-runner-test-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
$env:UNO_NIGHT_NO_TOAST = '1'
$runnerProc = $null

try {
    . (Join-Path $subpc 'night.ps1')

    # ---- 1. 時間帯 ----
    $cfg = Get-NightConfig $tmp
    Check 'config 既定' ($cfg.window.start -eq '02:00' -and $cfg.window.end -eq '08:00' -and $cfg.window.graceEnd -eq '08:30' -and $cfg.briefs.maxParallel -eq 2 -and $cfg.briefs.maxMinutes -eq 90 -and $cfg.routine.golden)
    $d0 = [DateTime]'2026-12-17'
    function Ph([string]$hm, [DateTime]$day = $d0) { Get-NightPhase $cfg $tmp ($day + [TimeSpan]::Parse($hm)) }
    Check '01:59 closed・次は 02:00' ((Ph '01:59').Phase -eq 'closed' -and (Ph '01:59').NextStart -eq ($d0.AddHours(2)))
    Check '02:00 open' ((Ph '02:00').Phase -eq 'open')
    Check '07:59 open' ((Ph '07:59').Phase -eq 'open')
    Check '08:00 grace' ((Ph '08:00').Phase -eq 'grace')
    Check '08:29 grace' ((Ph '08:29').Phase -eq 'grace')
    Check '08:30 closed' ((Ph '08:30').Phase -eq 'closed')
    Check '23:00 closed・次は明日 02:00' ((Ph '23:00').Phase -eq 'closed' -and (Ph '23:00').NextStart -eq $d0.AddDays(1).AddHours(2))
    Check '窓のキーは開始日' ((Ph '05:00').Key -eq '2026-12-17')
    Check '夜間待ちの文言(当日)' ((Get-NightWaitMessage (Ph '01:00') ($d0.AddHours(1))) -eq '夜間待ち(次は 02:00 開始)')
    Check '夜間待ちの文言(翌日は日付つき)' ((Get-NightWaitMessage (Ph '23:00') ($d0.AddHours(23))) -match '夜間待ち\(次は 12/18 02:00 開始\)')
    # 日をまたぐ窓
    $cfgX = Get-NightConfig $tmp; $cfgX.window.start = '23:00'; $cfgX.window.end = '03:00'; $cfgX.window.graceEnd = '03:30'
    Check '日をまたぐ窓(翌 01:00 は open でキーは前日)' ((Get-NightPhase $cfgX $tmp ($d0.AddHours(25))).Phase -eq 'open' -and (Get-NightPhase $cfgX $tmp ($d0.AddHours(25))).Key -eq '2026-12-17')
    # 上書き(環境変数・ファイル)
    $env:UNO_NIGHT_WINDOW = '2026-12-17T10:00:00,2026-12-17T10:10:00,2026-12-17T10:40:00'
    Check '上書き(env) 10:05 open' ((Ph '10:05').Phase -eq 'open' -and (Ph '10:05').Overridden)
    Check '上書き(env) 10:20 grace(猶予 10:40)' ((Ph '10:20').Phase -eq 'grace')
    Check '上書き(env) 10:41 closed' ((Ph '10:41').Phase -eq 'closed')
    Check '上書き(env) 09:00 closed・次は 10:00' ((Ph '09:00').Phase -eq 'closed' -and (Ph '09:00').NextStart -eq $d0.AddHours(10))
    $env:UNO_NIGHT_WINDOW = ''
    Remove-Item Env:\UNO_NIGHT_WINDOW
    Write-Utf8 (Join-Path $tmp 'night-override.json') '{"start":"2026-12-17T10:00:00","end":"2026-12-17T10:10:00"}'
    Check '上書き(file) 猶予は設定どおり 30 分' ((Ph '10:35').Phase -eq 'grace' -and (Ph '10:41').Phase -eq 'closed')
    Remove-Item -LiteralPath (Join-Path $tmp 'night-override.json') -Force
    Check '時刻文字列(Z なし)はローカル時刻のまま・Z 付きは変換' ((ConvertTo-LocalTime '2026-12-17T10:00:00') -eq [DateTime]'2026-12-17T10:00:00' -and (ConvertTo-LocalTime '2026-12-17T10:00:00Z') -eq ([DateTime]'2026-12-17T10:00:00Z').ToLocalTime())

    # ---- 2. ビルド時間(.ninja_log) ----
    $nl = Join-Path $tmp 'ninja_log'
    $rows = @('# ninja log v5', "0`t1000`t1`ta.obj`th1", "0`t5000`t1`tb.obj`th2", "100`t9100`t1`tc.obj`th3", "0`t2000`t1`ta.obj`th1b")   # a.obj は後の行(2000)が有効
    [IO.File]::WriteAllText($nl, ($rows -join "`n") + "`n")
    $rep = Get-NinjaReport $nl 2
    Check 'ninja: 件数 3・合計 16 秒・同名は後勝ち' ($rep.count -eq 3 -and $rep.totalSec -eq 16 -and $rep.top.Count -eq 2 -and $rep.top[0].name -eq 'c.obj' -and $rep.top[0].sec -eq 9)
    $prev = [pscustomobject]@{ count = 3; totalSec = 10; top = @([pscustomobject]@{ name = 'c.obj'; sec = 7 }); file = 'buildtime-x.json' }
    $txt = Format-BuildTimeReport $rep $prev
    Check 'ninja: 前回比の表示' ($txt -match '前回\(buildtime-x.json\)比' -and $txt -match '\+6' -and $txt -match 'c\.obj' -and $txt -match '\+2\.0')
    Check 'ninja: 前回なし' ((Format-BuildTimeReport $rep $null) -match '前回の記録は無い')

    # ---- 3. 使用率・API キーのガード ----
    $uf = Join-Path $tmp 'usage.json'
    $now = Get-Date
    function Usage([double]$pct, [double]$ageHours) { Write-Utf8 $uf ('{"updatedAt":"' + $now.AddHours(-$ageHours).ToUniversalTime().ToString('o') + '","sevenDay":{"percentUsed":' + $pct + '}}') }
    Usage 96 1;  Check '使用率 96% 新しい -> 起動しない' (-not (Test-UsageOk $uf 95 6 $now).Ok)
    Usage 95 1;  Check '使用率 95% -> 起動しない' (-not (Test-UsageOk $uf 95 6 $now).Ok)
    Usage 94 1;  Check '使用率 94% -> 起動してよい' ((Test-UsageOk $uf 95 6 $now).Ok)
    Usage 99 7;  Check '使用率 99% でも 7 時間前の記録は当てにしない' ((Test-UsageOk $uf 95 6 $now).Ok)
    Remove-Item $uf; Check '記録が無ければ起動してよい' ((Test-UsageOk $uf 95 6 $now).Ok)
    $oldKey = $env:ANTHROPIC_API_KEY
    $env:ANTHROPIC_API_KEY = 'x'; Check 'ANTHROPIC_API_KEY があれば起動しない' ([bool](Test-NightApiKey))
    if ($oldKey) { $env:ANTHROPIC_API_KEY = $oldKey } else { Remove-Item Env:\ANTHROPIC_API_KEY }

    # ---- 4. ブリーフの読み取り・プロンプト ----
    $bf = Join-Path $tmp 'b.md'
    Write-Utf8 $bf "---`nbranch: feature/foo   # 対象`npool: pool-2`n---`n# やること`nXを直す`n"
    $b = Read-Brief $bf
    Check 'ブリーフ: branch / pool / 本文' ($b.Branch -eq 'feature/foo' -and $b.Pool -eq 'pool-2' -and $b.Body -match 'Xを直す')
    $pr = New-BriefPrompt 'b' $b 'pool-2' 'C:\x\pool-2' 'feature/foo' 'C:\r\sp.ps1' 90
    Check 'プロンプトに決まりが入る' ($pr -match 'ccache' -and $pr -match 'ウィンドウを出さない' -and $pr -match '確認待ち' -and $pr -match 'master への merge・push はしない' -and $pr -match '証跡')

    # ---- 5. 定例のジョブ ----
    $rt = Join-Path $tmp 'rt'; New-Item -ItemType Directory -Force -Path $rt | Out-Null
    $ids = @(Add-RoutineJobs $rt $cfg '2026-12-18')
    Check '定例: 4 本' ($ids.Count -eq 4)
    $jobs = @($ids | ForEach-Object { Read-JsonFile (Join-Path $rt "jobs\$_\job.json") })
    Check '定例: reset -> ctest/golden は ok 条件・buildtime は any' ($jobs[1].after -contains $ids[0] -and $jobs[1].afterMode -eq 'ok' -and $jobs[2].afterMode -eq 'ok' -and $jobs[3].afterMode -eq 'any' -and $jobs[3].after.Count -eq 3)
    Check '定例: ctest / golden は gpu' ($jobs[1].gpu -and $jobs[2].gpu -and -not $jobs[0].gpu)
    Check '定例: ids が実行順に並ぶ' (($ids | Sort-Object) -join ',' -eq ($ids -join ','))
    $cfg2 = Get-NightConfig $tmp; $cfg2.routine.golden = $false; $cfg2.routine.buildTime = $false
    $ids2 = @(Add-RoutineJobs $rt $cfg2 '2026-12-19')
    Check '定例: 項目ごとに off にできる' ($ids2.Count -eq 2)
    [void](Add-NightRoutine $rt $cfg '2026-12-19')
    Check '定例: 前の夜の queued は取り下げ(cancel)' (Test-Path (Join-Path $rt "jobs\$($ids[0])\cancel"))
    Check '定例: routineKey を記録' ((Read-JsonFile (Join-Path $rt 'night-state.json')).routineKey -eq '2026-12-19')

    # ---- 6. 報告 ----
    $rp = Join-Path $tmp 'rp'
    $mkjob = { param($id, $kind, $step, $exit, $logText, $routine)
        $dir = Join-Path $rp "jobs\$id"; New-Item -ItemType Directory -Force -Path $dir | Out-Null
        $j = @{ id = $id; kind = $kind; pool = 'pool-1' }; if ($step) { $j.step = $step }; if ($routine) { $j.routine = $routine }
        Write-Utf8 (Join-Path $dir 'job.json') ($j | ConvertTo-Json -Compress)
        $s = (Get-Date).AddMinutes(-5).ToString('s'); $f = (Get-Date).AddMinutes(-2).ToString('s')
        Write-Utf8 (Join-Path $dir 'state.json') (@{ state = 'done'; started = $s; finished = $f; exit = $exit } | ConvertTo-Json -Compress)
        Write-Utf8 (Join-Path $dir 'log.txt') $logText }
    & $mkjob 'j-ok' 'build' 'reset' 0 'ok' '2026-12-17'
    & $mkjob 'j-ng' 'test' 'ctest' 1 "The following tests FAILED:`n`t 12 - FooTests (Failed)`n`nErrors while running CTest" '2026-12-17'
    & $mkjob 'j-ce' 'build' $null 1 "FAILED: foo.obj`nC:\x\foo.cpp(3): error C2065: 'x': undeclared" $null
    Write-Utf8 (Join-Path $rp 'night-reports\data\buildtime-2026-12-17.json') (@{ count = 3; totalSec = 16; top = @(@{ name = 'c.obj'; sec = 9 }) } | ConvertTo-Json -Depth 4)
    New-Item -ItemType Directory -Force -Path (Join-Path $rp 'night-briefs\done'), (Join-Path $rp 'night-briefs\pending') | Out-Null
    Write-Utf8 (Join-Path $rp 'night-briefs\done\t1.md') "# x`n<!-- night-result -->`n## 結果`n- 状態: 完了"
    $rep = New-NightReport $rp $cfg '2026-12-17' (Get-Date).AddHours(-1) (Get-Date).AddHours(1)
    Check '報告: 件数と失敗' ($rep -match '流したジョブ: 3 件\(成功 1 / 失敗 2\)')
    Check '報告: 失敗したテスト名・コンパイルエラー' ($rep -match 'FooTests \(Failed\)' -and $rep -match 'error C2065')
    Check '報告: 定例・ビルド時間・ブリーフ・C ドライブ' ($rep -match '### 定例' -and $rep -match 'c\.obj' -and $rep -match '完了: t1' -and $rep -match 'C ドライブの空き')
    Write-Utf8 (Join-Path $rp 'night-reports\old.md') 'x'; (Get-Item (Join-Path $rp 'night-reports\old.md')).LastWriteTime = (Get-Date).AddDays(-20)
    Remove-OldNightFiles $rp 14
    Check '報告: 14 日より古いものを消す' (-not (Test-Path (Join-Path $rp 'night-reports\old.md')) -and (Test-Path (Join-Path $rp 'night-reports\data\buildtime-2026-12-17.json')))

    # ---- 7. sub.ps1 -Host main: 昼の wait は終了コード 4 ----
    $sroot = Join-Path $tmp 'sroot'
    foreach ($f in 'runner.ps1', 'sub.ps1', 'busy.ps1', 'night.ps1') { New-Item -ItemType Directory -Force -Path $sroot | Out-Null; Copy-Item (Join-Path $subpc $f) (Join-Path $sroot $f) }
    Write-Utf8 (Join-Path $sroot 'jobs\j1\state.json') '{"state":"queued"}'; Write-Utf8 (Join-Path $sroot 'jobs\j1\job.json') '{"id":"j1","pool":"pool-1"}'
    function Run-Sub([string[]]$a, [hashtable]$envs = @{}) {
        $old = @{}; $envs['UNO_RUNNER_HOST'] = 'main'; $envs['UNO_RUNNER_ROOT'] = $sroot
        foreach ($k in $envs.Keys) { $old[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $envs[$k]) }
        try { $o = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $sroot 'sub.ps1') @a 2>&1 | Out-String; return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $o } }
        finally { foreach ($k in $old.Keys) { [Environment]::SetEnvironmentVariable($k, $old[$k]) } }
    }
    $r = Run-Sub @('wait', 'j1', '1', '30') @{ UNO_NIGHT_WINDOW = ((Get-Date).AddHours(3).ToString('s') + ',' + (Get-Date).AddHours(4).ToString('s')) }
    Check 'sub wait(昼): 終了コード 4 + 夜間待ち' ($r.Code -eq 4 -and $r.Out -match '夜間待ち\(次は') "code=$($r.Code) out=$($r.Out)"
    $r = Run-Sub @('wait', 'j1', '1', '30') @{ UNO_NIGHT_WINDOW = ((Get-Date).AddHours(-1).ToString('s') + ',' + (Get-Date).AddHours(1).ToString('s')) }
    Check 'sub wait(夜の時間帯): 待つ(終了コード 3)' ($r.Code -eq 3) "code=$($r.Code) out=$($r.Out)"
    $r = Run-Sub @('list')
    Check 'sub list(main の置き場)' ($r.Code -eq 0 -and $r.Out -match 'j1\s+queued')

    # ---- 8. サブPC側の既存の動き(-Host なし)は変えていない ----
    $spText = Get-Content -LiteralPath (Join-Path $subpc 'sp.ps1') -Raw
    Check 'sp.ps1 既定は subpc' ($spText -match "'subpc'" -and $spText -match 'DX12_RUNNER_HOST')

    # ================= 統合(一時フォルダの常駐ランナー) =================
    if ($Integration) {
        $wt = Join-Path $env:USERPROFILE 'dx12-wt'
        if (-not (Test-Path (Join-Path $wt 'pool-1'))) { Write-Host 'SKIP 統合: pool-1 が無い' }
        else {
            $root = Join-Path $tmp 'live'
            $env:UNO_RUNNER_ROOT = $root; $env:UNO_RUNNER_NO_TASK = '1'
            $sp = Join-Path $subpc 'sp.ps1'
            Remove-Item Alias:\sp -Force -ErrorAction SilentlyContinue   # sp は Set-ItemProperty の別名(関数より先に解決される)
            function Sp { param([string[]]$a) $o = & $pwshExe -NoProfile -File $sp @a 2>&1 | Out-String; return [pscustomobject]@{ Code = $LASTEXITCODE; Out = $o } }
            $dep = Sp @('deploy-scripts', '-Host', 'main')
            # 時間帯は夜(02-08)からずらす(今から 6 時間後に開始)=昼の状態。定例は off。ブリーフは使用率ガードを実ファイルで
            $ws = (Get-Date).AddHours(6)
            Write-Utf8 (Join-Path $root 'night.json') ((@{ window = @{ start = $ws.ToString('HH:mm'); end = $ws.AddHours(1).ToString('HH:mm'); graceEnd = $ws.AddHours(1).AddMinutes(30).ToString('HH:mm') }; routine = @{ enabled = $false }; briefs = @{ pools = @('pool-2') } } | ConvertTo-Json -Depth 4))
            $busyOff = '{"idleMinutes":0,"fullscreen":false,"otherUsers":false}'
            Write-Utf8 (Join-Path $root 'busy.json') $busyOff
            $runnerProc = Start-Process -FilePath 'powershell.exe' -ArgumentList @('-NoProfile', '-WindowStyle', 'Hidden', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'runner.ps1'), '-Mode', 'main', '-Root', $root) -PassThru -WindowStyle Hidden
            $alive = $false; for ($i = 0; $i -lt 20; $i++) { Start-Sleep -Milliseconds 500; if (Test-Path (Join-Path $root 'heartbeat.txt')) { $alive = $true; break } }
            Check '統合: ランナーが起動' $alive
            function JobState([string]$id) { Read-JsonFile (Join-Path $root "jobs\$id\state.json") }
            function Wait-State([string]$id, [string]$want, [int]$sec) { for ($i = 0; $i -lt $sec; $i++) { $s = JobState $id; if ($s -and $s.state -eq $want) { return $true }; Start-Sleep -Seconds 1 }; return $false }

            # 昼: queued のまま・wait は 4
            $r = Sp @('run', '-Host', 'main', '-Pool', 'pool-1', '-Line', 'cmd /c echo hi')
            $id1 = ([regex]::Match($r.Out, 'job: (\S+)')).Groups[1].Value
            Check '統合(昼): ジョブを出せる・夜間待ちの表示' ($id1 -and $r.Out -match '夜間待ち') $r.Out
            Start-Sleep -Seconds 7
            Check '統合(昼): queued のまま' ((JobState $id1).state -eq 'queued')
            $r = Sp @('wait', '-Host', 'main')
            Check '統合(昼): wait は終了コード 4' ($r.Code -eq 4 -and $r.Out -match '夜間待ち\(次は') "code=$($r.Code) $($r.Out)"
            # 夜: 上書きで開く -> 流れる
            [void](Sp @('night-override', '-Minutes', '10', '-GraceMinutes', '1'))
            Check '統合(夜): ジョブが流れて終わる' (Wait-State $id1 'done' 30)
            $r = Sp @('wait', $id1, '-Host', 'main')
            Check '統合(夜): wait は 0' ($r.Code -eq 0 -and $r.Out -match 'DONE') "code=$($r.Code) $($r.Out)"
            Check '統合(夜): ログに hi' ((Get-Content (Join-Path $root "jobs\$id1\log.txt") -Raw) -match 'hi')
            # 使用中: 走っているジョブを一時停止 -> 再開
            $sleepJs = Join-Path $tmp 'sleep40.js'; Write-Utf8 $sleepJs 'setTimeout(function () {}, 40000);'
            $r = Sp @('run', '-Host', 'main', '-Pool', 'pool-1', '-Line', "node $sleepJs")
            $id2 = ([regex]::Match($r.Out, 'job: (\S+)')).Groups[1].Value
            Check '統合(夜): 長いジョブが走る' (Wait-State $id2 'running' 15)
            Start-Sleep -Seconds 3
            Write-Utf8 (Join-Path $root 'busy.json') '{"idleMinutes":100000,"fullscreen":false,"otherUsers":false}'
            Start-Sleep -Seconds 12
            $nodeP = @(Get-CimInstance Win32_Process -Filter "Name='node.exe'" | Where-Object { $_.CommandLine -match 'sleep40\.js' })
            $susp = $false; foreach ($np in $nodeP) { $p = Get-Process -Id $np.ProcessId -ErrorAction SilentlyContinue; if ($p -and @($p.Threads | Where-Object { $_.WaitReason -eq 'Suspended' }).Count -gt 0) { $susp = $true } }
            Check '統合(使用中): ジョブのプロセスが一時停止' ($nodeP.Count -gt 0 -and $susp)
            $r = Sp @('run', '-Host', 'main', '-Pool', 'pool-2', '-Line', 'cmd /c echo second')
            $id3 = ([regex]::Match($r.Out, 'job: (\S+)')).Groups[1].Value
            Start-Sleep -Seconds 8
            Check '統合(使用中): 新しいジョブは取らない' ((JobState $id3).state -eq 'queued')
            Write-Utf8 (Join-Path $root 'busy.json') $busyOff
            Start-Sleep -Seconds 12
            $susp2 = $false; foreach ($np in $nodeP) { $p = Get-Process -Id $np.ProcessId -ErrorAction SilentlyContinue; if ($p -and @($p.Threads | Where-Object { $_.WaitReason -eq 'Suspended' }).Count -gt 0) { $susp2 = $true } }
            Check '統合(使用中が解けて): 再開・待ちのジョブも流れる' (-not $susp2 -and (Wait-State $id3 'done' 20))
            # 猶予の終わり: 走っているジョブを止めて queued に戻す。報告が書かれる
            [void](Sp @('night-override', '-Minutes', '10', '-GraceMinutes', '1'))
            $r = Sp @('run', '-Host', 'main', '-Pool', 'pool-1', '-Line', "node $sleepJs")
            $id2 = ([regex]::Match($r.Out, 'job: (\S+)')).Groups[1].Value
            Check '統合(猶予): 長いジョブが走る' (Wait-State $id2 'running' 20)
            $over = @{ start = (Get-Date).AddMinutes(-2).ToString('s'); end = (Get-Date).AddSeconds(-1).ToString('s'); graceEnd = (Get-Date).AddSeconds(14).ToString('s') } | ConvertTo-Json -Compress
            Write-Utf8 (Join-Path $root 'night-override.json') $over
            Start-Sleep -Seconds 7
            Check '統合(猶予中): 新しいジョブは取らない・走っているものは続く' ((JobState $id2).state -eq 'running')
            Check '統合(猶予の終わり): queued に戻る' (Wait-State $id2 'queued' 30)
            $note = (JobState $id2).note
            Check '統合(猶予の終わり): 理由が note に' ($note -match '時間帯の終了') $note
            Start-Sleep -Seconds 8
            $reports = @(Get-ChildItem (Join-Path $root 'night-reports') -Filter '*.md' -ErrorAction SilentlyContinue)
            Check '統合(朝): 報告が書かれる' ($reports.Count -ge 1) (Get-Content (Join-Path $root 'night-error.txt') -ErrorAction SilentlyContinue | Out-String)
            if ($reports.Count) {
                $rtxt = Get-Content $reports[0].FullName -Raw -Encoding UTF8
                Check '統合(朝): 報告に流したジョブと未実行・C ドライブ' ($rtxt -match '流したジョブ: [2-9] 件' -and $rtxt -match '未実行' -and $rtxt -match 'C ドライブの空き')
            }
            Check '統合: ランナーの内部エラーが無い' (-not (Test-Path (Join-Path $root 'night-error.txt'))) (Get-Content (Join-Path $root 'night-error.txt') -ErrorAction SilentlyContinue | Out-String)
            [void](Sp @('cancel', $id2, '-Host', 'main'))

            if ($Brief) {
                # 何もしない夜間ブリーフを claude -p で 1 回
                $bn = 'dummy-night-test'
                Write-Utf8 (Join-Path $root "night-briefs\pending\$bn.md") "---`nbranch: feature/night-runner`npool: pool-2`n---`n# やること`nこれは動作確認用のダミー。ファイルを読まず・編集せず・ツールを一切使わず、「了解」とだけ答えて終了する。`n## 受け入れ条件`n- 何も変更しない"
                [void](Sp @('night-override', '-Minutes', '10', '-GraceMinutes', '1'))
                $done = $false; for ($i = 0; $i -lt 180; $i++) { if ((Test-Path (Join-Path $root "night-briefs\done\$bn.md")) -or (Test-Path (Join-Path $root "night-briefs\failed\$bn.md"))) { $done = $true; break }; Start-Sleep -Seconds 2 }
                Check '統合(ブリーフ): 処理された' $done
                $df = Join-Path $root "night-briefs\done\$bn.md"
                $ff = Join-Path $root "night-briefs\failed\$bn.md"
                $res = if (Test-Path $df) { Get-Content $df -Raw -Encoding UTF8 } elseif (Test-Path $ff) { Get-Content $ff -Raw -Encoding UTF8 } else { '' }
                Write-Host ($res -split "`n" | Select-Object -Last 14 | Out-String)
                Check '統合(ブリーフ): done に移り、結果が付く' ((Test-Path $df) -and $res -match 'night-result' -and $res -match 'コミット: \(無し\)') $res
            }
        }
    }
} finally {
    if ($runnerProc) {
        Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" | Where-Object { $_.CommandLine -match 'night-runner-test' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
        Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match 'night-runner-test' -or $_.CommandLine -match 'setTimeout\(function\(\)\{\},40000\)' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
        Start-Sleep -Seconds 1
    }
    Remove-Item Env:\UNO_RUNNER_ROOT, Env:\UNO_RUNNER_NO_TASK -ErrorAction SilentlyContinue
    if ($tmp -and $tmp.StartsWith([IO.Path]::GetTempPath()) -and $tmp -match 'night-runner-test-') { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
}
if ($fail) { Write-Host "$fail 件失敗"; exit 1 }
Write-Host 'すべて成功'
