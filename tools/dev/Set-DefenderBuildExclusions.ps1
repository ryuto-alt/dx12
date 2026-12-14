<#
  ビルド出力フォルダだけを Windows Defender のリアルタイム保護の対象外(フォルダ除外)にする。
  cl.exe / link.exe が書く大量の .obj / .pdb / .exe をスキャンされないので、ビルドとテスト起動が速くなる。

    pwsh -NoProfile -File tools\dev\Set-DefenderBuildExclusions.ps1            # 追加(管理者へ自己昇格。UAC の確認が出る)
    pwsh -NoProfile -File tools\dev\Set-DefenderBuildExclusions.ps1 -Remove    # 追加した除外だけを外す
    pwsh -NoProfile -File tools\dev\Set-DefenderBuildExclusions.ps1 -List      # 昇格せずに、いまの除外と、このスクリプトの対象を表示

  対象(これだけ。プロセス除外・ソース・Downloads・ユーザーフォルダ全体は入れない):
    <ユーザー>\dx12\build                 本体のビルド出力(FetchContent の assimp-src / assimp-build も build\release\_deps の下なので含まれる)
    <ユーザー>\dx12-wt\*\build            worktree のビルド出力(Defender の除外はパスに * を使える。* は 1 階層ぶん。worktree のソースは対象外)
    <ユーザー>\.cache\uno-ccache          ccache のキャッシュ(cmake/UnoCcache.cmake の既定の置き場。UNO_CCACHE_DIR で変えたらここも)
  追加前の除外は一切変えない。-Remove は上の 3 つだけを外す(他の除外は触らない)。
  実行内容は画面に出し、<TEMP>\uno-defender-exclusions.log にも残す。
#>
param(
    [switch]$Remove,
    [switch]$List,
    [string]$UserHome = '',
    [string]$LogPath = '',
    [switch]$Elevated
)
$ErrorActionPreference = 'Stop'
if (-not $UserHome) { $UserHome = $env:USERPROFILE }
if (-not $LogPath) { $LogPath = Join-Path $env:TEMP 'uno-defender-exclusions.log' }

$targets = @(
    (Join-Path $UserHome 'dx12\build'),
    (Join-Path $UserHome 'dx12-wt\*\build'),
    (Join-Path $UserHome '.cache\uno-ccache')
)

function Write-Both([string]$m) { Write-Host $m; Add-Content -LiteralPath $LogPath -Value $m -Encoding utf8 }

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    return ([Security.Principal.WindowsPrincipal]$id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if ($List) {
    Write-Host 'このスクリプトの対象:'; $targets | ForEach-Object { Write-Host "  $_" }
    try { $cur = @((Get-MpPreference).ExclusionPath) } catch { Write-Host "Get-MpPreference に失敗: $($_.Exception.Message)"; exit 1 }
    Write-Host 'いまの Defender のフォルダ除外:'; $cur | ForEach-Object { Write-Host "  $_" }
    exit 0
}

if (-not (Test-Admin)) {
    Write-Host '管理者権限が要るので昇格します(UAC の確認が出ます)...'
    Remove-Item -LiteralPath $LogPath -Force -ErrorAction SilentlyContinue
    $a = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-UserHome', $UserHome, '-LogPath', $LogPath, '-Elevated')
    if ($Remove) { $a += '-Remove' }
    try {
        $p = Start-Process -FilePath (Get-Process -Id $PID).Path -ArgumentList $a -Verb RunAs -Wait -PassThru
    } catch { Write-Host "昇格できませんでした(UAC を拒否した?): $($_.Exception.Message)"; exit 1 }
    if (Test-Path -LiteralPath $LogPath) { Get-Content -LiteralPath $LogPath }
    exit $p.ExitCode
}

try {
    Write-Both ("[{0}] {1}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $(if ($Remove) { '除外を外す' } else { '除外を追加' }))
    $before = @((Get-MpPreference).ExclusionPath)
    foreach ($t in $targets) {
        $has = $before -contains $t
        if ($Remove) {
            if ($has) { Remove-MpPreference -ExclusionPath $t; Write-Both "  removed: $t" } else { Write-Both "  (無い): $t" }
        } else {
            if (-not $has) { Add-MpPreference -ExclusionPath $t; Write-Both "  added:   $t" } else { Write-Both "  (済み):  $t" }
        }
    }
    $after = @((Get-MpPreference).ExclusionPath)
    Write-Both '現在のフォルダ除外:'
    foreach ($x in $after) { Write-Both "  $x" }
    exit 0
} catch {
    Write-Both "失敗: $($_.Exception.Message)(Defender が別の製品の管理下 / 組織のポリシーで変更不可の可能性)"
    exit 1
} finally {
    if ($Elevated) { Start-Sleep -Seconds 3 }
}
