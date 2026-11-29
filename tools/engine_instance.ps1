<#
  エンジン(エディタ)を「exe のコピー」から背景起動/停止するヘルパ。開発エージェントと人が使う。
  build\release\DX12Engine.exe を直接起動すると、その exe が握られて次のビルドで LNK1104 になる。
  そのため必ずインスタンス専用フォルダへコピー(可能ならハードリンク)してから起動する。

    pwsh tools/engine_instance.ps1 -Name p2 -Port 8811 -Project C:\path\to\proj    # 起動(背景・窓は出ない)
    pwsh tools/engine_instance.ps1 -Name p2 -Stop                                   # 停止
    pwsh tools/engine_instance.ps1 -Name p2 -Port 8811 -Project ... -Refresh        # 最新ビルドへ入れ替えて再起動
    pwsh tools/engine_instance.ps1 -List                                            # 自分たちのインスタンス一覧
    pwsh tools/engine_instance.ps1 -Snapshot -Lane b                                # 緑のビルドを %USERPROFILE%\dx12-snap\b\<sha>\ へ写す(元のレーンの worktree で)
    pwsh tools/engine_instance.ps1 -Name p2 -Port 8811 -Project ... -FromSnapshot b/<sha>   # スナップショットから起動(b/latest = 最新)
    pwsh tools/engine_instance.ps1 -Name p2 -Port 8811 -ExtraArgs "--a --b" -DryRun # 起動せず、組み立てた引数だけ JSON で出す

  - 既定は --background(オフスクリーン・仮想入力・前面化しない)。画面不要なら -Mode headless。
  - データ領域(最近のプロジェクト等)は DX12E_DATA_DIR をインスタンスごとに分離し、ユーザーの %APPDATA% を汚さない。
  - --idle-exit 45: 45 分操作が無ければエンジンが自分で終了する(閉じ忘れ対策)。
  - 出力は 1 行の JSON({name,pid,port,dir,slot})。
  - -ExtraArgs: `pwsh -File` では string[] が 1 本のカンマ連結で届き、`-Command` では本物の配列で届く。さらに "--a --b" のように空白でつないだ 1 本の文字列も受ける
    (tools/lib/ArgList.ps1。値のカンマ 300,800,1200 は割らない。空白を含む値は "…" で囲めば 1 引数のまま)。どの渡し方でも同じ引数列になる。
  - スナップショット(K28。EXEC_W2 §0.3): ビルドしないレーン(NB)は、元のレーンの worktree の build\release から直接エンジンを起動しない
    (起動中の exe / dll がロックされ、元のレーンの増分ビルドの link が LNK1104 / LNK1168 で落ち、計測の対象も途中で変わる)。
    元のレーンが緑のビルドを `-Snapshot -Lane <レーン>` で %USERPROFILE%\dx12-snap\<レーン>\<sha>\ へ**実体のコピー**として写す
    (exe / dll / .cso / D3D12 / assets / shaders-src / UI 書体。ハードリンクにしない = リンカが元の exe を書き換えても、スナップショットは変わらず、ロックもしない)。
    NB は `-FromSnapshot <レーン>/<sha>` で、そのフォルダだけから起動する。スナップショットは各レーン 3 つまで残す(-SnapKeep。古い順に消す)。
    同じ sha が既にあれば何もせず再利用する(-Force で作り直し)。作業ツリーに未コミットの変更があれば sha に -dirty が付く。
    夜間ビルド dx12-nightly も `-Snapshot -Lane nightly -BuildDir <ビルド出力> -Sha <sha> -SourceRoot <そのソースの worktree>` で写してから使う。
    置き場は -SnapRoot / 環境変数 DX12_SNAP_ROOT で変えられる(テスト用)。
  - GPU の枠(Global\dx12-gpu。tools/lib/SlotLock.psm1 / docs/AGENT_KIT.md)を、エンジンが生きている間ずっと持つ。
    枠を持つ専用プロセス(tools/lib/slot_hold.ps1)を先に立て、エンジンの pid ファイルを見張らせる。
    エンジンが終了する(-Stop、--idle-exit、クラッシュ)と自動で解放される。昼は枠が 1 本なので、
    使い終わったら必ず -Stop すること(放置すると --idle-exit までの最大 45 分、他の GPU 作業が待たされる)。
    枠待ちの既定は 8 分(DX12_SLOT_WAIT_MIN / -SlotWaitMin)。エージェントの前景ツールは 10 分で切れるので、取れなければ終了コード 3 で返る(あとでもう一度)。
    起動した engine_instance が待っている間に kill されても、枠を待つ専用プロセスは取らずに終わる(-ParentPid)。
    親(run_ui_tests.ps1 / golden.mjs)が既に枠を持っているとき(DX12_SLOT_HELD_GPU)は取らない。
    -NoSlot または DX12_SLOTS_DISABLE=1 で従来どおり(枠なし)。スロット 2(離席中)で取れたときはエンジンも Idle 優先度。
#>
param(
    [string]$Name,
    [int]$Port = 0,
    [string]$Project = '',
    [ValidateSet('background', 'headless')][string]$Mode = 'background',
    [string[]]$ExtraArgs = @(),
    # 既定は build\release。ビルド出力のスナップショット（exe + DLL + shaders）を指すと、他人のビルドに影響されずに撮れる（A/B 検証用）。
    [string]$BuildDir = '',
    [int]$IdleExitMin = 45,
    [switch]$Stop,
    [switch]$Refresh,
    [switch]$List,
    [switch]$NoSlot,           # GPU の枠を取らない(従来の挙動)
    [int]$SlotWaitMin = -1,    # 枠が空くまで待つ分数(-1 = 既定。DX12_SLOT_WAIT_MIN > 8 分)。超えたら終了コード 3(あとでもう一度)
    [switch]$Snapshot,         # 緑のビルドを %USERPROFILE%\dx12-snap\<lane>\<sha>\ へ写す(K28)。-Lane が要る
    [string]$Lane = '',        # -Snapshot の置き場の名前(b / c / b2 / cf / nightly など。lane- は付けても付けなくてもよい)
    [string]$Sha = '',         # -Snapshot の sha(既定 = このリポジトリの HEAD の短縮 12 桁。-BuildDir を指すときは必須)
    [string]$SourceRoot = '',  # -Snapshot で assets / shaders-src / 書体を取るソースの worktree(既定 = このスクリプトのリポジトリ)
    [string]$FromSnapshot = '', # 起動元のスナップショット <lane>/<sha>(<lane> か <lane>/latest で最新)。-BuildDir とは同時に使えない
    [string]$SnapRoot = '',    # スナップショットの置き場(既定 DX12_SNAP_ROOT > %USERPROFILE%\dx12-snap)
    [int]$SnapKeep = 3,        # 各レーンに残すスナップショットの数
    [switch]$Force,            # -Snapshot で同じ sha があっても作り直す
    [switch]$DryRun            # 起動せず、組み立てた引数と起動元を JSON で出す(コピーも枠取りもしない)
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$base = Join-Path $env:LOCALAPPDATA 'UnoEngine\agent-instances'
New-Item -ItemType Directory -Force $base | Out-Null

function Stop-Instance([string]$n) {
    $pidFile = Join-Path $base "$n\engine.pid"
    if (Test-Path $pidFile) {
        $p = [int](Get-Content $pidFile -ErrorAction SilentlyContinue)
        if ($p -gt 0) { & taskkill /PID $p /T /F 2>$null | Out-Null }
        Remove-Item $pidFile -ErrorAction SilentlyContinue
    }
    # 枠を持っている専用プロセスも止める(落とせば Mutex は放棄扱いで次の待ち手へ渡る)
    $holdFile = Join-Path $base "$n\slot.holder.pid"
    if (Test-Path $holdFile) {
        $hp = [int](Get-Content $holdFile -ErrorAction SilentlyContinue)
        if ($hp -gt 0) { & taskkill /PID $hp /T /F 2>$null | Out-Null }
        Remove-Item $holdFile -ErrorAction SilentlyContinue
    }
}

if ($List) {
    Get-ChildItem $base -Directory -ErrorAction SilentlyContinue | ForEach-Object {
        $pidFile = Join-Path $_.FullName 'engine.pid'
        $alive = $false; $pp = 0
        if (Test-Path $pidFile) { $pp = [int](Get-Content $pidFile); $alive = [bool](Get-Process -Id $pp -ErrorAction SilentlyContinue) }
        [pscustomobject]@{ name = $_.Name; pid = $pp; alive = $alive; dir = $_.FullName }
    } | ConvertTo-Json -Compress
    exit 0
}

# --- スナップショット(K28)
function Get-SnapRoot {
    if ($SnapRoot) { return [IO.Path]::GetFullPath($SnapRoot) }
    if ($env:DX12_SNAP_ROOT) { return [IO.Path]::GetFullPath($env:DX12_SNAP_ROOT) }
    return (Join-Path $env:USERPROFILE 'dx12-snap')
}
function ConvertTo-SnapLane([string]$v) {
    $l = $v.Trim().ToLower() -replace '^lane-', ''
    if ($l -notmatch '^[a-z0-9][a-z0-9-]{0,31}$') { return $null }
    return $l
}
function Test-SnapSha([string]$v) { return ($v -match '^[0-9A-Za-z][0-9A-Za-z._-]{0,63}$' -and $v -notmatch '\.\.') }
function Get-SnapCreated([string]$d) {
    $j = Join-Path $d 'snapshot.json'
    if (Test-Path $j) { try { return [datetime](Get-Content $j -Raw | ConvertFrom-Json).createdAt } catch {} }
    return (Get-Item $d).LastWriteTime
}
function Get-SnapDirs([string]$laneDir) {
    # 完成したスナップショット(snapshot.json がある)だけを新しい順に
    if (-not (Test-Path $laneDir)) { return @() }
    return @(Get-ChildItem $laneDir -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notlike '.tmp-*' -and (Test-Path (Join-Path $_.FullName 'snapshot.json')) } |
        Sort-Object { Get-SnapCreated $_.FullName } -Descending)
}

if ($Snapshot) {
    $lane = ConvertTo-SnapLane $Lane
    if (-not $lane) { Write-Host '[snap] -Lane が要ります(例: -Lane b / c / b2 / cf / nightly。英数字とハイフンだけ)'; exit 2 }
    if ($BuildDir -and -not $Sha) { Write-Host '[snap] -BuildDir を指すときは -Sha も要ります(そのビルドのソースの sha)'; exit 2 }
    $srcRoot = if ($SourceRoot) { [IO.Path]::GetFullPath($SourceRoot) } else { $root }
    $from = if ($BuildDir) { [IO.Path]::GetFullPath($BuildDir) } else { Join-Path $srcRoot 'build\release' }
    if (-not (Test-Path (Join-Path $from 'DX12Engine.exe'))) { Write-Host "[snap] ビルド出力がありません: $from"; exit 4 }
    $dirty = $false
    if (-not $Sha) {
        $Sha = ((& git -C $srcRoot rev-parse --short=12 HEAD 2>$null) | Select-Object -First 1)
        if (-not $Sha) { Write-Host '[snap] sha を求められません。-Sha を指定してください'; exit 2 }
        $Sha = "$Sha".Trim()
        if ((& git -C $srcRoot status --porcelain --untracked-files=no 2>$null | Select-Object -First 1)) { $dirty = $true; $Sha += '-dirty' }
    }
    if (-not (Test-SnapSha $Sha)) { Write-Host "[snap] sha の形が不正です: $Sha"; exit 2 }
    $laneDir = Join-Path (Get-SnapRoot) $lane
    $dest = Join-Path $laneDir $Sha
    if ((Test-Path (Join-Path $dest 'snapshot.json')) -and (Test-Path (Join-Path $dest 'DX12Engine.exe')) -and -not $Force) {
        Write-Output (@{ lane = $lane; sha = $Sha; dir = $dest; reused = $true } | ConvertTo-Json -Compress); exit 0
    }
    New-Item -ItemType Directory -Force $laneDir | Out-Null
    # 古い作りかけ(1 日以上前)は片付ける
    Get-ChildItem $laneDir -Directory -Filter '.tmp-*' -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -lt (Get-Date).AddDays(-1) } |
        ForEach-Object { Remove-Item $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
    $tmp = Join-Path $laneDir ".tmp-$PID"
    if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
    New-Item -ItemType Directory -Force $tmp | Out-Null
    try {
        # 実体のコピー(ハードリンクにしない)。インスタンスの起動時と同じ構成にそろえる
        robocopy $from $tmp DX12Engine.exe GameRuntime.exe gh.exe *.dll /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "exe / dll のコピーに失敗($LASTEXITCODE)" }
        if (Test-Path (Join-Path $from 'shaders')) { robocopy (Join-Path $from 'shaders') (Join-Path $tmp 'shaders') /MIR /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "shaders のコピーに失敗($LASTEXITCODE)" } }
        if (Test-Path (Join-Path $from 'D3D12')) { robocopy (Join-Path $from 'D3D12') (Join-Path $tmp 'D3D12') /MIR /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "D3D12 のコピーに失敗($LASTEXITCODE)" } }
        if (Test-Path (Join-Path $srcRoot 'assets')) { robocopy (Join-Path $srcRoot 'assets') (Join-Path $tmp 'assets') /MIR /XF 'splash_d.*' /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "assets のコピーに失敗($LASTEXITCODE)" } }
        Import-Module (Join-Path $PSScriptRoot 'lib\UiFonts.psm1') -Force
        Copy-DxUiFonts -BuildDir $from -RepoRoot $srcRoot -InstanceDir $tmp
        if (Test-Path (Join-Path $srcRoot 'shaders')) { robocopy (Join-Path $srcRoot 'shaders') (Join-Path $tmp 'shaders-src') /MIR /NFL /NDL /NJH /NJS /NP | Out-Null; if ($LASTEXITCODE -ge 8) { throw "shaders-src のコピーに失敗($LASTEXITCODE)" } }
        $branch = ((& git -C $srcRoot rev-parse --abbrev-ref HEAD 2>$null) | Select-Object -First 1)
        $meta = [ordered]@{ lane = $lane; sha = $Sha; branch = "$branch"; dirty = $dirty; createdAt = (Get-Date).ToString('o'); exeBytes = (Get-Item (Join-Path $tmp 'DX12Engine.exe')).Length }
        Set-Content -Path (Join-Path $tmp 'snapshot.json') -Value ($meta | ConvertTo-Json -Compress) -Encoding UTF8
        if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
        Move-Item $tmp $dest
    } catch {
        Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "[snap] 失敗: $_"; exit 1
    }
    # 古いものを消す(新しい順に SnapKeep 個を残す。今作ったものは必ず残す)
    $pruned = @()
    $all = Get-SnapDirs $laneDir
    for ($i = [Math]::Max(1, $SnapKeep); $i -lt $all.Count; $i++) {
        if ($all[$i].FullName -ieq $dest) { continue }
        Remove-Item $all[$i].FullName -Recurse -Force -ErrorAction SilentlyContinue
        $pruned += $all[$i].Name
    }
    $global:LASTEXITCODE = 0
    Write-Output (@{ lane = $lane; sha = $Sha; dir = $dest; reused = $false; pruned = $pruned } | ConvertTo-Json -Compress); exit 0
}

if ($FromSnapshot) {
    if ($BuildDir) { Write-Host '[snap] -FromSnapshot と -BuildDir は同時に使えません'; exit 2 }
    $parts = @($FromSnapshot.Trim() -split '[\\/]' | Where-Object { $_ -ne '' })
    $lane = if ($parts.Count -ge 1) { ConvertTo-SnapLane $parts[0] } else { $null }
    $want = if ($parts.Count -ge 2) { $parts[1] } else { 'latest' }
    if (-not $lane -or $parts.Count -gt 2 -or ($want -ne 'latest' -and -not (Test-SnapSha $want))) { Write-Host "[snap] -FromSnapshot は <lane>/<sha> の形で指定してください: $FromSnapshot"; exit 2 }
    $laneDir = Join-Path (Get-SnapRoot) $lane
    $dirs = Get-SnapDirs $laneDir
    $hit = if ($want -eq 'latest') { $dirs | Select-Object -First 1 } else { $dirs | Where-Object { $_.Name -ieq $want } | Select-Object -First 1 }
    if (-not $hit) {
        Write-Host ("[snap] スナップショットがありません: {0}/{1}(ある sha: {2})。元のレーンで -Snapshot -Lane {0} を先に実行してください" -f $lane, $want, $(if ($dirs.Count) { ($dirs | ForEach-Object { $_.Name }) -join ', ' } else { 'なし' }))
        exit 4
    }
    $BuildDir = $hit.FullName
}
if (-not $Name) { Write-Error '-Name が必要です'; exit 2 }
$dir = Join-Path $base $Name

if ($Stop) { Stop-Instance $Name; Write-Output (@{ name = $Name; stopped = $true } | ConvertTo-Json -Compress); exit 0 }
if ($Refresh) { Stop-Instance $Name }

if (Test-Path (Join-Path $dir 'engine.pid')) {
    $old = [int](Get-Content (Join-Path $dir 'engine.pid'))
    if (Get-Process -Id $old -ErrorAction SilentlyContinue) { Write-Error "既に起動中です(pid=$old)。-Refresh か -Stop を使ってください"; exit 3 }
}
if ($Port -le 0) { Write-Error '-Port が必要です'; exit 2 }

$src = if ($BuildDir) { $BuildDir } else { Join-Path $root 'build\release' }
# 起動引数(-File では string[] が 1 本のカンマ連結で届く。値のカンマ(300,800,1200)を割らずに引数へ組み直す。tools/lib/ArgList.ps1)
. (Join-Path $PSScriptRoot 'lib\ArgList.ps1')
$args2 = @("--$Mode", '--mcp-port', "$Port", '--idle-exit', "$IdleExitMin")
if ($Project) { $args2 += @('--project', $Project) }
$args2 += ConvertTo-DxArgList $ExtraArgs
if ($DryRun) {
    Write-Output (@{ dryRun = $true; name = $Name; port = $Port; mode = $Mode; buildDir = $src; fromSnapshot = [bool]$FromSnapshot; buildExists = [bool](Test-Path (Join-Path $src 'DX12Engine.exe')); args = @($args2) } | ConvertTo-Json -Compress)
    exit 0
}
if (-not (Test-Path (Join-Path $src 'DX12Engine.exe'))) { Write-Error "ビルド出力がありません: $src"; exit 4 }
New-Item -ItemType Directory -Force $dir, (Join-Path $dir 'data') | Out-Null

# exe コピー(DLL は同一ボリュームならハードリンクでディスク節約。失敗したらコピー)
robocopy $src $dir DX12Engine.exe GameRuntime.exe gh.exe *.dll /NFL /NDL /NJH /NJS /NP | Out-Null
robocopy (Join-Path $src 'shaders') (Join-Path $dir 'shaders') /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
# Agility のランタイム（exe の隣の D3D12\）。無いと D3D12SDKPath の先が空になり、in-box のランタイムに縮退する（W05-03）。
if (Test-Path (Join-Path $src 'D3D12')) {
    robocopy (Join-Path $src 'D3D12') (Join-Path $dir 'D3D12') /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
}
$assetRoot = if ($FromSnapshot) { $src } else { $root }   # スナップショットは自分の assets / shaders-src を持つ(その sha のもの)。このリポジトリのものと混ぜない
robocopy (Join-Path $assetRoot 'assets') (Join-Path $dir 'assets') /MIR /XF 'splash_d.*' /NFL /NDL /NJH /NJS /NP | Out-Null
# UI 書体（IBM Plex）。assets の /MIR では入らないので build 出力 / third_party から足す（DF-W1-R1B-01）。/MIR の後に呼ぶ。
Import-Module (Join-Path $PSScriptRoot 'lib\UiFonts.psm1') -Force
Copy-DxUiFonts -BuildDir $src -RepoRoot $assetRoot -InstanceDir $dir
# UI 書体（IBM Plex）。assets/ の /MIR では入らない（POST_BUILD が build 側の exe 隣へ置くだけ）ので、build 出力 → 無ければ third_party のサブセットを assets/editor/fonts/ui へ足す。
# FindUiFontFile は exe 隣の assets/editor/fonts/ui を最初に見る。無いと旧書体へ縮退し、UI ゴールデン・UI テストが旧書体で撮れる（DF-W1-R1A-01）。
$uiFontDst = Join-Path (Join-Path $dir 'assets') 'editor\fonts\ui'
$uiFontSrc = Join-Path $src 'assets\editor\fonts\ui'
New-Item -ItemType Directory -Force $uiFontDst | Out-Null
if (Test-Path $uiFontSrc) { robocopy $uiFontSrc $uiFontDst *.ttf /NFL /NDL /NJH /NJS /NP | Out-Null }
else { foreach ($g in 'ibm-plex','plemoljp','noto-sans-jp') { $gs = Join-Path $root "third_party\fonts\$g\subset"; if (Test-Path $gs) { robocopy $gs $uiFontDst *.ttf /NFL /NDL /NJH /NJS /NP | Out-Null } } }
# HLSL ソース（配布版の shaders-src/ と同じ置き場）。マテリアルグラフ（GraphMaterialSystem）が ForwardGraph.hlsl などを実行時に DXC でコンパイルする。
# exe 隣に assets/ があると「配布レイアウト」とみなされ、ソースの場所は exe 隣の shaders-src/ になる。
robocopy (Join-Path $assetRoot $(if ($FromSnapshot) { 'shaders-src' } else { 'shaders' })) (Join-Path $dir 'shaders-src') /MIR /NFL /NDL /NJH /NJS /NP | Out-Null

# --- GPU の枠(エンジンの寿命のあいだ持つ)
$slotInfo = 'none'; $slotPrio = 'BelowNormal'; $holdProc = $null
if ($SlotWaitMin -lt 0) { Import-Module (Join-Path $PSScriptRoot 'lib\SlotLock.psm1') -Force; $SlotWaitMin = Get-DxSlotDefaultWaitMin }
if (-not $NoSlot -and $env:DX12_SLOTS_DISABLE -ne '1') {
    if ($env:DX12_SLOT_HELD_GPU -match '^\d+$') { $slotInfo = "nested:$($env:DX12_SLOT_HELD_GPU)"; if ($env:DX12_SLOT_PRIORITY) { $slotPrio = $env:DX12_SLOT_PRIORITY } }
    else {
        $ready = Join-Path $dir 'slot.ready'
        Remove-Item $ready -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $dir 'engine.pid') -ErrorAction SilentlyContinue
        # Start-Process は配列の要素を囲まないので、空白を含むパス(ユーザープロファイル・インスタンス名)でも壊れないよう 1 本の文字列にして全部 "" で囲む
        $q = { param($v) '"' + ([string]$v -replace '"', '\"') + '"' }
        $holdArgs = @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'lib\slot_hold.ps1'), '-Kind', 'gpu', '-Label', "engine:$Name", '-WaitMinutes', "$SlotWaitMin",
            '-ParentPid', "$PID", '-WatchPidFile', (Join-Path $dir 'engine.pid'), '-ReadyFile', $ready)
        $holdProc = Start-Process pwsh -PassThru -WindowStyle Hidden -ArgumentList (($holdArgs | ForEach-Object { & $q $_ }) -join ' ')
        Set-Content -Path (Join-Path $dir 'slot.holder.pid') -Value $holdProc.Id
        $t0 = Get-Date
        while (-not (Test-Path $ready) -and -not $holdProc.HasExited -and ((Get-Date) - $t0).TotalMinutes -lt ($SlotWaitMin + 1)) { Start-Sleep -Milliseconds 300 }
        $r = if (Test-Path $ready) { (Get-Content $ready -Raw).Trim() } else { '' }
        if ($r -notmatch '^ACQUIRED slot=(\d+)/\d+ priority=(\w+)') {
            try { & taskkill /PID $holdProc.Id /T /F 2>$null | Out-Null } catch {}
            Remove-Item (Join-Path $dir 'slot.holder.pid') -ErrorAction SilentlyContinue
            Write-Error "GPU の枠が $SlotWaitMin 分以内に取れませんでした(他の GPU 作業が実行中)。しばらくしてから同じコマンドをもう一度(retry)"; exit 3
        }
        $slotInfo = "gpu:$($Matches[1])"; $slotPrio = $Matches[2]
    }
}

$env:DX12E_DATA_DIR = Join-Path $dir 'data'
$env:DX12E_NO_SPLASH = '1'   # 起動画面(スプラッシュ)を前面へ出さない
$proc = Start-Process -FilePath (Join-Path $dir 'DX12Engine.exe') -ArgumentList (ConvertTo-DxProcessArgs $args2) -WorkingDirectory $dir -WindowStyle Hidden -PassThru
Set-Content -Path (Join-Path $dir 'engine.pid') -Value $proc.Id
try { $proc.PriorityClass = $slotPrio } catch {}
Write-Output (@{ name = $Name; pid = $proc.Id; port = $Port; dir = $dir; mode = $Mode; slot = $slotInfo } | ConvertTo-Json -Compress)
