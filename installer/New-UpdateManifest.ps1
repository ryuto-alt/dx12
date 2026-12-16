# 自動更新用のファイル一覧（差分更新）を作る。installer/build.ps1 と tools/update/update_fetch_e2e.ps1 が dot-source して使う。
#
# 自動更新（src/core/Updater.cpp / UpdateDelta.h）は、このファイルがリリースにあれば「手元と違うファイルだけ」を zip から Range 要求で取る
# （nvngx_dlss.dll・gh.exe・dxcompiler.dll など版をまたいで変わらない大きなファイルを落とさない）。
# 無いリリース・SHA256SUMS と合わないリリースは、従来どおり zip 全体を取る。
#
# 形式（UTF-8・LF・BOM なし）:
#   #uno-update-manifest 1
#   zip-name <zip のファイル名>
#   zip-size <バイト数>
#   zip-sha256 <16 進>
#   file <sha256> <サイズ> <zip の中の相対パス>
function New-UpdateManifest {
  param(
    [Parameter(Mandatory)][string]$Stage,      # zip の元になったフォルダ（この直下が zip の直下になる）
    [Parameter(Mandatory)][string]$Zip,
    [Parameter(Mandatory)][string]$OutPath
  )
  $zipHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Zip).Hash.ToLowerInvariant()
  $stageRoot = (Resolve-Path -LiteralPath $Stage).Path.TrimEnd('\')
  $lines = New-Object System.Collections.Generic.List[string]
  $lines.Add("#uno-update-manifest 1")
  $lines.Add("zip-name $(Split-Path -Leaf $Zip)")
  $lines.Add("zip-size $((Get-Item -LiteralPath $Zip).Length)")
  $lines.Add("zip-sha256 $zipHash")
  $files = Get-ChildItem -LiteralPath $Stage -Recurse -File | ForEach-Object {
    [pscustomobject]@{ Rel = $_.FullName.Substring($stageRoot.Length + 1).Replace('\', '/'); Size = $_.Length; Path = $_.FullName }
  } | Sort-Object { $_.Rel } -Culture ([cultureinfo]::InvariantCulture)
  foreach ($f in $files) {
    $h = (Get-FileHash -Algorithm SHA256 -LiteralPath $f.Path).Hash.ToLowerInvariant()
    $lines.Add("file $h $($f.Size) $($f.Rel)")
  }
  [IO.File]::WriteAllText($OutPath, (($lines -join "`n") + "`n"), (New-Object System.Text.UTF8Encoding $false))

  # zip の中の名前と一覧の名前が食い違うと、差分更新が毎回「使えない」になる（静かに全体取得へ戻る）。ここで検出して止める。
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  $zf = [IO.Compression.ZipFile]::OpenRead($Zip)
  try {
    $zipNames = New-Object System.Collections.Generic.HashSet[string]
    foreach ($e in $zf.Entries) { if (-not $e.FullName.EndsWith('/') -and -not $e.FullName.EndsWith('\')) { [void]$zipNames.Add($e.FullName.Replace('\', '/')) } }
  } finally { $zf.Dispose() }
  $missing = @($files | Where-Object { -not $zipNames.Contains($_.Rel) })
  if ($missing.Count -gt 0) { throw ("ファイル一覧と zip の名前が合わない（差分更新が使えなくなる）: " + (($missing | Select-Object -First 5 | ForEach-Object { $_.Rel }) -join ', ')) }
  if ($zipNames.Count -ne @($files).Count) { throw "ファイル一覧($(@($files).Count))と zip のファイル数($($zipNames.Count))が違う" }
  return @($files).Count
}
