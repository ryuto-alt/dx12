#pragma once

// プレイヤーごとの小さなファイル（SCENE_LOAD_UNOPAK_DESIGN §7）。置き場は UserDataDir()
// （配布ゲーム: %LOCALAPPDATA%/<ゲーム名>/）。★exe の隣へは書かない。
//
//   settings.bin : "UNST" u16 ver(=1) u16 0 u32 count | {u32 keyLen, key, u8 type(=1 f64), f64}* | u32 FNV-1a(以降の全バイト以前)
//   input.bin    : "UNIN" u16 ver(=1) u16 0 u32 actions | {u32 nameLen, name, u32 n, {i32 key, f32 c[3]}*}* | u32 FNV-1a
//
// どちらも原子的に書く（AtomicFile: 一時ファイル → flush → 置き換え）。改ざん検知はしない（設定は誰が書き換えても困らない。
// 壊れていたら既定へ戻すだけ）。セーブ（.sav）だけが HMAC 付き（save/SaveCodec.h）。
//
// 出荷時の既定値は pak の中（__settings_defaults__ / __input_bindings_defaults__）。こちらは「プレイヤーが変えた分」だけを持つ
// （既定値の層とは別。既定値をプレイヤーのファイルへ焼き込まない）。
//
// 旧形式からの移行（初回起動）: exe の隣の settings.json / input_bindings.json を読み、新形式を書き、
// 元を *.migrated へ改名する。

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace dx12e::save
{

std::filesystem::path SettingsBinPath();   // UserDataDir()/settings.bin
std::filesystem::path InputBinPath();      // UserDataDir()/input.bin

// ---- 符号化（純関数）----
std::string EncodeSettings(const std::map<std::string, double>& values);
bool        DecodeSettings(std::string_view bytes, std::map<std::string, double>& out);

// root は { "<action>": [ {"key": int, "c": [r,g,b]}, ... ], ... }（input_bindings.json と同じ形）
std::string EncodeInputBindings(const nlohmann::json& root);
bool        DecodeInputBindings(std::string_view bytes, nlohmann::json& root);

// ---- ファイル（原子的に書く）----
bool WriteSettingsFile(const std::filesystem::path& p, const std::map<std::string, double>& values, std::string* err = nullptr);
bool ReadSettingsFile(const std::filesystem::path& p, std::map<std::string, double>& out);   // 無い / 壊れていれば false
bool WriteInputFile(const std::filesystem::path& p, const nlohmann::json& root, std::string* err = nullptr);
bool ReadInputFile(const std::filesystem::path& p, nlohmann::json& root);

// ---- 既定値の層（純関数。Application::PersistGet / PersistSet が使う）----
// get: プレイヤーの値 → 出荷時の既定値 → 呼び出し側の既定。
template <class Store, class Defaults>
double LayeredGet(const Store& mine, const Defaults& defaults, const std::string& key, double fallback)
{
    if (auto it = mine.find(key); it != mine.end()) return it->second;
    if (auto dt = defaults.find(key); dt != defaults.end()) return dt->second;
    return fallback;
}
// set: 既定値と同じ値はプレイヤーのファイルへ入れない（入っていれば消す）。違う値だけを持つ。
template <class Store, class Defaults>
void LayeredSet(Store& mine, const Defaults& defaults, const std::string& key, double v)
{
    if (auto dt = defaults.find(key); dt != defaults.end() && dt->second == v) mine.erase(key);
    else mine[key] = v;
}

// ---- 旧 JSON からの移行 ----
enum class MigrateResult
{
    NoLegacy,     // 旧ファイルが無い（何もしない）
    Migrated,     // 新形式を書き、旧ファイルを *.migrated へ改名した
    Failed,       // 旧ファイルが読めない / 書けない。out には読めた分が入ることがある。旧ファイルは触らない
};
// bin が既にあるなら移行しない（NoLegacy を返す）。
MigrateResult MigrateLegacySettings(const std::filesystem::path& legacyJson, const std::filesystem::path& bin,
                                    std::map<std::string, double>& out);
MigrateResult MigrateLegacyInput(const std::filesystem::path& legacyJson, const std::filesystem::path& bin,
                                 nlohmann::json& root);

} // namespace dx12e::save
