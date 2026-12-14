#pragma once
// ===========================================================================
// LoadingConfig — ロード画面の設定（assets/loading.json）と、純ロジック（設計書 §5.2）。
//   このヘッダは標準ライブラリだけに依存する（Win32 / D2D / JSON ライブラリに触れない）。tests/loading_overlay_test.cpp が直接通す。
//   ・LoadingConfig      … 正本（loading.json）。style = gauge（既定）/ keyart / minimal / custom。
//   ・ParseLoadingJson   … JSON 文字列 → 設定 + 検証（errors は致命、warnings は丸めた・無視した項目）。
//                           JSON の実体は LoadingConfig.cpp の 1 か所だけが触る（DataDoc / UNOB へ移すときはここだけ差し替える）。
//   ・ReadLoadingConfig  … assets/loading.json を vfs 経由で読む入口（1 関数）。無ければ既定（gauge）。
//   ・LoadOptions        … scene.load(path, {loading=, image=, transition=, tips=}) / Trigger FadeToScene の上書き。
//   ・ProgressEaser      … 単調な進捗へイージングをかける（表示用）。
//   ・EvalKeyframes      … custom のキーフレーム（位置・拡大・不透明度・回転 + イージング）。
//   ・ShowGate           … 150ms 未満で終わるロードは重ね窓を出さない / 最短表示時間。
//   ・FrameIntervalStats … 描画スレッドのフレーム間隔の統計（A1: p99 ≤ 20ms、最大 ≤ 50ms）。
// ===========================================================================
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e::loading
{

// ---------------------------------------------------------------- イージング

enum class Ease : uint8_t { Linear, InQuad, OutQuad, InOutQuad, InCubic, OutCubic, InOutCubic, OutBack };

inline float EaseValue(Ease e, float t)
{
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    switch (e)
    {
    case Ease::Linear:     return t;
    case Ease::InQuad:     return t * t;
    case Ease::OutQuad:    return 1.0f - (1.0f - t) * (1.0f - t);
    case Ease::InOutQuad:  return t < 0.5f ? 2.0f * t * t : 1.0f - 2.0f * (1.0f - t) * (1.0f - t);
    case Ease::InCubic:    return t * t * t;
    case Ease::OutCubic:   { const float u = 1.0f - t; return 1.0f - u * u * u; }
    case Ease::InOutCubic: { if (t < 0.5f) return 4.0f * t * t * t; const float u = -2.0f * t + 2.0f; return 1.0f - u * u * u * 0.5f; }
    case Ease::OutBack:    { const float c1 = 1.70158f, c3 = c1 + 1.0f; const float u = t - 1.0f; return 1.0f + c3 * u * u * u + c1 * u * u; }
    }
    return t;
}

inline const char* EaseName(Ease e)
{
    static const char* const k[] = {"linear", "inQuad", "outQuad", "inOutQuad", "inCubic", "outCubic", "inOutCubic", "outBack"};
    return k[static_cast<size_t>(e)];
}
inline std::optional<Ease> EaseFromName(std::string_view s)
{
    for (size_t i = 0; i < 8; ++i)
        if (s == EaseName(static_cast<Ease>(i))) return static_cast<Ease>(i);
    return std::nullopt;
}

// ---------------------------------------------------------------- 設定

enum class LoadingStyle : uint8_t { Gauge, KeyArt, Minimal, Custom };

inline const char* StyleName(LoadingStyle s)
{
    switch (s)
    {
    case LoadingStyle::Gauge:   return "gauge";
    case LoadingStyle::KeyArt:  return "keyart";
    case LoadingStyle::Minimal: return "minimal";
    case LoadingStyle::Custom:  return "custom";
    }
    return "gauge";
}
inline std::optional<LoadingStyle> StyleFromName(std::string_view s)
{
    if (s == "gauge") return LoadingStyle::Gauge;
    if (s == "keyart") return LoadingStyle::KeyArt;
    if (s == "minimal") return LoadingStyle::Minimal;
    if (s == "custom") return LoadingStyle::Custom;
    return std::nullopt;
}

// 画面遷移（SceneTransition の 28 種類。値は renderer/SceneTransition.h の TransitionType と同じ番号）。-1 = プロジェクトの既定
inline constexpr int kTransitionKindCount = 28;
const char* TransitionKindName(int kind);                 // 範囲外は ""
std::optional<int> TransitionKindFromName(std::string_view s);   // 大文字小文字を区別しない

// custom の 1 キー（t は ms。オーバーレイを出してからの経過）。値は次のキーまでイージングで補間する。
struct Keyframe
{
    float tMs = 0.0f;
    float x = 0.5f, y = 0.5f;        // 画面に対する中心位置 0..1
    float scale = 1.0f;
    float opacity = 1.0f;
    float rotationDeg = 0.0f;
    Ease  ease = Ease::Linear;       // このキーから次のキーへ向かうときのイージング
    bool operator==(const Keyframe&) const = default;
};

struct KeyframeValue
{
    float x = 0.5f, y = 0.5f, scale = 1.0f, opacity = 1.0f, rotationDeg = 0.0f;
};

// custom の要素 1 つ（画像 / 文字 / ゲージバー）
struct CustomElement
{
    enum class Kind : uint8_t { Image, Text, Gauge };
    Kind kind = Kind::Image;
    std::string image;               // Image: assets 相対パス
    std::string text;                // Text: 文言（{percent} は進捗 % に置き換わる）
    float width = 0.2f, height = 0.2f;   // 画面に対する比率（Text では height が文字の高さ比）
    uint32_t colorRgb = 0xFFFFFF;    // Text / Gauge の色
    bool loop = false;               // 最後のキーまで行ったら先頭へ戻る
    std::vector<Keyframe> keys;      // 空なら静止（x=y=0.5）
    bool operator==(const CustomElement&) const = default;
};

struct LoadingConfig
{
    LoadingStyle style = LoadingStyle::Gauge;
    std::vector<std::string> images;      // 背景画像（assets 相対）。複数ならロードごとにランダム。keyart の既定は splash.json の image
    bool hasAccent = false;
    uint32_t accentRgb = 0xF0C23B;        // 0xRRGGBB
    std::string caption;                  // 図番風の文言（gauge）/ 下部の文言（keyart）。空なら段の名前
    std::vector<std::string> tips;        // ヒントの文章（一定間隔で切り替える）
    float tipIntervalSec = 4.0f;
    int closeTransition = -1;             // 閉じる遷移（-1 = 既定）
    int openTransition = -1;
    int closeMs = 0;                      // 0 = 既定（プロジェクトの設定の長さ）
    int openMs = 0;
    int minShowMs = 0;                    // 出したら最低この時間は見せる（0..10000）
    int skipBelowMs = 150;                // これより短く終わるロードでは重ね窓を出さない（0..2000）
    std::vector<CustomElement> elements;  // custom のとき
    uint32_t backgroundRgb = 0x000000;    // minimal / custom の地色

    bool operator==(const LoadingConfig&) const = default;
};

struct ParseResult
{
    LoadingConfig config;
    std::vector<std::string> errors;     // 致命（この設定は使わない）
    std::vector<std::string> warnings;   // 丸めた・無視した
    bool Ok() const { return errors.empty(); }
};

// JSON → 設定。空文字列は「既定（gauge）」で Ok。形が壊れていれば errors。
ParseResult ParseLoadingJson(std::string_view jsonText);
// 設定 → JSON（整形つき・キー順固定）。ParseLoadingJson で読み戻すと同じ値になる。
std::string SerializeLoadingJson(const LoadingConfig& cfg);
// 範囲・参照の検証（Parse が使う。エディタ・MCP の loading_screen_set も使う）。値を丸めたら true。
bool ClampAndValidate(LoadingConfig& cfg, std::vector<std::string>& warnings, std::vector<std::string>& errors);

// keyart で images が空のとき、assets/splash.json の "image" を既定の絵として入れる（入れたら true）。ReadLoadingConfig と、
// シーンごとの上書きで keyart になったとき（LoadingOverlay::OnBeginLoading）が呼ぶ。
bool FillDefaultKeyArtImage(LoadingConfig& cfg);

// assets/loading.json を読む（1 関数。DataDoc へ移すときはここだけ差し替える）。ファイルが無い = 既定で true。
// 読めたが壊れている = false（err に理由。cfg は既定のまま）。
bool ReadLoadingConfig(LoadingConfig& cfg, std::string& err, std::vector<std::string>* warnings = nullptr);

// ---------------------------------------------------------------- シーンごとの上書き（Lua / Trigger）

// ScriptEngine が Lua のテーブルを渡すための中立の入れ物（Lua に依存しない）。
struct OptionValue
{
    bool isList = false;
    bool isNumber = false;
    double number = 0.0;
    std::string str;
    std::vector<std::string> list;
};
using OptionMap = std::map<std::string, OptionValue>;

struct LoadOptions
{
    std::optional<LoadingStyle> style;       // loading = "keyart"
    std::optional<std::string>  image;       // image = "ui/chapter2.png"（背景 1 枚）
    std::optional<int>          closeTransition;   // transition = 3 または "Wipe"
    std::optional<int>          openTransition;    // openTransition = ...
    std::optional<std::vector<std::string>> tips;
    std::optional<std::string>  caption;
    std::optional<int>          minShowMs;
    bool empty() const { return !style && !image && !closeTransition && !openTransition && !tips && !caption && !minShowMs; }
};
// キー: loading / image / transition / openTransition / tips / caption / minShow。未知のキーと不正な値は warnings に積んで無視する。
LoadOptions ParseLoadOptions(const OptionMap& in, std::vector<std::string>* warnings = nullptr);
LoadingConfig ApplyLoadOptions(const LoadingConfig& base, const LoadOptions& opt);

// ---------------------------------------------------------------- 純ロジック

// 表示する進捗。入力は 0..1 の単調な値（SceneLoadPipeline の Overall()）。出力は目標へ指数的に近づく単調増加値（戻らない）。
//   tauMs: 追従の時定数。finish() の後は残りを finishMs で 1.0 へ寄せる。
class ProgressEaser
{
public:
    explicit ProgressEaser(float tauMs = 120.0f) : m_tau(tauMs) {}
    void Reset() { m_shown = 0.0f; m_target = 0.0f; m_lastMs = -1.0; m_finishing = false; }
    void SetTarget(float t01) { t01 = std::clamp(t01, 0.0f, 1.0f); if (t01 > m_target) m_target = t01; }
    void Finish() { m_finishing = true; m_target = 1.0f; }
    // nowMs: 単調な時計（ms）。戻り値は 0..1
    float Update(double nowMs)
    {
        if (m_lastMs < 0.0) { m_lastMs = nowMs; return m_shown; }
        const float dt = static_cast<float>(std::max(0.0, nowMs - m_lastMs));
        m_lastMs = nowMs;
        const float tau = m_finishing ? m_tau * 0.5f : m_tau;
        const float k = 1.0f - std::exp(-dt / std::max(1.0f, tau));
        float next = m_shown + (m_target - m_shown) * k;
        if (m_target - next < 0.0005f) next = m_target;
        if (next > m_shown) m_shown = next;
        return m_shown;
    }
    float Shown() const { return m_shown; }

private:
    float  m_tau;
    float  m_shown = 0.0f, m_target = 0.0f;
    double m_lastMs = -1.0;
    bool   m_finishing = false;
};

// custom のキーフレームを時刻 tMs で評価する。キーが 0 個 = 静止（x=y=0.5, scale=1, opacity=1）。1 個 = そのキーの値。
inline KeyframeValue EvalKeyframes(const std::vector<Keyframe>& keys, float tMs, bool loop)
{
    KeyframeValue out;
    if (keys.empty()) return out;
    auto val = [](const Keyframe& k) { return KeyframeValue{k.x, k.y, k.scale, k.opacity, k.rotationDeg}; };
    if (keys.size() == 1) return val(keys.front());
    const float last = keys.back().tMs;
    if (loop && last > 0.0f)
    {
        tMs = std::fmod(tMs, last);
        if (tMs < 0.0f) tMs += last;
    }
    if (tMs <= keys.front().tMs) return val(keys.front());
    if (tMs >= last) return val(keys.back());
    size_t i = 0;
    while (i + 1 < keys.size() && keys[i + 1].tMs <= tMs) ++i;
    const Keyframe& a = keys[i];
    const Keyframe& b = keys[i + 1];
    const float span = b.tMs - a.tMs;
    const float u = span > 0.0f ? EaseValue(a.ease, (tMs - a.tMs) / span) : 1.0f;
    auto lerp = [u](float p, float q) { return p + (q - p) * u; };
    return KeyframeValue{lerp(a.x, b.x), lerp(a.y, b.y), lerp(a.scale, b.scale), lerp(a.opacity, b.opacity), lerp(a.rotationDeg, b.rotationDeg)};
}

// 重ね窓を出すかどうか（§5.1: 150ms 未満で終わるロードでは出さない / 最短表示時間）。
//   Begin から skipBelowMs 経っても End が来なければ Show。End が先に来たら一度も出さない。
//   出したあと、最短表示時間（minShowMs）が過ぎるまで Dismiss を返さない。
class ShowGate
{
public:
    enum class Action : uint8_t { Wait, Show, Dismiss, None };
    void Begin(double nowMs, int skipBelowMs, int minShowMs)
    {
        m_beginMs = nowMs; m_skip = skipBelowMs; m_min = minShowMs;
        m_shown = false; m_ended = false; m_shownMs = 0.0; m_active = true;
    }
    void End(double nowMs) { m_ended = true; m_endMs = nowMs; }
    bool Active() const { return m_active; }
    bool Shown() const { return m_shown; }
    // 毎フレーム呼ぶ。Show / Dismiss は 1 回だけ返る。
    Action Poll(double nowMs)
    {
        if (!m_active) return Action::None;
        if (!m_shown)
        {
            if (m_ended) { m_active = false; return Action::None; }                  // 出す前に終わった（ちらつき防止）
            if (nowMs - m_beginMs >= m_skip) { m_shown = true; m_shownMs = nowMs; return Action::Show; }
            return Action::Wait;
        }
        if (m_ended && nowMs - m_shownMs >= m_min) { m_active = false; return Action::Dismiss; }
        return Action::Wait;
    }
    double ShownMs() const { return m_shownMs; }
    // 最短表示時間が終わるまでの残り ms（出していない・既に過ぎていれば 0）
    double MinShowRemaining(double nowMs) const { return m_shown ? std::max(0.0, m_min - (nowMs - m_shownMs)) : 0.0; }

private:
    double m_beginMs = 0, m_endMs = 0, m_shownMs = 0;
    int    m_skip = 150, m_min = 0;
    bool   m_shown = false, m_ended = false, m_active = false;
};

// 重ね窓の不透明度（クロスフェード）。Cover（S1）で絵を取り込んで α=1 → 新シーンの最初のフレームが Present されたら fadeMs で 0 へ。
class CrossfadeState
{
public:
    void Reset() { m_revealMs = -1.0; }
    void MarkFirstFramePresented(double nowMs) { if (m_revealMs < 0.0) m_revealMs = nowMs; }
    bool Revealing() const { return m_revealMs >= 0.0; }
    // 0..1（1 = 完全に不透明）
    float Alpha(double nowMs, float fadeMs) const
    {
        if (m_revealMs < 0.0) return 1.0f;
        if (!(fadeMs > 0.0f)) return 0.0f;
        const float u = static_cast<float>((nowMs - m_revealMs) / fadeMs);
        return 1.0f - EaseValue(Ease::InOutQuad, u);
    }
    bool Done(double nowMs, float fadeMs) const { return m_revealMs >= 0.0 && nowMs - m_revealMs >= fadeMs; }

private:
    double m_revealMs = -1.0;
};

// フレーム間隔の統計（描画スレッドの Present / 合成の間隔 ms）。A1: p99 ≤ 20ms・最大 ≤ 50ms。
struct FrameIntervalStats
{
    size_t count = 0;
    double meanMs = 0, p50Ms = 0, p99Ms = 0, maxMs = 0;
    bool PassesA1() const { return count >= 2 && p99Ms <= 20.0 && maxMs <= 50.0; }
};
inline FrameIntervalStats SummarizeFrameIntervals(std::vector<double> ms)
{
    FrameIntervalStats s;
    s.count = ms.size();
    if (ms.empty()) return s;
    std::sort(ms.begin(), ms.end());
    auto pct = [&](double p) {
        if (ms.size() == 1) return ms[0];
        const double pos = std::clamp(p, 0.0, 1.0) * static_cast<double>(ms.size() - 1);
        const size_t i = static_cast<size_t>(pos);
        const size_t j = std::min(i + 1, ms.size() - 1);
        return ms[i] + (ms[j] - ms[i]) * (pos - static_cast<double>(i));
    };
    double sum = 0;
    for (double v : ms) sum += v;
    s.meanMs = sum / static_cast<double>(ms.size());
    s.p50Ms = pct(0.5);
    s.p99Ms = pct(0.99);
    s.maxMs = ms.back();
    return s;
}

// ---------------------------------------------------------------- 配線の純ロジック（Application が使う。tests/loading_overlay_test.cpp が検査）

// Lua の表（loadScene(path, {…}) など）を「次のロード 1 回だけ」預かる。切替先（assets 相対）が一致した要求にだけ渡し、
// 一致しても一致しなくても Take で捨てる（別のシーンへの切替に前の上書きが漏れない）。
class LoadOptionStash
{
public:
    void Set(const std::string& rel, LoadOptions opt) { m_rel = rel; m_opt = std::move(opt); }
    bool HasFor(const std::string& rel) const { return !m_rel.empty() && m_rel == rel; }
    const LoadOptions& Peek() const { return m_opt; }
    // 切替先が一致したときだけ値を返す（空の LoadOptions は nullopt）。どちらでも預かりは空になる。
    std::optional<LoadOptions> Take(const std::string& rel)
    {
        std::optional<LoadOptions> r;
        if (HasFor(rel) && !m_opt.empty()) r = m_opt;
        m_rel.clear();
        m_opt = LoadOptions{};
        return r;
    }
private:
    std::string m_rel;
    LoadOptions m_opt;
};

// 閉じる遷移の種類の決め方。優先順: Lua の表の transition > 明示の型（fadeToScene = 0 / transitionToScene の番号 / ID）>
// loading.json の closeTransition > プロジェクトの既定。typeCount は遷移の種類数（範囲外は無視）。
inline int ResolveCloseTransition(int requestedType, const std::optional<int>& optsType, int configType, int projectDefault, int typeCount)
{
    auto ok = [&](int v) { return v >= 0 && v < typeCount; };
    if (optsType && ok(*optsType)) return *optsType;
    if (ok(requestedType)) return requestedType;
    if (ok(configType)) return configType;
    return projectDefault;
}
// 閉じる遷移の秒。0 以下 = 指定なし → loading.json の closeMs → プロジェクトの既定。
inline float ResolveCloseSeconds(float requestedSec, int configCloseMs, float projectDefaultSec)
{
    if (requestedSec > 0.0f) return requestedSec;
    if (configCloseMs > 0) return static_cast<float>(configCloseMs) / 1000.0f;
    return projectDefaultSec;
}

// ヒントの選び方（時間で順に切り替える。空なら -1）
inline int TipIndexAt(size_t tipCount, float tipIntervalSec, double elapsedMs, uint32_t seed)
{
    if (tipCount == 0) return -1;
    const double step = std::max(0.5f, tipIntervalSec) * 1000.0;
    return static_cast<int>((static_cast<uint64_t>(std::max(0.0, elapsedMs) / step) + seed) % tipCount);
}

} // namespace dx12e::loading
