<#
  並列作業用の git worktree を作り、本体と資産を共有したまま configure まで済ませる。

    pwsh tools/worktree_setup.ps1 -Lane A                       # %USERPROFILE%\dx12-wt\lane-a、ブランチ wave-lane-a
    pwsh tools/worktree_setup.ps1 -Lane D                       # ビルドしないレーン(NB)。既定で configure しない(-NoBuild)
    pwsh tools/worktree_setup.ps1 -Lane D -WhatIf               # 何もせず、ポート・junction・npm ci の予定だけ表示
    pwsh tools/worktree_setup.ps1 -Lane E                       # W2 の副レーン(E = AV / B2 = BS / CF)。lane-e、ブランチ w2/av
    pwsh tools/worktree_setup.ps1 -Lane F                       # W2 の NB(F = NB-P / G = NB-S)。D と同じくビルドしない(-NoBuild)
    pwsh tools/worktree_setup.ps1 -Lane B -Branch wave1/lane-b -Base overhaul/wave0
    pwsh tools/worktree_setup.ps1 -Path %USERPROFILE%\dx12-wt\wt-selftest -Branch wt-selftest   # レーン外(使い捨て)
    pwsh tools/worktree_setup.ps1 -Path ... -Remove             # worktree を片付ける(--force)

  やっていること:
    1. git worktree add(ブランチが無ければ -Base から作る)。
    2. 本体からコピー: src/core/generated/AssetKey.h(gitignore 対象)、third_party/gh-cli(約 40MB、未追跡)。
    3. chcp 65001 の下で configure(Ninja / Release)。次を本体と共有してディスクと時間を節約する:
         -DVCPKG_INSTALLED_DIR=<本体>\build\release\vcpkg_installed  -DVCPKG_MANIFEST_INSTALL=OFF
         -DFETCHCONTENT_SOURCE_DIR_ASSIMP=<本体>\build\release\_deps\assimp-src
    4. 本体に third_party/dlss と third_party/agility があれば、各 worktree へ junction を張る(取得物の二重ダウンロードを避ける。
       -Remove は junction を先に外し、リンク先(本体側)を消さない)。
    5. tools/mcp-server で npm ci(-NoNpm で省略)。
    6. VCPKG_DEFAULT_BINARY_CACHE を共通の固定パス(%USERPROFILE%\dx12-vcpkg-cache。tools/build.ps1 も同じ既定を使う)にそろえる。
    7. ポートを表示する(下の表 $mcpPortsW / $uiPortsW が 1 か所の正。9 レーンで重ならないことも検査する)。
         エンジン MCP: A 8851 / B 8852 / C 8853 / D 8855 / E 8857 / B2 8858 / CF 8859 / F 8850 / G 8854
         UI テスト   : A〜D = 8911〜8914 / E 8916 / B2 8917 / CF 8918 / F 8919 / G 8920
         ドッグフードと E2E 専用は MCP 8856 / UI 8915 でレーンには割り当てない。
         エージェントが tools/kit.ps1 engine-start で使う 8881〜8889 と、MCP フリートの自動割当帯 8860〜8899 も避ける。
         W2 の新レーンのブランチの既定は w2/<名前>(E = av / B2 = bs / CF = cf / F = nbp / G = nbs)。A〜D は従来どおり wave-lane-<x>。
  ビルドは configure 後に `pwsh tools/build.ps1`(PC 全体で直列化される)。本体の build\release は触らない。
#>
param(
    [ValidateSet('A', 'B', 'C', 'D', 'E', 'B2', 'CF', 'F', 'G', '')][string]$Lane = '',
    [string]$Path = '',
    [string]$Branch = '',
    [string]$Base = 'HEAD',   # 本体 worktree の HEAD(実行元 worktree の HEAD ではない)
    [Alias('NoBuild')][switch]$NoConfigure,
    [switch]$NoNpm,
    [switch]$OwnDeps,   # 依存(vcpkg_installed)をレーン専用にする。本体の installed dir が vcpkg.json の overrides と合わないときは自動で有効
    [switch]$WhatIf,   # 何も作らず、予定(ポート / junction / npm ci / バイナリキャッシュ)だけ表示
    [switch]$Remove
)
$ErrorActionPreference = 'Stop'

# 本体(メイン worktree)のルートを求める。worktree の中から呼ばれても本体を指す。
$here = Split-Path -Parent $PSScriptRoot
$common = (git -C $here rev-parse --path-format=absolute --git-common-dir).Trim()
$main = (Split-Path -Parent $common) -replace '/', '\'

if ($Lane) {
    $Lane = $Lane.ToUpper()
    if ($Lane -in @('D', 'F', 'G')) { $NoConfigure = $true }   # NB レーン(NB-T / NB-P / NB-S)はビルドしない
    if (-not $Path)   { $Path = Join-Path (Join-Path (Split-Path -Parent $main) 'dx12-wt') "lane-$($Lane.ToLower())" }
    # A〜D は従来の既定(wave-lane-<x>)のまま。W2 で足したレーンは w2/<名前>。
    $w2Branch = @{ E = 'av'; B2 = 'bs'; CF = 'cf'; F = 'nbp'; G = 'nbs' }
    if (-not $Branch) { $Branch = if ($w2Branch.ContainsKey($Lane)) { "w2/$($w2Branch[$Lane])" } else { "wave-lane-$($Lane.ToLower())" } }
}
if (-not $Path) { Write-Host '[wt] -Lane か -Path を指定してください'; exit 2 }
$Path = [IO.Path]::GetFullPath($Path)
if (-not $Branch) { $Branch = Split-Path -Leaf $Path }

# 本体から junction で共有する取得物（スクリプトが取得する。コミットしない）
$junctionNames = @('third_party\dlss', 'third_party\agility')

if ($Remove) {
    # 登録済みのリンク worktree だけを対象にする(本体や無関係なフォルダは絶対に消さない)。
    if ($Path.TrimEnd('\') -ieq $main.TrimEnd('\')) { Write-Host "[wt] 本体は削除できません: $Path"; exit 2 }
    $registered = @(git -C $main worktree list --porcelain | Where-Object { $_ -like 'worktree *' } |
        ForEach-Object { ($_.Substring(9).Trim() -replace '/', '\').TrimEnd('\') })
    if ($LASTEXITCODE -ne 0) { Write-Host '[wt] git worktree list failed'; exit 1 }
    if ($registered -inotcontains $Path.TrimEnd('\')) {
        Write-Host "[wt] 登録された worktree ではないため削除しません: $Path"
        Write-Host '[wt] (git worktree list で確認。残骸フォルダは手で削除してください)'
        exit 2
    }
    # junction(取得物の共有)を先に外す。リンク先(本体側)は消さない(rmdir はリンクだけを外す)。
    foreach ($j in $junctionNames) {
        $jp = Join-Path $Path $j
        $it = Get-Item -LiteralPath $jp -Force -ErrorAction SilentlyContinue
        if ($it -and ($it.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            cmd /c "rmdir `"$jp`"" | Out-Null
            # 外れたことを確認する。まだ残っていれば、この先の remove / Remove-Item -Recurse がリンク先
            # (本体側の取得物)を消しかねないので、ここで中止する(二重の安全)。
            $left = Get-Item -LiteralPath $jp -Force -ErrorAction SilentlyContinue
            if ($left -and ($left.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                Write-Host "[wt] junction を外せませんでした。本体側を守るため中止します: $jp"
                exit 1
            }
        }
    }
    git -C $main worktree remove --force $Path
    if ($LASTEXITCODE -ne 0) { Write-Host '[wt] git worktree remove failed'; exit 1 }
    # git 成功後に残ったフォルダ(ロック等で消えなかった分)だけ片付ける。
    if (Test-Path $Path) { Remove-Item -Recurse -Force $Path }
    git -C $main worktree prune
    Write-Host "[wt] removed $Path"
    exit 0
}

# ポートの表(ここが 1 か所の正。docs/PARALLEL_WORK.md の表も同じ値)。
#   MCP: 手動用の帯 8850〜8859 の中(8856 はドッグフードと E2E 専用なので使わない)。E / B2 / CF = 8857〜8859、F = 8850、G = 8854。
#        EXEC_W2 の案(8857〜8861)の 8860 / 8861 は MCP フリートの自動割当帯(8860〜8899)に入るので使わない。
#   UI テスト: 8911〜8920(8915 は専用)。フリートの帯の外。
#   エージェントの tools/kit.ps1 engine-start は 8881〜8889 を使うので、どちらの表もそこに掛からない。
$mcpPortsW = @{ A = 8851; B = 8852; C = 8853; D = 8855; E = 8857; B2 = 8858; CF = 8859; F = 8850; G = 8854 }
$uiPortsW  = @{ A = 8911; B = 8912; C = 8913; D = 8914; E = 8916; B2 = 8917; CF = 8918; F = 8919; G = 8920 }
# 表の自己検査: 重複と予約帯(8856 / 8915 の専用ポート、フリート 8860〜8899、kit 8881〜8889)に掛からないこと。
$portProblems = @()
foreach ($tbl in @(@('MCP', $mcpPortsW), @('UI', $uiPortsW))) {
    $seen = @{}
    foreach ($k in ($tbl[1].Keys | Sort-Object)) {
        $v = [int]$tbl[1][$k]
        if ($seen.ContainsKey($v)) { $portProblems += "$($tbl[0]) ポート $v が $($seen[$v]) と $k で重複" } else { $seen[$v] = $k }
        if ($v -in 8856, 8915) { $portProblems += "$($tbl[0]) ポート $v($k)はドッグフード専用" }
        if ($v -ge 8860 -and $v -le 8899) { $portProblems += "$($tbl[0]) ポート $v($k)は MCP フリート / kit の帯(8860〜8899)の中" }
    }
}
if ($portProblems.Count -gt 0) { $portProblems | ForEach-Object { Write-Host "[wt] ポート表の誤り: $_" }; exit 1 }
if ($WhatIf) {
    Write-Host "[wt] WhatIf: path=$Path branch=$Branch configure=$(-not $NoConfigure)"
    if ($Lane) { Write-Host ("[wt] WhatIf: lane {0}: engine MCP port {1}, UI test port {2}" -f $Lane, $mcpPortsW[$Lane], $uiPortsW[$Lane]) }
    Write-Host ("[wt] WhatIf: all lanes: {0}" -f ((($mcpPortsW.Keys | Sort-Object) | ForEach-Object { "{0}=mcp{1}/ui{2}" -f $_, $mcpPortsW[$_], $uiPortsW[$_] }) -join ' '))
    Write-Host ("[wt] WhatIf: ports unique across {0} lanes = True (MCP 8856 / UI 8915 are reserved, fleet 8860-8899 and kit 8881-8889 are avoided)" -f $mcpPortsW.Count)
    foreach ($j in $junctionNames) {
        $src = Join-Path $main $j
        Write-Host ("[wt] WhatIf: junction {0} -> {1} ({2})" -f $j, $src, $(if (Test-Path $src) { 'あり' } else { '本体に無いので張らない' }))
    }
    Write-Host ("[wt] WhatIf: npm ci in tools\mcp-server = {0}" -f (-not $NoNpm))
    $bc = if ($env:VCPKG_DEFAULT_BINARY_CACHE) { $env:VCPKG_DEFAULT_BINARY_CACHE } else { Join-Path $env:USERPROFILE 'dx12-vcpkg-cache' }
    Write-Host "[wt] WhatIf: VCPKG_DEFAULT_BINARY_CACHE=$bc"
    exit 0
}

$sw = [Diagnostics.Stopwatch]::StartNew()
if (Test-Path $Path) { Write-Host "[wt] already exists: $Path (半端な残骸なら -Remove を先に実行)"; exit 2 }

# 事前条件は worktree add の前に確認する(失敗して半端な worktree を残さない)。
$key = 'src\core\generated\AssetKey.h'
if (-not (Test-Path (Join-Path $main $key))) { Write-Host "[wt] 本体に $key が無い(本体を一度 configure してください)"; exit 1 }
$vcpkgInst = Join-Path $main 'build\release\vcpkg_installed'
$assimp = Join-Path $main 'build\release\_deps\assimp-src'
if (-not $NoConfigure) {
    foreach ($p in @($vcpkgInst, $assimp)) { if (-not (Test-Path $p)) { Write-Host "[wt] 本体に $p が無い。本体を先にビルドしてください"; exit 1 } }
}
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Path) | Out-Null

git -C $main show-ref --verify --quiet "refs/heads/$Branch"
if ($LASTEXITCODE -eq 0) { git -C $main worktree add $Path $Branch }
else { git -C $main worktree add -b $Branch $Path $Base }
if ($LASTEXITCODE -ne 0) { Write-Host '[wt] git worktree add failed'; exit 1 }

# 未追跡だがビルドに必要なものを本体からコピーする。
New-Item -ItemType Directory -Force -Path (Split-Path -Parent (Join-Path $Path $key)) | Out-Null
Copy-Item (Join-Path $main $key) (Join-Path $Path $key)
$gh = Join-Path $main 'third_party\gh-cli'
if (Test-Path $gh) { Copy-Item -Recurse -Force $gh (Join-Path $Path 'third_party\gh-cli') }

# ポートの案内（値は上の表。8856 / 8915 はドッグフードと E2E 専用）
$mcpPorts = $mcpPortsW; $uiPorts = $uiPortsW   # 上の表を再利用
if ($Lane) { Write-Host ("[wt] lane {0}: engine MCP port {1}, UI test port {2}" -f $Lane, $mcpPorts[$Lane], $uiPorts[$Lane]) }

# junction（本体に取得物があるときだけ）
foreach ($j in $junctionNames) {
    $src = Join-Path $main $j
    if (Test-Path $src) {
        $dst = Join-Path $Path $j
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
        if (-not (Test-Path $dst)) { cmd /c "mklink /J `"$dst`" `"$src`"" | Out-Null; if ($LASTEXITCODE -eq 0 -and (Test-Path $dst)) { Write-Host "[wt] junction: $j -> $src" } else { Write-Host "[wt] junction 作成に失敗: $j (続行)" } }
    }
}

# npm ci（TS のテストを worktree 単体で走らせるため）
$mcpDir = Join-Path $Path 'tools\mcp-server'
if (-not $NoNpm -and (Test-Path (Join-Path $mcpDir 'package-lock.json')) -and (Get-Command npm -ErrorAction SilentlyContinue)) {
    Push-Location $mcpDir
    try { npm ci --no-audit --no-fund; if ($LASTEXITCODE -ne 0) { Write-Host '[wt] npm ci failed (続行)' } } finally { Pop-Location }
}

# vcpkg のバイナリキャッシュを共通の固定パスにそろえる
if (-not $env:VCPKG_DEFAULT_BINARY_CACHE) { $env:VCPKG_DEFAULT_BINARY_CACHE = Join-Path $env:USERPROFILE 'dx12-vcpkg-cache' }
New-Item -ItemType Directory -Force -Path $env:VCPKG_DEFAULT_BINARY_CACHE | Out-Null

if (-not $NoConfigure) {
    $cache = Join-Path $main 'build\release\CMakeCache.txt'
    $tc = $null
    if (Test-Path $cache) {
        $m = Select-String -Path $cache -Pattern '^CMAKE_TOOLCHAIN_FILE:[A-Z]+=(.+)$' | Select-Object -First 1
        if ($m) { $tc = $m.Matches[0].Groups[1].Value.Trim() }
    }
    if (-not $tc) { if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = Join-Path $env:USERPROFILE 'vcpkg' }; $tc = "$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" }
    # CMake に渡すパスは / 区切りにする(\r や \U が再パースで化けるのを避ける)。
    $tc = $tc -replace '\\', '/'
    $vcpkgInstC = $vcpkgInst -replace '\\', '/'
    $assimpC = $assimp -replace '\\', '/'

    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $vc = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
        cmd /c "`"$vc`" >nul && set" | ForEach-Object {
            if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
        }
    }
    Remove-Item Env:\VSLANG -ErrorAction SilentlyContinue
    try { (Get-Process -Id $PID).PriorityClass = 'BelowNormal' } catch {}
    # vcpkg.json の overrides（依存の版の固定）は VCPKG_MANIFEST_INSTALL=ON のときだけ効く。本体の installed dir が
    # その版になっていないうちは（依存を更新する変更が本体へ入る前後）、本体の dir を共有する(OFF)と古い依存で建ってしまう。
    # そのときは本体の dir を複製してレーン専用にし、ON で configure する（本体は触らない）。
    $ownInst = $null
    try {
        $vj = Get-Content -Raw (Join-Path $Path 'vcpkg.json') | ConvertFrom-Json
        foreach ($o in @($vj.overrides)) {
            $hit = @(Get-ChildItem (Join-Path $vcpkgInst 'vcpkg\info') -Filter ("{0}_{1}_*" -f $o.name, $o.version) -ErrorAction SilentlyContinue)
            if ($hit.Count -eq 0) { $OwnDeps = $true; Write-Host ("[wt] 本体の installed dir に {0} {1} が無い -> レーン専用の依存にする" -f $o.name, $o.version) }
        }
    } catch { Write-Host "[wt] vcpkg.json の overrides を読めない(共有のまま続行): $_" }
    if ($OwnDeps) {
        $ownInst = Join-Path $Path 'build\release\vcpkg_installed'
        New-Item -ItemType Directory -Force -Path $ownInst | Out-Null
        Write-Host "[wt] vcpkg_installed を複製: $ownInst"
        robocopy $vcpkgInst $ownInst /E /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { Write-Host '[wt] vcpkg_installed の複製に失敗'; exit 1 }
        $vcpkgInstC = $ownInst -replace '\\', '/'
    }
    Push-Location $Path
    try {
        $cfg = @('-S', '.', '-B', 'build\release', '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            "-DCMAKE_TOOLCHAIN_FILE=$tc", '-DVCPKG_TARGET_TRIPLET=x64-windows',
            "-DVCPKG_INSTALLED_DIR=$vcpkgInstC", "-DVCPKG_MANIFEST_INSTALL=$(if ($ownInst) { 'ON' } else { 'OFF' })",
            "-DFETCHCONTENT_SOURCE_DIR_ASSIMP=$assimpC")
        $cfg += '-DUNO_DEV_LINK=ON'   # worktree は全部、開発用リンカ設定(/OPT:NOICF /OPT:NOREF /INCREMENTAL)。統合(本体)・ゲート・夜間/リリースは OFF のまま(docs/BUILD_SPEED.md)
        $q = ($cfg | ForEach-Object { "`"$_`"" }) -join ' '
        & cmd /c "chcp 65001>nul && cmake $q"
        if ($LASTEXITCODE -ne 0) { Write-Host '[wt] configure failed'; exit 1 }
    } finally { Pop-Location }
}
Write-Host ("[wt] ready: {0} (branch {1}) in {2:n0}s. 次: cd {0}; pwsh tools/build.ps1" -f $Path, $Branch, $sw.Elapsed.TotalSeconds)
