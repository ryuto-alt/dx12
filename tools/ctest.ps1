<#
  ctest のラッパー。昼に GPU テストや UI テストを走らせてしまわないための既定を持つ。

    pwsh tools/ctest.ps1                       # 既定(反復): -Changed(変更に関係するテストだけ)+ gpu / ui / slow ラベルを除外
    pwsh tools/ctest.ps1 -All                  # 全件(-Changed なし)+ slow(遅い上位 7 本)も含める。gpu / ui は含めない
    pwsh tools/ctest.ps1 -Slow                 # slow ラベルを含める(-Changed の絞り込みは既定のまま外れる)
    pwsh tools/ctest.ps1 -R Anchor            # 名前の正規表現（ctest の -R をそのまま渡す）
    pwsh tools/ctest.ps1 -Changed              # 基準ブランチからの変更ファイルに関係するテストだけ(下記)
    pwsh tools/ctest.ps1 -Changed -Base master # 基準を指定(既定: DX12_BASE_REF > overhaul/wave0 > master)
    pwsh tools/ctest.ps1 -Changed -Plan        # 実行せず、選んだテストと理由だけを JSON で出す
    pwsh tools/ctest.ps1 -Gpu                  # gpu ラベルも含める（オーナーの離席中か、メインの指示があるときだけ）
    pwsh tools/ctest.ps1 -Ui                   # ui ラベルも含める（UiTests はエンジンを起動する。同上）
    pwsh tools/ctest.ps1 -N                    # 実行せず一覧だけ
    pwsh tools/ctest.ps1 -StrictRed            # known_red.json を無視する(統合・ゲートの全件確認はこれ)
    pwsh tools/ctest.ps1 -Dir build\tracy      # 別ビルドディレクトリ

  やっていること:
    1. VS 同梱の ctest.exe を自動で探す（PATH の ctest は使わない）。
    2. プロセス優先度を BelowNormal にする（子プロセスに継承される）。
    3. --timeout 300 --output-on-failure。CPU だけのテスト(gpu / ui ラベル無し)は -j10（-Jobs 指定で上書き）で、操作中(枠 1)は
       E コアだけに固定して流す（i7-14700F など。GetLogicalProcessorInformationEx で EfficiencyClass の低いコアを検出。検出できなければ固定しない。
       DX12_CTEST_NO_PIN=1 で固定しない）。gpu / ui ラベルのテストは、その後に -j1(1 本ずつ。GPU のロックを守る)で、固定なしで流す。
       -Gpu / -Ui が無ければ ctest は 1 回(CPU グループだけ)。2 回に分けても、要約・終了コード・known_red・合格の記録は 1 回分として扱う。
    4. 既定で -LE "^(gpu|ui)$"（ラベルは小文字。-Gpu で gpu、-Ui で ui を除外から外す）。
    5. テストの枠(Global\dx12-test。昼 1 本・離席中 最大 3 本。枠 2 以降は Idle 優先度)を取ってから走らせる。
       -Gpu / -Ui のときは先に GPU の枠(Global\dx12-gpu)も取る(順序は常に gpu -> test)。DX12_SLOTS_DISABLE=1 で従来どおり。
       tools/lib/SlotLock.psm1 / docs/AGENT_KIT.md の「枠」の節を参照。
    6. known_red(tools/known_red.json。名前・理由・期限つきの既知の赤)に載っているテストだけが赤のときは終了コード 0。
       新しい赤(載っていない・期限切れ)があれば非 0。-StrictRed で無効。
    7. 終わりに「N 件中 M 件合格、新しい赤、既知の赤」の要約を出し、合格したテストの exe の署名を
       <Dir>\.ctest-pass-stamp.json に記録する(-Changed が「リンクし直された exe」を見分けるのに使う)。

  -Changed の選び方(tools/lib/ChangedMap.psm1。迷ったら全件):
    - 変更ファイル = 基準との共通祖先からの差分 + 作業ツリー + 未追跡。docs / *.md / mcp-server などは無視。
    - tests/<x>.cpp、CMake の add_executable に載っている src/*.cpp -> その exe のテスト。
    - src/ の他のファイルは、テストのソースがそのファイル名を #include していれば拾う。
    - それでも対応が無い src/ の変更は「前回合格のあとにリンクし直された exe」(要ビルド)で補う。合格の記録が無ければ全件。
    - tests/CMakeLists.txt は追加行に出てきたテスト名だけ。名前が読めなければ全件。他の CMakeLists / cmake/ / vcpkg.json は全件。
    - tools/ctest_changed_map.json の rules(パターン -> テスト名の正規表現)で足し引きできる。
    統合とゲートは -Changed を使わず全件のまま。
  ビルドはしない。先に pwsh tools/build.ps1 -Tests で建てておくこと。
#>
param(
    [string]$R = '',
    [switch]$Gpu,
    [switch]$Ui,
    [switch]$N,
    [switch]$Changed,
    [string]$Base = '',
    [switch]$Plan,
    [switch]$StrictRed,
    [switch]$All,    # 全件(-Changed の絞り込みをしない)+ slow ラベルも含める。gpu / ui は含めない(それは -Gpu / -Ui)
    [switch]$Slow,   # slow ラベル(遅い上位 7 本)を含める
    [string]$KnownRed = '',
    [string]$Dir = 'build\release',
    [int]$Jobs = 10,   # CPU だけのテストの並列数(未指定: 操作中は 10 を E コアで、離席中は 論理コア-4 を空きメモリで頭打ち)。gpu / ui のテストは常に 1 本ずつ
    [int]$Timeout = 300,
    [int]$SlotWaitMinutes = -1,  # -1 = 既定: DX12_SLOT_WAIT_MIN > 8 分(エージェントの前景ツールは 10 分で切れる。取れなければ終了コード 3 + retry の案内)
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Rest
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Import-Module (Join-Path $PSScriptRoot 'lib\SlotLock.psm1') -Force
Import-Module (Join-Path $PSScriptRoot 'lib\ChangedMap.psm1') -Force

# --- 1. ctest.exe を探す（VS 同梱）
$ctest = $null
$candidates = @(
    'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
)
foreach ($c in $candidates) { if (Test-Path $c) { $ctest = $c; break } }
if (-not $ctest) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -property installationPath 2>$null
        if ($vs) {
            $p = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
            if (Test-Path $p) { $ctest = $p }
        }
    }
}
if (-not $ctest) {
    $cmd = Get-Command ctest.exe -ErrorAction SilentlyContinue
    if ($cmd) { $ctest = $cmd.Source }
}
if (-not $ctest) { Write-Host '[ctest] ctest.exe が見つかりません'; exit 2 }

$buildDir = if ([IO.Path]::IsPathRooted($Dir)) { $Dir } else { Join-Path $root $Dir }
if (-not (Test-Path (Join-Path $buildDir 'CTestTestfile.cmake'))) {
    Write-Host "[ctest] CTestTestfile.cmake がありません: $buildDir（先に configure / build.ps1 -Tests）"
    exit 2
}

# --- 3/4. 除外ラベル
$exclude = @()
if (-not $Gpu) { $exclude += 'gpu' }
if (-not $Ui)  { $exclude += 'ui' }
# slow ラベル(実測の遅い上位 7 本。tests/CMakeLists.txt の LABELS)は、日々の反復では外す。
# 含める条件: -Slow / -All / -Gpu / -Ui(ゲートや離席中の全件)/ -R(名前を指定したテストは含める)/ -N(一覧)
$includeSlow = $Slow -or $All -or $Gpu -or $Ui -or [bool]$R -or $N -or $Rest
if (-not $includeSlow) { $exclude += 'slow' }
# 反復の既定は -Changed(変更に関係するテストだけ)。絞り込まれるのは -R / -Gpu / -Ui / -All / -Slow / -StrictRed / -N / -Plan / -Base が無い素の呼び出しだけ。
# 統合・ゲート(-StrictRed / -Gpu -Ui)や -All は従来どおり全件。DX12_CTEST_NO_CHANGED=1 で既定の -Changed をやめる。
if (-not $Changed -and -not ($R -or $Gpu -or $Ui -or $All -or $Slow -or $StrictRed -or $N -or $Plan -or $Base -or $Rest) -and $env:DX12_CTEST_NO_CHANGED -ne '1' -and $env:DX12_STRICT_RED -ne '1') {
    $Changed = [switch]$true
    Write-Host '[ctest] 既定の反復モード: -Changed(変更に関係するテストだけ)+ slow / gpu / ui を除外。全件は -All(遅い 7 本も含む)'
}

# --- テスト一覧(名前・exe・ラベル)。-N 以外では常に取る(-Changed の選択と合格の記録に使う)
function Get-TestList {
    $json = & $ctest --test-dir $buildDir --show-only=json-v1 2>$null | Out-String
    $j = $json | ConvertFrom-Json
    $list = @()
    foreach ($t in $j.tests) {
        $labels = @()
        foreach ($p in @($t.properties)) { if ($p.name -eq 'LABELS') { $labels = @($p.value) } }
        $exe = if ($t.command -and $t.command.Count -gt 0) { [string]$t.command[0] } else { '' }
        $targs = if ($t.command -and $t.command.Count -gt 1) { @($t.command | Select-Object -Skip 1 | ForEach-Object { [string]$_ }) } else { @() }
        $list += [pscustomobject]@{ name = $t.name; exe = $exe; args = $targs; labels = $labels }
    }
    return $list
}
$tests = @()
if (-not $N) {
    try { $tests = @(Get-TestList) } catch { Write-Host "[ctest] テスト一覧を読めませんでした($($_.Exception.Message))。-Changed は全件にします"; $tests = @() }
}
$eligible = @($tests | Where-Object { $t = $_; -not ($t.labels | Where-Object { $exclude -contains $_ }) })

# --- -Changed: 選択
$selectedNames = $null
$selMode = 'all'
if ($Changed -and $tests.Count -gt 0) {
    $ch = Get-DxChangedFiles $root $Base
    if (-not $ch) {
        Write-Host '[ctest] -Changed: 基準ブランチが見つからない(-Base か DX12_BASE_REF で指定)。全件にします'
    } else {
        $cmakePath = Join-Path $root 'tests\CMakeLists.txt'
        $cmakeText = if (Test-Path $cmakePath) { Get-Content -LiteralPath $cmakePath -Raw -Encoding utf8 } else { '' }
        $smap = Read-DxTestSourceMap $cmakeText 'tests'
        $rules = Read-DxJsonFile (Join-Path $PSScriptRoot 'ctest_changed_map.json')
        $cmNames = $null
        if ($ch.Files -contains 'tests/CMakeLists.txt') { $cmNames = Get-DxCMakeAddedNames $root $ch.MergeBase }
        $stamp = Read-DxPassStamp (Join-Path $buildDir '.ctest-pass-stamp.json')
        $srcText = { param($rel) $p = Join-Path $root $rel; if (Test-Path -LiteralPath $p) { Get-Content -LiteralPath $p -Raw -Encoding utf8 } else { '' } }
        $sel = Get-DxCtestSelection -Changed $ch.Files -Tests $eligible -SourceMap $smap -Rules $rules -CMakeNames $cmNames -Stamp $stamp -TestSourceText $srcText -RepoRoot $root
        $selMode = $sel.Mode
        Write-Host ("[ctest] -Changed vs {0} ({1} files): mode={2}, {3}/{4} tests" -f $ch.Base, $ch.Files.Count, $sel.Mode, $sel.Names.Count, $eligible.Count)
        # ★ループ変数を $r にしない: PowerShell は大文字小文字を区別しないので、パラメーター $R(-R の正規表現)を上書きして「-Changed と -R の両方に合うテストは無い」になり、選んだテストが 0 件で緑になる
        foreach ($reasonLine in ($sel.Reasons | Select-Object -First 12)) { Write-Host "         - $reasonLine" }
        if ($sel.Mode -ne 'full') { $selectedNames = @($sel.Names) }
        if ($Plan) {
            @{ base = $ch.Base; mode = $sel.Mode; tests = $sel.Names; reasons = $sel.Reasons; files = $ch.Files } | ConvertTo-Json -Depth 4 -Compress
            exit 0
        }
        if ($sel.Mode -eq 'none') { Write-Host '[ctest] 影響するテストはありません(0 件)。終了コード 0'; exit 0 }
    }
}
if ($Plan -and -not $selectedNames) { @{ mode = $selMode; tests = @($eligible | ForEach-Object name) } | ConvertTo-Json -Compress; exit 0 }

$args2 = @('--test-dir', $buildDir, '--timeout', "$Timeout", '--output-on-failure')
$rx = $R
if ($selectedNames) {
    $alt = ($selectedNames | Where-Object { $_ -match $(if ($R) { $R } else { '.' }) } | ForEach-Object { [regex]::Escape($_) }) -join '|'
    if (-not $alt) { Write-Host '[ctest] -Changed と -R の両方に合うテストはありません'; exit 0 }
    $rx = '^(' + $alt + ')$'
}
if ($rx) { $args2 += @('-R', $rx) }
if ($N) { $args2 += '-N' }
if ($Rest) { $args2 += $Rest }

if ($N) {
    if ($exclude.Count -gt 0) { $args2 += @('-LE', ('^(' + ($exclude -join '|') + ')$')) }
    Write-Host "[ctest] $ctest $($args2 -join ' ')"
    & $ctest @args2
    exit $LASTEXITCODE
}

# --- E コア(EfficiencyClass が最小のコア)のアフィニティマスク。全コア同じ(ハイブリッドでない)・複数のプロセッサグループ・失敗なら $null
function Get-DxEfficiencyCoreMask {
    try {
        if (-not ('Dx12CoreInfo' -as [type])) {
            Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class Dx12CoreInfo {
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetLogicalProcessorInformationEx(int rel, IntPtr buf, ref int len);
    // コアごとに (EfficiencyClass, マスク) を並べた配列。グループが 1 つでないときは null
    public static long[] Cores() {
        int len = 0;
        GetLogicalProcessorInformationEx(0, IntPtr.Zero, ref len);   // RelationProcessorCore = 0
        if (len <= 0) return null;
        IntPtr buf = Marshal.AllocHGlobal(len);
        try {
            if (!GetLogicalProcessorInformationEx(0, buf, ref len)) return null;
            var list = new System.Collections.Generic.List<long>();
            int off = 0;
            while (off < len) {
                int rel = Marshal.ReadInt32(buf, off);
                int size = Marshal.ReadInt32(buf, off + 4);
                if (size <= 0) break;
                if (rel == 0) {
                    int eff = Marshal.ReadByte(buf, off + 9);
                    int groups = Marshal.ReadInt16(buf, off + 30);
                    if (groups != 1) return null;
                    long mask = Marshal.ReadInt64(buf, off + 32);
                    list.Add(eff); list.Add(mask);
                }
                off += size;
            }
            return list.ToArray();
        } finally { Marshal.FreeHGlobal(buf); }
    }
}
"@
        }
        $c = [Dx12CoreInfo]::Cores()
        if (-not $c -or $c.Count -lt 4) { return $null }
        $effs = @(); for ($i = 0; $i -lt $c.Count; $i += 2) { $effs += $c[$i] }
        $min = ($effs | Measure-Object -Minimum).Minimum; $max = ($effs | Measure-Object -Maximum).Maximum
        if ($min -eq $max) { return $null }
        [long]$mask = 0
        for ($i = 0; $i -lt $c.Count; $i += 2) { if ($c[$i] -eq $min) { $mask = $mask -bor $c[$i + 1] } }
        if ($mask -eq 0) { return $null }
        return $mask
    } catch { return $null }
}

# --- 5. 枠(gpu -> test の順)
if ($SlotWaitMinutes -lt 0) { $SlotWaitMinutes = Get-DxSlotDefaultWaitMin }
$gpuSlot = $null; $testSlot = $null
try {
    if ($Gpu -or $Ui) {
        $gpuSlot = Enter-DxSlot -Kind gpu -Label 'ctest -Gpu/-Ui' -WaitMinutes $SlotWaitMinutes
        if (-not $gpuSlot) { Write-Host '[ctest] retry: GPU の枠が空かなかった。しばらくしてからこのコマンドをもう一度(終了コード 3)'; exit 3 }
    }
    $testSlot = Enter-DxSlot -Kind test -Label 'ctest' -WaitMinutes $SlotWaitMinutes
    if (-not $testSlot) { Write-Host '[ctest] retry: テストの枠が空かなかった。しばらくしてからこのコマンドをもう一度(終了コード 3)'; exit 3 }
    # --- 2. 優先度(枠 2 以降は Idle)
    try { (Get-Process -Id $PID).PriorityClass = $(if ($testSlot.Priority -eq 'Idle' -or ($gpuSlot -and $gpuSlot.Priority -eq 'Idle')) { 'Idle' } else { 'BelowNormal' }) } catch {}
    $serialLabel = '^(gpu|ui)$'
    # CPU グループ(と時間で決まるグループ)は gpu / ui に加えて、slow を外す指定のときは slow も除外する
    $cpuLE = if ($includeSlow) { $serialLabel } else { '^(gpu|ui|slow)$' }
    # グループ分け: 一覧が読めて -Rest(ctest へ素通しの追加引数)が無いときだけ、CPU グループと gpu/ui グループの 2 回に分ける。
    # 分けないとき(一覧が読めない等)は 1 回で、gpu / ui を含むなら 1 本ずつ。
    $serialNames = @()
    $split = ($tests.Count -gt 0) -and (-not $Rest)
    if ($split -and ($Gpu -or $Ui)) {
        $serialNames = @($eligible | Where-Object { $_.labels | Where-Object { $_ -eq 'gpu' -or $_ -eq 'ui' } } |
            Where-Object { (-not $selectedNames) -or ($selectedNames -contains $_.name) } |
            Where-Object { (-not $R) -or ($_.name -match $R) } | ForEach-Object name)
    }
    # CPU テストの並列数(-Jobs 未指定のとき): 離席中(枠 1 で最後の入力から DX12_BUILD_IDLE_MIN 分以上)= 論理コア-4・固定なし、
    # 操作中 = 従来どおり 10 本・E コア固定。どちらも空き物理メモリ / 0.75GB(テスト 1 本の目安)で頭打ち。選んだ値は表示する。
    $awayRun = $false
    $jobsWhy = 'default'
    if (-not $PSBoundParameters.ContainsKey('Jobs') -and $testSlot.Slot -le 1 -and (Test-DxUserAway)) {
        $Jobs = [Math]::Max(2, [Environment]::ProcessorCount - 4); $awayRun = $true; $jobsWhy = 'user away: logical-4, no core pinning'
    } elseif ($PSBoundParameters.ContainsKey('Jobs')) { $jobsWhy = 'explicit -Jobs' }
    $freeGbNow = Get-DxSlotFreePhysicalGb
    $ramCap = [Math]::Max(2, [int][Math]::Floor($freeGbNow / 0.75))
    if ($Jobs -gt $ramCap) { $jobsWhy += ('; capped by free RAM {0:n1} GB / 0.75 = {1}' -f $freeGbNow, $ramCap); $Jobs = $ramCap }
    Write-Host ("[ctest] cpu jobs={0} ({1})" -f $Jobs, $jobsWhy)
    $groups = @()   # @{ Name; Args; Jobs; Pin; Junit }
    $tmpBase = Join-Path ([IO.Path]::GetTempPath()) ("dx12-ctest-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    if ($split) {
        # 実測の時間(ms)で合否を決めるテスト(tools/ctest_serial_tests.json)は、並列・E コア固定の CPU グループから外し、その後に 1 本ずつ流す(負荷で偽の赤が出ないように)
        $listed = @(); $sj = Read-DxJsonFile (Join-Path $PSScriptRoot 'ctest_serial_tests.json'); if ($sj -and $sj.tests) { $listed = @($sj.tests | ForEach-Object { [string]$_.name }) }
        $timingNames = @($eligible | Where-Object { $listed -contains $_.name } |
            Where-Object { -not ($_.labels | Where-Object { $_ -eq 'gpu' -or $_ -eq 'ui' }) } |
            Where-Object { (-not $selectedNames) -or ($selectedNames -contains $_.name) } |
            Where-Object { (-not $R) -or ($_.name -match $R) } | ForEach-Object name)
        $cpuArgs = @('-LE', $cpuLE)
        $timingRx = ''
        if ($timingNames.Count -gt 0) {
            $timingRx = '^(' + (($timingNames | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')$'
            $cpuArgs += @('-E', $timingRx)
        }
        $groups += @{ Name = 'cpu'; Args = $cpuArgs; Jobs = $Jobs; Pin = $true; Junit = "$tmpBase-cpu.xml" }
        if ($timingRx) {
            # -R は 1 つしか持てないので、基本の引数の -R を「時間で決まるテストだけ」に差し替える
            $groups += @{ Name = 'timing'; Args = @('-LE', $cpuLE); Jobs = 1; Pin = $false; Junit = "$tmpBase-timing.xml"; Rx = $timingRx }
        }
        if ($serialNames.Count -gt 0) {
            $sa = @('-L', $serialLabel)
            if ($exclude.Count -gt 0) { $sa += @('-LE', ('^(' + ($exclude -join '|') + ')$')) }
            $groups += @{ Name = 'gpu/ui'; Args = $sa; Jobs = 1; Pin = $false; Junit = "$tmpBase-gpu.xml" }
        }
    } else {
        $fa = @()
        if ($exclude.Count -gt 0) { $fa = @('-LE', ('^(' + ($exclude -join '|') + ')$')) }
        $groups += @{ Name = 'all'; Args = $fa; Jobs = $(if ($Gpu -or $Ui) { 1 } else { $Jobs }); Pin = (-not ($Gpu -or $Ui)); Junit = "$tmpBase-all.xml" }
    }
    $pinMask = $null
    if ($testSlot.Slot -le 1 -and -not $awayRun -and $env:DX12_CTEST_NO_PIN -ne '1') { $pinMask = Get-DxEfficiencyCoreMask }
    $origAffinity = $null
    try { $origAffinity = (Get-Process -Id $PID).ProcessorAffinity } catch {}
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $code = 0
    $junits = @()
    foreach ($g in $groups) {
        $baseArgs = $args2
        if ($g.Rx) {
            $baseArgs = @(); $skipNext = $false
            foreach ($x in $args2) { if ($skipNext) { $skipNext = $false; continue }; if ($x -eq '-R') { $skipNext = $true; continue }; $baseArgs += $x }
            $baseArgs += @('-R', $g.Rx)
        }
        $ga = @('-j', "$($g.Jobs)") + $baseArgs + $g.Args + @('--output-junit', $g.Junit)
        $pinned = $false
        if ($g.Pin -and $pinMask) {
            try { (Get-Process -Id $PID).ProcessorAffinity = [IntPtr]$pinMask; $pinned = $true } catch {}
        }
        Write-Host ("[ctest] [{0}] {1} {2}{3}" -f $g.Name, $ctest, ($ga -join ' '), $(if ($pinned) { ("  (E core affinity: 0x{0:X})" -f $pinMask) } else { '' }))
        & $ctest @ga
        $c = $LASTEXITCODE
        if ($pinned -and $origAffinity) { try { (Get-Process -Id $PID).ProcessorAffinity = $origAffinity } catch {} }
        if ($c -ne 0 -and $code -eq 0) { $code = $c }
        $junits += $g.Junit
    }

    # --- 6/7. 結果の集計
    $res = [ordered]@{}
    foreach ($j in $junits) {
        $one = Read-DxJunit $j
        foreach ($k in $one.Keys) { $res[$k] = $one[$k] }
        Remove-Item -LiteralPath $j -Force -ErrorAction SilentlyContinue
    }
    $red = @($res.Keys | Where-Object { $res[$_] -eq 'failed' })
    $passed = @($res.Keys | Where-Object { $res[$_] -eq 'passed' })
    $skipped = @($res.Keys | Where-Object { $res[$_] -eq 'skipped' })
    $notRun = @($res.Keys | Where-Object { $res[$_] -eq 'notrun' })
    $kr = if ($StrictRed -or $env:DX12_KNOWN_RED_DISABLE -eq '1') { @{ Active = @{}; Expired = @() } }
          else { Get-DxKnownRed $(if ($KnownRed) { $KnownRed } else { Join-Path $PSScriptRoot 'known_red.json' }) 'ctest' }
    $newRed = @($red | Where-Object { -not $kr.Active.ContainsKey($_) })
    $knownRedNames = @($red | Where-Object { $kr.Active.ContainsKey($_) })
    $fixed = @($kr.Active.Keys | Where-Object { $res.Contains($_) -and $res[$_] -eq 'passed' })
    if ($res.Count -gt 0) {
        Write-Host ("[ctest] summary: {0} run, {1} passed, {2} skipped, {3} NEW RED, {4} known red, {5:n0}s" -f $res.Count, $passed.Count, $skipped.Count, $newRed.Count, $knownRedNames.Count, $sw.Elapsed.TotalSeconds)
        foreach ($tn in $newRed) { Write-Host "  NEW RED: $tn" }
        foreach ($tn in $notRun) { Write-Host "  NOT RUN (exe missing, or the test returned SKIP_RETURN_CODE 77 = environment skip; see the test output): $tn" }
        foreach ($tn in $knownRedNames) { Write-Host "  known red: $tn ($($kr.Active[$tn]))" }
        foreach ($tn in $kr.Expired) { if ($res.Contains($tn) -and $res[$tn] -eq 'failed') { Write-Host "  EXPIRED known red (counts as new): $tn" } }
        foreach ($tn in $fixed) { Write-Host "  now passing - remove from tools/known_red.json: $tn" }
        # 合格の記録(exe の署名)
        $stampPath = Join-Path $buildDir '.ctest-pass-stamp.json'
        $stamp = Read-DxPassStamp $stampPath
        foreach ($t in $tests) { if ($res.Contains($t.name)) { if ($res[$t.name] -eq 'passed') { $stamp[$t.name] = Get-DxExeSig $t.exe } else { $stamp.Remove($t.name) } } }
        try { Write-DxPassStamp $stampPath $stamp } catch {}
        if ($code -ne 0 -and $newRed.Count -eq 0 -and $knownRedNames.Count -gt 0 -and $red.Count -eq $knownRedNames.Count -and $notRun.Count -eq 0) {
            Write-Host '[ctest] 赤はすべて known_red に載っている既知のものだけ -> 終了コード 0'
            $code = 0
        }
    }
    exit $code
}
finally {
    Exit-DxSlot $testSlot
    Exit-DxSlot $gpuSlot
}
