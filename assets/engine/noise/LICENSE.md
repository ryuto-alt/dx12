# assets/engine/noise のライセンス

`stbn_scalar_64x64x32.dds`（R8_UNORM）と `stbn_vec2_64x64x32.dds`（R8G8_UNORM）は、`tools/gen/blue_noise.py` が
**手続きで生成した自作のデータ**です（Texture2DArray、64x64、32 フレーム、DX10 ヘッダ）。
外部の素材は含みません。NVIDIA の STBN のテクスチャもコードも読み込んでいません。

- 手法: 論文 "Spatiotemporal Blue Noise Masks"（Wolfe ほか、2022、CC BY 4.0）が示すエネルギー関数
  （空間のガウス × 時間のガウス）を使い、void-and-cluster を (フレーム, y, x) の 3 次元トーラスへ広げた自作の実装
  （sigma_空間 = 1.5 画素、sigma_時間 = 1.0 フレーム）。論文の文章と式を参考にしただけで、コードは流用していない。
- ライセンス: **CC0 1.0（パブリックドメイン相当）**。出どころを示さずに使ってよい
- 再現: `python tools/gen/blue_noise.py --size 64 --frames 32 --out-dir assets/engine/noise`
  （整数のエネルギーと固定シードで決定的。`UNO_STBN_REGEN=1 python -m pytest tools/gen` で照合する）
- 規約: フレーム番号 = 配列スライス番号（時間は 32 フレームで循環）。値は 0..255 の順位を等間隔に写したもので、ヒストグラムは平坦。
  `stbn_vec2` の R は `stbn_scalar` と同じ体積、G は別の種の独立した体積（成分間の相関は設計していない）
