# 使わない描画機能の遅延初期化の検査（W2-GR2 / GR-3）。窓は出さない・音は出さない・マウスに触らない。
#   空プロジェクトを --new-project で作り、シーンを「RT / SSR / SSGI / DLSS を使わない」形に書き換えて --build（ヘッドレス）し、
#   できた Game.exe を DX12E_SPLASH_NOSHOW=1 で起動してログを検査する:
#     1) 使わないシーン: 3 機能（DLSS / SSR・SSGI / RT）とも「使うときに作ります」と出て、起動時に作っていない
#     2) RT を使うシーン（既定のテンプレートのまま）: RT は「起動計測 ... （起動時）」で従来どおり作られる
#     3) 設定（settings.json）の feature_* = 0: 「使いません」と出て、RT を使うシーンでも作らず、最初のゲームフレームまで到達する
#     4) DX12E_LAZY_INIT=0: 使わないシーンでも従来どおり全部作る（A/B の逃げ道）
#   終了コード: 0=合格 1=不合格 77=環境スキップ（GameRuntime を建てていない・GPU なし 等）
param(
    [Parameter(Mandatory)][string]$EngineExe
)
$ErrorActionPreference = 'Stop'
$engineDir = Split-Path -Parent $EngineExe
if (-not (Test-Path (Join-Path $engineDir 'GameRuntime.exe'))) { Write-Host 'SKIP: GameRuntime.exe がありません'; exit 77 }
$work = Join-Path ([IO.Path]::GetTempPath()) ("gr2lazy_" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$fail = @()

function New-GameProject([string]$name, [bool]$useRt) {
    $proj = Join-Path $work $name
    $p = Start-Process -FilePath $EngineExe -ArgumentList @('--background', '--new-project', $proj, '--template', 'empty') -WorkingDirectory $engineDir -PassThru -Wait -WindowStyle Hidden
    if ($p.ExitCode -ne 0) { Write-Host "SKIP: プロジェクトを作れません ($($p.ExitCode))"; exit 77 }
    if (-not $useRt) {
        $scene = Join-Path $proj 'assets\scenes\main.json'
        $d = Get-Content $scene -Raw -Encoding UTF8 | ConvertFrom-Json
        foreach ($k in @('gi', 'raytracing', 'ssgi', 'ssr')) { $d.PSObject.Properties.Remove($k) }
        if ($d.PSObject.Properties['taa']) { $d.taa = [pscustomobject]@{ enabled = $true } }
        [IO.File]::WriteAllText($scene, ($d | ConvertTo-Json -Depth 64), (New-Object Text.UTF8Encoding($false)))
    }
    $p = Start-Process -FilePath $EngineExe -ArgumentList @('--background', '--build', $proj) -WorkingDirectory $engineDir -PassThru -Wait -WindowStyle Hidden
    $game = Join-Path $proj 'build\game\Game.exe'
    if ($p.ExitCode -ne 0 -or -not (Test-Path $game)) { Write-Host "SKIP: ゲームをビルドできません ($($p.ExitCode))"; exit 77 }
    return $game
}

function Invoke-Game([string]$game, [string]$settingsJson, [string]$lazyEnv) {
    $dir = Split-Path -Parent $game
    $sj = Join-Path $dir 'settings.json'
    if ($settingsJson) { [IO.File]::WriteAllText($sj, $settingsJson, (New-Object Text.UTF8Encoding($false))) }
    elseif (Test-Path $sj) { Remove-Item $sj -Force }
    $env:DX12E_SPLASH_NOSHOW = '1'
    $env:DX12E_GAME_SHOT = Join-Path $work 'shot.png'
    $env:DX12E_GAME_SHOT_SEC = '2'
    # 配布ゲームのログは既定で %LOCALAPPDATA%\<ゲーム名>\logs へ出る。この検査はゲームのフォルダで読むので、DX12E_LOG_DIR で戻す。
    $env:DX12E_LOG_DIR = $dir
    # プレイヤーの設定（settings.bin）はユーザーの %LOCALAPPDATA%\<ゲーム名> に書かれ、検査 3 の feature_* = 0 が次回へ持ち越されるので、
    # 実行ごとに作業フォルダの中へ隔離する。
    $ud = Join-Path $work 'userdata'
    if (Test-Path $ud) { Remove-Item $ud -Recurse -Force }
    $env:DX12E_USER_DATA_DIR = $ud
    if ($lazyEnv) { $env:DX12E_LAZY_INIT = $lazyEnv } else { Remove-Item Env:DX12E_LAZY_INIT -ErrorAction SilentlyContinue }
    try {
        $gp = Start-Process -FilePath $game -WorkingDirectory $dir -PassThru -Wait -WindowStyle Hidden
    } finally {
        Remove-Item Env:DX12E_SPLASH_NOSHOW, Env:DX12E_GAME_SHOT, Env:DX12E_GAME_SHOT_SEC, Env:DX12E_LAZY_INIT, Env:DX12E_LOG_DIR, Env:DX12E_USER_DATA_DIR -ErrorAction SilentlyContinue
    }
    $logFile = Join-Path $dir 'dx12_engine.log'
    $log = if (Test-Path $logFile) { Get-Content $logFile -Raw -Encoding UTF8 } else { '' }
    return @{ Exit = $gp.ExitCode; Log = $log }
}

function Check([string]$label, [bool]$cond) { if (-not $cond) { $script:fail += $label } }

try {
    New-Item -ItemType Directory -Force $work | Out-Null
    $gameNoRt = New-GameProject 'NoRt' $false
    $gameRt = New-GameProject 'Rt' $true

    # 1) 使わないシーン
    $r = Invoke-Game $gameNoRt '' ''
    Check '1: ゲームが正常終了しない' ($r.Exit -eq 0)
    Check '1: DLSS を遅延していない' ($r.Log -match 'アップスケーラ（DLSS） は使うときに作ります')
    Check '1: SSR/SSGI を遅延していない' ($r.Log -match 'SSR / SSGI は使うときに作ります')
    Check '1: RT を遅延していない' ($r.Log -match 'レイトレーシング（RT 影 / RT 反射 / DDGI） は使うときに作ります')
    Check '1: 使わないのに RT を作っている' ($r.Log -notmatch '起動計測: レイトレーシング')
    Check '1: 最初のゲームフレームが無い' ($r.Log -match 'GameBoot: 最初のゲームフレーム')
    Check '1: シーン画像が無い（描画が回っていない）' ($r.Log -match 'GAME_SHOT: \S+')

    # 4) 逃げ道: DX12E_LAZY_INIT=0
    $r = Invoke-Game $gameNoRt '' '0'
    Check '4: 遅延を止めたのに遅延している' ($r.Log -notmatch '使うときに作ります')
    Check '4: 遅延を止めたのに RT を作っていない' ($r.Log -match '起動計測: レイトレーシング.*起動時')

    # 2) RT を使うシーン（既定のテンプレート: GI「新」/ RT 影 / RT 反射 / SSGI / SSR）
    $r = Invoke-Game $gameRt '' ''
    Check '2: ゲームが正常終了しない' ($r.Exit -eq 0)
    Check '2: RT を使うシーンなのに起動時に作っていない' ($r.Log -match '起動計測: レイトレーシング.*起動時')
    Check '2: SSGI を使うシーンなのに起動時に作っていない' ($r.Log -match '起動計測: SSR / SSGI.*起動時')
    Check '2: RT を使うシーンなのに遅延している' ($r.Log -notmatch 'レイトレーシング（RT 影 / RT 反射 / DDGI） は使うときに作ります')

    # 3) 設定で使わない
    $r = Invoke-Game $gameRt '{"feature_raytracing":0,"feature_dlss":0,"feature_ssgi":0}' ''
    Check '3: ゲームが正常終了しない' ($r.Exit -eq 0)
    Check '3: RT の設定が効いていない' ($r.Log -match 'feature_raytracing=0）で使いません')
    Check '3: DLSS の設定が効いていない' ($r.Log -match 'feature_dlss=0）で使いません')
    Check '3: SSGI の設定が効いていない' ($r.Log -match 'feature_ssgi=0）で使いません')
    Check '3: 使わない設定なのに RT を作っている' ($r.Log -notmatch '起動計測: レイトレーシング')
    Check '3: 最初のゲームフレームが無い' ($r.Log -match 'GameBoot: 最初のゲームフレーム')

    if ($fail.Count -gt 0) { $fail | ForEach-Object { Write-Host "FAIL: $_" }; exit 1 }
    Write-Host 'OK: 遅延初期化（使わないシーン / RT を使うシーン / 設定で無効 / 逃げ道）'
    exit 0
}
finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
