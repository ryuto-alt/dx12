<#
  dx12 エンジンの標準ビルドラッパー。CPU を使い切らず、複数のエージェント/セッションが
  同時にビルドしても潰し合わないようにする。ビルドは必ずこれ経由で行う。

    pwsh tools/build.ps1                     # DX12Engine だけ Release 増分ビルド(テストは建てない)
    pwsh tools/build.ps1 -Target GameRuntime # ターゲット指定(複数可: -Target DX12Engine,GameRuntime)
    pwsh tools/build.ps1 -Tests              # 全ターゲット(テスト exe 含む)
    pwsh tools/build.ps1 -Tests -NoGameRuntime # 反復用: 全ターゲットから GameRuntime だけを外す(UnoAllNoGameRuntime)
    pwsh tools/build.ps1 -Jobs 8             # 並列数を明示(既定 = 論理コア/2, 最大 12)
    pwsh tools/build.ps1 -Dir build\tracy    # 別ビルドディレクトリ
    pwsh tools/build.ps1 -Dlss require       # DLSS SDK が無ければ失敗(終了コード 3)。夜間ビルドと公式リリース用
    pwsh tools/build.ps1 -Dlss off           # DLSS を入れない(-DUNO_ENABLE_DLSS=OFF)
    pwsh tools/build.ps1 -SlotProbe 15       # テスト用: 本番と同じ手順でロックを取り、スロット番号を出して 15 秒待つだけ(cmake なし)

  -NoGameRuntime(-Tests と併用。レーンの反復用):
    GameRuntime(PCH 6 秒 + 最長のリンク 12〜25 秒、約 1GB)を建てない。既定は従来どおり含める
    (統合・ゲート・build_game の UI テストは GameRuntime.exe を使うので、これを付けないこと。付けると古い GameRuntime のまま緑になり得る)。
    -Tests なしで付けても何も変わらない(ターゲット指定が優先)。UnoAllNoGameRuntime が無い古い構成なら自動で全部を建てる。

  -Dlss auto|require|off (既定 auto):
    auto    … SDK(third_party/dlss。pwsh tools/fetch_dlss.ps1 で取得)があれば DLSS 付き。無ければビルドの最後に
              「DLSS: OFF」を枠付きで表示し、DLSS 無しで成功する。
    require … SDK が無ければビルドせず終了コード 3。ビルド後に exe の隣へ nvngx_dlss.dll が無くても 3。
    off     … DLSS を入れない。古い nvngx_dlss.dll が出力に残っていれば消す。
    ゴールデンとショーケースは決定論モードで常に DLSS OFF なので、どのモードでも結果は同じ。

  やっていること:
    1. 名前付き Mutex で同時ビルド数を制限する(既定 2 本。環境変数 DX12_BUILD_SLOTS=1..3)。
       - スロット: Global\dx12-build(スロット 1。旧版 build.ps1 はこれだけを取る)と Global\dx12-build-<k>(k>=2)。
         利用者が操作中はビルド 1 本、10 分以上操作が無いときだけ 2 本目を Idle 優先度で走らせる。
         スロット 2 以降は「最後の入力から DX12_BUILD_IDLE_MIN 分(既定 10)以上」かつ
         「空き物理メモリが DX12_BUILD_MIN_FREE_GB(既定 8)以上」のときだけ取る。
         スロット 2 以降のビルドは Idle 優先度・-j 8(-Jobs で上書き可)。スロット 1 は BelowNormal・従来の -j。
         ★E コア 2 本目: 操作中でも、空き物理メモリが DX12_BUILD_ECORE_MIN_FREE_GB(既定 10)以上なら 2 本目を取れる。
           この 2 本目は E コア(GetLogicalProcessorInformationEx の EfficiencyClass が最小のコア)だけにアフィニティを固定し、
           Idle 優先度・-j 10(-Jobs で上書き可)で走る。アフィニティは build.ps1 自身のプロセスに設定するので、
           cmake / ninja / cl.exe / link.exe の子プロセスへ継承される。E コアが検出できない(全コア同じ)ときは使わない。
           DX12_BUILD_ECORE_SLOT=0 で無効(従来どおり、操作中は 1 本)。
         ミューテックスの名前とプロトコルは従来のまま(旧版 build.ps1 は操作中は 1 本と解釈して待つだけ)。
         (テスト用: DX12_BUILD_FAKE_IDLE_SEC で「最後の入力からの秒数」を差し替え)
       - 先にビルドディレクトリ単位の Mutex(Global\dx12-build-dir-<パスの SHA1 先頭16桁>)と
         <Dir>\.build-in-progress(PID。旧版は書かない)で、同じディレクトリを同時に建てないようにする。
       - 待っている間は待機中と表示する(30 秒ごとに各スロットの状態)。
       - 接頭辞は DX12_BUILD_SLOT_PREFIX で差し替え可(テスト用。既定 Global\dx12-build)。
    2. プロセス優先度を BelowNormal にする(cl.exe / link.exe に継承される)。PC 操作が重くならない。
    3. 並列数を制限(-j)し、Ninja の負荷平均制限(-l)も付ける。
    4. vcvars64 を自動で読み込む(通常の PowerShell / bash から直接呼べる)。
    5. ビルドは chcp 65001 下で走らせ、前後で #deps 0 を検査・報告する。
       検査は .ninja_deps が前回の「異常 0 件」の確認から変わったときだけ走る(何もしないビルドでは走らない)。
       ビルド前の検査はスロット取得の前、ビルド後の検査はスロット解放の後(他のビルドを待たせない)。
       検出時に clean するのはビルド前の検査だけ。意味(#deps 0 の obj を 1 度だけ clean して直す)は変えていない。
    6. vcvars64 の環境は %LOCALAPPDATA%\dx12-build-cache にキャッシュする(tools/lib/BuildEnv.psm1。VS を更新すれば自動で作り直す)。
       DX12_BUILD_NO_VCVARS_CACHE=1 でキャッシュを使わない。
    7. 所要時間を表示。終了コードは cmake の終了コードをそのまま返す。
#>
param(
    [string[]]$Target = @('DX12Engine'),
    [string]$Dir = 'build\release',
    [int]$Jobs = 0,
    [switch]$Tests,
    [switch]$NoGameRuntime,
    [switch]$KeepGoing,   # ninja -k 0: 失敗があっても建てられるものは全部建てる(失敗の一覧を一度に取りたいとき)
    [int]$WaitMinutes = 40,
    [int]$SlotProbe = 0,
    [ValidateSet('auto', 'require', 'off')][string]$Dlss = 'auto'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
Import-Module (Join-Path $PSScriptRoot 'lib\BuildEnv.psm1') -Force

# --- DLSS SDK の有無（CMakeLists.txt の UNO_DLSS_ACTIVE と同じ 3 ファイルで判定する）
$dlssSdk = Join-Path $root 'third_party\dlss'
# 構成済みなら CMake キャッシュの UNO_DLSS_SDK_DIR（ユーザーが差し替え可能）を優先する
$dirFull = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $Dir))
$dlssCache = Join-Path $dirFull 'CMakeCache.txt'
if (Test-Path $dlssCache) {
    $sd = Select-String -Path $dlssCache -Pattern '^UNO_DLSS_SDK_DIR:[A-Z]+=(.+)$' | Select-Object -First 1
    if ($sd) { $dlssSdk = $sd.Matches[0].Groups[1].Value.Trim() -replace '/', '\' }
}
$sdkPresent = (Test-Path (Join-Path $dlssSdk 'include\nvsdk_ngx_helpers.h')) -and
              (Test-Path (Join-Path $dlssSdk 'lib\Windows_x86_64\x64\nvsdk_ngx_d.lib')) -and
              (Test-Path (Join-Path $dlssSdk 'lib\Windows_x86_64\rel\nvngx_dlss.dll'))
if ($Dlss -eq 'require' -and -not $sdkPresent) {
    Write-Host '[build] -Dlss require: DLSS SDK (third_party/dlss) が無い。pwsh tools/fetch_dlss.ps1 で取得してから実行して'
    exit 3
}
$dlssWanted = ($Dlss -ne 'off') -and $sdkPresent   # このビルドで DLSS が有効になるはずか

# --- 並列数: 論理コアの半分、最大 12（16GB 機で cl 1本が最大 ~1GB 使うため）
$jobsExplicit = $Jobs -gt 0
if ($Jobs -le 0) {
    $logical = [Environment]::ProcessorCount
    $Jobs = [Math]::Max(2, [Math]::Min(12, [int]($logical / 2)))
}

# --- 1. 排他ロック: ビルドディレクトリ単位のロック + 最大 N 個の「スロット」(同時ビルド数)
#   スロット 1 は旧名 Global\dx12-build のまま(旧版 build.ps1 / nightly.ps1 はスロット 1 だけを取る)。
#   スロット k>=2 は Global\dx12-build-<k>。接頭辞は DX12_BUILD_SLOT_PREFIX で差し替え可(テスト用)。
$slotPrefix = if ($env:DX12_BUILD_SLOT_PREFIX) { $env:DX12_BUILD_SLOT_PREFIX } else { 'Global\dx12-build' }
$slotCount = 2
if ($env:DX12_BUILD_SLOTS -match '^\d+$') { $slotCount = [Math]::Max(1, [Math]::Min(3, [int]$env:DX12_BUILD_SLOTS)) }
$idleMinMin = 10.0
if ($env:DX12_BUILD_IDLE_MIN -match '^\d+(\.\d+)?$') { $idleMinMin = [double]$env:DX12_BUILD_IDLE_MIN }
$minFreeGb = 8.0
if ($env:DX12_BUILD_MIN_FREE_GB -match '^\d+(\.\d+)?$') { $minFreeGb = [double]$env:DX12_BUILD_MIN_FREE_GB }

$ecoreEnabled = $env:DX12_BUILD_ECORE_SLOT -ne '0'
$ecoreMinFreeGb = 10.0
if ($env:DX12_BUILD_ECORE_MIN_FREE_GB -match '^\d+(\.\d+)?$') { $ecoreMinFreeGb = [double]$env:DX12_BUILD_ECORE_MIN_FREE_GB }
$slotMode = 'normal'   # normal / idle(離席中の 2 本目) / ecore(操作中の E コア 2 本目)

$dirMutex = $null; $dirGot = $false
$slotMutexes = @(); $slotGot = 0       # $slotGot = 取れたスロット番号(0 = 未取得)
$markerPath = Join-Path $dirFull '.build-in-progress'; $markerWritten = $false
$sw = [Diagnostics.Stopwatch]::StartNew()

# Mutex を取る。放棄された Mutex(前のビルドが異常終了)も取得扱いにする。
function Enter-BuildMutex([System.Threading.Mutex]$m, [int]$ms, [string]$what) {
    try { return $m.WaitOne($ms) }
    catch [System.Threading.AbandonedMutexException] {
        Write-Host "[build] note: $what was abandoned by a crashed build. taking it over"
        return $true
    }
}
# 最後のキー/マウス入力からの経過秒。取れなければ 0(= 操作中扱いで安全側)。DX12_BUILD_FAKE_IDLE_SEC で差し替え可
function Get-UserIdleSec {
    if ($env:DX12_BUILD_FAKE_IDLE_SEC -match '^\d+(\.\d+)?$') { return [double]$env:DX12_BUILD_FAKE_IDLE_SEC }
    try {
        if (-not ('Dx12BuildIdle' -as [type])) {
            Add-Type -Name 'Dx12BuildIdle' -Namespace 'Dx12' -MemberDefinition @'
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)] public struct LASTINPUTINFO { public uint cbSize; public uint dwTime; }
[System.Runtime.InteropServices.DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LASTINPUTINFO p);
public static double IdleSec() {
    LASTINPUTINFO li = new LASTINPUTINFO(); li.cbSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf(typeof(LASTINPUTINFO));
    if (!GetLastInputInfo(ref li)) return 0;
    uint now = unchecked((uint)Environment.TickCount64);
    return unchecked(now - li.dwTime) / 1000.0;
}
'@
        }
        return [Dx12.Dx12BuildIdle]::IdleSec()
    } catch { return 0 }
}
# E コアのアフィニティマスク(グループ 0)。取れない / 全コア同じ効率クラスなら 0
function Get-EcoreMask {
    try {
        if (-not ('Dx12BuildCpu' -as [type])) {
            Add-Type -Name 'Dx12BuildCpu' -Namespace 'Dx12' -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError=true)] static extern bool GetLogicalProcessorInformationEx(int rel, IntPtr buf, ref int len);
public static ulong EcoreMask() {
    int len = 0; GetLogicalProcessorInformationEx(0, IntPtr.Zero, ref len);
    if (len <= 0) return 0;
    IntPtr buf = System.Runtime.InteropServices.Marshal.AllocHGlobal(len);
    try {
        if (!GetLogicalProcessorInformationEx(0, buf, ref len)) return 0;
        int off = 0; int minCls = 255, maxCls = 0;
        var items = new System.Collections.Generic.List<ulong[]>();
        while (off < len) {
            int rel = System.Runtime.InteropServices.Marshal.ReadInt32(buf, off); int size = System.Runtime.InteropServices.Marshal.ReadInt32(buf, off + 4);
            if (rel == 0) {
                // PROCESSOR_RELATIONSHIP: Flags(1) EfficiencyClass(1) Reserved(20) GroupCount(2) GroupMask[] { KAFFINITY Mask(8) WORD Group(2) pad(6) }
                int cls = System.Runtime.InteropServices.Marshal.ReadByte(buf, off + 9);
                int groups = System.Runtime.InteropServices.Marshal.ReadInt16(buf, off + 30);
                if (groups >= 1) {
                    ulong mask = unchecked((ulong)System.Runtime.InteropServices.Marshal.ReadInt64(buf, off + 32));
                    int grp = System.Runtime.InteropServices.Marshal.ReadInt16(buf, off + 40);
                    if (grp == 0) { items.Add(new ulong[] { (ulong)cls, mask }); if (cls < minCls) minCls = cls; if (cls > maxCls) maxCls = cls; }
                }
            }
            if (size <= 0) break;
            off += size;
        }
        if (maxCls == minCls) return 0;
        ulong r = 0; foreach (var it in items) if ((int)it[0] == minCls) r |= it[1];
        return r;
    } finally { System.Runtime.InteropServices.Marshal.FreeHGlobal(buf); }
}
'@
        }
        return [uint64][Dx12.Dx12BuildCpu]::EcoreMask()
    } catch { return [uint64]0 }
}
function Get-FreePhysicalGb {
    try { return [double](Get-CimInstance Win32_OperatingSystem -Property FreePhysicalMemory).FreePhysicalMemory / 1MB } catch { return 1e9 }
}
function Test-MarkerBusy([string]$path) {
    # 別プロセスが同じディレクトリをビルド中なら true(マーカーの PID が生きている)。旧版はマーカーを書かない
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    try { $raw = (Get-Content -LiteralPath $path -Raw -ErrorAction Stop).Trim() } catch { return $false }
    if ($raw -notmatch '^\d+$' -or [int]$raw -eq $PID) { return $false }
    return [bool](Get-Process -Id ([int]$raw) -ErrorAction SilentlyContinue)
}

try {
    $deadline = [DateTime]::UtcNow.AddMinutes($WaitMinutes)
    $announced = $false
    function Wait-Announce { if (-not $script:announced) { $script:announced = $true; Write-Host "[build] another build is running. waiting for the lock (up to $WaitMinutes min)..." } }

    # 1a. ディレクトリ単位のロック(同じディレクトリを同時に建てない)
    $dirHash = [BitConverter]::ToString([Security.Cryptography.SHA1]::HashData([Text.Encoding]::UTF8.GetBytes($dirFull.ToLowerInvariant()))).Replace('-', '').ToLowerInvariant().Substring(0, 16)
    $dirMutex = [System.Threading.Mutex]::new($false, "$slotPrefix-dir-$dirHash")
    if (-not (Enter-BuildMutex $dirMutex 0 'dir lock')) {
        Wait-Announce
        Write-Host "[build] same build dir is being built by another process. waiting..."
        $left = [int][Math]::Max(0, ($deadline - [DateTime]::UtcNow).TotalMilliseconds)
        if (-not (Enter-BuildMutex $dirMutex $left 'dir lock')) { Write-Host "[build] lock timeout"; exit 3 }
    }
    $dirGot = $true
    # 旧版(マーカーを書かない)との移行期の競合は残る。各レーンは自分の worktree のディレクトリを建てるので許容。
    while (Test-MarkerBusy $markerPath) {
        Wait-Announce
        if ([DateTime]::UtcNow -ge $deadline) { Write-Host "[build] lock timeout"; exit 3 }
        Start-Sleep -Seconds 3
    }

    # --- 事前: ninja の場所と #deps 0 検査(スロットの外。ディレクトリ単位のロックだけは持っている)
    # `#deps 0` の .obj のうち、本当に依存が欠落しているものだけを返す。
    # システムヘッダだけを include する TU は ninja が(INCLUDE 配下を除外するため)正当に #deps 0 になる。
    # ソースに `#include "..."`(プロジェクトヘッダ)がある obj だけを異常とみなす。
    function Get-BrokenDepObjs($ninjaExe, $dir) {
        $zero = @(& $ninjaExe -C $dir -t deps 2>$null | Where-Object { $_ -match '^(.+\.obj): #deps 0,.*\(VALID\)' -and $_ -notmatch '(^|[\/])_deps[\/]' } |   # .ddi(C++20 モジュール走査)の #deps 0 は正常なので .obj だけ。_deps/(外部ライブラリ)は対象外
                  ForEach-Object { $Matches[1] })
        foreach ($o in $zero) {
            $src = & $ninjaExe -C $dir -t query $o 2>$null | Where-Object { $_ -match '^\s{4}(\S.*\.(cpp|cc|cxx|c))\s*$' } | Select-Object -First 1
            if ($src -match '^\s{4}(\S.*)$') {
                $sp = $Matches[1]
                if (-not [IO.Path]::IsPathRooted($sp)) { $sp = Join-Path (Join-Path $root $dir) $sp }
                if ((Test-Path -LiteralPath $sp) -and -not (Select-String -LiteralPath $sp -Pattern '^\s*#\s*include\s*"' -Quiet)) { continue }
            }
            $o
        }
    }

    # `#deps 0` の obj を検出し、あれば一度だけ clean して再コンパイルさせる(次回以降は依存が正しく記録される)。
    $cache = Join-Path (Join-Path $root $Dir) 'CMakeCache.txt'
    $ninja = $null
    if (Test-Path $cache) {
        $m = Select-String -Path $cache -Pattern '^CMAKE_MAKE_PROGRAM:[A-Z]+=(.+)$' | Select-Object -First 1
        if ($m) { $ninja = $m.Matches[0].Groups[1].Value.Trim() }
    }
    $depsSigBefore = Get-NinjaDepsSig $dirFull
    if ($SlotProbe -le 0 -and $ninja -and (Test-Path $ninja)) {
        try { (Get-Process -Id $PID).PriorityClass = 'BelowNormal' } catch {}
        if (Test-DepsCheckNeeded $dirFull) {
            $bad = @(Get-BrokenDepObjs $ninja $Dir)
            if ($bad.Count -gt 0) {
                Write-Host "[build] WARNING: $($bad.Count) objects have no header deps (#deps 0). cleaning them once so they rebuild with correct deps."
                $bad | ForEach-Object -Begin { $batch = @() } -Process {
                    $batch += $_
                    if ($batch.Count -ge 50) { & $ninja -C $Dir -t clean @batch 2>$null | Out-Null; $batch = @() }
                } -End { if ($batch.Count -gt 0) { & $ninja -C $Dir -t clean @batch 2>$null | Out-Null } }
                $depsSigBefore = ''   # clean したので、ビルド後に必ず検査し直す
            }
        } else { Write-Host '[build] #deps check: skipped (.ninja_deps unchanged since the last clean check)' }
    }

    # 1b. スロット取得: 1..N を WaitOne(0) で順に試す。k>=2 は空きメモリが足りるときだけ。3 秒ごとにポーリング
    for ($k = 1; $k -le $slotCount; $k++) {
        $name = if ($k -eq 1) { $slotPrefix } else { "$slotPrefix-$k" }
        $slotMutexes += , [System.Threading.Mutex]::new($false, $name)
    }
    $lastReport = [DateTime]::UtcNow
    $ecoreMask = [uint64]0
    if ($ecoreEnabled -and $slotCount -ge 2) { $ecoreMask = Get-EcoreMask }
    while ($slotGot -eq 0) {
        $state = @()
        for ($k = 1; $k -le $slotCount; $k++) {
            $mode = 'normal'
            if ($k -ge 2) {
                $idle = Get-UserIdleSec
                $free = Get-FreePhysicalGb
                if ($idle -ge $idleMinMin * 60 -and $free -ge $minFreeGb) { $mode = 'idle' }
                elseif ($ecoreMask -ne 0 -and $free -ge $ecoreMinFreeGb) { $mode = 'ecore' }
                else {
                    if ($idle -lt $idleMinMin * 60) { $state += ("slot {0} not used: user active (idle {1:n0}s < {2:n0}s)" -f $k, $idle, ($idleMinMin * 60)) }
                    else { $state += ("slot {0} not used: low memory (free {1:n1} GB < {2:n1} GB)" -f $k, $free, $minFreeGb) }
                    if ($ecoreEnabled -and $ecoreMask -ne 0 -and $free -lt $ecoreMinFreeGb) { $state[-1] += (" / e-core slot: low memory (free {0:n1} GB < {1:n1} GB)" -f $free, $ecoreMinFreeGb) }
                    continue
                }
            }
            if (Enter-BuildMutex $slotMutexes[$k - 1] 0 "slot $k") { $slotGot = $k; $slotMode = $mode; break }
            $state += "slot $k busy"
        }
        if ($slotGot -ne 0) { break }
        Wait-Announce
        if ([DateTime]::UtcNow -ge $deadline) { Write-Host "[build] lock timeout"; exit 3 }
        if (([DateTime]::UtcNow - $lastReport).TotalSeconds -ge 30) {
            Write-Host ("[build] waiting {0:n0}s: {1}" -f $sw.Elapsed.TotalSeconds, ($state -join ', '))
            $lastReport = [DateTime]::UtcNow
        }
        Start-Sleep -Seconds 3
    }
    if ($announced) { Write-Host ("[build] lock acquired after {0:n0}s" -f $sw.Elapsed.TotalSeconds) }
    Write-Host "[build] slot $slotGot/$slotCount (mode=$slotMode)"
    # スロット 2 以降は -Jobs 未指定なら -j 8(E コアの 2 本目は -j 10。利用者が戻ってきても影響を小さくする)
    if (-not $jobsExplicit -and $slotGot -ge 2) { $Jobs = if ($slotMode -eq 'ecore') { 10 } else { 8 } }
    # 並列数の方針(docs/BUILD_SPEED.md): スロット 1 で -Jobs 未指定のとき
    #   離席中(最後の入力から $idleMinMin 分以上)= 論理コア-4(i7-14700F なら 24)。操作中 = 従来どおり min(12, 論理コア/2)。
    #   どちらも「空き物理メモリ / 1.5GB」(cl 1 本の実測ピーク ~1.5GB。sol2 / PCH の TU はもっと食う)で上限をかける。
    #   スロット 2 以降・E コアの 2 本目(上の固定値)と明示 -Jobs も、メモリの上限だけは守る(明示 -Jobs は上限を超えるとき警告して下げる)。
    $jobsWhy = if ($jobsExplicit) { 'explicit -Jobs' } elseif ($slotGot -ge 2) { "slot $slotGot ($slotMode)" } else { 'user active' }
    if (-not $jobsExplicit -and $slotGot -eq 1) {
        $idleNow = Get-UserIdleSec
        if ($idleNow -ge $idleMinMin * 60) {
            $Jobs = [Math]::Max(2, [Environment]::ProcessorCount - 4)
            $jobsWhy = ('user idle {0:n0}s >= {1:n0}s: logical-4' -f $idleNow, ($idleMinMin * 60))
        } else { $jobsWhy = ('user active (idle {0:n0}s): min(12, logical/2)' -f $idleNow) }
    }
    $gbPerJob = 1.5
    if ($env:DX12_BUILD_GB_PER_JOB -match '^\d+(\.\d+)?$') { $gbPerJob = [double]$env:DX12_BUILD_GB_PER_JOB }
    $freeNow = Get-FreePhysicalGb
    $ramCap = [Math]::Max(2, [int][Math]::Floor($freeNow / $gbPerJob))
    if ($Jobs -gt $ramCap) {
        $jobsWhy += ('; capped by free RAM {0:n1} GB / {1:n1} GB = {2}' -f $freeNow, $gbPerJob, $ramCap)
        $Jobs = $ramCap
    }
    Write-Host ("[build] jobs={0} ({1})" -f $Jobs, $jobsWhy)
    $prio = if ($slotGot -ge 2) { 'Idle' } else { 'BelowNormal' }

    # マーカー(ディレクトリが既にある場合だけ。無ければ cmake が作るので省略)
    if (Test-Path -LiteralPath $dirFull) { try { Set-Content -LiteralPath $markerPath -Value $PID -NoNewline; $markerWritten = $true } catch {} }

    # -SlotProbe: ロックの取り方を本番と同じにして、スロット番号を出して待つだけ(cmake は動かさない)
    if ($SlotProbe -gt 0) {
        $t0 = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
        Write-Host "PROBE mode=$slotMode ecoreMask=0x$($ecoreMask.ToString('x')) slot=$slotGot/$slotCount acquired=$t0 waited=$([int]$sw.Elapsed.TotalSeconds)"
        Start-Sleep -Seconds $SlotProbe
        Write-Host "PROBE released=$([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds())"
        exit 0
    }

    # --- 2. 優先度を下げる（子プロセスに継承される。スロット 2 以降は Idle）
    try { (Get-Process -Id $PID).PriorityClass = $prio } catch {}
    # E コアの 2 本目: 自プロセスのアフィニティを E コアだけにする(cmake / ninja / cl / link へ継承される)
    if ($slotMode -eq 'ecore') {
        try { (Get-Process -Id $PID).ProcessorAffinity = [IntPtr][int64]$ecoreMask; Write-Host ("[build] e-core slot: affinity 0x{0:x} (jobs={1})" -f $ecoreMask, $Jobs) }
        catch { Write-Host "[build] e-core affinity FAILED: $($_.Exception.Message)" }
    }

    # --- 4. vcvars64 を取り込む
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $vc = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
        if (-not (Test-Path $vc)) { Write-Host "[build] vcvars64.bat not found: $vc"; exit 2 }
        # vcvars64.bat が呼ぶ vswhere.exe は Installer ディレクトリが PATH に無いと「認識されていません」を出すので足しておく
        $vsInstaller = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'
        if ((Test-Path $vsInstaller) -and ($env:PATH -notlike "*$vsInstaller*")) { $env:PATH = "$env:PATH;$vsInstaller" }
        $vr = Import-VcvarsEnv -VcPath $vc
        Write-Host ("[build] vcvars64: {0} ({1:n1}s)" -f $(if ($vr.Hit) { 'cache hit' } else { 'loaded and cached' }), $vr.Seconds)
    }
    # ccache が PATH に無ければ %USERPROFILE%\tools\ccache を足す(ユーザー PATH 更新前に起動したシェル・ssh・タスクからでも
    # configure と ninja の自動 re-configure が ccache を見つけられるように。cmake/UnoCcache.cmake も同じ場所を探す)
    if (-not (Get-Command ccache -ErrorAction SilentlyContinue)) {
        $ccDir = Join-Path $env:USERPROFILE 'tools\ccache'
        if (Test-Path -LiteralPath (Join-Path $ccDir 'ccache.exe')) { $env:PATH = "$env:PATH;$ccDir" }
    }
    if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = Join-Path $env:USERPROFILE 'vcpkg' }
    # vcpkg のバイナリキャッシュは全 worktree で共通の固定パス(ninja の自動 re-configure にも効く)
    if (-not $env:VCPKG_DEFAULT_BINARY_CACHE) { $env:VCPKG_DEFAULT_BINARY_CACHE = Join-Path $env:USERPROFILE 'dx12-vcpkg-cache' }
    New-Item -ItemType Directory -Force -Path $env:VCPKG_DEFAULT_BINARY_CACHE | Out-Null

    # cl.exe の /showIncludes はコンソールのコードページで出る。CMake は configure 時の出力を UTF-8 で
    # rules.ninja の msvc_deps_prefix に書くので、ビルドも chcp 65001 で走らせて一致させる(下の cmd /c 参照)。
    # 一致しないと ninja が依存を 1 つも記録せず(.ninja_deps に `#deps 0`)、ヘッダを変えても再コンパイルされない。
    # VSLANG=1033 は使わない(configure 側の prefix とずれる原因になるため)。
    Remove-Item Env:\VSLANG -ErrorAction SilentlyContinue

    # rules.ninja の msvc_deps_prefix が UTF-8 で書かれているか確認する(CP932 だと 83 81 83 82 ... で不正な UTF-8)。
    $rules = Join-Path (Join-Path (Join-Path $root $Dir) 'CMakeFiles') 'rules.ninja'
    if (Test-Path $rules) {
        $line = [IO.File]::ReadAllLines($rules, [Text.Encoding]::Latin1) | Where-Object { $_ -match '^\s*msvc_deps_prefix\s*=' } | Select-Object -First 1
        if ($line) {
            $bytes = [Text.Encoding]::Latin1.GetBytes($line)
            $prefixOk = $false
            try {
                $strict = [Text.UTF8Encoding]::new($false, $true)
                $txt = $strict.GetString($bytes)
                # 日本語 MSVC の既定「メモ: インクルード ファイル:」(UTF-8)、または少なくとも非 ASCII の UTF-8 であること。
                # ASCII のみ(英語ロケール)の prefix は chcp 65001 でも同一なので問題ない。
                $jp = [string]::new([char[]](0x30E1,0x30E2,0x3A))   # "メモ:"
                $prefixOk = $txt.Contains($jp) -or ($txt -notmatch '[^\x00-\x7F]' -and $txt -match 'Note: including file:')
            } catch { $prefixOk = $false }
            if (-not $prefixOk) {
                Write-Host "[build] WARNING: msvc_deps_prefix in rules.ninja is not the expected UTF-8 'メモ: インクルード ファイル:' (configured under another codepage?). Header deps would show '#deps 0'. Re-run configure under 'chcp 65001'."
            }
        }
    }

    # --- 3a. DLSS の状態が前回の configure と違うときだけ構成し直す（UNO_ENABLE_DLSS と SDK の有無は configure で決まる）
    $dlssMarker = Join-Path (Join-Path $root $Dir) '.uno_dlss_configured'
    # 要求(-Dlss)も含めて記録する: ON / OFF:nosdk（SDK 無しで OFF）/ OFF:off（-Dlss off）
    $dlssWant = if ($dlssWanted) { 'ON' } elseif ($Dlss -eq 'off') { 'OFF:off' } else { 'OFF:nosdk' }
    # 注: マーカーが無い既存ビルドは最初の 1 回だけ（状態が同じでも）構成し直す。未構成のディレクトリは build.ps1 が configure しないので -Dlss off は効かない。
    # -Dlss require で SDK 無しの終了コード 3 はロック待ちタイムアウトと同じ。ログの "[build] -Dlss require" 行で見分ける。
    $dlssHave = ''
    if (Test-Path $dlssMarker) { $raw = Get-Content $dlssMarker -Raw; if ($raw) { $dlssHave = $raw.Trim() } }
    if ((Test-Path $cache) -and $dlssHave -ne $dlssWant) {
        $enableFlag = if ($Dlss -eq 'off') { 'OFF' } else { 'ON' }
        Write-Host "[build] DLSS configure state: '$dlssHave' -> '$dlssWant' (UNO_ENABLE_DLSS=$enableFlag). reconfiguring..."
        & cmd /c "chcp 65001>nul && cmake -S . -B `"$Dir`" -DUNO_ENABLE_DLSS=$enableFlag"
        if ($LASTEXITCODE -ne 0) { Write-Host "[build] reconfigure FAILED (exit $LASTEXITCODE)"; exit $LASTEXITCODE }
        Set-Content -Path $dlssMarker -Value $dlssWant -NoNewline
    }

    # --- 3. ビルド
    $args2 = @('--build', $Dir, '-j', $Jobs)
    if (-not $Tests) { foreach ($t in $Target) { $args2 += @('--target', $t) } }
    elseif ($NoGameRuntime) {
        # UnoAllNoGameRuntime は cmake/UnoDevBuild.cmake(あれば使う。無い構成なら全部を建てる)
        $hasIter = (Test-Path $dlssCache) -and (Select-String -Path (Join-Path $dirFull 'build.ninja') -Pattern '^build UnoAllNoGameRuntime:' -Quiet -ErrorAction SilentlyContinue)
        if ($hasIter) { $args2 += @('--target', 'UnoAllNoGameRuntime') } else { Write-Host '[build] -NoGameRuntime: UnoAllNoGameRuntime target not configured yet; building everything' }
    }
    $args2 += @('--', '-l', ([Environment]::ProcessorCount - 2))
    if ($KeepGoing) { $args2 += @('-k', '0') }
    Write-Host "[build] cmake $($args2 -join ' ')  (jobs=$Jobs, priority=$prio$(if ($slotMode -eq 'ecore') { ', e-core affinity' }))"
    # ccache の命中数(ビルド前後の差。他のビルドも同じキャッシュを使うので、同時に走っていると混ざる)
    function Get-CcacheCounters {
        $d = if ($env:UNO_CCACHE_DIR) { $env:UNO_CCACHE_DIR } else { Join-Path $env:USERPROFILE '.cache\uno-ccache' }
        if (-not (Get-Command ccache -ErrorAction SilentlyContinue) -or -not (Test-Path $d)) { return $null }
        $h = @{}
        try {
            $env:CCACHE_DIR = $d
            foreach ($l in (& ccache --print-stats 2>$null)) { if ($l -match '^(\w+)\t(\d+)') { $h[$Matches[1]] = [int64]$Matches[2] } }
        } catch { return $null }
        return $h
    }
    $ccBefore = Get-CcacheCounters
    # pdb は増分リンクのたびに太り、4GB に達するとリンクが LNK1140 で落ちる。3GB を超えていたら、リンクの前にその pdb だけをどける(docs/BUILD_SPEED.md §12.8)。
    # 対象は同じ名前の exe / dll が隣にある物(= この木のリンクの成果物)だけ。何をリンクし直すかは事前に分からない(ninja の予行は glob の確認で止まる)ので、
    # いったん .pdb.fat へ名前を変え、ビルドのあとで、新しい pdb ができていれば消し、できていなければ(リンクしていない)元に戻す。
    $fatPdbs = @(Get-ChildItem -Path $dirFull -Include *.pdb, *.pdb.fat -File -Recurse -Depth 3 -ErrorAction SilentlyContinue | Where-Object {
        $_.FullName -notmatch '\\(vcpkg_installed|_deps|CMakeFiles)\\' -and ($_.Extension -eq '.fat' -or $_.Length -gt 3GB) } | ForEach-Object {
        $pdb = $_.FullName -replace '\.fat$', ''
        if ((Test-Path -LiteralPath ([IO.Path]::ChangeExtension($pdb, '.exe'))) -or (Test-Path -LiteralPath ([IO.Path]::ChangeExtension($pdb, '.dll')))) {
            try { if ($_.Extension -ne '.fat') { Move-Item -LiteralPath $pdb -Destination "$pdb.fat" -Force -ErrorAction Stop }; $pdb }      # .fat は前のビルドが途中で切れた残り
            catch { Write-Host "[build] WARNING: $($_.TargetObject) が 3GB を超えているが、どけられない: $($_.Exception.Message)" }
        } } | Select-Object -Unique)
    $bsw = [Diagnostics.Stopwatch]::StartNew()
    $cmdArgs =($args2 | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' '
    $oldCp = $null
    try { $oldCp = ((& cmd /c chcp 2>$null) -replace '\D', '') } catch {}
    # 出力は流しながら溜める(LNK1235 の自動復旧用)。cmd は chcp 65001 下なので、受け取る側も UTF-8 にして表示を壊さない。
    $oldOutEnc = [Console]::OutputEncoding
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    $buildOut = [Collections.Generic.List[string]]::new()
    try {
        & cmd /c "chcp 65001>nul && cmake $cmdArgs" 2>&1 | ForEach-Object { $s = [string]$_; $buildOut.Add($s); $s }
        $code = $LASTEXITCODE
        # LNK1235(COFF シンボル テーブルが壊れている): ライブラリ(CoreApp.lib など)の中身の構成が変わった最初のリンクで、
        # 開発リンク(/INCREMENTAL)の .ilk を引き継いだ増分リンクが出す。ライブラリは壊れていない(同じ入力でも .ilk が無ければ通る)。
        # .ilk を消して 1 回だけ建て直す(docs/BUILD_SPEED.md §12.6)。
        if ($code -ne 0 -and ($buildOut | Where-Object { $_ -match 'LNK1235' } | Select-Object -First 1)) {
            $ilks = @(Get-ChildItem -Path $dirFull -Filter *.ilk -File -Recurse -ErrorAction SilentlyContinue)
            Write-Host "[build] LNK1235 を検出。増分リンクの .ilk $($ilks.Count) 件を消して 1 回だけ建て直す"
            $ilks | Remove-Item -Force -ErrorAction SilentlyContinue
            & cmd /c "chcp 65001>nul && cmake $cmdArgs" 2>&1 | ForEach-Object { $s = [string]$_; $buildOut.Add($s); $s }
            $code = $LASTEXITCODE
        }
    } finally {
        [Console]::OutputEncoding = $oldOutEnc
        foreach ($pdb in $fatPdbs) {
            $gb = (Get-Item -LiteralPath "$pdb.fat" -ErrorAction SilentlyContinue).Length / 1GB
            if (Test-Path -LiteralPath $pdb) {
                Remove-Item -LiteralPath "$pdb.fat" -Force -ErrorAction SilentlyContinue
                Write-Host ("[build] {0} が {1:n1}GB (上限 4GB) だったので、消して作り直した" -f (Split-Path -Leaf $pdb), $gb)
            } else { Move-Item -LiteralPath "$pdb.fat" -Destination $pdb -Force -ErrorAction SilentlyContinue }
        }
    }
    if ($oldCp -match '^\d+$' -and $oldCp -ne '65001') { & cmd /c "chcp $oldCp>nul" }   # 呼び出し元のコンソール コードページを戻す
    Write-Host ("[build] {0} in {1:n1}s (exit {2})" -f ($(if ($code -eq 0) { 'OK' } else { 'FAILED' })), $bsw.Elapsed.TotalSeconds, $code)
    $ccAfter = Get-CcacheCounters
    if ($ccBefore -and $ccAfter) {
        $dh = ($ccAfter['direct_cache_hit'] - $ccBefore['direct_cache_hit']) + ($ccAfter['preprocessed_cache_hit'] - $ccBefore['preprocessed_cache_hit'])
        $dm = $ccAfter['cache_miss'] - $ccBefore['cache_miss']
        if (($dh + $dm) -gt 0) { Write-Host ("[build] ccache: {0} hits / {1} misses ({2:p0} hit)" -f $dh, $dm, ($dh / ($dh + $dm))) }
    }
    # スロットを先に手放す(以降の検査は読み取りだけ。他のビルドを待たせない。ディレクトリ単位のロックは finally まで持つ)
    if ($slotGot -ne 0) { try { $slotMutexes[$slotGot - 1].ReleaseMutex() } catch {}; $slotGot = 0 }
    # ビルド後に `#deps 0` の .obj の件数を表示する(0 が正常)。.ninja_deps が変わっていないなら前回の結果のまま
    if ($ninja -and (Test-Path $ninja)) {
        $depsSigAfter = Get-NinjaDepsSig $dirFull
        if ($depsSigBefore -and $depsSigAfter -eq $depsSigBefore -and (Read-DepsCheckStamp $dirFull) -eq $depsSigAfter) {
            Write-Host "[build] #deps 0 objects: 0 (unchanged)"
        } else {
            $after = @(Get-BrokenDepObjs $ninja $Dir)
            if ($after.Count -gt 0) { Write-Host "[build] WARNING: #deps 0 objects after build: $($after.Count) (configure/build codepage mismatch?)" }
            else { Write-Host "[build] #deps 0 objects: 0"; Write-DepsCheckStamp $dirFull $depsSigAfter }
        }
    }
    # --- 5. DLSS の結果表示（成功したときだけ。出力に実際に nvngx_dlss.dll があるかを見る）
    if ($code -eq 0) {
        $outDir = Join-Path $root $Dir
        $dllOut = Join-Path $outDir 'nvngx_dlss.dll'
        if (-not $dlssWanted) {
            # 古いビルドの残りを消す（DlssWiringCheck の「無いときは無い」を守る）。exe が掴んでいれば諦める
            foreach ($stale in @($dllOut, (Join-Path $outDir 'licenses\NVIDIA_DLSS_LICENSE.txt'))) {
                if (Test-Path $stale) { try { Remove-Item -Force $stale -ErrorAction Stop } catch {} }
            }
        }
        $dllNow = Test-Path $dllOut
        if ($dlssWanted -and -not $dllNow) {
            Write-Host '[build] DLSS: SDK はあるが出力に nvngx_dlss.dll が無い（-Target に DX12Engine / GameRuntime を含めたか確認）'
            if ($Dlss -eq 'require') { exit 3 }
        } elseif ($dllNow) {
            Write-Host '[build] DLSS: ON'
        } elseif ($Dlss -eq 'off') {
            Write-Host '[build] DLSS: OFF (-Dlss off)'
        } else {
            $msg = 'DLSS: OFF (pwsh tools/fetch_dlss.ps1)'
            $bar = '+' + ('-' * ($msg.Length + 2)) + '+'
            Write-Host $bar; Write-Host "| $msg |"; Write-Host $bar
        }
    }
    exit $code
}
finally {
    if ($markerWritten) { try { Remove-Item -LiteralPath $markerPath -Force -ErrorAction SilentlyContinue } catch {} }
    if ($slotGot -ne 0) { try { $slotMutexes[$slotGot - 1].ReleaseMutex() } catch {} }
    foreach ($m in $slotMutexes) { try { $m.Dispose() } catch {} }
    if ($dirGot) { try { $dirMutex.ReleaseMutex() } catch {} }
    if ($dirMutex) { try { $dirMutex.Dispose() } catch {} }
}
