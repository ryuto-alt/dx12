# 配布ゲームの実ブート経路の検査（W2-GR1 + 起動スプラッシュの「遅いときだけ出す」）。窓は出さない・音は出さない・マウスに触らない。
#   サンプルプロジェクトを --build（ヘッドレス）で作り、できた Game.exe を DX12E_SPLASH_NOSHOW=1（起動画面もゲームの窓も表示しない検査モード）で
#   起動して、ログの GameBoot 行 / GameSplash 行で次を確かめる。assets/splash.json を変えて 3 通りで回す:
#     A. showAfterMs=0（必ず出す）・画像なし : 題名 + メーターの 1 枚目が重い初期化より前に出る / Finish が呼ばれる / メイン窓の表示要求 / 最初のゲームフレーム
#     B. showAfterMs=5000（遅いときだけ）    : 準備が 5 秒以内に終われば一度も出さずにゲームの窓へ（起動が 5 秒を超える環境では「出す」側を確かめる）
#     C. showAfterMs=0 + PNG の画像          : キーアートの窓（検査では作らない）が出る判定・Finish・メイン窓の表示要求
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

# 1 回ぶん: splash.json を書いてビルドし、検査モードで起動して、ログを返す
function Invoke-Variant([string]$name, [string]$splashJson, [bool]$withImage, [bool]$warmup = $false) {
    $assets = Join-Path $proj 'assets'
    New-Item -ItemType Directory -Force $assets | Out-Null
    Set-Content -Path (Join-Path $assets 'splash.json') -Value $splashJson -Encoding UTF8
    if ($withImage) {
        Add-Type -AssemblyName System.Drawing
        New-Item -ItemType Directory -Force (Join-Path $assets 'splash') | Out-Null
        $bmp = New-Object System.Drawing.Bitmap 1280, 720
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.Clear([System.Drawing.Color]::FromArgb(255, 30, 40, 70))
        $g.Dispose()
        $bmp.Save((Join-Path $assets 'splash\splash.png'), [System.Drawing.Imaging.ImageFormat]::Png)
        $bmp.Dispose()
    }
    $p = Start-Process -FilePath $EngineExe -ArgumentList @('--background', '--build', $proj) -WorkingDirectory $engineDir -PassThru -Wait -WindowStyle Hidden
    $game = Join-Path $proj 'build\game\Game.exe'
    if ($p.ExitCode -ne 0 -or -not (Test-Path $game)) { Write-Host "SKIP: ゲームをビルドできません ($name / $($p.ExitCode))"; exit 77 }
    $env:DX12E_SPLASH_NOSHOW = '1'
    $env:DX12E_GAME_SHOT = Join-Path $work "shot_$name.png"
    $env:DX12E_GAME_SHOT_SEC = '2'
    # 配布ゲームのログは既定で %LOCALAPPDATA%\<ゲーム名>\logs へ出る。この検査はゲームのフォルダで読むので、DX12E_LOG_DIR で戻す。
    $env:DX12E_LOG_DIR = Split-Path -Parent $game
    $logFile = Join-Path (Split-Path -Parent $game) 'dx12_engine.log'
    if ($warmup) {
        # 初回起動はドライバのシェーダ変換が温まっていない（20 秒前後かかることがある）。1 回捨てて、温まった状態の時間を測る
        Start-Process -FilePath $game -WorkingDirectory (Split-Path -Parent $game) -Wait -WindowStyle Hidden | Out-Null
    }
    Remove-Item $logFile -ErrorAction SilentlyContinue
    $gp = Start-Process -FilePath $game -WorkingDirectory (Split-Path -Parent $game) -PassThru -Wait -WindowStyle Hidden
    if ($gp.ExitCode -ne 0) { Write-Host "FAIL: ゲームの終了コード $($gp.ExitCode) ($name)"; exit 1 }
    return $(if (Test-Path $logFile) { Get-Content $logFile -Raw -Encoding UTF8 } else { '' })
}

function Get-Ms([string]$log, [string]$pattern) {
    $m = [regex]::Match($log, $pattern)
    if ($m.Success) { return [double]$m.Groups[1].Value } else { return -1.0 }
}

try {
    New-Item -ItemType Directory -Force $work | Out-Null
    $p = Start-Process -FilePath $EngineExe -ArgumentList @('--background', '--new-project', $proj, '--template', 'empty') -WorkingDirectory $engineDir -PassThru -Wait -WindowStyle Hidden
    if ($p.ExitCode -ne 0) { Write-Host "SKIP: プロジェクトを作れません ($($p.ExitCode))"; exit 77 }

    $fail = @()
    $summary = @()

    # ---- A: 必ず出す（題名 + メーター）
    $log = Invoke-Variant 'A' '{"showAfterMs":0,"minShowMs":0}' $false $true
    $first = Get-Ms $log 'スプラッシュ: first frame @ (\d+) ms'
    $fin = Get-Ms $log 'GameBoot: Finish 呼び出し @ (\d+) ms'
    $show = Get-Ms $log 'GameBoot: メイン窓の表示 @ (\d+) ms'
    $frame = Get-Ms $log 'GameBoot: 最初のゲームフレーム @ (\d+) ms'
    if ($log -notmatch '題名 \+ メーターモード') { $fail += 'A: 題名 + メーターのモードになっていない' }
    if ($first -lt 0) { $fail += 'A: 起動画面の 1 枚目が出ていない' }
    elseif ($first -gt $MaxSplashFirstMs) { $fail += "A: 起動画面の 1 枚目が遅い: $first ms" }
    if ($fin -lt 0) { $fail += 'A: Finish が呼ばれていない' }
    if ($show -lt 0) { $fail += 'A: メイン窓の表示要求が出ていない' }
    if ($frame -lt 0) { $fail += 'A: 最初のゲームフレームの記録が無い' }
    if ($first -ge 0 -and $frame -ge 0 -and $first -ge $frame) { $fail += 'A: 起動画面の 1 枚目が最初のゲームフレームより後' }
    if ($fin -ge 0 -and $show -ge 0 -and $show -lt $fin) { $fail += 'A: 窓の表示要求が Finish より前' }
    if ($log -notmatch 'GAME_SHOT: \S+') { $fail += 'A: ゲームがシーン画像を書いていない（描画が回っていない）' }
    $summary += "A(show) first=$first Finish=$fin show=$show frame=$frame"

    # ---- B: 遅いときだけ出す（showAfterMs=5000）
    $log = Invoke-Variant 'B' '{"showAfterMs":5000,"minShowMs":1000}' $false
    $fin = Get-Ms $log 'GameBoot: Finish 呼び出し @ (\d+) ms'
    $show = Get-Ms $log 'GameBoot: メイン窓の表示 @ (\d+) ms'
    $frame = Get-Ms $log 'GameBoot: 最初のゲームフレーム @ (\d+) ms'
    if ($fin -lt 0 -or $show -lt 0 -or $frame -lt 0) { $fail += 'B: Finish / 窓の表示要求 / 最初のゲームフレームのどれかが無い' }
    elseif ($fin -lt 4800) {
        # 速い起動: 一度も出さずにゲームの窓へ
        if ($log -notmatch 'GameSplash: 出さずにゲームの窓へ') { $fail += "B: 速い起動（Finish $fin ms）なのに「出さずに」の記録が無い" }
        if ($log -match 'GameSplash: 題名 \+ メーターを出す') { $fail += 'B: 速い起動なのに起動画面を出している' }
        if ($log -match 'スプラッシュ: first frame @') { $fail += 'B: 速い起動なのに起動画面の 1 枚目が描かれている' }
        if ($show -lt $fin) { $fail += 'B: 窓の表示要求が Finish より前' }
        $summary += "B(fast: no splash) Finish=$fin show=$show frame=$frame"
    }
    elseif ($fin -gt 5200) {
        if ($log -notmatch 'GameSplash: 題名 \+ メーターを出す') { $fail += "B: 遅い起動（Finish $fin ms）なのに起動画面を出していない" }
        $summary += "B(slow: splash shown) Finish=$fin show=$show frame=$frame"
    }
    else { $summary += "B(boundary) Finish=${fin} ms: 判定しない" }

    # ---- C: キーアート（画像）。検査モードなので窓は作らない
    $log = Invoke-Variant 'C' '{"image":"splash/splash.png","showAfterMs":0,"minShowMs":0,"progressBar":true}' $true
    $fin = Get-Ms $log 'GameBoot: Finish 呼び出し @ (\d+) ms'
    $show = Get-Ms $log 'GameBoot: メイン窓の表示 @ (\d+) ms'
    $frame = Get-Ms $log 'GameBoot: 最初のゲームフレーム @ (\d+) ms'
    $kshow = Get-Ms $log 'GameSplash: keyart: 表示 @ (\d+) ms'
    if ($log -notmatch 'GameSplash: キーアートモード') { $fail += 'C: キーアートのモードになっていない（画像を読めていない）' }
    if ($kshow -lt 0) { $fail += 'C: キーアートを出す判定が無い' }
    if ($fin -lt 0 -or $show -lt 0 -or $frame -lt 0) { $fail += 'C: Finish / 窓の表示要求 / 最初のゲームフレームのどれかが無い' }
    if ($fin -ge 0 -and $show -ge 0 -and $show -lt $fin) { $fail += 'C: 窓の表示要求が Finish より前' }
    if ($kshow -ge 0 -and $frame -ge 0 -and $kshow -ge $frame) { $fail += 'C: キーアートが最初のゲームフレームより後' }
    $summary += "C(keyart) show=$kshow Finish=$fin gameShow=$show frame=$frame"

    if ($fail.Count -gt 0) { $summary | ForEach-Object { Write-Host $_ }; $fail | ForEach-Object { Write-Host "FAIL: $_" }; exit 1 }
    $summary | ForEach-Object { Write-Host "OK: $_" }
    exit 0
}
finally {
    Remove-Item Env:DX12E_SPLASH_NOSHOW, Env:DX12E_GAME_SHOT, Env:DX12E_GAME_SHOT_SEC, Env:DX12E_LOG_DIR -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
