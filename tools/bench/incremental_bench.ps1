<#
  代表ヘッダの 1 行変更 → 増分ビルド(-Tests)の時間を測る。リファクタの前後比較用(docs/BUILD_SPEED.md)。

    pwsh tools/bench/incremental_bench.ps1                         # 6 種を順に測る
    pwsh tools/bench/incremental_bench.ps1 -Case Components,Scene  # 一部だけ
    pwsh tools/bench/incremental_bench.ps1 -Jobs 4 -OutJson bench.json

  やり方(1 ケースごと):
    1. 対象ファイルの末尾に `namespace dx12e_bench { inline constexpr int kTouch = <n>; }` を足す(コメントだけだと ccache がプリプロセス結果で命中して測れない)。
    2. CCACHE_DISABLE=1 のまま tools/build.ps1 -Tests を測る(= 実コンパイルの時間)。再コンパイルした TU 数は ninja の [N/M] 表示の N。
    3. git checkout でファイルを戻し、測らずに建て直す(次のケースの基準にそろえる)。
  最初に 1 回、何もしないビルド(基準)を走らせて、ビルドを最新にしておく。
  並列数は -Jobs(既定 4)。DX12_BUILD_SLOTS / DX12_BUILD_MIN_FREE_GB は呼び出し側の環境変数で与える。
  結果は他のビルドと同時に走ると膨らむ。同条件(同じ Jobs・同じ時間帯)で前後を比べる。
#>
[CmdletBinding()]
param(
    [string[]]$Case = @('Components', 'Application', 'EditorContext', 'Scene', 'GraphicsDevice', 'ScriptEngine'),
    [int]$Jobs = 4,
    [string]$Dir = 'build\release',
    [string]$OutJson = ''
)
$ErrorActionPreference = 'Stop'
$Case = @($Case | ForEach-Object { $_ -split ',' } | Where-Object { $_ })   # -File 経由だと "A,B" が 1 つの文字列で来る
$root =Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $root

# Components = 「Components.h の 1 部品」。分割後(R2)は部品ヘッダ Terrain.h を、分割前は Components.h を触る(同じ意味の比較)。
# ComponentsHot = 最も多くの TU が使う部品(分割後だけ。Transform.h)。ComponentsLeaf = 使う TU が少ない部品(分割後だけ。UIButton.h)。ComponentsUmbrella = 傘ヘッダ(Components.h)そのもの。
$files = @{
    Components     = $(if (Test-Path (Join-Path $root 'src/ecs/components/Terrain.h')) { 'src/ecs/components/Terrain.h' } else { 'src/ecs/Components.h' })
    ComponentsHot  = 'src/ecs/components/Transform.h'
    ComponentsLeaf = 'src/ecs/components/UIButton.h'
    ComponentsUmbrella = 'src/ecs/Components.h'
    Application    = 'src/core/Application.h'
    PlayState      = 'src/core/sub/PlayState.h'   # R4 段 1: サブシステムの State を触ったとき(それを include する TU だけが再コンパイルされるはず)
    McpIoState     = 'src/core/sub/McpIoState.h'    # R4 段 2a
    McpJobState    = 'src/core/sub/McpJobState.h'   # R4 段 2b（段 2a のコミットには無いので、2a の時点では測れない）
    VgState        = 'src/core/sub/VgState.h'       # R4 段 3
    GpuInstState   = 'src/core/sub/GpuInstState.h'  # R4 段 3
    ProjectState   = 'src/core/sub/ProjectState.h'  # R4 段 4a
    BuildState     = 'src/core/sub/BuildState.h'    # R4 段 4a
    GitState       = 'src/core/sub/GitState.h'      # R4 段 4b
    LightingState  = 'src/core/sub/LightingState.h' # R4 段 5
    LoadingState   = 'src/core/sub/LoadingState.h'  # R4 段 6
    McpRegisterList ='src/core/mcp/McpRegisterList.inc'   # R4 段 7: 登録表に 1 行(.inc は X マクロの中で展開されるので、末尾にコメント行だけを足す)
    McpNewGroup    = ''                                     # R4 段 7: 新しい MCP グループを 1 つ足す(ApplicationMcpBench.cpp + inc に 1 行 + CMake に 1 行。下で特別扱い)
    EditorContext  = 'src/editor/EditorContext.h'
    Scene          = 'src/scene/Scene.h'
    GraphicsDevice = 'src/graphics/GraphicsDevice.h'
    ScriptEngine   = 'src/scripting/ScriptEngine.h'
}

$env:CCACHE_DISABLE = '1'

function Invoke-Build([string]$Label) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $out = & pwsh -NoProfile -File (Join-Path $root 'tools\build.ps1') -Tests -Jobs $Jobs -Dir $Dir 2>&1 | Out-String
    $sw.Stop()
    $code = $LASTEXITCODE
    $n = 0
    foreach ($m in [regex]::Matches($out, '\[(\d+)/(\d+)\]')) { $n = [Math]::Max($n, [int]$m.Groups[1].Value) }
    # コンパイルされた .obj の数（ninja の "Building CXX object" 行。リンクやその他のステップとは別に数える。Core を変えると約 140 本のリンクが走るので、R4 の効果はこちらで見る）
    $cc = ([regex]::Matches($out, 'Building CXX object')).Count
    [pscustomobject]@{ Label = $Label; Sec = [math]::Round($sw.Elapsed.TotalSeconds, 1); Steps = $n; Compiles = $cc; Exit = $code; Tail = ($out -split "`n" | Select-Object -Last 6) -join "`n" }
}

$results = @()
Write-Host '[bench] 基準ビルド(何も変えずに最新へ)'
$base = Invoke-Build 'baseline'
Write-Host ("[bench] baseline: {0}s steps={1} exit={2}" -f $base.Sec, $base.Steps, $base.Exit)
if ($base.Exit -ne 0) { Write-Host $base.Tail; exit 1 }
$results += $base

foreach ($c in $Case) {
    if (-not $files.ContainsKey($c)) { Write-Host "[bench] 不明なケース: $c"; continue }
    $f = $files[$c]
    if ($c -eq 'McpNewGroup') {
        # 新グループ: 中身の無い登録関数 + 表に 1 行 + CMake に 1 行(再 configure を含めて何本建て直るかを測る)
        $benchCpp = Join-Path $root 'src/core/mcp/ApplicationMcpBench.cpp'
        $inc      = Join-Path $root 'src/core/mcp/McpRegisterList.inc'
        $cmake    = Join-Path $root 'src/core/CMakeLists.txt'
        try {
            [IO.File]::WriteAllText($benchCpp, "#include `"core/ApplicationInternal.h`"`n#include `"core/mcp/McpRegistrar.h`"`n`nnamespace dx12e`n{`nvoid McpRegistrar::RegisterBench(Application& /*app*/, McpContext& /*ctx*/) {}`n}`n")
            [IO.File]::AppendAllText($inc, "MCP_REGISTER(Bench)`n")
            $txt = [IO.File]::ReadAllText($cmake)
            $anchor = '    mcp/ApplicationMcpPlaylog.cpp'
            if (-not $txt.Contains($anchor)) { Write-Host '[bench] CMake の挿入位置が見つからない。スキップ'; continue }
            [IO.File]::WriteAllText($cmake, $txt.Replace($anchor, "    mcp/ApplicationMcpBench.cpp`n" + $anchor))
            $r = Invoke-Build $c
            Write-Host ("[bench] {0}: {1}s steps={2} compiles={3} exit={4}" -f $c, $r.Sec, $r.Steps, $r.Compiles, $r.Exit)
            if ($r.Exit -ne 0) { Write-Host $r.Tail }
            $results += $r
        } finally {
            git checkout -- src/core/mcp/McpRegisterList.inc src/core/CMakeLists.txt
            Remove-Item $benchCpp -Force -ErrorAction SilentlyContinue
        }
        Remove-Item Env:\CCACHE_DISABLE -ErrorAction SilentlyContinue
        $null = Invoke-Build "restore-$c"
        $env:CCACHE_DISABLE = '1'
        continue
    }
    $abs = Join-Path $root $f
    if (-not (Test-Path $abs)) { Write-Host "[bench] $f が無い。スキップ"; continue }
    try {
        if ($f -like '*.inc') { [IO.File]::AppendAllText($abs, "`n// bench $(Get-Random -Maximum 99999)`n") }
        else { [IO.File]::AppendAllText($abs, "`nnamespace dx12e_bench { inline constexpr int kTouch = $(Get-Random -Maximum 99999); }`n") }
        $r = Invoke-Build $c
        Write-Host ("[bench] {0}: {1}s steps={2} compiles={3} exit={4}" -f $c, $r.Sec, $r.Steps, $r.Compiles, $r.Exit)
        if ($r.Exit -ne 0) { Write-Host $r.Tail }
        $results += $r
    } finally {
        git checkout -- $f
    }
    # 測らない。次のケースの基準をそろえる。ccache を有効に戻す(元の内容の TU は直前の基準ビルドで保存済みなので命中して速い)
    Remove-Item Env:\CCACHE_DISABLE -ErrorAction SilentlyContinue
    $null = Invoke-Build "restore-$c"
    $env:CCACHE_DISABLE = '1'
}

$results | Select-Object Label, Sec, Steps, Compiles, Exit | Format-Table -AutoSize | Out-String | Write-Host
if ($OutJson) { $results | Select-Object Label, Sec, Steps, Compiles, Exit | ConvertTo-Json | Set-Content -Encoding utf8 $OutJson }
