#pragma once

// FallbackLightSelect.h — クラスタードを使わないビュー（副ビュー / 正射 / render_clustered=0）の
// 「効くライトを最大 N 灯だけ選ぶ」純関数。ヘッダオンリー・GPU 非依存（tests/fallback_light_select_test.cpp）。
//
// 以前は「ライト配列の先頭 64 灯の総当たり」で、配列の後ろにあるライトは、カメラのすぐそばでも黙って捨てられた。
// ここで CPU がビューごとに選び、選んだ添字を GPU へ渡す（シェーダは g_fallbackLightIndex[base + k] を引く）。
//
// 選び方:
//   条件 … ライトの球（position, range）がビューの視錐台と交わる（外れたものは絵に効かないので除く）
//   順番 … 「カメラからライトの球の表面までの距離」（球の内側なら 0）の昇順。同じなら明るさの降順。
//          それでも同じなら添字の昇順（決定的）。
//   超過 … 先頭 maxOut 灯だけ残す。
//   （選ばれなかった灯数は呼び出し側が outCandidates - 戻り値 で得て、警告に使う）
//   出力 … 選ばれた添字を【添字の昇順】で返す（灯数が少ないときは元の配列順 = 従来の総当たりと同じ加算順）。

#include "core/Types.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace dx12e
{
namespace fallbacklight
{

struct LightSphere
{
    float x, y, z;       // ワールド位置
    float range;         // 影響半径
    float brightness;    // 明るさ（color の最大成分 × intensity）
};

// 視錐台 6 面。法線は内向き（内側で dot(n, p) + d >= 0）。
struct Frustum
{
    float p[6][4];
};

// 行ベクトル規約（DirectXMath）の viewProj（非転置・行優先 16 要素）から 6 面を取り出す。
// 深度は D3D の 0..w（near: z >= 0）。透視でも正射でも同じ式で通る。
inline Frustum ExtractFrustum(const float m[16])
{
    // 列 j = (m[0*4+j], m[1*4+j], m[2*4+j], m[3*4+j])
    auto col = [&](int j, int r) { return m[r * 4 + j]; };
    Frustum f{};
    auto set = [&](int i, float sa, int ja, float sb, int jb)
    {
        for (int r = 0; r < 4; ++r) f.p[i][r] = sa * col(ja, r) + sb * col(jb, r);
    };
    set(0, 1.0f, 3, 1.0f, 0);    // left   : w + x
    set(1, 1.0f, 3, -1.0f, 0);   // right  : w - x
    set(2, 1.0f, 3, 1.0f, 1);    // bottom : w + y
    set(3, 1.0f, 3, -1.0f, 1);   // top    : w - y
    for (int r = 0; r < 4; ++r) f.p[4][r] = col(2, r);                     // near : z
    set(5, 1.0f, 3, -1.0f, 2);   // far    : w - z
    for (int i = 0; i < 6; ++i)
    {
        const float len = std::sqrt(f.p[i][0] * f.p[i][0] + f.p[i][1] * f.p[i][1] + f.p[i][2] * f.p[i][2]);
        if (len > 1e-12f)
            for (int r = 0; r < 4; ++r) f.p[i][r] /= len;
    }
    return f;
}

inline bool SphereIntersectsFrustum(const Frustum& f, float x, float y, float z, float r)
{
    for (int i = 0; i < 6; ++i)
        if (f.p[i][0] * x + f.p[i][1] * y + f.p[i][2] * z + f.p[i][3] < -r) return false;
    return true;
}

// 選んだ灯数を返す。out には添字（昇順）を maxOut 個まで書く。
inline u32 SelectFallbackLights(const LightSphere* lights, u32 count, const Frustum& frustum,
                                const float camPos[3], u32 maxOut, u32* out, u32* outCandidates = nullptr)
{
    // outCandidates: 視錐台と交わった灯数（maxOut で切る前）。「何灯中何灯を捨てたか」の警告に使う。
    struct Cand { float dist; float bright; u32 index; };
    std::vector<Cand> cands;
    cands.reserve(count);
    for (u32 i = 0; i < count; ++i)
    {
        const LightSphere& l = lights[i];
        if (!(l.range > 0.0f)) continue;
        if (!SphereIntersectsFrustum(frustum, l.x, l.y, l.z, l.range)) continue;
        const float dx = l.x - camPos[0], dy = l.y - camPos[1], dz = l.z - camPos[2];
        const float d  = std::sqrt(dx * dx + dy * dy + dz * dz) - l.range;
        cands.push_back({(std::max)(d, 0.0f), l.brightness, i});
    }
    if (outCandidates) *outCandidates = static_cast<u32>(cands.size());
    if (cands.size() > maxOut)
    {
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b)
        {
            if (a.dist != b.dist) return a.dist < b.dist;
            if (a.bright != b.bright) return a.bright > b.bright;
            return a.index < b.index;
        });
        cands.resize(maxOut);
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.index < b.index; });
    }
    for (size_t i = 0; i < cands.size(); ++i) out[i] = cands[i].index;
    return static_cast<u32>(cands.size());
}

} // namespace fallbacklight
} // namespace dx12e
