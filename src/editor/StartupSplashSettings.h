#pragma once

// ビルド設定窓の「起動スプラッシュ」欄が読み書く assets/splash.json の入出力（ヘッダオンリー。tests/startup_splash_settings_test.cpp が検査）。
//   ・読むのは image / showAfterMs / minShowMs / progressBar（解析は core/SplashGame.h の ApplyGameSplashJson と同じ規則）。
//   ・書くときは既存のキー（title / version / accent など）を保つ。AtomicFile で書く。
//   ・splash.json が JSON として読めないときは上書きしない（readOnly）。ユーザーの手書きを壊さない。

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "core/AtomicFileJson.h"
#include "core/SplashGame.h"

namespace dx12e::splash
{

struct StartupSplashSettings
{
    std::string image;                  // assets からの相対パス。空 = 画像なし
    int showAfterMs = 500;
    int minShowMs = 1000;
    bool progressBar = true;
    bool readOnly = false;              // splash.json があるが JSON として読めない（保存しない）
    bool operator==(const StartupSplashSettings& o) const
    {
        return image == o.image && showAfterMs == o.showAfterMs && minShowMs == o.minShowMs && progressBar == o.progressBar;
    }
    bool operator!=(const StartupSplashSettings& o) const { return !(*this == o); }
};

inline std::filesystem::path StartupSplashJsonPath(const std::filesystem::path& assetsDir) { return assetsDir / "splash.json"; }

inline StartupSplashSettings LoadStartupSplashSettings(const std::filesystem::path& assetsDir)
{
    StartupSplashSettings s;
    std::error_code ec;
    const auto p = StartupSplashJsonPath(assetsDir);
    if (!std::filesystem::is_regular_file(p, ec)) return s;
    std::ifstream f(p, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!nlohmann::json::accept(text)) { s.readOnly = true; return s; }
    const nlohmann::json j = nlohmann::json::parse(text);
    if (!j.is_object()) { s.readOnly = true; return s; }
    GameSplashConfig cfg;
    ApplyGameSplashJson(text, cfg);
    s.image = cfg.image;
    s.showAfterMs = cfg.showAfterMs;
    s.minShowMs = cfg.minShowMs;
    s.progressBar = cfg.progressBar;
    return s;
}

inline atomicfile::Result SaveStartupSplashSettings(const std::filesystem::path& assetsDir, const StartupSplashSettings& s)
{
    nlohmann::json j = nlohmann::json::object();
    std::error_code ec;
    const auto p = StartupSplashJsonPath(assetsDir);
    if (std::filesystem::is_regular_file(p, ec))
    {
        std::ifstream f(p, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!nlohmann::json::accept(text))
        {
            atomicfile::Result r;
            r.error = "splash.json を JSON として読めないため、上書きしませんでした";
            return r;
        }
        j = nlohmann::json::parse(text);
        if (!j.is_object())
        {
            atomicfile::Result r;
            r.error = "splash.json のルートがオブジェクトではないため、上書きしませんでした";
            return r;
        }
    }
    if (s.image.empty()) j.erase("image");
    else j["image"] = s.image;
    j["showAfterMs"] = ClampSplashTimingMs(s.showAfterMs);
    j["minShowMs"] = ClampSplashTimingMs(s.minShowMs);
    j["progressBar"] = s.progressBar;
    std::filesystem::create_directories(assetsDir, ec);
    return atomicfile::WriteJson(p, j, 2);
}

} // namespace dx12e::splash
