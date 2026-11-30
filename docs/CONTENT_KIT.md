# コンテンツキット(AS-1)

エンジンに同梱する素材(HDRI、PBR マテリアル、モデル、アニメ、デカール、フリップブック、SFX)の **台帳・取得・ライセンスの監査** をまとめた文書。
道具は `tools/content/`(標準ライブラリだけの Python。`python -I` で動く)、台帳は `assets/engine/kit/manifest.json`。

## 台帳(manifest)

1 資産 1 レコード。形は `tools/content/kit_schema.json`(JSON Schema 2020-12)が正。

| 欄 | 内容 |
|---|---|
| `id` | 英数字と `_`。大文字小文字を無視して一意(Windows のため) |
| `kind` | `hdri` / `material` / `model` / `anim` / `decal` / `flipbook` / `sfx` |
| `source` | `polyhaven` / `ambientcg` / `quaternius` / `self` |
| `url` / `apiId` / `sha256Raw` | 取得先(source ごとのホストに限る)、API 上の ID、**生データの sha256**(`self` 以外は必須) |
| `license` | `"CC0-1.0"` だけ(これ以外は台帳に載せられない) |
| `licenseEvidenceUrl` / `author` | 根拠の URL と作者(CREDITS に出る) |
| `cooked[]` | 仕上げで `assets/engine/kit/` の下にできるファイル(相対パス) |
| `tags` / `resolution` / `texelDensity?` / `tris?` | 検索用の情報 |

受け付けない出どころ: Sketchfab、Blender MCP の `generate_3d` の出力、Poly Pizza(台帳の url / 作者、`LICENSES.json`、`LICENSE*` の `Source:` のどれに現れても違反)。

## 取得(fetch_kit.py)

- 生データは `%LOCALAPPDATA%\UnoEngine\content\raw\<source>\<id>\`(`UNO_CONTENT_RAW` か `--raw-dir` で変更)。キャッシュが合っていれば通信しない(2 回目は 0 件)。
- 要求ごとに `User-Agent: UnoEngine-ContentKit/1`(個人の情報は入れない)。並列は 2 本まで。
- **ダウンロードの前に API のライセンスの欄を見る。** 欄があって CC0 でなければ捨てる。
  Poly Haven の `/info` と ambientCG の v3 `/assets` はアセットごとの license 欄を返さない(2026-11 時点で確認)ので、その 2 つはサイト全体が CC0 という方針
  ([Poly Haven license](https://polyhaven.com/license)、[ambientCG license](https://docs.ambientcg.com/license/))を `licenseEvidenceUrl` の根拠とし、
  欄が返ってきたときは必ず CC0 であることを確かめる。manifest の url は source ごとのホストに固定。
- sha256 が台帳と合わなければ保存せずに失敗。`--offline` は足りない資産を名前つきで並べて終了コード 2。
- Poly Haven の帰属は、ダウンロードした CC0 の資産そのものには要らない(API ToS 2.5)。`CREDITS.md` には義務ではないが出典を書く。
- `tools/forge/fetch_cc0.py`(forge の ambientCG v2 の流れ)には触らない。v3 への移行は W3 の AS-4。

## 仕上げ(cook_kit.py)

W2 の範囲は、HDRI(2K の `.hdr`)と PBR(2K の PNG)を `assets/engine/kit/<kind>/<id>/` へ置くだけ。BC7 などの圧縮は W3 の AS-2(texcook)、モデル / アニメの書き出しは W3〜W4 の AS-4 / AS-6(`COOKERS` の口は作ってある)。
出力は `.gitignore` で除く。`CREDITS.md` は `cook_kit.py --credits` が manifest から作る(決定論。時刻・パスを入れない)。配布(インストーラ、更新用 zip)は `assets\` を丸ごと入れるので、`CREDITS.md` はそのまま同梱される。

## ライセンスの監査(license_audit.py)

`assets/**` と `third_party/fonts/**` の全ファイルが、次の 3 経路のどれかで覆われていることを確かめる(違反は 1 件ずつ出して終了コード 1)。

1. kit の manifest のレコード(`cooked` のファイル)
2. 同じかより上のフォルダの `LICENSE*`(先頭 20 行に `License:` と `Source:` の行)
3. `assets/LICENSES.json` の glob(`glob` / `license` / `source`、ISC と OFL は `licenseFile` でライセンス文の実体を指す)

許すライセンス: `CC0-1.0`、`OFL-1.1`、`MIT`、`LicenseRef-UnoSelfMade`(自作。CC0 として出す)。`ISC` は lucide のアイコンだけ(オーナー決定 O8)で、ISC の本文が要る。

```
python -I tools/content/license_audit.py            # git が管理するファイル
python -I tools/content/license_audit.py --rev w1   # タグの先端の全件
python -I tools/content/license_audit.py --fs       # ディスク上の全件(配布の zip に入る形。cook 済みの kit を含む)
```

新しい資産を `assets/` に足すときは、台帳か LICENSE の行か `LICENSES.json` の glob を同じコミットで足すこと。

## 試験

`python -I tools/content/test_manifest.py`(通信しない。偽の通信と一時フォルダだけを使う)。
