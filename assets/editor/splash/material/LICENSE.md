# assets/editor/splash/material のライセンス

`hairline_aniso.png` / `glass_dust.png` / `engrave_height.png` は、`tools/gen/splash_material_tex.py`（numpy と Pillow だけ）が
**手続きで生成した自作のデータ**です。外部の素材・写真・他人の作品は一切含みません。

- ライセンス: **CC0 1.0（パブリックドメイン相当）**。出どころを示さずに使ってよい
- 再現: `python -I tools/gen/splash_material_tex.py`（乱数は固定シード。同じ環境では同じバイト列。`--check` で画素の一致を検査）
- `engrave_height.png` の字形は、起動画面の書体 `assets/editor/splash/fonts/splash_subset.ttf`（Uno Splash Mono Light）で描いた数字と「図番 UN」の
  形（高さの写し）です。書体のライセンスは同梱の書体側の表記（OFL）に従います。
- 規約: PNG は RGBA。アルファ = 高さ（ヘアライン・刻印）または濃さ（埃。最大 7/255）。RGB は無彩色の白。大きさは DPI 2.0 の文字盤に合わせた 1096 x 1096
