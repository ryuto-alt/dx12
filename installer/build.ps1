#!/usr/bin/env pwsh
# Uno Engine 配布物ビルド（個人用）。
#   1) Inno Setup インストーラを生成（installer\output\DX12Engine-Setup-vX.Y.Z.exe）
#   2) 自動アップデート用 zip を生成（installer\output\dx12-engine-vX.Y.Z.zip）
#      … exe 隣に assets/ が入った構成。GitHub Releases に上げると
#        起動時オートアップデートで配布される。
#
# ★ MCP サーバは配布物に同梱しない。別リポジトリ https://github.com/ryuto-alt/dx12-mcp から
#   取得する（エディタの「MCP / AI Bridge」パネルのワンクリック導入 / --install-mcp）。
#
# 前提: build\release が先にビルド済みであること（build_release.bat 等）。ISCC は任意。
# 使い方: pwsh -ExecutionPolicy Bypass -File installer\build.ps1 [-Dlss auto|require|off]
#   -Dlss auto    … 既定。build\release に nvngx_dlss.dll が無ければ警告つきで DLSS 無しの配布物を作る。
#   -Dlss require … 公式リリース用。nvngx_dlss.dll か NVIDIA のライセンス文が無ければ失敗する。
#   -Dlss off     … DLSS を配布物へ入れない（nvngx_dlss.dll を除く）。
#   DLSS を同梱するときは build\release\licenses\NVIDIA_DLSS_LICENSE.txt（SDK の LICENSE.txt のコピー）を licenses\NVIDIA_DLSS_LICENSE.txt として必ず添える。
#   -CheckDlssOnly … DLSS の判定だけ行って終了する（ctest DlssWiringCheck 用）。-SrcDir で exe のフォルダを差し替え可。
param(
  [ValidateSet("auto", "require", "off")][string]$Dlss = "auto",
  [string]$SrcDir = "",
  [switch]$CheckDlssOnly
)
$ErrorActionPreference = "Stop"

$here     = Split-Path -Parent $MyInvocation.MyCommand.Path   # installer/
$repoRoot = Split-Path -Parent $here
if ($SrcDir -and -not $CheckDlssOnly) {
  Write-Error "-SrcDir は -CheckDlssOnly と一緒にだけ使える（ISCC は dx12engine.iss の build\release を使うため、別の場所を指すと DLSS の判定と配布物がずれる）。"
}
$srcDir   = if ($SrcDir) { $SrcDir } else { Join-Path $repoRoot "build\release" }   # exe + dll + shaders
$outDir   = Join-Path $here "output"

# --- バージョンを Version.cpp から取得（定数の実体は Version.cpp に一本化した） ---
$verLine = Select-String -Path (Join-Path $repoRoot "src\core\Version.cpp") -Pattern 'kEngineVersion\s*=\s*"([0-9.]+(-[A-Za-z0-9.]+)?)"'
if (-not $verLine) { Write-Error "Version.cpp から kEngineVersion を取得できませんでした" }
$version = $verLine.Matches[0].Groups[1].Value
Write-Host "Uno Engine v$version の配布物をビルドします" -ForegroundColor Cyan

# --- DLSS の扱いを決める（SDK の中身は git に無い。取得は tools\fetch_dlss.ps1） ---
$dlssDll     = Join-Path $srcDir "nvngx_dlss.dll"
# ライセンス文はビルド出力（CMake が UNO_DLSS_SDK_DIR\LICENSE.txt から licenses\ へコピー）を使う。SDK の置き場を替えても DLL と一致する。
$dlssLicense = Join-Path $srcDir "licenses\NVIDIA_DLSS_LICENSE.txt"
$bundleDlss  = $false
if ($Dlss -eq "off") {
  Write-Host "DLSS: OFF (-Dlss off)" -ForegroundColor Yellow
} elseif (Test-Path $dlssDll) {
  if (-not (Test-Path $dlssLicense)) {
    Write-Error "nvngx_dlss.dll はあるが NVIDIA のライセンス文が無い: $dlssLicense（pwsh tools/fetch_dlss.ps1）。DLL とライセンス文は必ずセットで配る。"
  }
  $bundleDlss = $true
  Write-Host "DLSS: ON（nvngx_dlss.dll と NVIDIA_DLSS_LICENSE.txt を同梱）" -ForegroundColor Green
} elseif ($Dlss -eq "require") {
  Write-Error "-Dlss require: $dlssDll が無い。pwsh tools/fetch_dlss.ps1 で SDK を取得し、tools\build.ps1 -Dlss require で建て直してください。"
} else {
  Write-Warning "DLSS: OFF（nvngx_dlss.dll が無い。DLSS 無しの配布物になる。pwsh tools/fetch_dlss.ps1 → tools\build.ps1 -Dlss require）"
}
if ($CheckDlssOnly) { exit 0 }

if (-not (Test-Path (Join-Path $srcDir "DX12Engine.exe"))) {
  Write-Error "build\release\DX12Engine.exe が無い。先に build_release.bat を実行してください。"
}

# --- VC++ ランタイム（アプリローカル配置）の確認 ---
# exe と DLL は MSVCP140 / VCRUNTIME140 に動的リンクする。VC++ 再頒布パッケージの無い PC でも起動できるよう、
# cmake/UnoVcRedist.cmake が VC\Redist\MSVC\<版>\x64\Microsoft.VC14x.CRT の DLL を exe の隣へ置く。
# zip（exe + dll）も .iss（*.dll）もそれを拾うので、ここでは「置かれているか」だけを確かめる（無ければ起動できない配布物になるので止める）。
foreach ($crt in "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll") {
  if (-not (Test-Path (Join-Path $srcDir $crt))) {
    Write-Error "$crt が $srcDir に無い。VC++ ランタイムが同梱されていない配布物になります。vcvars64.bat を通した環境で cmake を configure し直してください（cmake/UnoVcRedist.cmake）。"
  }
}

# --- 再コンパイル漏れ(stale obj)検査 ---
# v1.4.2 と v1.4.4 の 2 度、「ヘッダー変更後に一部 .obj だけ ninja が再コンパイルを
# 取りこぼした混成 exe」を配布する事故が起きた(構造体レイアウト不一致で即クラッシュ)。
# ここでは src/ 以下の最新ソース更新時刻より古い .obj が build\release に残っていたら
# パッケージを中断する。誤検知(git checkout での mtime 更新など)でも、クリーン
# ビルドし直せば必ず通る=安全側に倒す。
# 事故るのは「ヘッダー変更 → それを include する他 TU の再コンパイル漏れ」。
# 「全 obj を最新ヘッダーと比較」では、そのヘッダーを include しない TU まで巻き込んで
# 誤検知するので、ninja が記録している実際の依存関係（-t deps）を使い、
# 各 obj を「その obj 自身が include しているヘッダー」の最新時刻とだけ比較する。
# ninja は PATH に無いことがある（VS 同梱版）。見つからなければ検査はスキップする。
$ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if (-not $ninja) {
  foreach ($p in @(
    "$env:ProgramFiles\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe",
    "$env:ProgramFiles\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe")) {
    if (Test-Path $p) { $ninja = $p; break }
  }
}
$depsRaw = ""
if ($ninja) {
  Push-Location $srcDir
  $depsRaw = (& $ninja -t deps 2>$null) -join "`n"
  Pop-Location
}
if (-not $depsRaw) {
  Write-Warning "ninja -t deps が読めなかったため、再コンパイル漏れ検査をスキップした。"
} else {
  $stale = @()
  $curObj = $null
  $curNewestDep = [datetime]::MinValue
  $curNewestName = ""
  $flush = {
    if ($curObj) {
      $objPath = Join-Path $srcDir $curObj
      if (Test-Path $objPath) {
        $objTime = (Get-Item $objPath).LastWriteTime
        if ($curNewestDep -gt $objTime) {
          $script:stale += [pscustomobject]@{ Obj = $curObj; Dep = $curNewestName; DepTime = $curNewestDep; ObjTime = $objTime }
        }
      }
    }
  }
  foreach ($line in $depsRaw -split "`n") {
    if ($line -match '^(\S.*?):\s+#deps') {
      & $flush
      $curObj = $matches[1]; $curNewestDep = [datetime]::MinValue; $curNewestName = ""
    } elseif ($line -match '^\s+(\S.*)$' -and $curObj) {
      $dep = $matches[1].Trim()
      $depPath = if ([IO.Path]::IsPathRooted($dep)) { $dep } else { Join-Path $srcDir $dep }
      if (Test-Path $depPath) {
        $t = (Get-Item $depPath).LastWriteTime
        if ($t -gt $curNewestDep) { $curNewestDep = $t; $curNewestName = $dep }
      }
    }
  }
  & $flush

  if ($stale.Count -gt 0) {
    $detail = ($stale | Select-Object -First 6 | ForEach-Object {
      "$($_.Obj) ($($_.ObjTime)) < $([IO.Path]::GetFileName($_.Dep)) ($($_.DepTime))" }) -join "; "
    Write-Error ("再コンパイル漏れを検出: 自分が include するヘッダーより古い .obj が " +
      "$($stale.Count) 個ある — $detail 。build\release を削除してクリーンビルドしてからやり直してください。")
  }
  Write-Host "再コンパイル漏れ検査 OK (ninja 依存グラフで全 obj が最新)" -ForegroundColor Green
}

# --- ビルド済み exe の版がソースと一致するか検証 ---
# 過去に Version 変更後の再コンパイルを VS が一部 obj で取りこぼし、「自分を旧版と思い込む
# Updater」入りの exe を配布 → 自動更新が無限ループする事故があった（v1.2.2〜v1.4.2）。
# exe 自身に --write-version で版を自己申告させ、ズレていたらパッケージを中断する。
$verProbe = Join-Path $outDir "exe_version_probe.txt"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
if (Test-Path $verProbe) { Remove-Item -Force $verProbe }
$proc = Start-Process -FilePath (Join-Path $srcDir "DX12Engine.exe") `
  -ArgumentList "--write-version", "`"$verProbe`"" -WorkingDirectory $srcDir -Wait -PassThru
$exeVersion = if (Test-Path $verProbe) { (Get-Content $verProbe -Raw).Trim() } else { "" }
Remove-Item -Force $verProbe -ErrorAction SilentlyContinue
if ($proc.ExitCode -ne 0 -or -not $exeVersion) {
  Write-Error "exe の版の自己申告(--write-version)に失敗した。旧版の exe が残っていないか確認し、build_release.bat からやり直してください。"
}
if ($exeVersion -ne $version) {
  Write-Error "版の不一致: Version.cpp は $version ですが exe は $exeVersion と自己申告した。再コンパイル漏れの疑い。build\release を消してクリーンビルドしてください。"
}
Write-Host "exe の版検証 OK (v$exeVersion)" -ForegroundColor Green

New-Item -ItemType Directory -Force -Path $outDir | Out-Null

# --- 1) Inno Setup インストーラ ---
$iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue)
if (-not $iscc) {
  foreach ($p in @("$env:ProgramFiles(x86)\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
                   "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe")) {
    if (Test-Path $p) { $iscc = $p; break }
  }
}
# Agility SDK の版は cmake/agility.lock.json の 1 つが正。ランタイムの DLL とライセンス文が無ければ止める
# （無いまま配ると、in-box のランタイムが古い PC で起動できない）。
$agilityLock = Get-Content (Join-Path $repoRoot "cmake/agility.lock.json") -Raw | ConvertFrom-Json
$agilityVersion = $agilityLock.version
$agilityCore = Join-Path $srcDir "D3D12/D3D12Core.dll"
$agilityLicense = Join-Path $repoRoot "third_party/agility/$agilityVersion/LICENSE.txt"
if (-not (Test-Path $agilityCore)) { Write-Error "D3D12/D3D12Core.dll が $srcDir に無い。cmake の configure とビルドをやり直してください（Agility SDK $agilityVersion）。" }
if (-not (Test-Path $agilityLicense)) { Write-Error "Agility のライセンス文が無い: $agilityLicense（pwsh tools/fetch_agility.ps1）" }

if ($iscc) {
  Write-Host "[1/2] インストーラを生成 (ISCC)..." -ForegroundColor Yellow
  $isccArgs = @("/DMyAppVersion=$version", "/DAgilityVersion=$agilityVersion")
  if ($bundleDlss) { $isccArgs += "/DDlssLicense=1" }       # .iss がライセンス文を {app}\licenses へ入れる
  if ($Dlss -eq "off") { $isccArgs += "/DDllExcludes=nvngx_dlss.dll" }
  & $iscc @isccArgs (Join-Path $here "dx12engine.iss")
} else {
  Write-Warning "[1/2] ISCC.exe が見つからないためインストーラはスキップします（Inno Setup 6 を入れてください）。"
}

# --- 2) 自動アップデート用 zip ---
Write-Host "[2/2] 自動アップデート用 zip を生成..." -ForegroundColor Yellow
$stage = Join-Path $outDir "stage"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

# exe + dll（build\release 直下）
Get-ChildItem -Path $srcDir -File | Where-Object { $_.Extension -in ".exe", ".dll" -and -not ($Dlss -eq "off" -and $_.Name -eq "nvngx_dlss.dll") } |
  ForEach-Object { Copy-Item $_.FullName -Destination $stage }
# D3D12 Agility のランタイム（D3D12Core.dll だけ。d3d12SDKLayers.dll は配らない）。
# Updater.cpp が robocopy /E で上書きするので、zip に無いと自動更新した環境が壊れる。
New-Item -ItemType Directory -Force -Path (Join-Path $stage "D3D12") | Out-Null
Copy-Item $agilityCore -Destination (Join-Path $stage "D3D12/D3D12Core.dll")
New-Item -ItemType Directory -Force -Path (Join-Path $stage "licenses") | Out-Null
Copy-Item $agilityLicense -Destination (Join-Path $stage "licenses/Microsoft.Direct3D.D3D12-LICENSE.txt")
if ($bundleDlss) { Copy-Item $dlssLicense -Destination (Join-Path $stage "licenses/NVIDIA_DLSS_LICENSE.txt") }
# 書体の OFL ライセンス文（OFL の同梱義務。assets/ の書体を zip でも配るので、自動更新の zip にも入れる）。tools/subset_fonts.py --check がこの記述を検査する
foreach ($ofl in "IBM-Plex-OFL.txt", "Noto-OFL.txt", "PlemolJP-OFL.txt") { Copy-Item (Join-Path $repoRoot "third_party/licenses/$ofl") -Destination (Join-Path $stage "licenses/$ofl") }
# shaders（.cso）
Copy-Item (Join-Path $srcDir "shaders") -Destination (Join-Path $stage "shaders") -Recurse -ErrorAction SilentlyContinue
# shaders-src（.hlsl/.hlsli ソース。配布エディタでのシェーダーホットリロード/エンジンシェーダー編集用。
# PathResolver::ShaderSourceDirW() が配布時に exe 隣の shaders-src/ を見る）
Copy-Item (Join-Path $repoRoot "shaders") -Destination (Join-Path $stage "shaders-src") -Recurse -ErrorAction SilentlyContinue
# assets
Copy-Item (Join-Path $repoRoot "assets") -Destination (Join-Path $stage "assets") -Recurse
# UI 書体のサブセット（IBM Plex / PlemolJP / Noto Sans JP。W1-A14）。.iss と同じ assets\editor\fonts\ui\ へ平らに入れる。
$uiFontDir = Join-Path $stage "assets\editor\fonts\ui"
New-Item -ItemType Directory -Force -Path $uiFontDir | Out-Null
foreach ($g in "ibm-plex", "plemoljp", "noto-sans-jp") { Copy-Item (Join-Path $repoRoot "third_party/fonts/$g/subset/*.ttf") -Destination $uiFontDir }
# ★起動音 splash_d.*（出どころ/ライセンス未確認の素材）は配布物へ入れない。開発機に変換済み WAV があっても
#   ここで落とす（.gitignore 済みだが、assets を丸ごとコピーするのでファイルが手元にあると混ざる）。
#   無くても起動音は埋め込みの案 A へ自動で縮退する。
Get-ChildItem -Path (Join-Path $stage "assets\editor\sounds") -Filter "splash_d.*" -ErrorAction SilentlyContinue |
  Remove-Item -Force
# ★editor.rc で exe へ RCDATA 埋め込み済みの Calibrate WAV（stems 含む約 2MB）は assets 側へ二重に入れない（iss の Excludes と同じ）。
Remove-Item -Recurse -Force (Join-Path $stage "assets\editor\sounds\calibrate") -ErrorAction SilentlyContinue
# ★ tools\mcp-server は同梱しない（別リポジトリ ryuto-alt/dx12-mcp から配布）
# tools\lua-defs（VSCode 補完用の Lua API 型定義）
$luaDefs = Join-Path $repoRoot "tools\lua-defs"
if (Test-Path $luaDefs) {
  Copy-Item $luaDefs -Destination (Join-Path $stage "tools\lua-defs") -Recurse
}
# ArduinoLab（Arduino / ESP32 の実験キット）とファームウェア。
#   samples\<名前>\ はエディタが初回起動時に Documents\UnoProjects へ 1 回だけ置く（InstallBundledSamples）。
#   hardware\firmware\ は hw_flash / ハードウェア窓が UnoLink ライブラリを探す場所（FindRepoRoot が exe の隣で見つける）。
#   ★git が管理しているファイルだけを入れる（エディタが作る .dx12/ や .autosave/ など手元の残りを配布しない）。
$bundle = @(
  @{ Src = "hardware/lab/ArduinoLab/"; Dst = "samples\ArduinoLab" },
  @{ Src = "hardware/lab/GroveLab/"; Dst = "samples\GroveLab" },
  @{ Src = "hardware/firmware/UnoLink/"; Dst = "hardware\firmware\UnoLink" },
  @{ Src = "hardware/firmware/UnoLinkGeneric/"; Dst = "hardware\firmware\UnoLinkGeneric" },
  @{ Src = "hardware/firmware/README.md"; Dst = "hardware\firmware\README.md" }
)
# git の出力（日本語のファイル名）を UTF-8 で読む。コンソールが CP932 のままだと名前が化けて Copy-Item が失敗する。
$prevOutEnc = [Console]::OutputEncoding; [Console]::OutputEncoding = [System.Text.Encoding]::UTF8
foreach ($b in $bundle) {
  $files = @(& git -C $repoRoot -c core.quotepath=off ls-files -- $b.Src)
  if ($files.Count -eq 0) { Write-Error "配布に入れるファイルが git にありません: $($b.Src)" }
  foreach ($f in $files) {
    $rel = $f.Substring($b.Src.TrimEnd('/').Length).TrimStart('/')
    $dst = if ($rel) { Join-Path (Join-Path $stage $b.Dst) ($rel -replace '/', '\') } else { Join-Path $stage $b.Dst }
    New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
    Copy-Item -LiteralPath (Join-Path $repoRoot ($f -replace '/', '\')) -Destination $dst
  }
}
[Console]::OutputEncoding = $prevOutEnc
# version.txt（更新後の確認用）
Set-Content -Path (Join-Path $stage "version.txt") -Value $version -NoNewline

# README
Copy-Item (Join-Path $here "README.txt") -Destination $stage -ErrorAction SilentlyContinue

$zip = Join-Path $outDir "dx12-engine-v$version.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal

# --- ファイル一覧（差分更新用）---
# 自動更新（Updater.cpp / UpdateDelta.h）は、これがあれば「手元と違うファイルだけ」を zip から Range 要求で取る（nvngx_dlss.dll・gh.exe・dxcompiler.dll など
# 版をまたいで変わらない大きなファイルを落とさない）。無いリリース・一覧が SHA256SUMS と合わないリリースは、従来どおり zip 全体を取る。
# 形式: #uno-update-manifest 1 / zip-name / zip-size / zip-sha256 / file <sha256> <サイズ> <相対パス>（UTF-8・LF・BOM なし）。
$manifestPath = Join-Path $outDir "dx12-engine-v$version.manifest.txt"
$zipHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash.ToLowerInvariant()
$stageRoot = (Resolve-Path -LiteralPath $stage).Path.TrimEnd('\')
$mLines = New-Object System.Collections.Generic.List[string]
$mLines.Add("#uno-update-manifest 1")
$mLines.Add("zip-name $(Split-Path -Leaf $zip)")
$mLines.Add("zip-size $((Get-Item -LiteralPath $zip).Length)")
$mLines.Add("zip-sha256 $zipHash")
$mFiles = Get-ChildItem -LiteralPath $stage -Recurse -File | ForEach-Object {
  [pscustomobject]@{ Rel = $_.FullName.Substring($stageRoot.Length + 1).Replace('\', '/'); Size = $_.Length; Path = $_.FullName }
} | Sort-Object { $_.Rel } -Culture ([cultureinfo]::InvariantCulture)
foreach ($f in $mFiles) {
  $h = (Get-FileHash -Algorithm SHA256 -LiteralPath $f.Path).Hash.ToLowerInvariant()
  $mLines.Add("file $h $($f.Size) $($f.Rel)")
}
[IO.File]::WriteAllText($manifestPath, (($mLines -join "`n") + "`n"), (New-Object System.Text.UTF8Encoding $false))
# zip の中の名前と一覧の名前が食い違うと、差分更新が毎回「使えない」になる（静かに全体取得へ戻る）。ここで検出して止める。
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zf = [IO.Compression.ZipFile]::OpenRead($zip)
try {
  $zipNames = New-Object System.Collections.Generic.HashSet[string]
  foreach ($e in $zf.Entries) { if (-not $e.FullName.EndsWith('/') -and -not $e.FullName.EndsWith('\')) { [void]$zipNames.Add($e.FullName.Replace('\', '/')) } }
} finally { $zf.Dispose() }
$missing = @($mFiles | Where-Object { -not $zipNames.Contains($_.Rel) })
if ($missing.Count -gt 0) { Write-Error ("ファイル一覧と zip の名前が合わない（差分更新が使えなくなる）: " + (($missing | Select-Object -First 5 | ForEach-Object { $_.Rel }) -join ', ')) }
if ($zipNames.Count -ne $mFiles.Count) { Write-Error "ファイル一覧($($mFiles.Count))と zip のファイル数($($zipNames.Count))が違う" }
Write-Host "ファイル一覧: $($mFiles.Count) 個（$manifestPath）" -ForegroundColor Green

Remove-Item -Recurse -Force $stage

# --- SHA-256（リリースに添付する。自動更新が展開の前に照合する）---
# 形式は sha256sum と同じ「<小文字 16 進 64 桁>  <ファイル名>」。<配布物名>.sha256 と、まとめた SHA256SUMS を作る。
# 自動更新（Updater.cpp）は <zip名>.sha256 → SHA256SUMS の順に探す。無いリリースは警告して続けるが、将来は必須にできる。
$sha256Files = @()
$sha256Targets = @($zip, $manifestPath)   # ファイル一覧も SHA256SUMS に入れる（Updater が一覧を信用する前にこれと照合する）
$setupExe = Join-Path $outDir "DX12Engine-Setup-v$version.exe"
if (Test-Path $setupExe) { $sha256Targets += $setupExe }
$sumLines = @()
foreach ($t in $sha256Targets) {
  $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $t).Hash.ToLowerInvariant()
  $line = "$hash  $(Split-Path -Leaf $t)"
  [IO.File]::WriteAllText("$t.sha256", "$line`n", (New-Object System.Text.UTF8Encoding $false))
  $sha256Files += "$t.sha256"
  $sumLines += $line
}
$sumsFile = Join-Path $outDir "SHA256SUMS"
[IO.File]::WriteAllText($sumsFile, (($sumLines -join "`n") + "`n"), (New-Object System.Text.UTF8Encoding $false))
$sha256Files += $sumsFile

Write-Host ""
Write-Host "=== 完了 ===" -ForegroundColor Green
Write-Host "  zip: $zip"
foreach ($s in $sha256Files) { Write-Host "  sha256: $s" }
Write-Host "  ファイル一覧: $manifestPath"
Write-Host "  リリース公開: gh release create v$version -R ryuto-alt/dx12 --target <branch> `"$zip`" `"$zip.sha256`" `"$manifestPath`" `"$manifestPath.sha256`" `"$sumsFile`""
Write-Host "  ※ ファイル一覧（.manifest.txt）と .sha256 も必ず添付すること。無いと次の更新が差分にならず、zip 全体（約 140MB）を取ることになる。"
Write-Host "  ※ <zip名>.sha256 も必ず添付すること（自動更新が展開の前に照合する。無いと警告つきで続行になる）。"
Write-Host "  ※ MCP サーバは同梱しない。エディタのボタン(または --install-mcp)が dx12-mcp から取得して登録する。"
Write-Host "  ※ zip はこのファイル名のままアップロードすること（#別名 で rename しない）。"
Write-Host "     Updater.cpp が api.github.com 不要の直リンク "
Write-Host "     (releases/download/vX.Y.Z/dx12-engine-vX.Y.Z.zip) をこの名前で決め打ちしている。"
