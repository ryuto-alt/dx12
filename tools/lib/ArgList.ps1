<#
  -ExtraArgs のような「エンジンへそのまま渡す引数」を正規化する(dot-source して使う)。

    . (Join-Path $PSScriptRoot 'lib\ArgList.ps1')
    $list = ConvertTo-DxArgList $ExtraArgs

  背景: pwsh -File では string[] 引数が「カンマでつないだ 1 本の文字列」で届く。昔はそれをカンマで全部割っていたので、
  値にカンマを含む引数(--splash-skip-at 300,800,1200)を渡せなかった。

  規則:
    ・2 要素以上の配列(= 本物の配列。-Command やスクリプト内の呼び出し)は、各要素をそのまま 1 引数にする(割らない)。
    ・1 要素だけのとき(1 本の文字列。-File 経由のカンマ連結を含む)は、カンマで区切って、次の規則で引数へ組み直す。
        - フラグ(--name / -name。先頭が - か -- で次が英字)の区切りは、そこで新しい引数にする。
        - フラグでない区切りは、直前がフラグなら「値」の始まり、それ以外(値が続くとき)は値の一部としてカンマごと連結する。
      例: "--splash-skip-at,300,800,1200,--splash-dump,C:\out" → --splash-skip-at / 300,800,1200 / --splash-dump / C:\out
          "--a,--b" → --a / --b     "--x,v" → --x / v     "300,800" → 300,800(1 本のまま)
    ・1 要素だけの文字列は、まず空白で単語に分ける("--a --b" → --a / --b。"…" で囲んだ部分は空白を含んでも 1 語で、囲みは外す)。
      各単語は、囲みが無ければ上のカンマの規則を単語ごとに当てる。囲んだ語はそのまま 1 引数(カンマも割らない)。
      空白を含む値を 1 本の文字列で渡すときは "…" で囲むこと。2 要素以上の配列は空白でも割らない。
    ・空の要素は捨てる。
#>
function ConvertTo-DxArgList {
    [CmdletBinding()]
    param([AllowNull()][AllowEmptyCollection()][object[]]$Value)
    $items = @($Value | Where-Object { $null -ne $_ } | ForEach-Object { [string]$_ })
    if ($items.Count -eq 0) { return @() }
    if ($items.Count -ge 2) { return @($items | Where-Object { $_ -ne '' }) }
    $out = New-Object System.Collections.Generic.List[string]
    # 1 本の文字列を、囲みの外の空白で単語に分ける
    $words = New-Object System.Collections.Generic.List[object]   # @{ text; quoted }
    $sb = New-Object System.Text.StringBuilder
    $inQ = $false; $quoted = $false
    foreach ($ch in $items[0].ToCharArray()) {
        if ($ch -eq [char]'"') { $inQ = -not $inQ; $quoted = $true; continue }
        if (-not $inQ -and [char]::IsWhiteSpace($ch)) {
            if ($sb.Length -gt 0 -or $quoted) { $words.Add(@{ text = $sb.ToString(); quoted = $quoted }) }
            [void]$sb.Clear(); $quoted = $false
            continue
        }
        [void]$sb.Append($ch)
    }
    if ($sb.Length -gt 0 -or $quoted) { $words.Add(@{ text = $sb.ToString(); quoted = $quoted }) }
    foreach ($w in $words) {
        if ($w.quoted) { if ($w.text -ne '') { $out.Add($w.text) }; continue }
        $cur = $null          # 値を組み立て中の引数(フラグでないもの)
        foreach ($tok in ($w.text -split ',')) {
            if ($tok -eq '') { continue }
            if ($tok -match '^--?[A-Za-z]') {
                if ($null -ne $cur) { $out.Add($cur); $cur = $null }
                $out.Add($tok)
            } else {
                if ($null -eq $cur) { $cur = $tok } else { $cur += ',' + $tok }
            }
        }
        if ($null -ne $cur) { $out.Add($cur) }
    }
    return @($out.ToArray())
}

# Start-Process -ArgumentList に渡す前に、空白を含む要素を "..." で囲む(PS7 は配列要素を囲まずに空白で連結するため)。
function ConvertTo-DxProcessArgs {
    [CmdletBinding()]
    param([AllowNull()][AllowEmptyCollection()][object[]]$Value)
    return @(@($Value) | ForEach-Object {
        $s = [string]$_
        if ($s -match '\s' -and $s -notmatch '^".*"$') { '"' + $s.Replace('"', '\"') + '"' } else { $s }
    })
}
