# 更新の取得（差分・分割ダウンロード・再開）の端から端までの確認。窓・音・GitHub への書き込みは無い。
#   pwsh tools\update\update_fetch_e2e.ps1 -Exe <DX12Engine.exe> -Work <作業フォルダ> [-ZipUrl <既存リリースの zip>] [-SlowKBps 4096]
# 1) 既存リリースの zip を 1 回だけ取り、展開 → ファイル一覧・SHA256SUMS を作って、ローカルの Range 対応サーバーで配る
# 2) 「手元の版」は展開物のコピー（小さなファイル 2 個を書き換え・1 個を消す）
# 3) 取得を 3 通りで測る: 1 本・全体 / 6 本・全体 / 6 本・差分。結果は <Work>\summary.json
# 終わったら -Work を丸ごと消すこと（約 1GB 使う）。
param(
  [Parameter(Mandatory)][string]$Exe,
  [Parameter(Mandatory)][string]$Work,
  [string]$ZipUrl = 'https://github.com/ryuto-alt/dx12/releases/download/v3.8.0/dx12-engine-v3.8.0.zip',
  [int]$SlowKBps = 4096,
  [int]$Port = 18081
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here '..\..\installer\New-UpdateManifest.ps1')
New-Item -ItemType Directory -Force $Work | Out-Null
$dist = Join-Path $Work 'dist'; $ext = Join-Path $Work 'ext'; $inst = Join-Path $Work 'inst'
New-Item -ItemType Directory -Force $dist, $ext | Out-Null
$zipName = Split-Path -Leaf $ZipUrl
$zip = Join-Path $dist $zipName
if (-not (Test-Path -LiteralPath $zip)) { & curl.exe -sSL -o $zip $ZipUrl; if ($LASTEXITCODE) { throw 'zip を取れない' } }
if (-not (Test-Path -LiteralPath (Join-Path $ext 'DX12Engine.exe'))) { & tar.exe -xf $zip -C $ext; if ($LASTEXITCODE) { throw '展開に失敗' } }
$mf = Join-Path $dist ($zipName -replace '\.zip$', '.manifest.txt')
$n = New-UpdateManifest -Stage $ext -Zip $zip -OutPath $mf
"manifest files: $n"
$sums = @()
foreach ($t in @($zip, $mf)) {
  $h = (Get-FileHash -Algorithm SHA256 -LiteralPath $t).Hash.ToLowerInvariant()
  $sums += "$h  $(Split-Path -Leaf $t)"
}
[IO.File]::WriteAllText((Join-Path $dist 'SHA256SUMS'), (($sums -join "`n") + "`n"), (New-Object Text.UTF8Encoding $false))

# 手元の版: 展開物のコピーを少しだけ変える
if (Test-Path -LiteralPath $inst) { [IO.Directory]::Delete($inst, $true) }
Copy-Item -Recurse -LiteralPath $ext -Destination $inst
$small = Get-ChildItem -LiteralPath $inst -Recurse -File | Where-Object { $_.Length -gt 0 -and $_.Length -lt 100KB } | Select-Object -First 3
if ($small.Count -ge 2) {
  [IO.File]::AppendAllText($small[0].FullName, "`nlocal edit")
  [IO.File]::AppendAllText($small[1].FullName, "`nlocal edit")
  if ($small.Count -ge 3) { [IO.File]::Delete($small[2].FullName) }
}

# サーバー
$log = Join-Path $Work 'server.log'
if (Test-Path -LiteralPath $log) { [IO.File]::Delete($log) }
$srv = Start-Process -PassThru -WindowStyle Hidden python -ArgumentList @((Join-Path $here 'range_http_server.py'), $dist, $Port, '--slow', $SlowKBps, '--log', $log)
Start-Sleep -Seconds 2
$url = "http://127.0.0.1:$Port/$zipName"
$results = [ordered]@{}
try {
  foreach ($case in @(
      @{ name = 'conn1_full';  args = @('--connections', '1', '--no-delta') },
      @{ name = 'conn6_full';  args = @('--connections', '6', '--no-delta') },
      @{ name = 'conn6_delta'; args = @('--connections', '6') })) {
    $stage = Join-Path $Work ("stage_" + $case.name)
    if (Test-Path -LiteralPath $stage) { [IO.Directory]::Delete($stage, $true) }
    $sw = [Diagnostics.Stopwatch]::StartNew()
    # GUI サブシステムの exe は & では待たないので Start-Process -Wait（窓は出ない CLI）
    $p = Start-Process -FilePath $Exe -ArgumentList (@('--update-fetch-test', $url, $inst, $stage) + @($case.args)) -Wait -PassThru -WindowStyle Hidden
    $code = $p.ExitCode
    $sw.Stop()
    $rj = "$stage.result.json"
    $r = if (Test-Path -LiteralPath $rj) { Get-Content -Raw -LiteralPath $rj | ConvertFrom-Json } else { $null }
    $results[$case.name] = [ordered]@{ exit = $code; wallSec = [math]::Round($sw.Elapsed.TotalSeconds, 2); result = $r }
    "{0}: exit={1} wall={2}s {3}" -f $case.name, $code, [math]::Round($sw.Elapsed.TotalSeconds, 2), ($r | ConvertTo-Json -Compress)
  }
  # 差分で出来た展開先が、本物の展開物と同じ内容か（手元の版 + 取った差分 = 新版）
  $stage = Join-Path $Work 'stage_conn6_delta'
  $src = $results['conn6_delta'].result.srcDir
  $bad = 0
  if ($src -and (Test-Path -LiteralPath $src)) {
    foreach ($f in Get-ChildItem -LiteralPath $src -Recurse -File) {
      $rel = $f.FullName.Substring($src.TrimEnd('\').Length + 1)
      $o = Join-Path $ext $rel
      if (-not (Test-Path -LiteralPath $o) -or (Get-FileHash -LiteralPath $o -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash) { $bad++ }
    }
  }
  $results['deltaStageMismatch'] = $bad
  "deltaStageMismatch=$bad"
} finally {
  if ($srv -and -not $srv.HasExited) { Stop-Process -Id $srv.Id -Force }
}
$results | ConvertTo-Json -Depth 6 | Set-Content -Encoding UTF8 (Join-Path $Work 'summary.json')
