# Lua API 型定義（VSCode 補完用）

エンジンの Lua API を VSCode で**予測変換（IntelliSense）**できるようにする型定義スタブ。
[Lua Language Server（sumneko.lua 拡張）](https://marketplace.visualstudio.com/items?itemName=sumneko.lua) が読む。

| ファイル | 内容 | 正（source of truth） |
|---|---|---|
| `dx12e.lua` | C++ バインディング全部（scene/input/camera/audio/physics/events/ui/fx、型、KEY_* 定数、log 等） | `src/scripting/ScriptEngine.cpp` の RegisterBindings / RegisterPhysicsBindings / RegisterEventsBinding |
| `dx12e-prelude.lua` | 高レベルヘルパー（actor/cameraFollow/cameraTPS/cameraLockOn/keyDown/FX.\*/vfx/goToScene/clamp…） | 同ファイル LoadPrelude() の kPrelude |

## ゲームプロジェクトへの導入

**自動**: 新規プロジェクトを作ると、エンジンが次を置く（`src/core/LuaDefsInstaller.cpp`）。
既存のプロジェクトはメニュー「ツール > Lua の型定義を配置」で置ける（エンジンを更新したあとの再配置も同じ）。

- `.dx12/lua-defs/dx12e.lua`, `dx12e-prelude.lua` … エンジンの版へ**上書き**する（手で編集しない）
- `.luarc.json`, `.vscode/extensions.json` … 無いときだけ作る（既にあれば触らない）

**自動更新**: プロジェクトを開いたとき（`Application::LoadProject`。ランチャー・起動引数・切替のどれも通る）、
`<project>/.dx12/lua-defs/` が**既に在る場合だけ**エンジンの版へ更新する（`RefreshLuaDefsIfPresent`）。
中身が同じなら書かない。フォルダが無いプロジェクトには作らない（置いていない人へ勝手に増やさない）。
`.luarc.json` / `.vscode` は作らない・触らない。失敗してもログ 1 行だけでプロジェクトを開くのは止めない。

置き元は、配布版なら exe 隣の `tools/lua-defs/`（インストーラ・zip・ビルド出力に入る）、開発ならソースツリーの `tools/lua-defs/`。

**手動**でやるなら:

1. このフォルダの `.lua` 2 ファイルをプロジェクトの `.dx12/lua-defs/` へコピー
2. プロジェクトルートに `.luarc.json` を作成:

```json
{
  "runtime.version": "Lua 5.4",
  "workspace.library": [".dx12/lua-defs"],
  "workspace.checkThirdParty": false,
  "diagnostics.disable": ["lowercase-global"]
}
```

3. `.vscode/extensions.json` で拡張を推奨（開いたときにインストール提案が出る）:

```json
{ "recommendations": ["sumneko.lua"] }
```

これで `.lua` を開けば `scene:` `fx:burst{` `actor(` などが説明付きで補完される。

- `runtime.version` は LuaLS が 5.5 未対応バージョンでも動くよう 5.4 を指定（エンジン本体の Lua は 5.5。スクリプト API 範囲では差なし）
- `lowercase-global` を無効にしているのは、ゲームスクリプトの流儀が `player = actor(...)`（OnStart で local なし代入）のため

### self の補完を効かせる

`OnStart`/`OnUpdate` の `self` は注釈を付けると補完が効く:

```lua
---@param self ScriptSelf
function OnStart(self)
  self.transform.position = Vec3.new(0, 1, 0)  -- ← .position が補完される
end
```

## メンテナンスのルール（重要）

**Lua API を追加・変更・削除したら、このスタブも必ず同時に更新すること。**

- `ScriptEngine.cpp` のバインディング変更 → `dx12e.lua`
- `LoadPrelude()` の kPrelude 変更 → `dx12e-prelude.lua`
- あわせて `docs/SCRIPTING.md` / `docs/API_REFERENCE.md` / 使い方サイト `docs/index.html`（master）も更新

スタブがコードとズレると「存在する API に波線が出る」「無い API が補完される」で逆に害になる。

### ずれるとテストが落ちる（`LuaDefsDriftTests`）

`tests/lua_defs_drift_test.cpp` が `src/scripting/` の束縛（usertype のキー / `set_function("名")` / `lua["名"] =` /
`create_named_table("名")` / prelude の `function` と代入）と、このフォルダの 2 ファイルを**双方向**に突き合わせる。

- 実装にあるのに型定義に無い → 名前（`scene.setSkybox` のような「修飾子.名前」）を挙げて落ちる
- 型定義にあるのに実装に無い → 同様に落ちる（無い API を補完に出さない）
- 意図的な差は `drift_allowlist.txt` に `名前  # 理由` で書く（理由は必須。末尾 `*` は前方一致）。
  どの差にも当たらない行は「古い例外」として落ちる＝型定義を書き足したら該当行を消す
- 2 ファイルが Lua として構文エラー無しで読めるかも見る（`luaL_loadfile`。実行はしない）
- 実行: `ctest -R LuaDefsDrift`
- 照合は名前の有無だけ。引数・戻り値の型の食い違いは見ない
- `drift_allowlist.txt` には恒久の例外（■ A）だけが残っている。「未整備の TODO」は無いので、API を足したら型定義も書き、例外へ逃がさない

API を足したら、このファイル（`dx12e.lua`、prelude 側は `dx12e-prelude.lua`）に書き足すこと。
