#pragma once
// プロジェクトの中だけを読む安全な `require`（docs/LUA_POWERUP_PLAN.md E-06 / D-5）。
//
//   local util = require("util")          -- assets/modules/util.lua か assets/lib/util.lua
//   local v    = require("math.vec")      -- '.' も '/' も区切り: modules/math/vec.lua（無ければ modules/math/vec/init.lua）
//
// ★決まり
//   - 探索先は assets/modules/ → assets/lib/ → scripting.json の modulePaths の順。名前は探索先からの相対。
//   - 名前に '..'・絶対パス・'\'・':'（ドライブ指定）・制御文字・空の要素があれば拒否（AssetRelPath.h の検証）。
//     実体の読み込みは呼び出し側（RequireConfig::readModule）が vfs 経由で行い、シンボリックリンクなどで
//     プロジェクトの外へ出るものを断る（配布ゲームは game.pak の中なので常に中）。
//   - モジュールは共有 globals の下で 1 回だけ実行し、戻り値を保持する（return 無し = true）。同じファイルは何度 require しても同じ値。
//   - 循環 require はエラー（a -> b -> a を表示）。
//   - チャンク名は "@modules/util.lua"（エラー位置がそのままファイル名:行になる）。
//   - package / package.loaded / package.path / loadlib は出さない（サンドボックスの方針は変えない）。
//
// エンジンに依存しない（読み込みの実体は RequireConfig で差し替える＝tests/lua_sandbox_test.cpp）。

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace sol { class state; }

namespace dx12e::luasandbox
{

struct RequireConfig
{
    // 探索先（assets 相対のフォルダ。末尾 '/'）。require のたびに呼ぶ（設定の変更に追従）。先頭が優先。
    std::function<std::vector<std::string>()> searchRoots;
    // 検査済みの正規化パス rel（"modules/util.lua"）の中身。無い・プロジェクトの外・読めないなら false。
    std::function<bool(const std::string& rel, std::string& out)> readModule;
    std::function<bool(const std::string& rel)> existsModule;
    // require が呼ばれるたびに（キャッシュに当たったときも）。requirerModule = いま読み込み中のモジュール（無ければ空）。
    // エンジンはこれで「モジュール → それを使うコンポーネント / 別のモジュール」の逆引きを作る。
    std::function<void(const std::string& moduleRel, const std::string& requirerModule)> onRequire;
    std::size_t maxModuleBytes = 4u * 1024u * 1024u;
};

// 名前 → 実体のパス（assets 相対）。名前の検査も行う。見つからなければ false と why（探した場所を含む）。
bool ResolveModuleName(const std::string& name, const std::vector<std::string>& roots,
                       const std::function<bool(const std::string&)>& exists,
                       std::string& outRel, std::string& why);

// 1 つの lua_State に require を生やす。★lua_State より先に壊すこと（sol::state の後に宣言する）。
class RequireHost
{
public:
    RequireHost(sol::state& lua, RequireConfig cfg);
    ~RequireHost();
    RequireHost(const RequireHost&) = delete;
    RequireHost& operator=(const RequireHost&) = delete;

    // キャッシュを捨てる（次の require で読み直す）。読み込み済みでなければ何もしない。
    void Invalidate(const std::string& moduleRel);
    void InvalidateAll();
    // 読み込み済み（キャッシュにある）モジュールの assets 相対パス
    std::vector<std::string> LoadedModules() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

} // namespace dx12e::luasandbox
