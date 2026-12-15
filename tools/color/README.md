# tools/color

トーンマッパ ID 6（AgX 完全版）・ID 7（Uno DRT）まわりの導出ツール。

- `agx_matrices.py` … AgX の inset / outset 行列を、原色ごとの縮小量と回転角から導く。`--cpp` で C++ / HLSL 用の数値。
  C++ の `ColorPipelineMath.h` の導出と 1e-9 で一致することを `tests/color_pipeline_test.cpp` が見る。
  値を変えたら `ColorPipelineMath.h` の `kAgxInset` / `kAgxOutset`、`shaders/post/ColorGrading.hlsli` の行列、
  テストの期待値の 3 か所を揃える。
- Uno DRT の式は `src/renderer/UnoDrt.{h,cpp}`（C++ の純関数）が正。第三者の実装は写していない。
