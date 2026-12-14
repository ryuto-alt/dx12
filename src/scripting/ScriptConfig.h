#pragma once
// スクリプトまわりのプロジェクト設定（assets/scripting.json）。
//
//   { "hotReload": "preserve", "modulePaths": ["shared/"] }
//   （{ "scripting": { ... } } の入れ子でも読める）
//
//   hotReload   : "preserve" = Play 中に .lua を保存したら self の値を残したまま関数だけ差し替える（OnStart は呼ばず OnReload）
//                 "restart"  = 従来どおり self ごと捨てて OnStart からやり直す
//                 ファイルが無い / 書いていない = "restart"（既存プロジェクトの挙動を変えない）。
//                 新規プロジェクトは "preserve" を書いて作る（project/Project.cpp）。
//   modulePaths : require の追加の探索先（assets 相対のフォルダ）。既定の assets/modules/ と assets/lib/ の後ろに足す。最大 16 件。
//
// ★assets の中に置くのは、require の探索先を配布ゲーム（game.unopak）でも vfs 経由で読むため。
// 純関数（エンジンに依存しない）。tests/lua_game_test.cpp が検証する。

#include <cstddef>
#include <string>
#include <vector>

namespace dx12e
{

inline constexpr const char* kScriptingConfigPath = "scripting.json";   // assets 相対
inline constexpr std::size_t kMaxModulePaths = 16;   // modulePaths の上限（require のたびに全部探すので、増やしすぎない）

struct ScriptingConfig
{
    bool hotReloadPreserve = false;
    std::vector<std::string> modulePaths;   // 検査済み・末尾 '/' つき
};

// JSON テキストを読む。壊れている / 値が不正なときは既定のまま（または不正な項目だけ飛ばして）false を返し err に理由。
// 戻り値 true = 問題なく読めた。
bool ParseScriptingConfig(const std::string& jsonText, ScriptingConfig& out, std::string& err);

} // namespace dx12e
