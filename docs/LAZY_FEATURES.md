# 描画機能の遅延初期化（配布ゲームの起動を速くする）

配布ゲーム（GameRuntime）は、シーンが使わない描画機能を**起動時に作らず**、使うときに作ります。
初回起動はドライバのシェーダ翻訳が走るので、使わない機能を作らないだけで数秒変わります（RT 一式だけで初回 5 秒前後）。

## 対象

| 機能 | 設定のキー | 作るきっかけ（シーンの設定） |
|---|---|---|
| レイトレーシング一式（RT 影 / RT-AO / RT 反射 / DDGI。DXR の加速構造） | `feature_raytracing` | RT 影・RT-AO・RT 反射・`forceBuildTlas`・DDGI が ON、GI モード「新」、RT のデバッグ表示 |
| compute スキニング（RT の中のスキン付き） | （RT に従う） | RT が生きていて、スキン付きのキャラが居る |
| DLSS（NGX の初期化） | `feature_dlss` | TAA が ON で、アップスケーラが DLSS |
| SSR / SSGI | `feature_ssgi` | SSR または SSGI が ON |

クラスタードライティング・デカール・ボリュメトリックフォグは、前方描画が常にテーブルを引くため遅延しません。

## 設定（プロジェクトの `settings.json`。ゲームのビルドに同梱されます）

| 値 | 意味 |
|---|---|
| `0` | 使わない。作らず、シーンの設定があっても無視します（RT は DXR 非対応 GPU と同じ扱い）。ゲームが使わないと決まっているなら、これが最速です |
| `1` | 自動（既定）。配布ゲームは、シーンが使うときだけ作る。エディタ / ヘッドレスは従来どおり起動時に作る |
| `2` | 常に起動時に作る（従来の挙動） |

例: `{"feature_raytracing": 0, "feature_dlss": 0, "feature_ssgi": 0}`

環境変数 `DX12E_LAZY_INIT=0|1` は検証用で、遅延を強制的にオフ / オンにします（エディタでも遅延を試せます。ホットリロードのハンドラは結ばれません）。

## 仕組み

- シーンは配布ゲームでは描画機能の初期化より前に読み込み済みなので、「シーンが使う機能は元の位置で作る」。使うシーンの起動は従来と同じです。
- 毎フレーム（`Update` の頭）、設定の変化・シーン遷移・MCP / Lua からの切り替えを見て、初めて要るものをその場で作ります（GPU を待つ 1 回だけの引っかかり）。
  ログに `起動計測: <機能> <ms> ms（起動時 / 初回使用時）` が残ります。
- 本体は `src/core/ApplicationLazyFeatures.cpp`（`AppAccess::LazyFeatureAtInit` / `LazyFeaturesTick`）。
- 検査は ctest `LazyFeatures`（`tests/lazy_features_test.ps1`）。

## 初回起動の計測のしかた

共有のドライバのシェーダキャッシュ（NVIDIA の DXCache など。他のゲームも使う）は**消さない**こと。
`DX12E_PSO_DRIVER_CACHE=off` は `ID3D12Device9::ShaderCacheControl` でこのデバイスだけキャッシュを切りますが、
Windows の「グラフィックス ツール」（オプション機能）が無い PC では `DXGI_ERROR_SDK_COMPONENT_MISSING (0x887A002D)` で効きません（ログの `PsoCache: ドライバのシェーダキャッシュを無効化` の `hr=` で分かります）。
その場合は、ビルドを変えた直後の初回起動（DXIL が変わるのでドライバのキャッシュが当たらない）を `GameBoot: 最初のゲームフレーム @ N ms` で測ります。
