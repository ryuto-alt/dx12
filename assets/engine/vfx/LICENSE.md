# assets/engine/vfx のライセンス

このフォルダの `*.dds` と `vfx_bake_manifest.json` は、`tools/vfx_bake/` の Python スクリプト(numpy のみ)が
**手続きで生成した自作のデータ**です。外部の素材・写真・他人のシミュレーション結果は一切含みません。

- ライセンス: **CC0 1.0(パブリックドメイン相当)**。出どころを示さずに使ってよい
- 内容: W1 = 炎・煙・火花・火の粉・カール場。W2(VFX-02b)= 雨の筋・しぶき・雪片、ほこり・霧・煙の柱(6-way + モーションベクトル)、溶接の火花、蛍と光の玉、陽炎と衝撃波の歪みの法線。W2 の分は合計 14MB 以下
- 再現: `python tools/vfx_bake/bake.py`(乱数は固定シード。同じ環境では同じ sha256 になる。全量は既定で 3 並列、`--jobs 1` で直列)
- 真正性: `vfx_bake_manifest.json` の sha256 を正とする(`python tools/vfx_bake/bake.py --verify`)
- 規約(軸、チャネル、MV の符号と範囲、6-way の向き)も同じ manifest の `conventions` に書いてある
