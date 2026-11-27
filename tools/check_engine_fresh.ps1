<#
  DX12Engine.exe が最新のソースで作られているかを確かめる（DF-W1-R2A-01 の再発防止）。
  テストだけを建てる修正（ctest -R ... の対象ビルド）では DX12Engine が再リンクされず、
  ダッグフードやゲートが古い exe で走る。ゲート / ダッグフードの前に実行する。

    pwsh tools/check_engine_fresh.ps1                # 古ければ終了コード 1
    pwsh tools/check_engine_fresh.ps1 -Dir build\x

  ninja -t inputs（ninja は CMakeCache の CMAKE_MAKE_PROGRAM）で DX12Engine の入力（.lib/.obj/ソース）を列挙し、
  exe より新しいものがあれば古いと判定する。古ければ
  tools\build.ps1 で建て直すこと。
#>
param([string]$Dir = 'build\release')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$full = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $Dir))
$ninja = 'ninja'
$m = Select-String -Path (Join-Path $full 'CMakeCache.txt') -Pattern '^CMAKE_MAKE_PROGRAM:FILEPATH=(.+)$' | Select-Object -First 1
if ($m) { $ninja = $m.Matches[0].Groups[1].Value.Trim() }
# ninja -n は先頭の CMake 再構成で止まって先を評価しないことがあるので、入力ファイルの更新時刻で比べる
$exe = Join-Path $full 'DX12Engine.exe'
if (-not (Test-Path $exe)) { Write-Host '[fresh] NG: DX12Engine.exe is missing. Run: pwsh tools/build.ps1'; exit 1 }
$exeTime = (Get-Item $exe).LastWriteTimeUtc
$inputs = & $ninja -C $full -t inputs DX12Engine 2>$null | Where-Object { $_ -and $_ -notmatch '^ninja:' }
$newer = @()
foreach ($i in $inputs) {
    $f = if ([IO.Path]::IsPathRooted($i)) { $i } else { Join-Path $full $i }
    if ((Test-Path -LiteralPath $f -PathType Leaf) -and (Get-Item -LiteralPath $f).LastWriteTimeUtc -gt $exeTime) { $newer += $i }
}
if ($newer.Count -eq 0) {
    Write-Host '[fresh] OK: DX12Engine.exe is up to date'
    exit 0
}
Write-Host "[fresh] NG: DX12Engine.exe is STALE ($($newer.Count) inputs are newer). Run: pwsh tools/build.ps1"
$newer | Select-Object -First 5 | ForEach-Object { Write-Host "  $_" }
exit 1
