# UI 書体（IBM Plex）をインスタンス / 検証用ディレクトリの assets/editor/fonts/ui へ足す（DF-W1-R1B-01）。
# assets/ の /MIR では入らない（POST_BUILD が build 側の exe 隣へ置くだけ）ので、build 出力 → 無ければ third_party のサブセットから足す。
# FindUiFontFile は exe 隣の assets/editor/fonts/ui を最初に見る。無いと旧書体（Segoe UI + Yu Gothic UI）へ縮退する。
# assets の /MIR より「後」に呼ぶこと（/MIR は元に無いファイルを消す）。
function Copy-DxUiFonts {
    param([Parameter(Mandatory)][string]$BuildDir, [Parameter(Mandatory)][string]$RepoRoot, [Parameter(Mandatory)][string]$InstanceDir)
    $dst = Join-Path (Join-Path $InstanceDir 'assets') 'editor\fonts\ui'
    $src = Join-Path $BuildDir 'assets\editor\fonts\ui'
    New-Item -ItemType Directory -Force $dst | Out-Null
    if (Test-Path $src) { robocopy $src $dst *.ttf /NFL /NDL /NJH /NJS /NP | Out-Null }
    else {
        foreach ($g in 'ibm-plex', 'plemoljp', 'noto-sans-jp') {
            $gs = Join-Path $RepoRoot "third_party\fonts\$g\subset"
            if (Test-Path $gs) { robocopy $gs $dst *.ttf /NFL /NDL /NJH /NJS /NP | Out-Null }
        }
    }
    $global:LASTEXITCODE = 0
}
Export-ModuleMember -Function Copy-DxUiFonts
