# DF-W1-R1B-01 の回帰: engine_instance.ps1 が assets の /MIR の後で UI 書体を足す（build 出力 / third_party の両経路）。GPU 不要。
param([Parameter(Mandatory)][string]$RepoRoot)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $RepoRoot 'tools\lib\UiFonts.psm1') -Force
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("uifonts_" + [guid]::NewGuid().ToString('N'))
try {
    $inst = Join-Path $tmp 'inst'; $buildA = Join-Path $tmp 'buildA'; $buildB = Join-Path $tmp 'buildB'
    New-Item -ItemType Directory -Force (Join-Path $buildA 'assets\editor\fonts\ui'), $buildB, (Join-Path $inst 'assets') | Out-Null
    Set-Content (Join-Path $buildA 'assets\editor\fonts\ui\UnoUISans-Regular.ttf') 'x'
    $fail = @()
    Copy-DxUiFonts -BuildDir $buildA -RepoRoot $RepoRoot -InstanceDir $inst
    if (-not (Test-Path (Join-Path $inst 'assets\editor\fonts\ui\UnoUISans-Regular.ttf'))) { $fail += 'build 出力の書体が入らない' }
    $inst2 = Join-Path $tmp 'inst2'
    Copy-DxUiFonts -BuildDir $buildB -RepoRoot $RepoRoot -InstanceDir $inst2
    if (-not (Test-Path (Join-Path $inst2 'assets\editor\fonts\ui\UnoUISans-Regular.ttf'))) { $fail += 'third_party 経路の書体が入らない' }
    # 配線: 2 つの起動スクリプトが assets /MIR の後で呼ぶ
    foreach ($f in 'tools\engine_instance.ps1', 'tools\dogfood\run.ps1') {
        $t = Get-Content (Join-Path $RepoRoot $f) -Raw
        $m = [regex]::Match($t, "(?s)'assets'\)\s*\(Join-Path \`$\w+ 'assets'\)\s*/MIR.*?Copy-DxUiFonts")
        if (-not $m.Success) { $fail += "$f が /MIR の後で Copy-DxUiFonts を呼んでいない" }
    }
    if ($fail) { $fail | ForEach-Object { Write-Error $_ -ErrorAction Continue }; exit 1 }
    Write-Output 'ok'; exit 0
} finally { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue }
