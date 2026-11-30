# コンテンツキット(AS-1)

CC0 の素材を、出どころと sha256 を固定して取り込むための台帳と道具。git には **台帳(`manifest.json`)・この README・`CREDITS.md`(生成)・サムネイル(`thumbs/`、256px 以下)** だけを入れる。
生データはリポジトリの外(`%LOCALAPPDATA%\UnoEngine\content\raw\`)、仕上げ済みのファイル(`hdri/<id>/`、`material/<id>/` など)は `.gitignore` で除く。

```
python -I tools/content/fetch_kit.py            # 足りない生データを取る(2 回目は 0 件)
python -I tools/content/fetch_kit.py --offline  # キャッシュだけで確かめる(足りなければ名前を並べて終了コード 2)
python -I tools/content/cook_kit.py             # 生データを assets/engine/kit/<kind>/<id>/ へ置く
python -I tools/content/cook_kit.py --credits   # CREDITS.md を manifest から作り直す
python -I tools/content/license_audit.py        # assets/ と third_party/fonts/ の全ファイルのライセンスの根拠を調べる
python -I tools/content/test_manifest.py        # 上の道具の試験(通信しない)
```

資産を足すときは `manifest.json` に 1 件書く(`kit_schema.json` で検証される)。CC0 以外・Sketchfab・Blender MCP の generate_3d の出力・Poly Pizza は受け付けない。
詳しくは `docs/CONTENT_KIT.md`。
