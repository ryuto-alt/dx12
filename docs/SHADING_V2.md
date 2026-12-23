# SHADING_V2 — シェーディング V2 の軸（W1-C3 / MH-0a）

シェーディングの新しい世代（マイクロシャドウ、GTSO、horizon occlusion、直接光 BRDF v2 など）を、
**既存のシーンの絵を 1 ビットも変えずに**入れていくための「軸」。このファイルは軸そのものの仕様で、
V2 の中身（C4 以降）は項目ごとにここへ追記する。

## 1. 用語

| 用語 | 意味 |
|---|---|
| `shadingRevision` | シーンごとの設定（`ShadingSettings::shadingRevision`）。1 = V1（従来。既定）、2 = V2。 |
| `UNO_SHADING_V2` | V2 のシェーダをコンパイルするときの `-D`。V1 の .cso は定義しない。 |
| V2 の .cso | `*V2_PS.cso`（名前の規則は下の表）。V1 の .cso とは別のファイル。 |

## 2. 約束事（変えない）

1. **V1 の .cso の DXC コマンドラインと DXIL は 1 文字も変えない。** V2 は別の .cso として並べる。
2. 既存シーンは `shadingRevision=1` のまま。V2 を選ぶのは新規シーンのルック（C8）と品質プリセット Epic（C7）だけ。
3. `shadingRevision=2` かつ全機能 OFF（`microShadow` / `horizonOcclusion` / `gtso` = false）は V1 と同じ絵になる。
   今は V2 の .cso に差分となるコードが無いので、機能のフラグに関係なく V1 と同じ命令列になる。
4. V2 の PSO は、`shadingRevision=2` のシーンを開く（または MCP で切り替える）まで作らない。起動時間を延ばさない。
5. V2 の .cso のプロファイルは V1 と同じ。SM 6.9 への引き上げは F 段で、別の .cso として行う。
6. V2 の .cso は `-HV 2021 -WX`（警告をエラーにする）。`uno_shader()` の `NEW` が付ける。

## 3. 宣言された V2 の .cso（`shaders/manifest/lane_c.cmake`）

| V2 の .cso | ソース / エントリ | 追加の `-D`（V2 以外） | 選ぶ側 | 状態 |
|---|---|---|---|---|
| `ForwardV2_PS` / `ForwardPhysV2_PS` | `forward/Forward.hlsl` `PSMain` | `UNO_PHYSICAL_LIGHTS=1`（Phys） | `ApplicationPipeline.cpp`（静的メッシュ・スキンド共用） | 結線済み |
| `ForwardMaskV2_PS` / `ForwardMaskPhysV2_PS` | 同上 | `ALPHA_TEST=1` | 同上 | 結線済み |
| `TerrainV2_PS` / `TerrainPhysV2_PS` | `forward/Terrain.hlsl` | | `ApplicationPipeline.cpp` | 結線済み |
| `VgResolveV2_PS` | `vg/VgResolve.hlsl`（ps_6_6） | | `VirtualGeometrySystem.cpp`（`LoadResolvePs`） | 結線済み（FU-E-25） |
| `ForwardFoliage{,Phys,Mask,MaskPhys}V2_PS` | `foliage/ForwardFoliage_PS.hlsl` | `FOLIAGE_MASK=1`、`UNO_PHYSICAL_LIGHTS=1` | `FoliageSystem.cpp`（`BuildForwardPsos`） | 結線済み（FU-E-25） |
| `WaterSurface{,Phys}V2_PS` / `WaterUnder{,Phys}V2_PS` | `water/WaterSurface.hlsl` / `water/WaterUnder.hlsl` | `UNO_PHYSICAL_LIGHTS=1` | `WaterRenderer.cpp`（`BuildPsos`） | 結線済み（FU-E-25） |

仮想ジオメトリ・植生・水の 3 系統は C3 では軸の宣言だけだったが、FU-E-25 で結線した（`renderer/ShadingRevisionPick.h` の `PickPs` が `FwdPsNameRev` と同じ流儀で `*V2_PS.cso` を選び、無ければ警告して V1 へ縮退する。`UpdateShadingRevision` が GPU を待った後に `SetShadingV2` で追従させる）。
結線は、選ぶ側のファイルの所有が決まった項目で行う（`FwdPsNameRev` と同じ形: V2 が無ければ警告して V1 へ縮退）。

## 4. 実行時の経路

```
MCP set_shading {shadingRevision:2}  /  シーンを開く
        │  m_scene->GetShadingSettings().shadingRevision
        ▼
Run ループの先頭（フレーム外）→ EnsureSplitResources → AppAccess::UpdateShadingRevision
        ├─ GraphMaterialSystem::SetShadingRevision(rev)     ← 毎フレーム。値が変わったときだけ作り直す
        └─ 反映済みの値と違えば WaitIdle → RecreateForwardPsos / RecreateSkinnedPsos / RecreateTerrainPsos
                                     └─ FwdPsNameRev が V2 の .cso を選ぶ（無ければ警告して V1 へ縮退）
```

- 反映済みの値と V2 の PSO の数は `dx12_get_shading` の `appliedRevision` / `v2PsoCount`（`v2Pso.{forward,skinned,terrain,water,foliage,vg}`。water = 水面+水中の PSO（0..2）、foliage = フォワード PSO（0..4）、vg = resolve の PSO（作った後だけ 1。VG を描く前は 0）。いずれも実体ができた V2 PSO だけを数える）と、ログの
  `shadingRevision=2: フォワードの V2 PSO N 本` で確認できる。
- `Application.h` は W1 では凍結なので、反映済みの値は `ApplicationPipeline.cpp` の中に持つ（`s_shadingRevApplied`）。
- `ForwardPsoProvider`（ステージフックの読み取り口）は、PSO のポインタを毎フレーム `m_pipelineState*` から詰める。
  PSO を差し替えれば V2 の PSO が自動で見える（`Select` の形は変えない）。

## 5. ForwardGraph（マテリアルグラフ）

実行時に DXC で ps_6_6 をコンパイルするので、同じ軸を実行時の引数で表す。

- `GraphMaterialSystem::SetShadingRevision(2)` のとき、**Forward 種別だけ**がコンパイル引数に `-D UNO_SHADING_V2=1` を足す。
  プレビュー（PreviewLite）とノード内サムネイル（NodeLdr / NodeRaw）は常に V1。
- キャッシュのキー（ディスクキャッシュ）: rev=2 のときだけ `extra` に `|sv2` を足す。**rev=1 のキーは 1 文字も変わらない**（既存のキャッシュが生きる）。
- 変種（`m_variants`）のキー: `VKey(hash, kind, rev)`。rev=1 は従来と同じ値。
- インスタンスの作り直し: 値が変わると、作り済みの Forward 種別のインスタンスを `graphDirty` にする。HLSL が同じでも rev が違えば別の Build
  になり、新しい版が描ける（Promote）まで旧版で描き続ける。
- 配布ビルド（`BakeForBuild`）は V1 だけを焼く。配布先で `shadingRevision=2` のグラフ材質は V1 のシェーダで描かれる（V2 の焼き込みは、V2 に中身が入る C5 以降で追加する）。

## 6. 検証

- V1 の DXIL が変わっていないこと: `pwsh tools/shader_dxil_equiv.ps1`（前後を `-Snapshot` で撮って `-Compare`）。
- V2 の .cso の命令列が V1 と同じであること（今は差分コードが無い）: 同じ `-D` で V1 / V2 を DXC に通して逆アセンブリを比較。
- `shadingRevision=2` の golden_core が V1 と画素一致すること、`appliedRevision=2` と `v2PsoCount>0` が出ること: MCP の
  `set_shading` → `get_shading`、`screenshot_final`。

## 7. 今後入るもの（このファイルの表に追記する）

| 項目 | 内容 | 入る場所 |
|---|---|---|
| C4 | ルックデブのハーネス（V1 / V2 の比較の土台） | `tests/golden/scenes/lookdev_*` |
| C5 | マイクロシャドウ、GTSO、horizon occlusion（`PfSlot::ShadingV2` のフラグで個別に切る） | **入った（W1-C5）。§9**。置き場は `BrdfV2.hlsli`（W2-C3 で `Lighting.hlsli` から移動。`Lighting.hlsli` が include する。§9.4）と `ForwardShade.hlsli` |
| MH-2 | 直接光の BRDF v2 | `BrdfV2.hlsli` |

`BrdfV2.hlsli` を `#include` するときは、同じ変更で `src/resource/ShaderRegistry.cpp` の依存表（`staticDeps`）に
`forward/BrdfV2.hlsli` を足す（`ShaderIncludeDeps` テストが漏れを検出する）。

## 8. 未解決（メインの判断待ち。C3 の所有外）

1. **水 / 植生 / VG の V2 の選択（FU-E-25 で解決済み。下は経緯）**: V2 の .cso（WaterSurface/Under{,Phys}V2、ForwardFoliage*V2、VgResolveV2）は宣言・ビルド済みだが、
   選ぶ側（`WaterRenderer`・`ApplicationWater.cpp`・`FoliageSystem.cpp`・`VirtualGeometrySystem.cpp`）は W1 の所有表に所有者がいない。
   C6（影のバイアスを「シーン全体が V2 のときだけ」下げる）の前提なので、所有を決めて `FwdPsNameRev` と同じ流儀で結線すること。
2. **shadingRevision の保存（FU-E-27 で解決済み）**: `scene/SceneShadingSerializerLaneC.cpp`（lane-C のサイドカー。`SceneSerializer.cpp` は保存 1 行・読み込み 1 行の呼び出しだけ）が
   `shading`（`shadingRevision` と V2 の欄）と `shadowPcss`（LS-02a の欄）を、既定と違う値だけ書く。`set_shading` / `set_shadow_pcss` は Undo 対象。
3. **ホットリロード**: Forward / Skinned / Terrain の V2 .cso は `RegisterShaderReloadHandlers` に登録済み。
   再コンパイル表（`ShaderRegistry`）には FU-E-26 で ForwardV2 / ForwardPhysV2 / TerrainV2 を足した。ForwardMaskV2 / ForwardMaskPhysV2 / TerrainPhysV2 / 水・植生・VG の V2 は未登録（rev=2 のとき警告を出す）。
   `BrdfV2.hlsli` を include するシェーダが現れたら `staticDeps` に足すこと。
4. **Application.cpp への直接の呼び出し**: `UpdateShadingRevision` は `EnsureSplitResources` の先頭から呼ばれている（相乗り）。
   マージ時に lane A が Run ループの `UpdateLightingUnits` の隣へ明示的に呼び、相乗りを外すこと。
5. 切替時に `InvalidateTemporalHistory(true)` を呼ぶ（TAA / DDGI / フォグの履歴を捨てる）。

### 8.x 追補（レビュー指摘の検証結果）
- 水・植生・VG の V2 結線、`shadingRevision` の保存、ShaderRegistry の V2 エントリ: 指摘は正しい。C3 では直さず、保存は FU-E-27（lane-C のサイドカー）、ShaderRegistry は FU-E-26 で対応した。
- ホットリロード: rev=2 のとき警告を出す。FU-E-26 で ForwardV2 / ForwardPhysV2 / TerrainV2 は再コンパイル表に入った。警告は残りの ForwardMaskV2 / ForwardMaskPhysV2 / TerrainPhysV2 / 水・植生・VG の V2 を名指しする。
- `s_v2PsoCount[2]` は地形の .cso が無い早期 return でも 0 に戻すようにした。
- BrdfV2.hlsli を include してよいのは `Lighting.hlsli` と、純関数だけを使う（`UNO_BRDFV2_MATH_ONLY`）`PtCommon.hlsli` / `IntegrateBRDFV2.hlsl` / `AtmosphereLuts.hlsl` だけ（W2-C3。ほかが include すると `ShadingV2AxisTests` が失敗する）。
- C3 の残り確認（FU-E-28、2026-11）: `shadingRevision=2` で V2 の 3 機能（microShadow / horizonOcclusion / gtso）を全部 OFF にすると、golden_core の core_pbr_spheres / core_csm_shadows / core_transparency / core_post_stack は V1 とネイティブ解像度で画素 SHA-256 が一致（appliedRevision=2・v2PsoCount=16）。機能を ON にすると差が出る（意図どおり）。GPU の `GraphMaterialTests`（§9 の shadingRevision の節を含む）は合格。

## 9. C5: マイクロシャドウ・GTSO・地平線オクルージョン（W1-C5）

`shadingRevision=2` かつ各機能が ON のときだけ効く。V1 の .cso は 1 命令も変わらない（`#ifdef UNO_SHADING_V2` の中だけ）。
CPU の写しは `src/renderer/ShadingV2Math.h`、性質の検査は `ShadingV2MathTests`。

### 9.1 式
| 機能 | 式 | 掛ける先 |
|---|---|---|
| マイクロシャドウ（Chan 2018） | `saturate(1 + k (saturate(abs(N.L) + 2 ao^2 - 1) - 1))`。ao = 材質 AO のみ（SSAO は画面依存で間接光向けなので入れない） | 太陽の `shadow`（CSM とコンタクト影の後）と、クラスタライトの radiance。IBL・間接光には掛けない |
| GTSO（Jimenez 2016） | 可視円錐（cos^2 Av = 1 - ao）と反射ローブ円錐（cos As = 2^(-3.32193 a^2)、a = roughness^2）の球面キャップの重なり（Oat and Sander の smoothstep 近似）÷「同じローブと半球の重なり」。軸は N と R の中間（近似ベントノーマル。N のままだと掠める角度で R が円錐の外へ出て黒い縁になる。真のベントノーマルは LS-07） | V1 の Lagarde の `so` を置き換え、`aoSpec`（IBL の鏡面。SSR が当たった所は SSR 優先）へ |
| 地平線（Filament の horizon fade） | `saturate(1 + k R.Ng)^2`。Ng = 視線側へ向けた幾何法線 | IBL・プローブ・SSR が入った後の `specularIBL`、IBL 無しの屋内では `probeSpec` |

★GTSO を半球の重なりで割るのは意図した差。割らないと ao = 1 でも掠める角度の反射が半分に落ち（フレネルが強い所）、地平線で切れる分を horizon とスプリットサムの LUT が持つので二重に暗くなる。

### 9.2 受け渡し
`PfSlot::ShadingV2`（`_clusterReserved[2]`）: x = shadingFlags（bit0 マイクロシャドウ / bit1 地平線 / bit2 GTSO。asuint）、y = microShadowK、z = horizonK（0..2）、w は C6 / MH-2 の欄。
`ApplicationRender.cpp` が毎フレーム書く。`shadingRevision != 2` のときは x = 0。分岐はすべて定数バッファの値による一様分岐。

### 9.3 MCP
`set_shading` / `get_shading` に `microShadow` / `horizonOcclusion` / `gtso`（bool、既定 true）と `microShadowK` / `horizonK`（0..2、既定 1。範囲外は `E_OUT_OF_RANGE`）。シーン JSON の `shading` に保存する（FU-E-27。既定と違う値だけ書く）。
TS 側（`tools/mcp-server/toolset/shading.ts` の shape）は NB の担当。それまでは `dx12_call` か生の MCP で使う。

### 9.4 BrdfV2.hlsli（W2-C3 で配管が済んだ）
`Lighting.hlsli` の V2 の区画にあった `UnoV2*` の関数とフラグ定数を、式を 1 文字も変えずに `BrdfV2.hlsli` へ移した（`Lighting.hlsli` はそれを `#include` する）。
同じ変更で次の 3 つを済ませた。
- `ShaderRegistry.cpp` の `staticDeps`（Forward / ForwardSkinned / ForwardGrid / ForwardInstanced / Terrain）に `forward/BrdfV2.hlsli` を足し、V2 の .cso（Forward / Mask / 物理 / Terrain の 6 本）を再コンパイルの表に載せた。V2 のシーンでの再読込みの警告は無い。
- `GraphMaterialSystem::BakeForBuild` は、`assets/scenes` の `.json` に `shadingRevision=2` が 1 つでもあれば、グラフ材質を V1（`shaders/graph/<ハッシュ>_PS.cso`）と V2（`..._V2_PS.cso`）の両方で焼く。無ければ従来の pak と同じ。
- DXIL 同値は `tools\shader_dxil_equiv.ps1 -Set V1|V2|All` で確かめる。

### 9.5 配布ビルド
`BakeForBuild` は、プロジェクトのシーンに `shadingRevision=2` が 1 つでもあれば V1 と V2 の両方を焼く（W2-C3。§9.4）。V2 のシーンが無ければ V1 だけ（従来どおり）。

### 9.6 適用範囲（W1 時点）
地平線オクルージョンはベース層の `specularIBL` / `probeSpec` だけ。クリアコート層の IBL・プローブ・SSR（`UNO_EXT_COAT` の中）には掛けていないので、法線マップ付きの金属にコートを載せると地平線の下を映すことがある。
地形（Terrain / TerrainPhys）・植生（ForwardFoliage）・VG の resolve は `UnoShadeLighting` を通るので、V2 の PSO ではマイクロシャドウ・GTSO・地平線オクルージョンが効く（dxc で V1/V2 の DXIL が異なることを確認済み）。地形の材質 AO はレイヤ AO、植生は材質 AO。水面は通らないので効かない。**この 3 経路（地形・植生・VG）に対する FLIP / 見た目の測定は未実施**（測れているのは lookdev 3 シーンと LS-B のみ）。
`hasIBL==0`（屋内フォールバック）の例外: 反射プローブの鏡面は GTSO ではなく従来の Lagarde so2 のまま（GTSO は IBL 経路の `so` だけを置き換える）。地平線オクルージョンは `probeSpec` にだけ掛かり、`ambientSpecular` の SSR 部分（`lerp(F0, ssrRgb, ssrConf)`）には掛けていない。
マイクロシャドウは太陽の `shadow` に掛けるため、植生の逆光透過（`UNO_SHADE_FOLIAGE_TRANSMISSION`）にも同じ |N·L| の減衰が入る（意図はしていないが、許容範囲として残している）。
V1 の絵が変わらないことは、`shading_v2_math_test` が V2 の記述（`UnoV2*` / `v2Ao` / `v2MicroK`）を `#ifdef UNO_SHADING_V2` の内側だけに限る字句検査で守る（DXIL の hash 比較までは自動化していない。変更時は dxc で V1 の .cso が不変なことを手で確認する）。
GTSO は解析式（`UnoV2CapsIntersection` を 2 回 = acos 6 回 / V2 画素）。V2 のフォワード GPU 時間は `lookdev_check` の perf（mainScene）で V1 と並べて記録する。予約済みの t40 GTSO LUT に替える余地がある。
**未達の受け入れ（C5 は完了にしない。C7/C8 は V2 を既定にしない）**: 金属球の地平線漏れ −50%（法線マップ付き金属球のシーンが無い）、GR-1 の凹部 EV ±0.1（`gi_eval` に shadingRevision=2 の条件が無い。NB の依頼）。Epic（DDGI あり）の測定も未実施。
`shadingFlags`（PfSlot::ShadingV2 の x）を書くのは `shadingv2::PackFlags` だけ。後続項目のビットも必ずそこへ足す。

## 10. C6: Epic の太陽影の構成（W1-C6 / LS-02a + AUD-01）

Epic = **RT の太陽影が静的な物を描き、動的 CSM は動的な物（スキンド・半透明）だけを描く**（既存の `skipRtCovered` の分担）。
`ShadowPcssSettings::epicDynamicCsm`（既定 false）が立ったときだけ働く。**既定（false）の経路は 1 ビットも変わらない**（V1 の DXIL 同値、3D ゴールデンのビット一致）。
CPU の写しと性質は `src/renderer/EpicCsm.h` / `tests/shadow_bias_math_test.cpp`。

### 10.1 構成
| 項目 | 旧経路（既定） | Epic（epicDynamicCsm） |
|---|---|---|
| カスケード | 4 本、遠端 400m | 3 本、遠端 200m（4 本目は「射影すると UV が範囲外 = 影なし」の番兵行列） |
| 影マップ | 2048 D32 × 4（64 MiB） | 2048 D16 × 3（24 MiB。`m_shadowMapDirty` で作り直す。SRV は R16_UNORM） |
| 影 PSO | DepthClip=TRUE、bias 8000 / 2.0 | **DepthClip=FALSE（pancaking）**、bias は D16 の単位へ換算（31 / 2.0）。静的・インスタンシング・スキンド・MASK 3 種・植生・VG |
| カリング | 6 面 | **near 面を外す**: `RenderDepthOnlyScene`（CPU）、VG の影の錐台（CPU の `PrepareVirtualGeometryShadow` と GPU の `ExecuteShadow`）、植生の影カスケードのカリング |
| PCSS | 3×3 PCF / Vogel の Load + SampleCmp | V2 の中だけ **Gather 版**: ブロッカー探索は `GatherRed` 8 回 × 4 テクセル、フィルタは `GatherCmpRed` × `gatherFilterTaps`（8..32） |
| カスケード境界 | 2 回サンプルして lerp | `cascadeDitherBlend` のとき IGN + 時間位相で片方だけサンプル（TAA / DLSS が平均する） |

切り替えは `AppAccess::UpdateEpicCsm`（`UpdateShadingRevision` の先頭から毎フレーム。GPU を待ってから PSO と影マップを差し替える）。PSO を 1 本でも作れなければ旧経路のまま（`epicCsmApplied=false`）。
状態と PSO は `RenderBackendExt::epicCsm`（Application.h は凍結なのでここへ持つ）。

### 10.2 バイアスの規則（V1 の受光面にアクネを出さない）
1. **影を描く側（ラスタ DepthBias）を `casterBiasScaleV2`（既定 0.25）倍にするのは「Epic かつシーン全体が `shadingRevision=2`」のときだけ**。V1 のシーンでは倍率 1（D16 換算のみ）。revision や倍率が変わると PSO を作り直す。
2. **受光側の法線オフセットは V2 の .cso の中だけ**（`UNO_V2_FLAG_CSM_RECEIVER`）: `worldPos += Ng * texelWorld[c] * (base + slope * (1 - |N.L|))`。`Ng` は光の側へ向けた幾何法線、
   `texelWorld` は `PfSlot::CsmTexel`、`base` / `slope` / タップ数は `PfSlot::ShadingV2.w`（各 8 ビット。`EpicCsm.h` の `PackReceiver`）。受光側の深度バイアス（`shadowParams.y`）は従来のまま。
3. フラグ（`PackFlags(settings, pcss)`）: bit3 受光側オフセット、bit4 Gather PCSS（PCSS 有効時のみ）、bit5 カスケードのディザ。**epicDynamicCsm かつ shadingRevision=2 のときだけ立つ**。

### 10.3 MCP
`set_shadow_pcss` / `get_shadow_pcss` に `epicDynamicCsm` / `pancaking` / `gatherPcss` / `cascadeDitherBlend` / `receiverNormalOffsetBase` / `receiverNormalOffsetSlope`（0..4）/ `casterBiasScaleV2`（0.05..1）/ `gatherFilterTaps`（8..32）。
`get` は `epicCsmApplied`（D16 × 3 へ切り替え済みか）を返す。シーン JSON の `shadowPcss` に保存する（FU-E-27。既定と違う値だけ書く。C7 / C8 が品質プリセット / プロファイルから立てる）。
TS 側（`tools/mcp-server`）は NB の担当。

### 10.4 既知の範囲外
- GPU 駆動のインスタンス群（`GpuInstDrawDepth` → `GpuInstCull`、`ApplicationInstanceGpu.cpp`）のカリングは、W2-CF2 から Epic の動的 CSM + pancaking のカスケード（`texelWorld > 0`）で near 面を外す（CPU / VG / 植生と同じ規則）。それ以外のパスと、Epic でないときは従来どおり 6 面で判定する（光に近い側で箱の外の群は落ちる）。
- 夜間に測る項目（ShadowCsm ≤ 0.25ms、静止 8 フレームの差、LS-A のスキンドの影の縁の幅、LS-F の夕方の cascade0）は GPU を占有する窓で行う。

### 10.5 Epic の見た目の変化（意図した挙動）
- カスケード境界のブレンドで cascade2 の遠端が番兵の cascade3（影なし）と混ざるため、V1 でも V2 でも 200m の手前で影がフェードして消える。
- RT 無しの Epic では、静的な物の影が 200〜400m で消える（旧経路は 400m まで）。RT ON では静的な物の影は RT が描く。
- Epic のとき `m_shadowDsvHandles[3]` は、解放済みの旧リソースを指したまま残る（今は誰も使わない）。`kNumCascades` で回すコードを足すときは、`epicCsm.active` のとき 3 本までにすること。
- バイアスを下げてよい判定は「適用済み revision==2、フォワード（MASK 含む）・スキンド・地形・水・植生のどれも V1 へ縮退していない」こと。VG は V2 PSO が初回描画まで 0 のため判定に入らない。
- 未確認（実機）: 植生と VG の Epic 経路。検証シーンに植生と VG を置き、`DX12_D3D_DEBUG=1` でエラー 0 件を夜間に確認すること。

## 11. C4: LTC の面光源（W3-C4 / LS-06）

面光源は新しいコンポーネント `AreaLight`（`src/ecs/components/AreaLight.h`。保存キー `areaLight`）。形は矩形（バーンドア付き）・円盤・チューブ。`Components.h` / `ClusteredLightCulling.h` / `ClusterCull.hlsl` は変えない。

- **オプトイン**: AreaLight を置かないシーンは、ライト列も保存のバイト列も設定の指紋も従来と同じ。設定は `ShadingSettings` の旧 `_pad[3]` の中（`areaLightsMode`: 0 = LTC / 1 = 代表点、`maxLtcLights`: 0 = 既定 16）。0 が既定になる向きで持つので指紋が変わらない。保存は `settingsV2.shading`（既定と違う欄だけ）。
- **詰め込み**: `renderer/AreaLightPacking.h` が唯一の口。type 2 rect / 3 disk / 4 tube。`LightGPU` の読み替え表は同ファイルの先頭。カリングは「半角 90° のスポット」として行う（`cosOuter = 0`、`sinOuter = 1`）。
- **V1 のシーン**（`shadingRevision` が 1、または V2 の PSO が 1 本でも V1 へ縮退している間）と、V2 でも `maxLtcLights` を超えた灯・`areaLightsMode = 1`・表を読めないときは、中心のスポット（半角 89°）へ縮退して送る。`dx12_get_shading` の `areaLights` に数が出る（`v1Fallback` が AREA_LIGHT_V1_FALLBACK の相当）。
- **LTC の表**: `assets/engine/ltc/ltc_ggx_v2.dds`（64x64 R16G16B16A16F x 2 枚の配列）。`tools/gen/ltc_fit.py` の自作フィット（Heitz et al. 2016 の手法の文章と式だけを参照。公開のコードと表は読んでいない。BRDF は `BrdfV2.hlsli` と同じ高さ相関 Smith の GGX）。`python tools/gen/ltc_fit.py` で再生成（約 40 秒）、`python -m pytest tools/gen/test_ltc_fit.py` で検証。クラスタのテーブルの t35 へ、V2 のシーンに AreaLight が現れた最初のフレームに作って書く（`LtcTables`）。
- **シェーダ**: `shaders/forward/Ltc.hlsli`。多角形（矩形 4 頂点、円盤 12 角形、チューブは正対する細い矩形）を M^-1 で変換し、**地平線（z = 0）で厳密に切って**辺のベクトル形状係数の z 成分を足す。計画書の「球の LUT で引く近似（切らない）」は、M^-1 の変換後に地平線をまたぐ多角形で 10〜50% ずれたため採らなかった。鏡面 = (F0 A + F90 B) x 形状係数 x マルチスキャッタ補償、拡散 = albedo (1 - metallic) (1 - 鏡面アルベド) x Lambert の形状係数。`Lighting.hlsli` の灯のループで **スポットの分岐より前**（`L.type > 1.5`）。影響半径の端は最後の 25% の滑らかな窓。
- **バーンドア**（rect）: 着目点から見える区間を軸ごとに詰める（`BarnClipAxis`。CPU の写しは `AreaLightPacking.h`）。
- **他の読み手**: フォグ（V1 / V2 とも）と RT ヒット / DDGI は、type 2 以上を「中心の点光源 + 形状係数のクランプ min(π, 面積 cosθ / d²)」として扱う（影・コーン無し）。コンタクトシャドウは `contactChannel = -1` なので読まない。パストレーサーはライトを ECS の PointLight / SpotLight から直接作るので AreaLight は入らない（二重に数えない。発光三角形としての追加は未実装）。
- **精度**（`tools/gen/test_ltc_fit.py`）: 矩形 76 配置 x roughness 10 段 x 視線角 9 段 x F0 2 値で、LTC の積分と GGX の力ずくの積分の差を「その (roughness, NoV, F0) の鏡面アルベド」で割った平均が 2% 以内。
- **未実装 / 省略**（W4 以降）: `castShadows` のスポットの影（保存だけ）、`twoSided` の裏面（保存だけ）、EON のアルベド比、異方性・シーン・クリアコートの重ね、Inspector の節と Lua の bind、サイズのハンドル、PT の発光三角形、`scene_lint`（master に無い）。

## 12. C5: SSILVB（可視性ビットマスクの画面空間ライティング。W3-C5 / LS-07）

`ssgi.algorithm = 1` のとき、GTAO（`SSAOPass`）と SSGI（`ScreenSpaceGiPass`）の代わりに 1 本のパスで AO・近距離の照り返し・ベント法線を作る。既定の 0 は従来と同じ。

- **効く条件**（`AppAccess::SsilvbWanted`）: `shadingRevision = 2` で V1 へ縮退した PSO が無い、`ssao.enabled` か `ssgi.enabled` のどちらかが ON、主ビュー・透視。満たさないフレームは従来の GTAO / SSGI で描く。`dx12_get_ssgi` の `ssilvbActive` で確かめられる。走るフレームは SSAO・SSGI・RT-AO を止める（SSR はそのまま）。
- **パス**（`shaders/screenspace/SSILVB.hlsl`、持ち主は `ScreenSpaceGiPass::Lighting()`）: 不透明の直後に色を半分へ縮める → 視深度と再投影した色のミップ → トレース（32 セクタ。区切りはコサイン加重の立体角が等しくなる位置）→ 時間蓄積 → 平滑化 → フル解像度へ。トレースは常に半解像度。
- **出力**: t8 = RGBA8（R 可視率 / GB ワールドのベント法線 / A 可視円錐の cos）、t17 = 照り返し（rgb）と「遮蔽のうち色が分かった割合」（a）。V2 の PS は `g_ssao` を `Texture2D<float4>` で宣言する。V1 は `float` のままで R を読む。
- **フォワード**（V2 だけ。`UNO_V2_FLAG_BENT_NORMAL_AO` = bit 6、ビューごとに `shadingv2::WithBentNormalAo` で書く）: 拡散の放射照度 = 遠方（DDGI / IBL をベント法線の向きで引く）x（可視率 + `UNO_V2_UNKNOWN_FILL` x 不明な遮蔽）+ 照り返し。画面空間の遮蔽はここに入っているので、後段の拡散 AO は材質 AO だけ。GTSO の軸はベント法線。反射の遮られた分には遮蔽物の平均の色を入れる。GTSO の粗さは 0.55 を下限にする（円錐 1 つの近似では、滑らかな金属に縁の硬い影が出るため）。
- **光源の色に入らない物**: 半透明・VFX・ポスト。フォワードを不透明と半透明の 2 回に分け、間で色を取る（水面があるときの分け方と同じ）。
- **設定**: `sliceCount`（1..4）/ `sliceSteps`（左右の合計、4..32）/ `thicknessNear` / `thicknessScale` / `lvbIntensity`（照り返しの強さ。既定 1.0 = 等倍）。`intensity` は従来の SSGI 専用。`radius` / `clampValue` / `feedback` は SSGI と共用。`radius` は画面上の幅だけでなく実際の距離でも切る。保存は `settingsV2.ssgi`（既定と違う欄だけ）。
- **履歴**: カメラの瞬間移動は `upscale::IsCameraCut`（10m / 40 度）で切る。それより小さい飛びは、画面の 4 辺との距離が変わった画素と、今の値と食い違う画素の履歴を減らす。
- **決定論の撮影**: ノイズの位相は履歴を捨てたときに 0 へ戻り、以後は 1 フレームずつ進む（TAA のように毎フレーム 0 へは戻さない）。撮影は必ず履歴の破棄から始まるので、同じ手順なら同じ絵になる。
- **確定した構成**（2026-12-23）: High = GTAO のまま / Epic = 2x12 + RT 反射フル / Cinematic = 3x16。プリセットが書くのは段数だけで、`radius`（既定 6m）と `lvbIntensity`（既定 1.0）はシーンの値を使う。上の構成はどちらも既定値で測った。High を 1x12 にしないのは、下の A3 が許容 20% を超えるため（FLIP と GPU 時間は GTAO より良い）。3x16 は 2x12 より壁のむらが小さいが、FLIP の改善は測れていない。
- **GPU 時間**（RTX 3060 Laptop、内部 1080p、AO と間接光のパスの合計）: GTAO 1.46ms / GTAO + SSGI 2.40ms / 1x12 0.76ms / 2x12 1.02ms / 3x16 1.46ms。VRAM は 720p で約 30MB、1080p で約 72MB。
- **残る欠点**（GR-1 / GR-2 をパストレーサーと比べた結果。`tools/parity` の `gi_eval` で測る）
  - A3（GR-1 の天井の R/G 比の、正解との差。許容 20%）が増える: GTAO 13.0% → 2x12 + RT 反射フル + TAA 19.5%、1x12 20.2%。`lvbIntensity` を 0.8 / 0.9 に下げても下がらない（原因は未確認）。
  - A3 は同じ設定でも撮り直しで最大 2.7 ポイント動く。1 回の値で合否を決めず、3 回の平均で見る。
  - 窓の下の壁が桃色に寄り、敷物のまわりの床が正解より暗い。露出を上げると、壁に薄いまだらが見える（TAA でほぼ消える）。
  - AO だけの表示では、カット直後の残りが GTAO より多い（最終の絵では GTAO と同じか小さい）。
