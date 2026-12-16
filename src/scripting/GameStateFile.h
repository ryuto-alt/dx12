#pragma once

// game.state のセーブスロット（game.saveState / loadState / hasState / deleteState）のファイル入出力。
// Lua にも sol にも依存しない純ロジック（tests/game_state_test.cpp で単体テストする）。
//
// ファイルは JSON: {"version": 1, "slot": "<名前>", "state": <game.state の中身 (luajson 形式)>}
//   - 書き込みは「同じフォルダの一時ファイルへ書いてから置き換え」。途中で落ちても元のスロットは壊れない。
//   - 読み込みは壊れたファイル・知らない版・state 欠落を、理由つきの失敗として返す（例外は投げない）。

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace dx12e::gamestate
{

constexpr int kFileVersion = 1;

// スロット名: 英数字・'_'・'-' だけ、1〜64 文字（ファイル名にそのまま使うので、パス区切りや '.' は断る）。
inline bool IsValidSlotName(const std::string& s, std::string* why = nullptr)
{
    if (s.empty() || s.size() > 64)
    {
        if (why) *why = "スロット名は 1〜64 文字にしてください";
        return false;
    }
    for (const char ch : s)
    {
        const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || ch == '-';
        if (!ok)
        {
            if (why) *why = "スロット名に使えるのは英数字と _ - だけです: " + s;
            return false;
        }
    }
    return true;
}

inline std::filesystem::path SlotPath(const std::filesystem::path& dir, const std::string& slot)
{
    return dir / (slot + ".json");
}

// ファイルの中身（テキスト）を作る。
inline std::string MakeFileText(const std::string& slot, const nlohmann::json& state)
{
    nlohmann::json j;
    j["version"] = kFileVersion;
    j["slot"]    = slot;
    j["state"]   = state;
    return j.dump(2);
}

// テキストから state を取り出す。失敗は false と理由。
inline bool ParseFileText(const std::string& text, nlohmann::json& state, std::string& err)
{
    nlohmann::json j = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object())
    {
        err = "セーブファイルが壊れています（JSON として読めません）";
        return false;
    }
    if (!j.contains("version") || !j["version"].is_number_integer())
    {
        err = "セーブファイルに version がありません";
        return false;
    }
    const int ver = j["version"].get<int>();
    if (ver != kFileVersion)
    {
        err = "知らない版のセーブファイルです（version " + std::to_string(ver) + "。この版が読めるのは " + std::to_string(kFileVersion) + "）";
        return false;
    }
    if (!j.contains("state"))
    {
        err = "セーブファイルに state がありません";
        return false;
    }
    state = std::move(j["state"]);
    return true;
}

// 一時ファイルへ書いてから置き換える。
inline bool WriteAtomic(const std::filesystem::path& path, const std::string& text, std::string& err)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) { err = "フォルダを作れません: " + path.parent_path().string() + "（" + ec.message() + "）"; return false; }
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { err = "書き込めません: " + tmp.string(); return false; }
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        f.flush();
        if (!f) { err = "書き込みに失敗しました: " + tmp.string(); fs::remove(tmp, ec); return false; }
    }
    fs::rename(tmp, path, ec);   // Windows では既存ファイルを置き換える
    if (ec) { err = "置き換えに失敗しました: " + path.string() + "（" + ec.message() + "）"; fs::remove(tmp, ec); return false; }
    return true;
}

inline bool ReadAll(const std::filesystem::path& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

inline bool SaveSlot(const std::filesystem::path& dir, const std::string& slot, const nlohmann::json& state, std::string& err)
{
    if (!IsValidSlotName(slot, &err)) return false;
    return WriteAtomic(SlotPath(dir, slot), MakeFileText(slot, state), err);
}

inline bool LoadSlot(const std::filesystem::path& dir, const std::string& slot, nlohmann::json& state, std::string& err)
{
    if (!IsValidSlotName(slot, &err)) return false;
    std::string text;
    if (!ReadAll(SlotPath(dir, slot), text)) { err = "スロット \"" + slot + "\" がありません"; return false; }
    return ParseFileText(text, state, err);
}

inline bool HasSlot(const std::filesystem::path& dir, const std::string& slot)
{
    if (!IsValidSlotName(slot)) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(SlotPath(dir, slot), ec);
}

inline bool DeleteSlot(const std::filesystem::path& dir, const std::string& slot)
{
    if (!IsValidSlotName(slot)) return false;
    std::error_code ec;
    return std::filesystem::remove(SlotPath(dir, slot), ec) && !ec;
}

// 存在するスロット名（名前順）。壊れていても名前は出す。
inline std::vector<std::string> ListSlots(const std::filesystem::path& dir)
{
    std::vector<std::string> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return out;
    for (const auto& ent : std::filesystem::directory_iterator(dir, ec))
    {
        if (!ent.is_regular_file(ec)) continue;
        const auto& p = ent.path();
        if (p.extension() != ".json") continue;
        const std::string stem = p.stem().string();
        if (IsValidSlotName(stem)) out.push_back(stem);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace dx12e::gamestate
