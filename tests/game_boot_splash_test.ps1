# 配布ゲームの実ブート経路の検査（W2-GR1）。窓は出さない・音は出さない・マウスに触らない。
#   サンプルプロジェクトを --build（ヘッドレス）で作り、できた Game.exe を DX12E_SPLASH_NOSHOW=1（起動画面もゲームの窓も表示しない検査モード）で
#   起動して、ログの GameBoot 行で次を確かめる:
#     起動画面の 1 枚目が重い初期化より前に出る / Finish が呼ばれる / メイン窓の表示要求が出る / 最初のゲームフレームが来る / 1 枚目の時刻
#   終了コード: 0=合格 1=不合格 77=環境スキップ（GameRuntime を建てていない・GPU なし 等）
param(
    [Parameter(Mandatory)][string]$EngineExe,
    [double]$MaxSplashFirstMs = 3000
)
$ErrorActionPreference = 'Stop'
$engineDir = Split-Path -Parent $EngineExe
if (-not (Test-Path (Join-Path $engineDir 'GameRuntime.exe'))) { Write-Host 'SKIP: GameRuntime.exe がありません'; exit 77 }
$work = Join-Path ([IO.Path]::GetTempPath()) ("gr1boot_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$proj = Join-Path $work 'BootSample'
try {
    New-Item -ItemType Directory -Force $work | Out-Null
    $p = Start-Process -FilePath $EngineExe -ArgumentList @('--background', '--new-project', $proj, '--template', 'empty') -WorkingDirectory $engineDir -PassThru -Wait -WindowStyle Hidden
    if ($p.ExitCode -ne 0) { Write-Host "SKIP: プロジェクトを作れません ($($p.ExitCode))"; exit 77 }
    $p = Start-Process -FilePath $EngineExe -ArgumentList @('--background', '--build', $proj) -WorkingDirectory $engineDir -PassThru -Wait -WindowStyle Hidden
    $game = Join-Path $proj 'build\game\Game.exe'
    if ($p.ExitCode -ne 0 -or -not (Test-Path $game)) { Write-Host "SKIP: ゲームをビルドできません ($($p.ExitCode))"; exit 77 }

    $env:DX12E_SPLASH_NOSHOW = '1'
    $env:DX12E_GAME_SHOT = Join-Path $work 'shot.png'
    $env:DX12E_GAME_SHOT_SEC = '2'
    # 標準出力は CP932 として読まれて化けるので、UTF-8 のログファイルを読む
    # WIN32 アプリなので Start-Process -Wait で待つ。ログ（dx12_engine.log）は作業フォルダに書かれる
    # 配布ゲームのログは既定で %LOCALAPPDATA%\<ゲーム名>\logs へ出る。この検査はゲームのフォルダで読むので、DX12E_LOG_DIR で戻す。
    $env:DX12E_LOG_DIR = Split-Path -Parent $game
    $gp = Start-Process -FilePath $game -WorkingDirectory (Split-Path -Parent $game) -PassThru -Wait -WindowStyle Hidden
    if ($gp.ExitCode -ne 0) { Write-Host "FAIL: ゲームの終了コード $($gp.ExitCode)"; exit 1 }
    $logFile = Join-Path (Split-Path -Parent $game) 'dx12_engine.log'
    $log = if (Test-Path $logFile) { Get-Content $logFile -Raw -Encoding UTF8 } else { '' }

    $fail = @()
    $m1 = [regex]::Match($log, 'スプラッシュ: first frame @ (\d+) ms')
    $mFin = [regex]::Match($log, 'GameBoot: Finish 呼び出し @ (\d+) ms')
    $mShow = [regex]::Match($log, 'GameBoot: メイン窓の表示 @ (\d+) ms')
    $mFrame = [regex]::Match($log, 'GameBoot: 最初のゲームフレーム @ (\d+) ms')
    if (-not $m1.Success) { $fail += '起動画面の 1 枚目が出ていない' }
    elseif ([double]$m1.Groups[1].Value -gt $MaxSplashFirstMs) { $fail += "起動画面の 1 枚目が遅い: $($m1.Groups[1].Value) ms" }
    if (-not $mFin.Success) { $fail += 'Finish が呼ばれていない' }
    if (-not $mShow.Success) { $fail += 'メイン窓の表示要求が出ていない' }
    if (-not $mFrame.Success) { $fail += '最初のゲームフレームの記録が無い' }
    if ($m1.Success -and $mFrame.Success -and ([double]$m1.Groups[1].Value -ge [double]$mFrame.Groups[1].Value)) { $fail += '起動画面の 1 枚目が最初のゲームフレームより後' }
    if ($mFin.Success -and $mShow.Success -and ([double]$mShow.Groups[1].Value -lt [double]$mFin.Groups[1].Value)) { $fail += '窓の表示要求が Finish より前' }
    if ($log -notmatch 'GAME_SHOT: \S+') { $fail += 'ゲームがシーン画像を書いていない（描画が回っていない）' }
    if ($fail.Count -gt 0) { $fail | ForEach-Object { Write-Host "FAIL: $_" }; exit 1 }
    Write-Host ("OK: splash first={0} ms / game first frame={1} ms / Finish={2} ms / show={3} ms" -f $m1.Groups[1].Value, $mFrame.Groups[1].Value, $mFin.Groups[1].Value, $mShow.Groups[1].Value)
    exit 0
}
finally {
    Remove-Item Env:DX12E_SPLASH_NOSHOW, Env:DX12E_GAME_SHOT, Env:DX12E_GAME_SHOT_SEC, Env:DX12E_LOG_DIR -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
