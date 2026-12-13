# VcCrtLocalDeps: 配布フォルダの exe / dll の依存が、すべて「同じフォルダ」か「OS 標準（System32）」で満たされるかを調べる。
#   ・VC++ ランタイム（msvcp140* / vcruntime140* / concrt140 / vccorlib140）は System32 に頼らず、必ず同じフォルダに無ければならない
#     （VC++ 再頒布パッケージの無い PC で起動できるように。cmake/UnoVcRedist.cmake がアプリローカル配置する）。
#   ・それ以外の依存は同じフォルダにあるか、System32 にある（OS 標準の DLL。ucrtbase.dll・kernel32.dll・d3d12.dll など）。
#   ・api-ms-win-* / ext-ms-win-* は OS の API セット（実体は無い）なので対象外。
# dumpbin /dependents を使う（Visual Studio が無ければ SKIP = 終了コード 77）。
# 使い方: pwsh -File crt_local_deps_test.ps1 -BinDir <GameRuntime.exe のあるフォルダ>
param(
  [Parameter(Mandatory = $true)][string]$BinDir,
  [string[]]$Roots = @("GameRuntime.exe", "DX12Engine.exe"),
  [string]$Config = ""   # ビルド構成（$<CONFIG>）。Debug は CRT を同梱しない（開発機専用）ので SKIP する
)
$ErrorActionPreference = "Stop"
if ($Config -eq "Debug") { Write-Host "SKIP: Debug 構成は VC++ ランタイムを同梱しない"; exit 77 }

function Find-Dumpbin {
  $cmd = Get-Command dumpbin.exe -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }
  $candidates = @()
  if ($env:VCToolsInstallDir) { $candidates += (Join-Path $env:VCToolsInstallDir "bin\Hostx64\x64\dumpbin.exe") }
  foreach ($pf in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
    if (-not $pf) { continue }
    $vs = Join-Path $pf "Microsoft Visual Studio"
    if (Test-Path $vs) {
      $candidates += (Get-ChildItem -Path $vs -Recurse -Filter dumpbin.exe -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match "Hostx64\\x64" } | Sort-Object FullName -Descending | ForEach-Object { $_.FullName })
    }
  }
  foreach ($c in $candidates) { if ($c -and (Test-Path $c)) { return $c } }
  return $null
}

$dumpbin = Find-Dumpbin
if (-not $dumpbin) { Write-Host "SKIP: dumpbin.exe が見つかりません（Visual Studio が必要）"; exit 77 }
$BinDir = (Resolve-Path $BinDir).Path
$sys32 = Join-Path $env:SystemRoot "System32"
Write-Host "dumpbin: $dumpbin"
Write-Host "BinDir : $BinDir"

# フォルダ直下の exe / dll の一覧（小文字名 → フルパス）。
$local = @{}
Get-ChildItem -Path $BinDir -File | Where-Object { $_.Extension -in ".dll", ".exe" } | ForEach-Object { $local[$_.Name.ToLowerInvariant()] = $_.FullName }

function Get-Dependents([string]$file) {
  $out = & $dumpbin /nologo /dependents $file 2>&1
  $deps = @()
  $inList = $false
  foreach ($line in $out) {
    $t = "$line".Trim()
    if ($t -match "^Image has the following dependencies") { $inList = $true; continue }
    if ($t -match "^Image has the following delay load dependencies") { $inList = $true; continue }   # 遅延読み込みも同じ扱い
    if ($t -match "^Summary") { break }
    if ($inList -and $t -match "^[\w\.\-\+]+\.(dll|DLL)$") { $deps += $t.ToLowerInvariant() }
  }
  return $deps
}

# VC++ ランタイムは同じフォルダに無ければならない
$vcRuntime = '^(msvcp140.*|vcruntime140.*|concrt140|vccorlib140|vcomp140|mfc140.*)\.dll$'
$vcOk = $true
foreach ($need in "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll") {
  if (-not $local.ContainsKey($need)) { Write-Host "FAIL: $need が $BinDir に無い（アプリローカル配置されていない）"; $vcOk = $false }
}

$queue = New-Object System.Collections.Queue
$seen = @{}
foreach ($r in $Roots) {
  if ($local.ContainsKey($r.ToLowerInvariant())) { $queue.Enqueue($r.ToLowerInvariant()) }
  else { Write-Host "note: $r は $BinDir に無いので調べません" }
}
if ($queue.Count -eq 0) { Write-Host "FAIL: 調べる exe が $BinDir にありません"; exit 1 }

$failures = @()
while ($queue.Count -gt 0) {
  $name = $queue.Dequeue()
  if ($seen.ContainsKey($name)) { continue }
  $seen[$name] = $true
  foreach ($dep in (Get-Dependents $local[$name])) {
    if ($dep -like "api-ms-win-*" -or $dep -like "ext-ms-win-*") { continue }
    if ($local.ContainsKey($dep)) { $queue.Enqueue($dep); continue }
    if ($dep -match $vcRuntime) { $failures += "$name -> $dep（VC++ ランタイムが同じフォルダに無い）"; continue }
    if (Test-Path (Join-Path $sys32 $dep)) { continue }   # OS 標準
    $failures += "$name -> $dep（同じフォルダにも System32 にも無い）"
  }
}

Write-Host ("調べた exe/dll: {0} 個" -f $seen.Count)
if ($failures.Count -gt 0 -or -not $vcOk) {
  $failures | Sort-Object -Unique | ForEach-Object { Write-Host "FAIL: $_" }
  exit 1
}
Write-Host "OK: すべての依存が同じフォルダか OS 標準（System32）で満たされる"
exit 0
