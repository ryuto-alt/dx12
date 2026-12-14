#include "core/loading/LoadingConfig.h"

#include <cctype>
#include <cstdio>

#include <nlohmann/json.hpp>

#include "core/DataDoc.h"   // テキストでもクック済み（UNOB）でも読む
#include "core/vfs/Vfs.h"

namespace dx12e::loading
{

namespace
{
using json = nlohmann::json;

// renderer/SceneTransition.h の TransitionType と同じ並び（番号 = 保存値）。tests/loading_overlay_test.cpp が個数を検査する。
constexpr const char* kTransitionNames[kTransitionKindCount] = {
    "FadeBlack", "Wipe", "Circle", "WipeVertical", "Seek", "FadeWhite", "Blinds", "RadialClock", "Diamond",
    "WipeDiagonal", "Curtain", "SlidePush", "BlindsVertical", "Star", "Plus", "Heart", "Dissolve", "Mosaic",
    "Melt", "Shatter", "Glitch", "Hexagon", "Checker", "Spiral", "Ripple", "Flood", "Burn", "SpeedLines"};

bool IEquals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

std::string HexColor(uint32_t rgb)
{
    char b[16];
    std::snprintf(b, sizeof(b), "#%06X", rgb & 0xFFFFFFu);
    return b;
}

bool ParseHexColor(const std::string& s, uint32_t& out)
{
    if (s.size() != 7 || s[0] != '#') return false;
    uint32_t v = 0;
    for (size_t i = 1; i < 7; ++i)
    {
        const char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
        else return false;
    }
    out = v;
    return true;
}

// 遷移: 数値（0..27）または名前。成功で true。
bool ReadTransition(const json& v, int& out, std::string& why)
{
    if (v.is_number_integer())
    {
        const int n = v.get<int>();
        if (n < -1 || n >= kTransitionKindCount) { why = "遷移の番号が範囲外です（-1..27）: " + std::to_string(n); return false; }
        out = n;
        return true;
    }
    if (v.is_string())
    {
        const std::string s = v.get<std::string>();
        if (s.empty() || s == "default") { out = -1; return true; }
        if (auto k = TransitionKindFromName(s)) { out = *k; return true; }
        why = "遷移の名前が分かりません: " + s;
        return false;
    }
    why = "遷移は番号か名前で指定します";
    return false;
}

template <class T>
bool GetNum(const json& j, const char* key, T& out)
{
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return false;
    out = static_cast<T>(it->get<double>());
    return true;
}

} // namespace

const char* TransitionKindName(int kind) { return (kind >= 0 && kind < kTransitionKindCount) ? kTransitionNames[kind] : ""; }

std::optional<int> TransitionKindFromName(std::string_view s)
{
    for (int i = 0; i < kTransitionKindCount; ++i)
        if (IEquals(s, kTransitionNames[i])) return i;
    return std::nullopt;
}

bool ClampAndValidate(LoadingConfig& c, std::vector<std::string>& warnings, std::vector<std::string>& errors)
{
    bool clamped = false;
    auto clampInt = [&](int& v, int lo, int hi, const char* name) {
        if (v < lo || v > hi) { warnings.push_back(std::string(name) + " を " + std::to_string(lo) + ".." + std::to_string(hi) + " に丸めました"); v = std::clamp(v, lo, hi); clamped = true; }
    };
    clampInt(c.closeMs, 0, 10000, "closeMs");
    clampInt(c.openMs, 0, 10000, "openMs");
    clampInt(c.minShowMs, 0, 10000, "minShowMs");
    clampInt(c.skipBelowMs, 0, 2000, "skipBelowMs");
    if (c.closeTransition < -1 || c.closeTransition >= kTransitionKindCount) { warnings.push_back("closeTransition が範囲外のため既定に戻しました"); c.closeTransition = -1; clamped = true; }
    if (c.openTransition < -1 || c.openTransition >= kTransitionKindCount) { warnings.push_back("openTransition が範囲外のため既定に戻しました"); c.openTransition = -1; clamped = true; }
    if (!(c.tipIntervalSec >= 0.5f) || c.tipIntervalSec > 60.0f) { warnings.push_back("tipInterval を 0.5..60 秒に丸めました"); c.tipIntervalSec = std::isfinite(c.tipIntervalSec) ? std::clamp(c.tipIntervalSec, 0.5f, 60.0f) : 4.0f; clamped = true; }
    if (c.images.size() > 32) { warnings.push_back("images は 32 枚までです（超えた分を捨てました）"); c.images.resize(32); clamped = true; }
    if (c.tips.size() > 128) { warnings.push_back("tips は 128 件までです"); c.tips.resize(128); clamped = true; }
    for (const std::string& im : c.images)
        if (im.empty() || im.find("..") != std::string::npos || im.find(':') != std::string::npos || im[0] == '/' || im[0] == '\\')
            errors.push_back("images に使えないパスがあります: " + im + "（assets 相対で書いてください）");
    if (c.elements.size() > 64) { errors.push_back("custom の要素は 64 個までです"); }
    for (size_t i = 0; i < c.elements.size(); ++i)
    {
        CustomElement& e = c.elements[i];
        const std::string at = "elements[" + std::to_string(i) + "]";
        if (e.kind == CustomElement::Kind::Image)
        {
            if (e.image.empty()) errors.push_back(at + ": 画像のパスがありません");
            else if (e.image.find("..") != std::string::npos || e.image.find(':') != std::string::npos || e.image[0] == '/' || e.image[0] == '\\')
                errors.push_back(at + ": 使えないパスです: " + e.image);
        }
        if (e.keys.size() > 64) errors.push_back(at + ": キーは 64 個までです");
        for (size_t k = 0; k < e.keys.size(); ++k)
        {
            Keyframe& kf = e.keys[k];
            if (!std::isfinite(kf.tMs) || !std::isfinite(kf.x) || !std::isfinite(kf.y) || !std::isfinite(kf.scale) || !std::isfinite(kf.opacity) || !std::isfinite(kf.rotationDeg))
                errors.push_back(at + ".keys[" + std::to_string(k) + "]: 数値が有限ではありません");
            if (kf.opacity < 0.0f || kf.opacity > 1.0f) { kf.opacity = std::clamp(kf.opacity, 0.0f, 1.0f); warnings.push_back(at + ": opacity を 0..1 に丸めました"); clamped = true; }
            if (kf.scale < 0.0f || kf.scale > 20.0f) { kf.scale = std::clamp(kf.scale, 0.0f, 20.0f); warnings.push_back(at + ": scale を 0..20 に丸めました"); clamped = true; }
            if (k > 0 && kf.tMs < e.keys[k - 1].tMs) errors.push_back(at + ".keys: t は昇順にしてください");
        }
        if (!(e.width >= 0.0f && e.width <= 4.0f) || !(e.height >= 0.0f && e.height <= 4.0f)) { e.width = std::clamp(std::isfinite(e.width) ? e.width : 0.2f, 0.0f, 4.0f); e.height = std::clamp(std::isfinite(e.height) ? e.height : 0.2f, 0.0f, 4.0f); warnings.push_back(at + ": width / height を 0..4 に丸めました"); clamped = true; }
    }
    if (c.style == LoadingStyle::Custom && c.elements.empty()) warnings.push_back("style が custom ですが elements が空です（背景だけを出します）");
    return clamped;
}

ParseResult ParseLoadingJson(std::string_view text)
{
    ParseResult r;
    // 空白だけ = 既定
    bool blank = true;
    for (char ch : text) if (!std::isspace(static_cast<unsigned char>(ch))) { blank = false; break; }
    if (blank) return r;

    // JSON テキストとクック済み（UNOB）のどちらでも読める（配布の pak の loading.json は UNOB）
    json j = datadoc::Parse(text, /*allowExceptions*/ false);
    if (j.is_discarded() || !j.is_object())
    {
        r.errors.push_back("loading.json を JSON として読めません");
        return r;
    }
    LoadingConfig& c = r.config;
    std::string why;

    if (auto it = j.find("style"); it != j.end())
    {
        if (!it->is_string()) r.errors.push_back("style は文字列です");
        else if (auto s = StyleFromName(it->get<std::string>())) c.style = *s;
        else r.errors.push_back("style が分かりません: " + it->get<std::string>() + "（gauge / keyart / minimal / custom）");
    }
    if (auto it = j.find("images"); it != j.end())
    {
        if (it->is_array()) { for (const auto& v : *it) if (v.is_string()) c.images.push_back(v.get<std::string>()); else r.warnings.push_back("images に文字列でない項目がありました（無視）"); }
        else if (it->is_string()) c.images.push_back(it->get<std::string>());
        else r.errors.push_back("images は文字列の配列です");
    }
    if (auto it = j.find("accent"); it != j.end())
    {
        uint32_t rgb = 0;
        if (it->is_string() && ParseHexColor(it->get<std::string>(), rgb)) { c.hasAccent = true; c.accentRgb = rgb; }
        else r.warnings.push_back("accent は \"#RRGGBB\" で書いてください（無視）");
    }
    if (auto it = j.find("background"); it != j.end())
    {
        uint32_t rgb = 0;
        if (it->is_string() && ParseHexColor(it->get<std::string>(), rgb)) c.backgroundRgb = rgb;
        else r.warnings.push_back("background は \"#RRGGBB\" で書いてください（無視）");
    }
    if (auto it = j.find("caption"); it != j.end() && it->is_string()) c.caption = it->get<std::string>();
    if (auto it = j.find("tips"); it != j.end())
    {
        if (it->is_array()) { for (const auto& v : *it) if (v.is_string()) c.tips.push_back(v.get<std::string>()); }
        else r.warnings.push_back("tips は文字列の配列です（無視）");
    }
    GetNum(j, "tipInterval", c.tipIntervalSec);
    for (const char* key : {"closeTransition", "openTransition"})
    {
        auto it = j.find(key);
        if (it == j.end()) continue;
        int k = -1;
        if (ReadTransition(*it, k, why)) (std::string(key) == "closeTransition" ? c.closeTransition : c.openTransition) = k;
        else r.warnings.push_back(std::string(key) + ": " + why + "（既定にします）");
    }
    GetNum(j, "closeMs", c.closeMs);
    GetNum(j, "openMs", c.openMs);
    GetNum(j, "minShowMs", c.minShowMs);
    GetNum(j, "skipBelowMs", c.skipBelowMs);

    if (auto it = j.find("elements"); it != j.end())
    {
        if (!it->is_array()) r.errors.push_back("elements は配列です");
        else
        {
            for (const auto& ej : *it)
            {
                if (!ej.is_object()) { r.errors.push_back("elements の項目はオブジェクトです"); continue; }
                CustomElement e;
                const std::string kind = ej.value("kind", std::string("image"));
                if (kind == "image") e.kind = CustomElement::Kind::Image;
                else if (kind == "text") e.kind = CustomElement::Kind::Text;
                else if (kind == "gauge") e.kind = CustomElement::Kind::Gauge;
                else { r.errors.push_back("elements.kind が分かりません: " + kind); continue; }
                e.image = ej.value("image", std::string());
                e.text = ej.value("text", std::string());
                GetNum(ej, "width", e.width);
                GetNum(ej, "height", e.height);
                e.loop = ej.value("loop", false);
                if (auto cit = ej.find("color"); cit != ej.end())
                {
                    uint32_t rgb = 0;
                    if (cit->is_string() && ParseHexColor(cit->get<std::string>(), rgb)) e.colorRgb = rgb;
                    else r.warnings.push_back("elements.color は \"#RRGGBB\" で書いてください（無視）");
                }
                if (auto kit = ej.find("keys"); kit != ej.end() && kit->is_array())
                {
                    for (const auto& kj : *kit)
                    {
                        if (!kj.is_object()) continue;
                        Keyframe k;
                        GetNum(kj, "t", k.tMs);
                        GetNum(kj, "x", k.x);
                        GetNum(kj, "y", k.y);
                        GetNum(kj, "scale", k.scale);
                        GetNum(kj, "opacity", k.opacity);
                        GetNum(kj, "rotation", k.rotationDeg);
                        if (auto eit = kj.find("ease"); eit != kj.end() && eit->is_string())
                        {
                            if (auto ez = EaseFromName(eit->get<std::string>())) k.ease = *ez;
                            else r.warnings.push_back("ease が分かりません: " + eit->get<std::string>() + "（linear にします）");
                        }
                        e.keys.push_back(k);
                    }
                }
                c.elements.push_back(std::move(e));
            }
        }
    }
    ClampAndValidate(c, r.warnings, r.errors);
    return r;
}

std::string SerializeLoadingJson(const LoadingConfig& c)
{
    json j = json::object();
    j["version"] = 1;
    j["style"] = StyleName(c.style);
    j["images"] = c.images;
    if (c.hasAccent) j["accent"] = HexColor(c.accentRgb);
    j["background"] = HexColor(c.backgroundRgb);
    j["caption"] = c.caption;
    j["tips"] = c.tips;
    j["tipInterval"] = c.tipIntervalSec;
    if (c.closeTransition >= 0) j["closeTransition"] = TransitionKindName(c.closeTransition);
    if (c.openTransition >= 0) j["openTransition"] = TransitionKindName(c.openTransition);
    j["closeMs"] = c.closeMs;
    j["openMs"] = c.openMs;
    j["minShowMs"] = c.minShowMs;
    j["skipBelowMs"] = c.skipBelowMs;
    json els = json::array();
    for (const CustomElement& e : c.elements)
    {
        json ej = json::object();
        ej["kind"] = e.kind == CustomElement::Kind::Image ? "image" : e.kind == CustomElement::Kind::Text ? "text" : "gauge";
        if (!e.image.empty()) ej["image"] = e.image;
        if (!e.text.empty()) ej["text"] = e.text;
        ej["width"] = e.width;
        ej["height"] = e.height;
        ej["color"] = HexColor(e.colorRgb);
        ej["loop"] = e.loop;
        json ks = json::array();
        for (const Keyframe& k : e.keys)
            ks.push_back({{"t", k.tMs}, {"x", k.x}, {"y", k.y}, {"scale", k.scale}, {"opacity", k.opacity}, {"rotation", k.rotationDeg}, {"ease", EaseName(k.ease)}});
        ej["keys"] = ks;
        els.push_back(ej);
    }
    j["elements"] = els;
    return j.dump(2);
}

bool FillDefaultKeyArtImage(LoadingConfig& cfg)
{
    if (cfg.style != LoadingStyle::KeyArt || !cfg.images.empty()) return false;
    const std::vector<uint8_t> bytes = vfs::ReadAsset("splash.json");
    if (bytes.empty()) return false;
    const json j = datadoc::Parse(bytes, /*allowExceptions*/ false);   // テキストでも UNOB でも
    if (j.is_discarded() || !j.is_object()) return false;
    auto it = j.find("image");
    if (it == j.end() || !it->is_string()) return false;
    const std::string im = it->get<std::string>();
    if (im.empty() || im.find("..") != std::string::npos || im.find(':') != std::string::npos || im[0] == '/' || im[0] == '\\') return false;
    cfg.images.push_back(im);
    return true;
}

bool ReadLoadingConfig(LoadingConfig& cfg, std::string& err, std::vector<std::string>* warnings)
{
    cfg = LoadingConfig{};
    err.clear();
    const std::vector<uint8_t> bytes = vfs::ReadAsset("loading.json");
    if (bytes.empty()) return true;   // 無ければ既定（gauge）
    ParseResult r = ParseLoadingJson(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (warnings) *warnings = r.warnings;
    if (!r.Ok())
    {
        err = r.errors.front();
        return false;
    }
    cfg = std::move(r.config);
    FillDefaultKeyArtImage(cfg);
    return true;
}

// ---------------------------------------------------------------- シーンごとの上書き

LoadOptions ParseLoadOptions(const OptionMap& in, std::vector<std::string>* warnings)
{
    LoadOptions o;
    auto warn = [&](const std::string& m) { if (warnings) warnings->push_back(m); };
    auto transitionOf = [&](const OptionValue& v, const char* key) -> std::optional<int> {
        if (v.isNumber)
        {
            const int n = static_cast<int>(v.number);
            if (n >= -1 && n < kTransitionKindCount) return n;
            warn(std::string(key) + ": 遷移の番号が範囲外です（無視）");
            return std::nullopt;
        }
        if (auto k = TransitionKindFromName(v.str)) return *k;
        warn(std::string(key) + ": 遷移の名前が分かりません: " + v.str + "（無視）");
        return std::nullopt;
    };
    for (const auto& [key, v] : in)
    {
        if (key == "loading")
        {
            if (auto s = StyleFromName(v.str)) o.style = *s;
            else warn("loading: 種類が分かりません: " + v.str + "（無視）");
        }
        else if (key == "image")
        {
            if (v.str.empty() || v.str.find("..") != std::string::npos || v.str.find(':') != std::string::npos || v.str[0] == '/' || v.str[0] == '\\')
                warn("image: 使えないパスです（無視）");
            else o.image = v.str;
        }
        else if (key == "transition") { if (auto t = transitionOf(v, "transition")) o.closeTransition = t; }
        else if (key == "openTransition") { if (auto t = transitionOf(v, "openTransition")) o.openTransition = t; }
        else if (key == "tips")
        {
            if (v.isList) o.tips = v.list;
            else if (!v.str.empty()) o.tips = std::vector<std::string>{v.str};
        }
        else if (key == "caption") o.caption = v.str;
        else if (key == "minShow")
        {
            if (v.isNumber) o.minShowMs = std::clamp(static_cast<int>(v.number), 0, 10000);
        }
        else warn("未知のキーです（無視）: " + key);
    }
    return o;
}

LoadingConfig ApplyLoadOptions(const LoadingConfig& base, const LoadOptions& o)
{
    LoadingConfig c = base;
    if (o.style) c.style = *o.style;
    if (o.image)
    {
        c.images = {*o.image};
        if (!o.style && c.style != LoadingStyle::Custom) c.style = LoadingStyle::KeyArt;   // 画像だけ指定したら keyart にする
    }
    if (o.closeTransition) c.closeTransition = *o.closeTransition;
    if (o.openTransition) c.openTransition = *o.openTransition;
    if (o.tips) c.tips = *o.tips;
    if (o.caption) c.caption = *o.caption;
    if (o.minShowMs) c.minShowMs = *o.minShowMs;
    return c;
}

} // namespace dx12e::loading
