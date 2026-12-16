#include "gui/uiv2/UiV2LargeIcons.h"

#include <cmath>
#include <unordered_map>

#include "gui/uiv2/UiV2Icons.h"

namespace dx12e::ui::v2::icons
{
namespace
{
struct State
{
    LargeLoader loader;
    std::string dir;
    std::unordered_map<std::string, LargeTex> cache;
};
State& S() { static State s; return s; }
} // namespace

void SetLargeLoader(const LargeLoader& fn, const std::string& iconsDir)
{
    State& s = S();
    s.loader = fn;   // 呼び出しごとに差し替える（ローダーはフレームのコマンドリストを掴むため）
    if (s.dir != iconsDir) { s.dir = iconsDir; s.cache.clear(); }
}

int LargeSizeFor(float px)
{
    static const int kLarge[4] = {32, 48, 64, 128};
    int best = kLarge[0];
    float bd = 1e9f;
    for (int v : kLarge)
    {
        // 縮小して使うほうが滲まないので、px 以上で一番近い大きさを選ぶ（無ければ最大）。
        const float d = static_cast<float>(v) - px;
        const float score = d >= -0.5f ? d : 1000.0f - d;
        if (score < bd) { bd = score; best = v; }
    }
    return best;
}

LargeTex LoadLarge(const char* id, float px)
{
    State& s = S();
    if (!id || !*id || !s.loader || s.dir.empty()) return {};
    const int sz = LargeSizeFor(px);
    const std::string key = std::string(id) + "|" + std::to_string(sz);
    auto it = s.cache.find(key);
    if (it != s.cache.end()) return it->second;
    LargeTex t = s.loader(s.dir + LargeIconPath(id, sz));
    s.cache.emplace(key, t);
    return t;
}

bool DrawLarge(ImDrawList* dl, const char* id, ImVec2 center, float px, ImU32 tint)
{
    if (!dl) return false;
    const LargeTex t = LoadLarge(id, px);
    if (t.id == 0) return false;
    const float h = std::floor(px * 0.5f + 0.5f);
    const ImVec2 mn(std::floor(center.x - h + 0.5f), std::floor(center.y - h + 0.5f));
    dl->AddImage(static_cast<ImTextureID>(t.id), mn, ImVec2(mn.x + h * 2.0f, mn.y + h * 2.0f), ImVec2(0, 0), ImVec2(1, 1), tint);
    return true;
}

void ClearLargeCache() { S().cache.clear(); }

} // namespace dx12e::ui::v2::icons
