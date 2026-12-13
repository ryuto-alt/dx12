#pragma once
// ============================================================================
// Lua の型定義（tools/lua-defs）をプロジェクトへ配置する。
//
// 置くもの（プロジェクトルート = projectRoot 直下）:
//   .dx12/lua-defs/dx12e.lua, dx12e-prelude.lua   エンジンの Lua API の型定義（LuaLS の ---@ 注釈）。
//                                                 エンジンを更新したら新しい版へ**上書き**する（手で編集する場所ではない）。
//   .luarc.json                                   LuaLS の設定。**既にあれば触らない**（利用者の設定を壊さない）。
//   .vscode/extensions.json                       sumneko.lua を推奨。**既にあれば触らない**。
//   .vscode/dx12-lua.code-snippets                VS Code のスニペット（dx12-component など）。**既にあれば触らない**（E-16）。
//
// 呼ぶ場所: 新規プロジェクト作成（project/Project.cpp の CreateDefaultStructure）と、
//           メニュー「ツール > Lua の型定義を配置」（既存プロジェクト向け。editor/EditorCommands.cpp）。
// 探し方: エンジン側の置き場は FindEngineLuaDefsDir()（LuaDefsLocate.cpp）。
//
// 標準ライブラリ + core/AtomicFile だけに依存する（tests/lua_defs_install_test.cpp が単体でビルドする）。
// 仕様: docs/LUA_POWERUP_PLAN.md L1-D / E-09。
// ============================================================================

#include <filesystem>
#include <string>

namespace dx12e::luadefs
{
struct InstallResult
{
    bool        ok            = false;   // 型定義の配置まで成功したか（.luarc.json 等の失敗は ok を落とさず error に書く）
    int         defsCopied    = 0;       // 配置した .lua の数
    bool        wroteLuarc    = false;   // .luarc.json を新規に書いた
    bool        wroteVsExt    = false;   // .vscode/extensions.json を新規に書いた
    bool        wroteSnippets = false;   // .vscode/dx12-lua.code-snippets を新規に書いた（E-16）
    std::string error;                   // 標準語の説明（空なら問題なし）
};

// 配置する型定義のファイル名（engineDefsDir 直下）。
inline constexpr const char* kDefsFiles[] = { "dx12e.lua", "dx12e-prelude.lua" };

// .luarc.json の中身（LuaLS の設定）。
std::string LuarcJsonText();
// .vscode/extensions.json の中身。
std::string VsCodeExtensionsText();
// .vscode/dx12-lua.code-snippets の中身（VS Code のスニペット。dx12-component / dx12-prop-* / dx12-events-on / dx12-test など）。
std::string VsCodeSnippetsText();

// engineDefsDir（tools/lua-defs）の型定義を projectRoot へ配置する。
InstallResult InstallLuaDefs(const std::filesystem::path& projectRoot,
                             const std::filesystem::path& engineDefsDir);

// 既存プロジェクトの型定義の自動更新（プロジェクトを開いたときに呼ぶ）。
// <projectRoot>/.dx12/lua-defs/ が**既に在るときだけ**、engineDefsDir の型定義で更新する（中身が同じなら書かない）。
// 無ければ何もしない（利用者が置いていないプロジェクトへ勝手に作らない）。.luarc.json / .vscode は作らない・触らない。
// 戻り値: ok=true は「更新済み / 変更なし / 対象外（.dx12/lua-defs が無い）」。失敗時は error に理由。
InstallResult RefreshLuaDefsIfPresent(const std::filesystem::path& projectRoot,
                                      const std::filesystem::path& engineDefsDir);

// エンジン側の tools/lua-defs の場所。見つからなければ空。
// 順: エンジン同梱 assets の親/tools/lua-defs（配布=exe 隣、開発=ソースツリー）→ exe 隣/tools/lua-defs。
std::filesystem::path FindEngineLuaDefsDir();
} // namespace dx12e::luadefs
