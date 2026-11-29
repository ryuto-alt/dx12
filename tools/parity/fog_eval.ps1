# 体積光(フォグ)の検証ハーネス(W2-NB-C3)の入口。専用 venv の Python で `python -m parity.fog_eval <引数>` を実行する(終了コードもそのまま返す)。
#   pwsh -NoProfile -File tools/parity/fog_eval.ps1 --snapshot <lane>/<sha>          # NB はスナップショットから起動する(K28)
#   pwsh -NoProfile -File tools/parity/fog_eval.ps1 --build-dir <build/release のあるフォルダ>
#   pwsh -NoProfile -File tools/parity/fog_eval.ps1 --offline                         # エンジン無し(位相関数の積分だけ)
#   pwsh -NoProfile -File tools/parity/fog_eval.ps1 --from-dir .dx12\parity\fog\<日時>   # 撮影済みから指標だけ再計算
#   pwsh -NoProfile -File tools/parity/fog_eval.ps1 --compare a\fog_eval.json b\fog_eval.json
# 出力: <repo>/.dx12/parity/fog/<日時>/(git 管理外)。エンジンは engine_instance.ps1 で背景起動(name=fogeval・既定 port 8854(レーン G の MCP 帯))して終わりに必ず停止する。窓は出ない。
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$py = Join-Path $here '.venv\Scripts\python.exe'
if (-not (Test-Path $py)) {
    Write-Error "venv がありません。先に: pwsh -NoProfile -File $here\setup.ps1"
    exit 2
}
$env:PYTHONUTF8 = '1'
Push-Location $here
try {
    & $py -m parity.fog_eval @args
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
