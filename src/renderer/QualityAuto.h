#pragma once
// ===========================================================================
// 「自動」の品質: GPU（名前・VRAM・DXR / DLSS の可否）から段を決める純関数。
//   表（段・GPU の目安・係数）の正は budgets/quality_presets.json の auto。★数値をここに書かない。
//   段 = 土台のプリセット（High / Epic …）+ 実行時の調整（QualityTuning）。適用は core/QualityPresetApply.cpp。
//   GPU もデバイスも要らない（tests/quality_auto_test.cpp）。
// ===========================================================================
#include "renderer/QualityLimits.h"
#include "renderer/QualityPreset.h"

#include <cstdio>
#include <string>
#include <string_view>

namespace dx12e
{

struct GpuFacts
{
    std::string name;                 // DXGI の Description（UTF-8）
    u64  dedicatedVramBytes = 0;
    bool integrated = false;          // メモリを CPU と共有する（UMA）
    bool dxr  = false;                // インラインのレイトレーシングが使える
    bool dlss = false;                // DLSS が使える
};

struct QualityAutoTier
{
    const char*     id    = "";       // "epic_light" など（MCP・ログ）
    const char*     label = "";       // 画面の表示名
    QualityPresetId base  = QualityPresetId::Low;
    float minScore  = 0.0f;
    float minVramGb = 0.0f;
    bool  needsDxr  = false;
    QualityTuning tune;
};

struct QualityAutoDecision
{
    size_t      tier = 0;             // GetQualityAutoTiers() の添字
    float       score = 0.0f;         // 係数を掛けた後の目安（RTX 5060 = 100）
    float       rtScore = 0.0f;       // レイトレーシングを使う段で比べる目安
    bool        laptop = false;
    bool        known  = false;       // 表に名前があったか（false = VRAM からの見積もり）
    std::string matched;              // 当たった表の名前
    std::string reason;               // 画面と MCP に出す理由（1 文）
};

namespace qualityauto
{
struct GpuRow { const char* match; float score, laptop, rt; };
struct EstRow { float minVramGb, score; };

inline constexpr GpuRow kGpus[] = {
#define UNO_QT_GPU(match, score, laptop, rt) { match, static_cast<float>(score), static_cast<float>(laptop), static_cast<float>(rt) },
#include "renderer/QualityPresetTable.inc"
#undef UNO_QT_GPU
};
inline constexpr EstRow kEstimates[] = {
#define UNO_QT_EST(minVramGb, score) { static_cast<float>(minVramGb), static_cast<float>(score) },
#include "renderer/QualityPresetTable.inc"
#undef UNO_QT_EST
};
struct Params { float laptopFactor = 1.0f, noDlssFactor = 1.0f, integratedScore = 0.0f; };
constexpr Params MakeParams()
{
    Params p;
#define UNO_QT_PARAM(name, value) p.name = static_cast<float>(value);
#include "renderer/QualityPresetTable.inc"
#undef UNO_QT_PARAM
    return p;
}
inline constexpr Params kParams = MakeParams();

constexpr QualityPresetId BaseFromKey(const char* k)
{
    if (qualitydetail::StrEq(k, "low"))    return QualityPresetId::Low;
    if (qualitydetail::StrEq(k, "medium")) return QualityPresetId::Medium;
    return qualitydetail::IdFromKey(k);
}

inline constexpr size_t kTierCount = 0
#define UNO_QT_TIER(id, label, base, minScore, minVramGb, needsDxr) + 1
#include "renderer/QualityPresetTable.inc"
#undef UNO_QT_TIER
    ;

inline std::array<QualityAutoTier, kTierCount> MakeTiers()
{
    std::array<QualityAutoTier, kTierCount> a{};
    size_t n = 0;
#define UNO_QT_TIER(id_, label_, base_, minScore_, minVramGb_, needsDxr_) \
    { QualityAutoTier& t = a[n++]; t.id = #id_; t.label = label_; t.base = BaseFromKey(#base_); t.minScore = static_cast<float>(minScore_); \
      t.minVramGb = static_cast<float>(minVramGb_); t.needsDxr = (needsDxr_) != 0; }
#include "renderer/QualityPresetTable.inc"
#undef UNO_QT_TIER
#define UNO_QT_TUNE(tier_, key_, value_) \
    for (QualityAutoTier& t : a) if (qualitydetail::StrEq(t.id, #tier_)) t.tune.key_ = static_cast<decltype(t.tune.key_)>(value_);
#include "renderer/QualityPresetTable.inc"
#undef UNO_QT_TUNE
    return a;
}

inline bool IsDigit(char c) { return c >= '0' && c <= '9'; }
inline bool IsAlpha(char c) { return c >= 'a' && c <= 'z'; }

// 比べやすい形へ: 小文字・英数字だけ・区切りは空白 1 つ・前後にも空白。"(R)" "(TM)" は捨てる。
//   くっついた書き方も分ける（"RTX3060Ti" → "rtx 3060 ti"）。
inline std::string Normalize(std::string_view in)
{
    std::string low;
    for (const char c : in) low += qualitydetail::Lower(c);
    for (const char* junk : { "(r)", "(tm)", "(c)" })
        for (size_t p; (p = low.find(junk)) != std::string::npos;) low.replace(p, std::string_view(junk).size(), " ");
    std::string out = " ";
    auto sep = [&] { if (out.back() != ' ') out += ' '; };
    for (size_t i = 0; i < low.size(); ++i)
    {
        const char c = low[i];
        if (!IsDigit(c) && !IsAlpha(c)) { sep(); continue; }
        if (IsDigit(c) && (out.ends_with(" rtx") || out.ends_with(" gtx") || out.ends_with(" rx"))) sep();
        if (c == 't' && IsDigit(out.back()) && low.compare(i, 2, "ti") == 0) sep();
        out += c;
    }
    sep();
    return out;
}

// AMD / Intel のノート用（"RX 7600M XT" "RX 6800S" "Arc A770M"）: 型番の末尾の m / s を外した形を返す。無ければ空。
inline std::string StripMobileSuffix(const std::string& norm)
{
    std::string out = norm;
    bool hit = false;
    for (size_t i = 1; i + 1 < out.size(); ++i)
        if ((out[i] == 'm' || out[i] == 's') && out[i + 1] == ' ' && i >= 3 && IsDigit(out[i - 1]) && IsDigit(out[i - 2]) && IsDigit(out[i - 3]))
        {
            out.erase(i, 1);
            hit = true;
        }
    return hit ? out : std::string();
}

// 表から最も長く一致する行（"rtx 5060 ti" は "rtx 5060" より優先）。単語の途中では一致しない。
inline const GpuRow* FindGpu(const std::string& norm)
{
    const GpuRow* best = nullptr;
    size_t bestLen = 0;
    for (const GpuRow& g : kGpus)
    {
        const std::string key = " " + std::string(g.match) + " ";
        if (key.size() > bestLen && norm.find(key) != std::string::npos) { best = &g; bestLen = key.size(); }
    }
    return best;
}
} // namespace qualityauto

inline const std::array<QualityAutoTier, qualityauto::kTierCount>& GetQualityAutoTiers()
{
    static const auto tiers = qualityauto::MakeTiers();
    return tiers;
}

inline QualityAutoDecision DecideQualityAuto(const GpuFacts& gpu)
{
    using namespace qualityauto;
    QualityAutoDecision d;
    const float vramGb = static_cast<float>(static_cast<double>(gpu.dedicatedVramBytes) / (1024.0 * 1024.0 * 1024.0));

    // ---- 名前 → 目安 ----
    const std::string norm = Normalize(gpu.name);
    d.laptop = norm.find(" laptop ") != std::string::npos || norm.find(" mobile ") != std::string::npos || norm.find(" max q ") != std::string::npos;
    const GpuRow* row = FindGpu(norm);
    if (!row)
    {
        const std::string stripped = StripMobileSuffix(norm);
        if (!stripped.empty() && (row = FindGpu(stripped)) != nullptr) d.laptop = true;
    }
    if (row)
    {
        d.known   = true;
        d.matched = row->match;
        const float rtRatio = (row->rt > 0.0f && row->score > 0.0f) ? row->rt / row->score : 1.0f;
        d.score   = !d.laptop ? row->score : (row->laptop > 0.0f ? row->laptop : row->score * kParams.laptopFactor);
        d.rtScore = d.score * rtRatio;
    }
    else
    {
        if (gpu.integrated) d.score = kParams.integratedScore;
        else
        {
            for (const EstRow& e : kEstimates)
                if (vramGb >= e.minVramGb) { d.score = e.score; break; }
            if (d.laptop) d.score *= kParams.laptopFactor;
        }
        d.rtScore = d.score;
    }
    if (!gpu.dlss) { d.score *= kParams.noDlssFactor; d.rtScore *= kParams.noDlssFactor; }

    // ---- 目安 → 段（重い段から見て、最初に条件を全部満たすもの。最後の段は無条件）----
    const auto& tiers = GetQualityAutoTiers();
    bool vramHeld = false, dxrHeld = false;
    d.tier = tiers.size() - 1;
    for (size_t i = 0; i < tiers.size(); ++i)
    {
        const QualityAutoTier& t = tiers[i];
        if ((t.needsDxr ? (std::min)(d.score, d.rtScore) : d.score) < t.minScore) continue;
        if (t.needsDxr && !gpu.dxr) { dxrHeld = true; continue; }
        if (vramGb < t.minVramGb)   { vramHeld = true; continue; }
        d.tier = i;
        break;
    }

    // ---- 理由 ----
    char b[256];
    std::snprintf(b, sizeof(b), "%s、VRAM %.1fGB", gpu.name.empty() ? "不明な GPU" : gpu.name.c_str(), static_cast<double>(vramGb));
    d.reason = b;
    if (d.laptop)      d.reason += "、ノート用";
    if (!d.known)      d.reason += gpu.integrated ? "、内蔵 GPU" : "、表に無い GPU なので VRAM から見積もり";
    if (!gpu.dlss)     d.reason += "、DLSS なし";
    if (dxrHeld)       d.reason += "、レイトレーシングが使えないので下げた";
    else if (vramHeld) d.reason += "、VRAM に合わせて下げた";
    std::snprintf(b, sizeof(b), "。速さの目安 %.0f（RTX 5060 = 100）で %s", static_cast<double>(tiers[d.tier].needsDxr ? (std::min)(d.score, d.rtScore) : d.score), tiers[d.tier].label);
    d.reason += b;
    return d;
}

} // namespace dx12e
