#pragma once

// ===========================================================================
// 配布ゲーム（GameRuntime）の起動画面（W2-GR1）
// ---------------------------------------------------------------------------
// 配布ゲームは初回起動（ドライバのシェーダ変換が温まっていない）で 20 秒前後かかる。その間、空の窓を見せない。
// エディタと同じ起動画面の機構（専用スレッド・Graphite Gauge・実進捗）を、ゲーム向けに次のとおり変えて使う。
//   ・題名はゲームのタイトル（pak の __manifest__）。エンジンのワードマーク・キャッチコピー・「エディタ」の文言は出さない。
//   ・アクセント色（指針・トンボ）は、ゲームが任意で指定できる（pak の assets/splash.json の "accent"）。読みにくい色は既定に戻す。
//   ・起動音は鳴らさない（エディタの音も、設定ファイルの読み出しもしない）。エディタ専用の UI・履歴・前回の起動時間も出さない。
//   ・工程の名前の最後は「エディタ UI」ではなく「ゲーム」。進捗の重みは配布ゲームの実測（初回起動: レンダラーの PSO 群が支配的）。
//   ・完了要求（Finish）が来たら、演出のイントロは飛ばして最短でロック→退場へ進む（速い起動で演出を待たせない）。
//
// このヘッダは純ロジック（Win32 に依存しない）。テストは tests/splash_game_test.cpp。
// 窓を出す入口 ShowGameStartup は SplashScreen.cpp にある（SplashScreen.h は W2 で凍結のため、ここに宣言する）。
// ===========================================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "core/SplashProgress.h"

namespace dx12e::splash
{

struct GameSplashConfig
{
    std::string title;             // ゲームの題名（UTF-8）。空なら "..." ではなく既定の題名（kDefaultGameTitle）
    std::string version;           // 版（UTF-8。空なら表示しない）。エンジンの版ではなくゲームの版
    bool hasAccent = false;        // アクセント色を指定した（読みやすさの検査を通ったときだけ true）
    std::uint32_t accentRgb = 0;   // 0xRRGGBB
    // キーアート起動スプラッシュ（assets/splash.json の image / showAfterMs / minShowMs / progressBar）
    std::string image;             // assets からの相対パス（"splash/splash.png"）。空 = 画像なし（題名 + メーターの画面）
    int showAfterMs = 500;         // プロセス開始からこの時間までにゲームの準備ができたら、一度も出さない（0..5000）
    int minShowMs = 1000;          // 一度出したら最低この時間は見せる（0..5000）
    bool progressBar = true;       // 画像の下端に進み具合のバー
};

inline constexpr int kSplashTimingMaxMs = 5000;

inline constexpr const char* kDefaultGameTitle = "Game";

// ---------------------------------------------------------------- アクセント色

// "#RRGGBB" / "RRGGBB"（大文字小文字どちらでも）。失敗は false（rgb は触らない）。
inline bool ParseHexColor(std::string_view s, std::uint32_t& rgb)
{
    if (!s.empty() && s.front() == '#') s.remove_prefix(1);
    if (s.size() != 6) return false;
    std::uint32_t v = 0;
    for (char ch : s)
    {
        int d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else return false;
        v = (v << 4) | static_cast<std::uint32_t>(d);
    }
    rgb = v;
    return true;
}

// WCAG の相対輝度（sRGB → 線形）。
inline double RelativeLuminance(std::uint32_t rgb)
{
    auto lin = [](int c8) {
        const double c = c8 / 255.0;
        return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const int r = static_cast<int>((rgb >> 16) & 0xFF), g = static_cast<int>((rgb >> 8) & 0xFF), b = static_cast<int>(rgb & 0xFF);
    return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
}

// 起動画面の地（color.surface.bg0 = 0x131312）に対するコントラスト比。
inline constexpr std::uint32_t kGameSplashBg = 0x131312;
inline double ContrastAgainstBg(std::uint32_t rgb)
{
    const double a = RelativeLuminance(rgb), b = RelativeLuminance(kGameSplashBg);
    const double hi = std::max(a, b), lo = std::min(a, b);
    return (hi + 0.05) / (lo + 0.05);
}

// 暗い地の上で線・点として読める色か（3:1 以上。非テキストの UI 部品の基準）。
inline constexpr double kGameAccentMinContrast = 3.0;
inline bool AccentIsReadable(std::uint32_t rgb) { return ContrastAgainstBg(rgb) >= kGameAccentMinContrast; }

// ---------------------------------------------------------------- ゲームの設定（assets/splash.json）

// {"title": "...", "version": "...", "accent": "#RRGGBB"}。どのキーも任意。壊れた JSON・型違いは何も変えない。
// title / version は manifest の値を上書きする（空文字では上書きしない）。
// ヘッダオンリーのまま依存を増やさないよう、必要な形（フラットな文字列キー）だけを読む軽い走査にしている。
inline bool ExtractFlatJsonString(std::string_view json, std::string_view key, std::string& out)
{
    const std::string needle = "\"" + std::string(key) + "\"";
    size_t p = json.find(needle);
    if (p == std::string_view::npos) return false;
    p += needle.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size() || json[p] != '"') return false;
    ++p;
    std::string v;
    while (p < json.size() && json[p] != '"')
    {
        if (json[p] == '\\' && p + 1 < json.size())
        {
            const char n = json[p + 1];
            if (n == '"' || n == '\\' || n == '/') { v += n; p += 2; continue; }
            if (n == 'n') { v += ' '; p += 2; continue; }
            return false;   // \uXXXX などは扱わない（UTF-8 のまま書いてもらう）
        }
        v += json[p++];
    }
    if (p >= json.size()) return false;   // 閉じていない
    out = std::move(v);
    return true;
}

// フラットな JSON の数値（"key": 123 / 12.5 / -3）。数値でなければ（文字列・真偽値など）false。
inline bool ExtractFlatJsonNumber(std::string_view json, std::string_view key, double& out)
{
    const std::string needle = "\"" + std::string(key) + "\"";
    size_t p = json.find(needle);
    if (p == std::string_view::npos) return false;
    p += needle.size();
    auto ws = [&] { while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p; };
    ws();
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    ws();
    const size_t b = p;
    if (p < json.size() && (json[p] == '-' || json[p] == '+')) ++p;
    const size_t digitsStart = p;
    while (p < json.size() && ((json[p] >= '0' && json[p] <= '9') || json[p] == '.' || json[p] == 'e' || json[p] == 'E' || json[p] == '-' || json[p] == '+')) ++p;
    if (p == digitsStart) return false;
    const size_t numEnd = p;
    ws();
    if (p < json.size() && json[p] != ',' && json[p] != '}') return false;   // 数値の直後は区切りだけ
    const std::string tok(json.substr(b, numEnd - b));
    char* end = nullptr;
    const double v = std::strtod(tok.c_str(), &end);
    if (end == tok.c_str() || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

// フラットな JSON の真偽値（true / false）。それ以外は false。
inline bool ExtractFlatJsonBool(std::string_view json, std::string_view key, bool& out)
{
    const std::string needle = "\"" + std::string(key) + "\"";
    size_t p = json.find(needle);
    if (p == std::string_view::npos) return false;
    p += needle.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size() || json[p] != ':') return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    auto word = [&](std::string_view w) {
        if (json.substr(p, w.size()) != w) return false;
        size_t q = p + w.size();
        while (q < json.size() && (json[q] == ' ' || json[q] == '\t' || json[q] == '\r' || json[q] == '\n')) ++q;
        return q >= json.size() || json[q] == ',' || json[q] == '}';
    };
    if (word("true")) { out = true; return true; }
    if (word("false")) { out = false; return true; }
    return false;
}

// 時間（ms）の丸め: 0..5000。範囲外は端へ。
inline int ClampSplashTimingMs(double v)
{
    if (v < 0.0) return 0;
    if (v > kSplashTimingMaxMs) return kSplashTimingMaxMs;
    return static_cast<int>(std::lround(v));
}

// image のパスとして受け付けるか（assets からの相対。絶対パス・".."・バックスラッシュ・空は不可）
inline bool IsSafeSplashImagePath(std::string_view p)
{
    if (p.empty() || p.size() > 260) return false;
    if (p.front() == '/' || p.find('\\') != std::string_view::npos || p.find(':') != std::string_view::npos) return false;
    size_t start = 0;
    while (start <= p.size())
    {
        size_t e = p.find('/', start);
        if (e == std::string_view::npos) e = p.size();
        const std::string_view seg = p.substr(start, e - start);
        if (seg.empty() || seg == "..") return false;
        start = e + 1;
    }
    // 拡張子は png / jpg / jpeg だけ
    auto lower = [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); };
    const size_t dot = p.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string ext;
    for (size_t i = dot + 1; i < p.size(); ++i) ext += lower(p[i]);
    return ext == "png" || ext == "jpg" || ext == "jpeg";
}

inline void ApplyGameSplashJson(std::string_view json, GameSplashConfig& cfg)
{
    std::string v;
    if (ExtractFlatJsonString(json, "image", v) && IsSafeSplashImagePath(v)) cfg.image = v;
    double num = 0.0;
    if (ExtractFlatJsonNumber(json, "showAfterMs", num)) cfg.showAfterMs = ClampSplashTimingMs(num);
    if (ExtractFlatJsonNumber(json, "minShowMs", num)) cfg.minShowMs = ClampSplashTimingMs(num);
    bool flag = true;
    if (ExtractFlatJsonBool(json, "progressBar", flag)) cfg.progressBar = flag;
    if (ExtractFlatJsonString(json, "title", v) && !v.empty()) cfg.title = v;
    if (ExtractFlatJsonString(json, "version", v) && !v.empty()) cfg.version = v;
    std::uint32_t rgb = 0;
    if (ExtractFlatJsonString(json, "accent", v) && ParseHexColor(v, rgb) && AccentIsReadable(rgb))
    {
        cfg.hasAccent = true;
        cfg.accentRgb = rgb;
    }
}

// 題名の最終決定（空なら既定。長すぎる題名は 80 バイトで切る。UTF-8 の途中では切らない）
inline std::string NormalizeGameTitle(std::string t)
{
    while (!t.empty() && (t.back() == ' ' || t.back() == '\r' || t.back() == '\n' || t.back() == '\t')) t.pop_back();
    if (t.empty()) return kDefaultGameTitle;
    if (t.size() > 80)
    {
        size_t n = 80;
        while (n > 0 && (static_cast<unsigned char>(t[n]) & 0xC0) == 0x80) --n;   // 継続バイトの手前まで戻る
        t.resize(n);
    }
    return t;
}

// ---------------------------------------------------------------- 工程

// 配布ゲームの進捗の重み（合計 1.0）。配布ゲームが実際に通る段階だけ。
//   実測（初回起動 約 21 秒。ドライバのシェーダ変換が温まっていない状態のログ）: メイン PSO ≈ 8.1 秒 / RT 系 ≈ 5 秒 /
//   追加 PSO ≈ 2.5 秒 / ポスト ≈ 1.3 秒 / SSAO・TAA・SSGI ≈ 1.2 秒 / クラスタ・フォグ・デカール ≈ 1 秒。
//   メイン PSO は Scripts 段階の中（SetStage(Scripts) から SetStage(ShadowMap) の間）、RT 以降は Renderer 段階の中で作られるので、重みは 2 段階へ寄せる。2 回目以降（約 1.2 秒）は重みの比のまま速く進む。
inline std::vector<StageWeight> GameStartupPlan()
{
    return {
        { Stage::Window,    0.01, 0.2 },
        { Stage::Graphics,  0.04, 0.6 },
        { Stage::Audio,     0.01, 0.2 },
        { Stage::Physics,   0.01, 0.2 },
        { Stage::Shaders,   0.04, 0.6 },
        { Stage::Assets,    0.04, 0.6 },
        { Stage::Scripts,   0.39, 4.0 },    // スクリプト + メイン PSO（SetStage(Scripts) から ShadowMap までに PSO 群を作る。初回は約 8 秒）
        { Stage::ShadowMap, 0.04, 0.6 },
        { Stage::EditorUi,  0.02, 0.4 },    // ゲームでは UI の準備（段階名は共通）
        { Stage::Renderer,  0.34, 3.0 },    // RT・ポスト・SSAO/TAA/SSGI・クラスタ・フォグ・デカール
        { Stage::EnvMap,    0.03, 0.5 },
        { Stage::Finalize,  0.03, 0.4 },
    };
}

// 段階の文言（ゲーム向け。「エディタ」を出さない）。空文字 = 共通の文言を使う
inline const char* GameStageLabelUtf8(Stage s)
{
    switch (s)
    {
    case Stage::Scripts: return "シェーダーとスクリプトを準備中...";
    case Stage::EditorUi: return "画面の部品を準備中...";
    case Stage::Renderer: return "描画の準備中...";
    default: return "";
    }
}

inline const wchar_t* GameStepName(int i)
{
    static const wchar_t* const kGame[5] = { L"コア", L"デバイス", L"シェーダー", L"アセット", L"ゲーム" };
    return (i < 0 || i >= 5) ? L"" : kGame[i];
}

// ---------------------------------------------------------------- 入口（SplashScreen.cpp）

// 配布ゲームの起動画面を出す。窓の生成までで戻る（描画の初期化は専用スレッド。メインスレッドを待たせない）。
// ShowCommon と同様、抑止（SetSuppressed）・表示中の再呼び出しは何もしない。音は鳴らさない。
void ShowGameStartup(const GameSplashConfig& cfg);

// 起動画面の 1 枚目を載せた時刻（プロセスの生成からの ms）。まだなら負。「<0.5 秒で出る」の計測（--splash-game-selftest）に使う。
double GameSplashFirstFrameProcessMs();

// 起動画面が Tips（エディタの操作案内）を 1 度でも出したか。配布ゲームでは false でなければならない（縮退の classic カードも含む）。
bool GameSplashTipShown();

// 検証用: 窓を人の画面に出さないモード（SplashScreen::SetTestNoShow）か。メイン窓の表示もこのとき抑える（実ブート経路の自動検査用）。
bool GameSplashTestNoShow();

// プロセスの生成からの経過 ms（実ブートの「最初のゲームフレームまで」の計測用。取れなければ負）。
double GameSplashProcessAgeMs();

// ShowGameStartup が呼ばれた時刻（プロセスの生成からの ms）。呼ばれていなければ負。
double GameSplashShowCalledProcessMs();

// この表示で起動音を鳴らす設定になっているか（配布ゲームは常に false。検査用）。
bool GameSplashSoundRequested();

} // namespace dx12e::splash
