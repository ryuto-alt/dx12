#pragma once

// ランチャーと更新内容の画面の Graphite Gauge 化（W2-A11 / GG §6.2）の純ロジック。ヘッダオンリー・ImGui 非依存（tests/launcher_graphite_test.cpp が検査する）。
//   ・図番 UN-x.y.z（カードの表題欄・「…で作成」）… 版の文字列から作る。読めない版は空（欄ごと出さない）
//   ・画素版マーク 16px の矩形（LauncherScreen::LogoRectScreen の値）
//   ・更新内容のカードの入場（popupIn・ずらし）。時間は motion トークン（UiMotionTokens.gen.h）だけから引く
//   ・ニュースの未読（最新版を見たら既読）
//   ・サムネイルを書く条件（BUG-34。空の新規シーンの絵で上書きしない）
//   ・選択タイルのトンボの腕（腕 9px。予算 06）
//   ・ダウンロードの数値だけの文言

#include "editor/UiMotionTokens.gen.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace dx12e::launchergg
{

// ---------------------------------------------------------------- 図番
// "3.0.1" / "v3.0.1" / "3.0.0-pre" → {3,0,1} / {3,0,1} / {3,0,0}。先頭の数字 3 つ組だけを読む（後ろの接尾辞は図番に入れない）。
inline bool ParseVersion3(const std::string& v, int out[3])
{
    size_t i = 0;
    if (i < v.size() && (v[i] == 'v' || v[i] == 'V')) ++i;
    for (int k = 0; k < 3; ++k)
    {
        if (i >= v.size() || v[i] < '0' || v[i] > '9') return false;
        long n = 0;
        size_t digits = 0;
        while (i < v.size() && v[i] >= '0' && v[i] <= '9')
        {
            n = n * 10 + (v[i] - '0');
            if (++digits > 6) return false;
            ++i;
        }
        out[k] = static_cast<int>(n);
        if (k < 2)
        {
            if (i >= v.size() || v[i] != '.') return false;
            ++i;
        }
    }
    return true;
}

// 図番 "UN-x.y.z"。読めない版・空は空文字（呼び出し側は欄ごと出さない）。
inline std::string FigNo(const std::string& version)
{
    int p[3];
    if (!ParseVersion3(version, p)) return std::string();
    char buf[48];
    std::snprintf(buf, sizeof(buf), "UN-%d.%d.%d", p[0], p[1], p[2]);
    return buf;
}

// 「UN-0.1.0 で作成」。版が読めなければ空（欄ごと出さない。BUG-34）。
inline std::string CreatedWith(const std::string& version)
{
    const std::string f = FigNo(version);
    return f.empty() ? std::string() : f + " で作成";
}

// ---------------------------------------------------------------- 画素版マーク（BA-7 の目標）
inline constexpr float kLogoLogicalPx = 16.0f;   // 画素版マークの一辺（論理 px。EditorChrome::LogoRectScreen と同じ）
inline constexpr float kLogoLeftLogical = 16.0f; // ナビの左端から
inline constexpr float kLogoTopLogical = 12.0f;  // ランチャーの上端から（上端の帯 40px の中で縦中央）

struct RectF
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float w() const { return x1 - x0; }
    float h() const { return y1 - y0; }
};

// origin = ランチャーの窓の左上（メインビューポートの Pos、物理 px）、dpi = 表示倍率。物理 px の矩形を返す。
inline RectF LogoRect(float originX, float originY, float dpi)
{
    RectF r;
    r.x0 = originX + kLogoLeftLogical * dpi;
    r.y0 = originY + kLogoTopLogical * dpi;
    r.x1 = r.x0 + kLogoLogicalPx * dpi;
    r.y1 = r.y0 + kLogoLogicalPx * dpi;
    return r;
}

// ---------------------------------------------------------------- 更新内容のカードの入場
// カードの入場は popupIn（器ごとのフェード＋2px）。カード i は i 段ずらして始める。
// ずらしの間隔は GG のトークンに無い。数値を C++ に書かず、いちばん近い既存のトークン（popupIn の時間）を暫定で使う
// （GG final の改訂を依頼済み: tokens.motion に stagger を足す。足されたらここだけを差し替える）。
inline constexpr float StaggerStepMs() { return ui::motion_tokens::kPopupIn.ms; }
inline constexpr float CardEnterMs() { return ui::motion_tokens::kPopupIn.ms; }
inline constexpr float CardRisePxLogical() { return 2.0f; }   // popupIn の「＋2px」（トークンの注記 M06）

// カード index が入り始める時刻（入場の時計の ms）。Reduce Motion は全部 0（即時）。
inline float CardStartMs(int index, bool reduceMotion)
{
    return reduceMotion ? 0.0f : static_cast<float>(index) * StaggerStepMs();
}
// カード index の入場の進み 0..1（曲線をかける前。呼び出し側が ui::anim::Ease(Standard, t) を通す）。Reduce Motion は常に 1。
inline float CardEnterT(int index, float clockMs, bool reduceMotion)
{
    if (reduceMotion) return 1.0f;
    const float t = (clockMs - CardStartMs(index, false)) / CardEnterMs();
    return std::clamp(t, 0.0f, 1.0f);
}

// ---------------------------------------------------------------- ニュースの未読
// 最新版を見ていなければ未読。最後に見た版が空（初回）も未読。
inline bool NewsUnread(const std::string& lastSeenVersion, const std::string& latestVersion)
{
    if (latestVersion.empty()) return false;
    return lastSeenVersion != latestVersion;
}
inline const char* UnreadLabel() { return "● 未読"; }

// ---------------------------------------------------------------- サムネイル（BUG-34）
// 空の新規シーンの絵でカードのサムネイルを上書きしない。
//   entityCount = シーンのエンティティ数、untouchedTemplate = 新規シーンのテンプレートのまま（保存もしていない・編集の履歴も無い）。
// 書く条件: エンティティが 1 個以上あり、テンプレートのままではないこと。
inline bool ShouldWriteThumbnail(size_t entityCount, bool untouchedTemplate)
{
    return entityCount > 0 && !untouchedTemplate;
}

// ---------------------------------------------------------------- 選択タイルのトンボ（予算 06）
// タイル矩形の四隅に 1 本ずつの L 字（腕 arm）。矩形の外へ outset 出す。各隅は横の腕と縦の腕の 2 つの帯（太さ thick）。
struct TrimBar { float x0, y0, x1, y1; };
struct TrimCorner { TrimBar h, v; };
inline void MakeTileTrim(float x0, float y0, float x1, float y1, float arm, float outset, float thick, TrimCorner out[4])
{
    const float ax0 = x0 - outset, ay0 = y0 - outset, ax1 = x1 + outset, ay1 = y1 + outset;
    // 左上
    out[0].h = { ax0, ay0, ax0 + arm, ay0 + thick };
    out[0].v = { ax0, ay0, ax0 + thick, ay0 + arm };
    // 右上
    out[1].h = { ax1 - arm, ay0, ax1, ay0 + thick };
    out[1].v = { ax1 - thick, ay0, ax1, ay0 + arm };
    // 右下
    out[2].h = { ax1 - arm, ay1 - thick, ax1, ay1 };
    out[2].v = { ax1 - thick, ay1 - arm, ax1, ay1 };
    // 左下
    out[3].h = { ax0, ay1 - thick, ax0 + arm, ay1 };
    out[3].v = { ax0, ay1 - arm, ax0 + thick, ay1 };
}

// ---------------------------------------------------------------- ダウンロードの数値
// 「1.31 / 2.10 GB · 残り 約 2 分」。総量が分からないとき（total <= 0）は「1.31 GB」。残りは etaSec < 0 で省く。
inline std::string FormatDownload(double doneBytes, double totalBytes, double etaSec)
{
    constexpr double kGB = 1024.0 * 1024.0 * 1024.0, kMB = 1024.0 * 1024.0;
    const bool gb = (totalBytes > 0 ? totalBytes : doneBytes) >= kGB;
    const double unit = gb ? kGB : kMB;
    const char* un = gb ? "GB" : "MB";
    char buf[96];
    if (totalBytes > 0) std::snprintf(buf, sizeof(buf), "%.2f / %.2f %s", doneBytes / unit, totalBytes / unit, un);
    else                std::snprintf(buf, sizeof(buf), "%.2f %s", doneBytes / unit, un);
    std::string s = buf;
    if (etaSec >= 0.0)
    {
        char e[48];
        if (etaSec < 60.0) std::snprintf(e, sizeof(e), " · 残り 1 分未満");
        else               std::snprintf(e, sizeof(e), " · 残り 約 %d 分", static_cast<int>(std::ceil(etaSec / 60.0)));
        s += e;
    }
    return s;
}

} // namespace dx12e::launchergg
