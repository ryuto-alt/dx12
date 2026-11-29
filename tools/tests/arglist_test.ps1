<#
  tools/lib/ArgList.ps1(-ExtraArgs の正規化)と、それを使う engine_instance.ps1 / dogfood/run.ps1 の受け取り方のテスト。
  エンジンは起動しない(pwsh -File 経由の引数の届き方と -DryRun だけを見る)。
    pwsh tools/tests/arglist_test.ps1
#>
$ErrorActionPreference = 'Stop'
$toolsDir = Split-Path -Parent $PSScriptRoot
. (Join-Path $toolsDir 'lib\ArgList.ps1')
$fail = 0
function Assert-That([bool]$c, [string]$m) { if ($c) { Write-Host "  PASS: $m" } else { Write-Host "  FAIL: $m"; $script:fail++ } }
function J($a) { return (@($a) -join '|') }

Write-Host '(a) ConvertTo-DxArgList'
Assert-That ((J (ConvertTo-DxArgList @())) -eq '') 'empty'
Assert-That ((J (ConvertTo-DxArgList $null)) -eq '') 'null'
Assert-That ((J (ConvertTo-DxArgList '--background')) -eq '--background') 'single flag'
Assert-That ((J (ConvertTo-DxArgList '--a,--b')) -eq '--a|--b') 'flags joined by comma are split'
Assert-That ((J (ConvertTo-DxArgList '--x,v')) -eq '--x|v') 'flag,value is split (legacy form)'
Assert-That ((J (ConvertTo-DxArgList '--splash-skip-at,300,800,1200')) -eq '--splash-skip-at|300,800,1200') 'inner commas of a list value are kept'
Assert-That ((J (ConvertTo-DxArgList '--splash-skip-at,300,800,1200,--splash-dump,C:\out')) -eq '--splash-skip-at|300,800,1200|--splash-dump|C:\out') 'list value followed by another flag'
Assert-That ((J (ConvertTo-DxArgList '300,800')) -eq '300,800') 'bare list stays one argument'
Assert-That ((J (ConvertTo-DxArgList '--n,-5')) -eq '--n|-5') 'negative number is a value, not a flag'
Assert-That ((J (ConvertTo-DxArgList @('--splash-skip-at', '300,800,1200'))) -eq '--splash-skip-at|300,800,1200') 'real array: elements untouched'
Assert-That ((@(ConvertTo-DxArgList @('--a', 'x,y', '--b'))).Count -eq 3) 'real array: count preserved'
Assert-That ((J (ConvertTo-DxArgList '--a --b')) -eq '--a|--b') 'single string with a space: 2 args'
Assert-That ((J (ConvertTo-DxArgList '--p "C:\x y\z" --q')) -eq '--p|C:\x y\z|--q') 'quoted value with a space stays 1 arg'
Assert-That ((J (ConvertTo-DxArgList '--splash-skip-at 300,800,1200 --x')) -eq '--splash-skip-at|300,800,1200|--x') 'space-separated flag with a comma list value'
Assert-That ((@(ConvertTo-DxArgList @('--a b', '--c'))).Count -eq 2) 'real array: elements are not split on spaces'
Assert-That ((J (ConvertTo-DxProcessArgs @('--p', 'C:\a b\c', '1,2'))) -eq '--p|"C:\a b\c"|1,2') 'process args quote only whitespace'

Write-Host '(b) pwsh -File delivery'
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('dx12-arglist-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force $tmp | Out-Null
try {
    $probe = Join-Path $tmp 'probe.ps1'
    $libPath = (Join-Path $toolsDir 'lib\ArgList.ps1')
    Set-Content -Path $probe -Value @"
param([string[]]`$ExtraArgs = @())
. '$libPath'
(ConvertTo-DxArgList `$ExtraArgs) -join '|'
"@
    $r = (& pwsh -NoProfile -File $probe -ExtraArgs --splash-skip-at,300,800,1200,--splash-dump,out | Out-String).Trim()
    Assert-That ($r -eq '--splash-skip-at|300,800,1200|--splash-dump|out') "-File with comma-joined list: $r"
    $r = (& pwsh -NoProfile -File $probe -ExtraArgs '--splash-skip-at,300,800,1200' | Out-String).Trim()
    Assert-That ($r -eq '--splash-skip-at|300,800,1200') "-File single quoted string: $r"
    $r = (& pwsh -NoProfile -Command "& '$probe' -ExtraArgs @('--splash-skip-at','300,800,1200')" | Out-String).Trim()
    Assert-That ($r -eq '--splash-skip-at|300,800,1200') "-Command real array: $r"

    Write-Host '(c) dogfood/run.ps1 -DryRun'
    $run = Join-Path $toolsDir 'dogfood\run.ps1'
    $ph = '{evidence}'
    $r = (& pwsh -NoProfile -File $run -Wave w1 -Action start -DryRun -NameSuffix '-arglisttest' -ExtraArgs "--splash-skip-at,300,800,1200,--splash-selftest,$ph" -EvidenceDir C:\ev | Out-String)
    Assert-That ($r -match '-ExtraArgs --splash-skip-at 300,800,1200 --splash-selftest C:[\\]ev') "run.ps1 keeps list args: $($r.Trim())"
}
finally { Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue }

if ($fail -gt 0) { Write-Host "FAILED: $fail"; exit 1 }
Write-Host 'ALL PASSED'
