#pragma once

// オートセーブ退避スロット（assets/scenes/.autosave/）の中身を扱う純粋な部分。
//
// なぜ Application から切り出したか: ここは「消す/消さない」を間違えると
// ユーザーの未保存作業がそのまま消える場所なので、GPU もウィンドウも要らない形にして
// テストで固定したい（tests/autosave_test.cpp）。
//
// スロットの中身:
//   scene.json … 退避したシーン本体
//   scene.nav  … ナビメッシュのサイドカー（焼いてあるときだけ）
//   scene.parts/ … 分割保存のシーンのセルファイル（シーン設定で分割が ON のときだけ。docs/SCENE_FORMAT_DESIGN.md §4.3）
//   meta.json  … { originPath, engineVersion, savedAtUnix }

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include "core/SafeRemove.h"   // 再帰削除の最後の砦（ルート・ホームなどは消さない）
#include <fstream>
#include <string>
#include <vector>

namespace dx12e::autosave
{

// スロット内のファイル名（呼び出し側が末尾 '/' 付きのディレクトリを渡す）。
inline std::string ScenePath(const std::string& dir) { return dir + "scene.json"; }
inline std::string MetaPath (const std::string& dir) { return dir + "meta.json";  }
inline std::string NavPath  (const std::string& dir) { return dir + "scene.nav";  }
inline std::string PartsPath(const std::string& dir) { return dir + "scene.parts"; }

// meta.json の originPath。読めない/無い/壊れているときは空文字。
inline std::string OriginPath(const std::string& dir)
{
    std::error_code ec;
    const std::string metaP = MetaPath(dir);
    if (!std::filesystem::exists(metaP, ec)) return {};
    try
    {
        std::ifstream mf(metaP, std::ios::binary);
        if (!mf) return {};
        nlohmann::json meta;
        mf >> meta;
        return meta.value("originPath", std::string());
    }
    catch (...) { return {}; }   // 壊れた meta は「無い」と同じ扱い（黙って諦める）
}

// 2 つのパスが同じファイルを指すか（区切り文字・大文字小文字・相対の揺れを吸収）。
inline bool SamePath(const std::string& a, const std::string& b)
{
    if (a.empty() || b.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    return fs::weakly_canonical(fs::path(a), ec) == fs::weakly_canonical(fs::path(b), ec);
}

// 退避が scenePath のものなら消して true。別シーンの退避／退避なしなら false（触らない）。
//
// ★別シーンなら絶対に消さないこと。そこにしか無い未保存作業を消すことになる。
inline bool DiscardIfFor(const std::string& dir, const std::string& scenePath)
{
    if (scenePath.empty()) return false;
    if (!SamePath(OriginPath(dir), scenePath)) return false;

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove(ScenePath(dir), ec);
    fs::remove(MetaPath(dir),  ec);
    fs::remove(NavPath(dir),   ec);
    saferm::RemoveAll(PartsPath(dir), ec);   // 分割保存のセルファイル（このスロットの中だけ）
    return true;
}

// スロットに退避が入っているか（scene.json があるもの。meta だけ残った半端な状態は「入っていない」）。
inline bool HasSlot(const std::string& dir)
{
    std::error_code ec;
    return std::filesystem::exists(ScenePath(dir), ec);
}

// いまのシーン currentScene を書く前に、既存のスロットを世代へ退避する必要があるか。
// 既存のスロットがあり、その originPath が今のシーンと違う（または読めない）なら true。
// ＝別のシーンの未復旧の退避を、今のシーンの退避で黙って上書きしてしまうのを防ぐ。
inline bool NeedsRotate(const std::string& dir, const std::string& currentScene)
{
    if (!HasSlot(dir)) return false;
    const std::string origin = OriginPath(dir);
    if (origin.empty()) return true;               // 出どころ不明の退避も上書きしない
    return !SamePath(origin, currentScene);
}

// 世代フォルダ名: "<日時>_<シーン名>"（例 20261213-101530_main）。シーン名に使えない文字は '_' に置き換える。
inline std::string ArchiveName(const std::string& stamp, const std::string& originPath)
{
    std::string stem = originPath.empty() ? std::string("unknown")
                                          : std::filesystem::path(originPath).stem().string();
    if (stem.empty()) stem = "unknown";
    for (char& c : stem)
        if (static_cast<unsigned char>(c) < 0x20 || std::strchr("<>:\"/\\|?*", c) != nullptr) c = '_';
    return stamp + "_" + stem;
}

// 既存のスロットを dir/<日時>_<シーン名>/ へ移す（コピーではなく rename。同じドライブ内なので一瞬）。
// 成功したら世代フォルダのパス、失敗したら空文字（このとき元のスロットはそのまま＝呼び出し側は書かない）。
inline std::string RotateSlot(const std::string& dir, const std::string& stamp)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!HasSlot(dir)) return {};
    const std::string name = ArchiveName(stamp, OriginPath(dir));
    fs::path dst = fs::path(dir) / name;
    for (int n = 2; fs::exists(dst, ec) && n < 100; ++n)
        dst = fs::path(dir) / (name + "_" + std::to_string(n));
    fs::create_directories(dst, ec);
    if (ec) return {};

    const std::string files[] = { ScenePath(dir), MetaPath(dir), NavPath(dir), PartsPath(dir) };
    bool ok = true;
    for (const std::string& f : files)
    {
        if (!fs::exists(f, ec)) continue;
        fs::rename(f, dst / fs::path(f).filename(), ec);
        if (ec) { ok = false; break; }
    }
    if (!ok)
    {
        // 途中で失敗したら、動かせたものを元へ戻す（半端な世代と半端なスロットを残さない）。
        for (const std::string& f : files)
        {
            const fs::path moved = dst / fs::path(f).filename();
            if (fs::exists(moved, ec) && !fs::exists(f, ec)) fs::rename(moved, f, ec);
        }
        saferm::RemoveAll(dst, ec, fs::path(dir));
        return {};
    }
    return dst.string();
}

// 世代フォルダ（dir 直下のサブフォルダで scene.json を持つもの）を古い順に消して keep 個まで減らす。
inline void PruneArchives(const std::string& dir, size_t keep)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> arch;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
    {
        if (!it->is_directory(ec)) continue;
        if (it->path().filename() == "scene.parts") continue;   // 分割保存のセルファイルは世代ではない
        if (fs::exists(it->path() / "scene.json", ec)) arch.push_back(it->path());
    }
    if (arch.size() <= keep) return;
    std::sort(arch.begin(), arch.end());   // 名前が日時で始まるので、辞書順 = 古い順
    for (size_t i = 0; i + keep < arch.size(); ++i)
        saferm::RemoveAll(arch[i], ec, fs::path(dir));
}

// 2 つのファイルの中身が完全に同じか。サイズ違いは読まずに false。
// 片方でも開けなければ false（＝「同じとは言い切れない」側に倒す）。
inline bool SameBytes(const std::string& a, const std::string& b)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto sa = fs::file_size(a, ec); if (ec) return false;
    const auto sb = fs::file_size(b, ec); if (ec) return false;
    if (sa != sb) return false;

    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    constexpr size_t kChunk = 64 * 1024;
    std::vector<char> ba(kChunk), bb(kChunk);
    for (;;)
    {
        fa.read(ba.data(), static_cast<std::streamsize>(kChunk));
        fb.read(bb.data(), static_cast<std::streamsize>(kChunk));
        const auto na = fa.gcount(), nb = fb.gcount();
        if (na != nb) return false;
        if (na == 0) return true;
        if (std::memcmp(ba.data(), bb.data(), static_cast<size_t>(na)) != 0) return false;
    }
}

} // namespace dx12e::autosave
