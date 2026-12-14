<#
  固定パスの作業用 worktree のプール(借りる / 返す / 状態)。build/ を使い回して、新しい作業の初回ビルドを避ける。

  なぜ: 新しい worktree の初回ビルドは、PCH と絶対パスのため ccache が 46% しか当たらず 10〜17 分かかる(docs/BUILD_SPEED.md §1)。
        固定パスの worktree でブランチだけ切り替えれば、build/ の ninja の増分と ccache(同じパスなら 100% 命中)がそのまま効く。

    pwsh tools/worktree_pool.ps1 -Action Init -Count 3                       # pool-1..3 を作る(worktree_setup.ps1 と同じ configure。1 本 数分 + build/ はまだ空)
    pwsh tools/worktree_pool.ps1 -Action Status                              # 各スロットのブランチ・借り手・build 中か・未コミットの有無
    pwsh tools/worktree_pool.ps1 -Action Acquire -Branch feature/foo         # 空きを 1 本借りてブランチを切り替える(無ければ -Base から作る。既定は fetch した origin/master)。パスを出力
    pwsh tools/worktree_pool.ps1 -Action Acquire -Branch feature/foo -Base release/v3.3.0 -Owner "セッション名"
    pwsh tools/worktree_pool.ps1 -Action Release -Slot 2                     # 返す(未コミットがあれば拒む。ブランチは外す=detach するので他の人が使える)
    pwsh tools/worktree_pool.ps1 -Action Release -Slot 2 -Force              # 借り手が消えたときの強制返却(貸出票が有効でも返す。未コミットがあるスロットは -Force でも返さない)

  使用中の印(貸出票): <worktree の親>\.pool\pool-<N>.lease.json(owner / branch / 借りた時刻 / 借り手の PID)。
    借りられないスロット = ① 貸出票があり、期限(-StaleHours、既定 12 時間)内、または借り手の PID が生きている
                         ② ビルド中(build\release\.build-in-progress の PID が生きている)
                         ③ 未コミットの変更がある(誰かの作業が残っている)
    他のセッションが使用中のスロットは絶対に取らない。全部塞がっていれば終了コード 3(待つか Init で増やす)。
    貸出票の作成は排他(CreateNew)。2 つのセッションが同時に借りても同じスロットを取らない。

  build.ps1 / with_slot.ps1 との関係(整合):
    - 借りたら `cd <パス>; pwsh tools/build.ps1 ...`。build.ps1 のスロット(Global\dx12-build*)とビルドディレクトリの Mutex は従来どおり。プールは作業用 worktree の排他だけを担当する。
    - プールの worktree は worktree_setup.ps1(-Path ... -Branch pool/<N> -NoNpm)で作る。ポート表・junction・vcpkg 共有・UNO_DEV_LINK=ON もそのまま。
    - ブランチを切り替えると CMake がファイル一覧(VerifyGlobs)を再 configure することがある。build.ps1 / ninja が自動で行う(chcp 65001 の下で)。
    - レーン(lane-a..g)は従来どおり worktree_setup.ps1 -Lane。プールはレーン外の作業(リファクタ・調査・レビュー)用。
  push / master へのマージはしない(このスクリプトは git switch と worktree の作成しかしない)。
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Init', 'Status', 'Acquire', 'Release')][string]$Action,
    [int]$Count = 3,                 # Init: 作る本数(pool-1..Count。既にあるものは飛ばす)
    [int]$Slot = 0,                  # Release: 返すスロット番号。Acquire: 指定すればそのスロットだけを試す
    [string]$Branch = '',            # Acquire: 切り替え先のブランチ
    [string]$Base = '',              # Init: プールの初期ブランチの作成元 / Acquire: ブランチが無いときの作成元。省略 = git fetch した <Remote>/master(ローカルの master / 本体の HEAD は使わない)。指定すれば fetch せずそのまま使う
    [string]$Remote = 'origin',      # 省略時の -Base に使う remote(fetch に失敗したらエラーで止まる)
    [string]$Owner = '',             # Acquire: 貸出票に書く名前(既定: ユーザー@ホスト)。Release: 借り手本人として同じ名前を渡すと返せる
    [int]$OwnerPid = 0,              # Acquire: 借り手の PID(生きている間は期限を無視)。0 = 期限だけで判断
    [double]$StaleHours = 12,
    [switch]$Force,
    [switch]$Json                    # Status: JSON で出す
)
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $PSScriptRoot
$common = (git -C $here rev-parse --path-format=absolute --git-common-dir).Trim()
$main = (Split-Path -Parent $common) -replace '/', '\'
$wtRoot = Join-Path (Split-Path -Parent $main) 'dx12-wt'
$leaseDir = Join-Path $wtRoot '.pool'

function Get-SlotPath([int]$n) { Join-Path $wtRoot "pool-$n" }
function Get-LeasePath([int]$n) { Join-Path $leaseDir "pool-$n.lease.json" }

function Test-PidAlive([int]$p) {
    if ($p -le 0) { return $false }
    return [bool](Get-Process -Id $p -ErrorAction SilentlyContinue)
}

function Read-Lease([int]$n) {
    $lp = Get-LeasePath $n
    if (-not (Test-Path $lp)) { return $null }
    try { return Get-Content -Raw $lp | ConvertFrom-Json } catch { return $null }
}

function Test-LeaseActive($lease) {
    if (-not $lease) { return $false }
    if (Test-PidAlive ([int]$lease.pid)) { return $true }
    try { $age = ((Get-Date) - [datetime]$lease.acquired).TotalHours } catch { return $true }   # 読めない票は塞がっている扱い
    return $age -lt $StaleHours
}

function Test-BuildRunning([string]$path) {
    $m = Join-Path $path 'build\release\.build-in-progress'
    if (-not (Test-Path $m)) { return $false }
    $txt = (Get-Content -Raw $m -ErrorAction SilentlyContinue)
    if ($txt -match '(\d+)') { return Test-PidAlive ([int]$Matches[1]) }
    return $true
}

function Get-SlotState([int]$n) {
    $path = Get-SlotPath $n
    $o = [ordered]@{ slot = $n; path = $path; exists = (Test-Path $path); branch = ''; dirty = $false; building = $false; lease = $null; leaseActive = $false; state = 'missing' }
    if (-not $o.exists) { return [pscustomobject]$o }
    $b = (git -C $path branch --show-current 2>$null)
    $o.branch = if ($b) { $b.Trim() } else { '(detached)' }
    $o.dirty = [bool](git -C $path status --porcelain 2>$null | Select-Object -First 1)
    $o.building = Test-BuildRunning $path
    $o.lease = Read-Lease $n
    $o.leaseActive = Test-LeaseActive $o.lease
    $o.state = if ($o.leaseActive) { 'in-use' } elseif ($o.building) { 'building' } elseif ($o.dirty) { 'dirty' } else { 'free' }
    return [pscustomobject]$o
}

function Get-ExistingSlots {
    if (-not (Test-Path $wtRoot)) { return @() }
    @(Get-ChildItem $wtRoot -Directory -Filter 'pool-*' | Where-Object { $_.Name -match '^pool-(\d+)$' } |
        ForEach-Object { [int]($_.Name -replace '^pool-', '') } | Sort-Object)
}

# 作成元の ref を決める。-Base 指定あり = そのまま(fetch しない)。無し = git fetch <Remote> してから <Remote>/master。fetch 失敗は止める。
function Resolve-BaseRef {
    if ($Base) { $ref = $Base }
    else {
        git -C $main fetch $Remote 2>&1 | ForEach-Object { Write-Host "[pool] fetch: $_" }
        if ($LASTEXITCODE -ne 0) { Write-Host "[pool] git fetch $Remote に失敗。ローカルの master には切り替えず中止する(-Base を指定すれば fetch なしで進める)"; exit 5 }
        $ref = "$Remote/master"
    }
    $sha = (git -C $main rev-parse --verify --quiet "$ref^{commit}" 2>$null)
    if ($LASTEXITCODE -ne 0 -or -not $sha) { Write-Host "[pool] 作成元 $ref が見つからない"; exit 5 }
    Write-Host "[pool] 作成元: $ref ($($sha.Trim().Substring(0, 8)))"
    return $ref
}

switch ($Action) {
    'Init' {
        New-Item -ItemType Directory -Force -Path $leaseDir | Out-Null
        $needNew = 1..$Count | Where-Object { -not (Test-Path (Get-SlotPath $_)) }
        $baseRef = if ($needNew) { Resolve-BaseRef } else { '' }
        for ($i = 1; $i -le $Count; $i++) {
            $p = Get-SlotPath $i
            if (Test-Path $p) { Write-Host "[pool] pool-$i は既にある。スキップ"; continue }
            Write-Host "[pool] pool-$i を作る(configure まで。数分)"
            & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'worktree_setup.ps1') -Path $p -Branch "pool/$i" -Base $baseRef -NoNpm
            if ($LASTEXITCODE -ne 0) { Write-Host "[pool] pool-$i の作成に失敗"; exit 1 }
            Write-Host "[pool] pool-${i}: ブランチ pool/$i を $baseRef から作った"
        }
        Write-Host '[pool] 完了。最初の借り手が pwsh tools/build.ps1 -Tests で 1 回だけ build/ を温める(以降は増分 + ccache)'
    }
    'Status' {
        $rows = foreach ($n in Get-ExistingSlots) { Get-SlotState $n }
        if ($Json) { $rows | ConvertTo-Json -Depth 4; break }
        if (-not $rows) { Write-Host "[pool] プールが無い($wtRoot\pool-*)。-Action Init で作る"; break }
        foreach ($r in $rows) {
            $who = if ($r.lease) { "{0} ({1}, {2})" -f $r.lease.owner, $r.lease.branch, $r.lease.acquired } else { '-' }
            Write-Host ("pool-{0}  {1,-9} branch={2,-32} dirty={3} building={4} lease={5}" -f $r.slot, $r.state, $r.branch, $r.dirty, $r.building, $who)
        }
    }
    'Acquire' {
        if (-not $Branch) { Write-Host '[pool] -Branch が要る'; exit 2 }
        if (-not $Owner) { $Owner = "$env:USERNAME@$env:COMPUTERNAME" }
        New-Item -ItemType Directory -Force -Path $leaseDir | Out-Null
        $cands = if ($Slot -gt 0) { @($Slot) } else { Get-ExistingSlots }
        if (-not $cands) { Write-Host '[pool] プールが無い。-Action Init で作る'; exit 3 }
        # このブランチが別の worktree で使われていたら、切り替えられない(git の制約)。先に知らせる。
        $inUse = git -C $main worktree list --porcelain | Where-Object { $_ -eq "branch refs/heads/$Branch" }
        if ($inUse) { Write-Host "[pool] ブランチ $Branch は別の worktree で使用中(git worktree list)。そこで作業するか、別名のブランチを切る"; exit 4 }
        git -C $main show-ref --verify --quiet "refs/heads/$Branch"
        $baseRef = if ($LASTEXITCODE -ne 0) { Resolve-BaseRef } else { '' }   # ブランチが無いときだけ作成元が要る(貸出票を取る前に fetch の失敗で止める)
        foreach ($n in $cands) {
            $st = Get-SlotState $n
            if ($st.state -ne 'free') { continue }
            # 貸出票を排他的に作る(同時に 2 人が来ても片方だけが取れる)。古い票は期限切れのときだけ消す。
            $lp = Get-LeasePath $n
            if ((Test-Path $lp) -and -not $st.leaseActive) { Remove-Item -Force $lp }
            $lease = [ordered]@{ owner = $Owner; branch = $Branch; acquired = (Get-Date).ToString('o'); pid = $OwnerPid; host = $env:COMPUTERNAME }
            try {
                $fs = [IO.File]::Open($lp, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
                $bytes = [Text.Encoding]::UTF8.GetBytes(($lease | ConvertTo-Json))
                $fs.Write($bytes, 0, $bytes.Length); $fs.Dispose()
            } catch { continue }   # 他のセッションが先に取った
            # 作業中に誰かが汚した可能性があるので、取れた後にもう一度確認する
            if ((Get-SlotState $n).dirty) { Remove-Item -Force $lp; continue }
            $path = $st.path
            git -C $main show-ref --verify --quiet "refs/heads/$Branch"
            if ($LASTEXITCODE -eq 0) { git -C $path switch $Branch; $from = '既存のブランチ' }
            else { git -C $path switch -c $Branch $baseRef; $from = "$baseRef から新規作成" }
            if ($LASTEXITCODE -ne 0) { Remove-Item -Force $lp; Write-Host "[pool] ブランチ切替に失敗: $Branch"; exit 1 }
            Write-Host "[pool] pool-$n を借りた: $path (branch $Branch、$from)"
            Write-Host "[pool] 次: cd $path; pwsh tools/build.ps1 -Tests   (DX12_BUILD_SLOTS / DX12_BUILD_MIN_FREE_GB は従来どおり)"
            Write-Output $path
            exit 0
        }
        Write-Host '[pool] 空きが無い(全部使用中 / ビルド中 / 未コミットあり)。待つか、-Action Init -Count N で増やす'
        Get-ExistingSlots | ForEach-Object { $s = Get-SlotState $_; Write-Host ("  pool-{0}: {1} {2}" -f $s.slot, $s.state, $(if ($s.lease) { $s.lease.owner } else { '' })) }
        exit 3
    }
    'Release' {
        if ($Slot -le 0) { Write-Host '[pool] -Slot が要る'; exit 2 }
        $st = Get-SlotState $Slot
        if (-not $st.exists) { Write-Host "[pool] pool-$Slot が無い"; exit 2 }
        if ($st.building) { Write-Host '[pool] ビルド中。終わってから返す'; exit 3 }
        if ($st.dirty) { Write-Host "[pool] 未コミットの変更がある。コミットか退避をしてから返す(借り手が消えたなら、変更はそのまま残す = 誰かが拾う)"; exit 3 }
        $isBorrower = $st.lease -and $Owner -and ($st.lease.owner -eq $Owner)   # 借り手本人は -Owner を同じ名前で渡して返せる
        if ($st.lease -and $st.leaseActive -and -not $Force -and -not $isBorrower) {
            Write-Host "[pool] 貸出票は有効($($st.lease.owner), $($st.lease.acquired))。借り手本人が返す。強制は -Force"
            exit 3
        }
        git -C $st.path switch --detach
        if ($LASTEXITCODE -ne 0) { Write-Host '[pool] detach に失敗'; exit 1 }
        Remove-Item -Force (Get-LeasePath $Slot) -ErrorAction SilentlyContinue
        Write-Host "[pool] pool-$Slot を返した(ブランチ $($st.branch) は他の worktree で使える)"
    }
}
