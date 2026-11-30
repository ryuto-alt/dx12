// CSM の静的キャッシュ（renderer/CsmCacheLogic.h）の純関数の検査。GPU 不要。W2-C5。
// 実行: ctest --output-on-failure -R CsmCache
#include "renderer/CsmCacheLogic.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <tuple>
#include <utility>

using namespace dx12e;
namespace cc = dx12e::csmcache;

namespace
{
int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...)                                                                                   \
    do {                                                                                                   \
        ++g_checks;                                                                                        \
        if (!(cond)) { ++g_fail; std::printf("  NG  line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)

DirectX::XMFLOAT3 Dir(float deg)   // x-y 面で deg だけ傾けた向き
{
    const float r = deg * 3.14159265f / 180.0f;
    return {std::sin(r), -std::cos(r), 0.0f};
}

// 帯の片が覆う「ライト空間テクセル」の集合（画素 + k*res）。新しく見えたテクセルを過不足なく覆うことの検査に使う。
std::set<std::pair<int, int>> CoveredTexels(const cc::ScrollPlan& p, int res)
{
    std::set<std::pair<int, int>> s;
    for (const auto& pc : p.pieces)
        for (int y = pc.px.y0; y < pc.px.y1; ++y)
            for (int x = pc.px.x0; x < pc.px.x1; ++x)
                s.insert({x + pc.kx * res, y + pc.ky * res});
    return s;
}

void TestInvalidate()
{
    cc::InvalidateInputs in;
    in.haveState = true; in.modePrev = in.modeNow = 2; in.resPrev = in.resNow = 4096;
    in.scenePrev = in.sceneNow = 3; in.lightPrev = Dir(0); in.lightNow = Dir(0);
    CHECK(cc::DecideInvalidate(in) == cc::Invalidate::None, "変化なしは無効化しない");
    auto a = in; a.haveState = false;
    CHECK(cc::DecideInvalidate(a) == cc::Invalidate::None, "初回は無効化ではなく構築");
    a = in; a.modeNow = 1;                    CHECK(cc::DecideInvalidate(a) == cc::Invalidate::ModeChanged, "モード変更");
    a = in; a.resNow = 2048;                  CHECK(cc::DecideInvalidate(a) == cc::Invalidate::ResChanged, "解像度変更");
    a = in; a.sceneNow = 4;                   CHECK(cc::DecideInvalidate(a) == cc::Invalidate::SceneSwitch, "シーン切替");
    a = in; a.lightNow = Dir(0.02f);          CHECK(cc::DecideInvalidate(a) == cc::Invalidate::None, "0.02 度は閾値内");
    a = in; a.lightNow = Dir(0.05f);          CHECK(cc::DecideInvalidate(a) == cc::Invalidate::LightDir, "0.05 度は閾値超");
    a = in; a.lightNow = Dir(0.05f); a.sunContinuous = true;
    CHECK(cc::DecideInvalidate(a) == cc::Invalidate::None, "走る太陽は 0.25 度の刻みまで待つ");
    a.lightNow = Dir(0.3f);                   CHECK(cc::DecideInvalidate(a) == cc::Invalidate::LightDir, "走る太陽 0.3 度で更新");
    a = in; a.groupHashChanged = true;        CHECK(cc::DecideInvalidate(a) == cc::Invalidate::GroupChanged, "群の変化");
    CHECK(cc::CascadeShapeOk(10.0f, 10.0f) && cc::CascadeShapeOk(10.0f, 8.0f), "同じ / 小さい球は窓に収まる");
    CHECK(!cc::CascadeShapeOk(10.0f, 11.0f) && !cc::CascadeShapeOk(10.0f, 4.0f) && !cc::CascadeShapeOk(0.0f, 1.0f), "広がった / 縮みすぎ / 無効は不可");
    CHECK(cc::EffectiveRes(1, 1024) == 1024 && cc::EffectiveRes(1, 512) == 512 && cc::EffectiveRes(1, 4096) == 1024, "Epic の解像度");
    CHECK(cc::EffectiveRes(2, 1024) == 4096 && cc::EffectiveRes(2, 2048) == 2048 && cc::EffectiveRes(0, 1024) == 0, "High の解像度");
    CHECK(cc::LayerBytes(1024) == 6u * 1024 * 1024 && cc::LayerBytes(4096) == 96u * 1024 * 1024, "VRAM: Epic 6MB / High 96MB");
}

void TestScroll()
{
    const int res = 256;
    CHECK(cc::PlanScroll({0, 0}, {0, 0}, res).kind == cc::ScrollKind::None, "動かなければ何もしない");
    CHECK(cc::PlanScroll({0, 0}, {64, 0}, res).kind == cc::ScrollKind::Full, "1/4 以上は全面");
    CHECK(cc::PlanScroll({0, 0}, {0, -70}, res).kind == cc::ScrollKind::Full, "y も 1/4 以上は全面");
    {   // 右へ 10、周回をまたがない
        auto p = cc::PlanScroll({0, 0}, {10, 0}, res);
        CHECK(p.kind == cc::ScrollKind::Strips && p.texels == 10 * res, "x の帯だけ: %lld", (long long)p.texels);
        CHECK(p.pieces.size() == 1 && p.pieces[0].px == (cc::RectI{0, 0, 10, 256}) && p.pieces[0].kx == 1, "帯の画素の矩形（周回の 1 周目）");
    }
    {   // L 字: x +8, y +5。帯の面積 = res*8 + (res-8)*5
        auto p = cc::PlanScroll({100, 40}, {108, 45}, res);
        CHECK(p.texels == res * 8 + (res - 8) * 5, "L 字の面積 %lld", (long long)p.texels);
    }
    for (auto [ox, oy, nx, ny] : {std::tuple{100, 40, 108, 45}, {-5, -3, -20, 9}, {250, 250, 240, 261}, {-300, 513, -290, 500}, {0, 0, -1, -1}})
    {   // 新しく見えたテクセル（新しい窓 − 古い窓）を過不足なく覆う。負の座標・周回・逆向きも
        auto p = cc::PlanScroll({ox, oy}, {nx, ny}, res);
        std::set<std::pair<int, int>> want;
        for (int y = ny; y < ny + res; ++y)
            for (int x = nx; x < nx + res; ++x)
                if (!(x >= ox && x < ox + res && y >= oy && y < oy + res)) want.insert({x, y});
        CHECK(p.kind == cc::ScrollKind::Strips && CoveredTexels(p, res) == want, "帯が過不足なく覆う (%d,%d)->(%d,%d)", ox, oy, nx, ny);
        for (const auto& pc : p.pieces)
            CHECK(pc.px.x0 >= 0 && pc.px.x1 <= res && pc.px.y0 >= 0 && pc.px.y1 <= res && !pc.px.Empty(), "片は画素の範囲内");
    }
    // ラップのオフセット
    auto o = cc::WrapOffset({-1, 300}, 256);
    CHECK(std::fabs(o.x - 255.0f / 256.0f) < 1e-6f && std::fabs(o.y - 44.0f / 256.0f) < 1e-6f, "WrapOffset は正の剰余");
    CHECK(cc::PosMod(-256, 256) == 0 && cc::FloorDiv(-1, 256) == -1 && cc::FloorDiv(256, 256) == 1, "剰余 / 床除算");
    // 原点のヒステリシス
    auto t = cc::TargetOrigin(1000.4f, -50.6f, res);
    CHECK(t.x == 1000 - 128 && t.y == -51 - 128, "目標の原点");
    CHECK(cc::ScrollOrigin({t.x - 1, t.y}, t, res) == cc::Int2({t.x - 1, t.y}), "res/64 未満の差は動かさない");
    CHECK(cc::ScrollOrigin({t.x - 4, t.y}, t, res) == t, "res/64 以上で動かす");
}

void TestMatrixAndZ()
{
    using namespace DirectX;
    const auto basis = cc::MakeBasis(Dir(20.0f));
    const XMFLOAT3 O{3.0f, 2.0f, -5.0f};
    const f32 texel = 0.25f; const int res = 512;
    const cc::ZRange z = cc::FixZRange(-10.0f, 30.0f);
    CHECK(z.zMin < -10.0f && z.zMax > 30.0f && cc::ZRangeCovers(z, -10.0f, 30.0f) && !cc::ZRangeCovers(z, -10.0f, 100.0f), "Z の範囲は固定で余白つき");
    cc::Int2 origin{40, -17};
    const auto vp = cc::BuildViewProj(basis, O, texel, res, origin, z);
    XMFLOAT3 p{7.3f, 1.1f, 4.4f};
    auto lt = cc::ToLightTexel(basis, O, p, texel);
    XMFLOAT4 c; XMStoreFloat4(&c, XMVector4Transform(XMVectorSet(p.x, p.y, p.z, 1), XMLoadFloat4x4(&vp)));
    const float px = (c.x * 0.5f + 0.5f) * res, py = (1.0f - (c.y * 0.5f + 0.5f)) * res;
    CHECK(std::fabs(px - (lt.x - origin.x)) < 1e-2f && std::fabs(py - (lt.y - origin.y)) < 1e-2f, "ライト空間テクセル → 画素 (%f,%f) vs (%f,%f)", px, py, lt.x - origin.x, lt.y - origin.y);
    CHECK(c.z >= 0.0f && c.z <= 1.0f, "Z は固定の範囲で [0,1]: %f", c.z);
    // 原点（窓）が動いても Z は変わらない = 保存した深度が安定
    auto vp2 = cc::BuildViewProj(basis, O, texel, res, {origin.x + 100, origin.y - 50}, z);
    XMFLOAT4 c2; XMStoreFloat4(&c2, XMVector4Transform(XMVectorSet(p.x, p.y, p.z, 1), XMLoadFloat4x4(&vp2)));
    CHECK(c.z == c2.z, "窓のスクロールで深度が変わらない");
    // 片の行列: shift = k*res。画素 = tx - k*res
    auto vpk = cc::BuildViewProj(basis, O, texel, res, {1 * res, -1 * res}, z);
    XMFLOAT4 ck; XMStoreFloat4(&ck, XMVector4Transform(XMVectorSet(p.x, p.y, p.z, 1), XMLoadFloat4x4(&vpk)));
    CHECK(std::fabs((ck.x * 0.5f + 0.5f) * res - (lt.x - res)) < 1e-2f, "片の行列の x");
    // カスケードごとの行列の保持
    const auto basis2 = cc::MakeBasis(Dir(35.0f));
    auto vpB = cc::BuildViewProj(basis2, O, texel, res, origin, z);
    CHECK(std::memcmp(&vp, &vpB, sizeof(vp)) != 0, "光の方向が違えば行列も違う（古いカスケードは古い行列で引く）");
    auto vpAgain = cc::BuildViewProj(basis, O, texel, res, origin, z);
    CHECK(std::memcmp(&vp, &vpAgain, sizeof(vp)) == 0, "同じ入力は同じ行列（決定論）");
    // 片のカリング用の行列: 片の矩形の隅が NDC の隅へ
    cc::RectI rect{100, 200, 164, 232};
    auto cull = cc::BuildPieceCullViewProj(vp, rect, res);
    XMFLOAT4X4 S; XMStoreFloat4x4(&S, XMMatrixMultiply(XMMatrixInverse(nullptr, XMLoadFloat4x4(&vp)), XMLoadFloat4x4(&cull)));
    XMVECTOR a = XMVectorSet((100.0f / res) * 2 - 1, 1 - 2 * (200.0f / res), 0.5f, 1);
    XMVECTOR b = XMVectorSet((164.0f / res) * 2 - 1, 1 - 2 * (232.0f / res), 0.5f, 1);
    XMFLOAT4 ra, rb; XMStoreFloat4(&ra, XMVector4Transform(a, XMLoadFloat4x4(&S))); XMStoreFloat4(&rb, XMVector4Transform(b, XMLoadFloat4x4(&S)));
    CHECK(std::fabs(ra.x + 1) < 1e-4f && std::fabs(ra.y - 1) < 1e-4f && std::fabs(rb.x - 1) < 1e-4f && std::fabs(rb.y + 1) < 1e-4f, "片の矩形が NDC 全体へ広がる");
}

void TestMisc()
{
    float prev = -1.0f;
    for (unsigned i = 0; i <= cc::kCrossfadeFrames + 2; ++i)
    {
        float w = cc::CrossfadeWeight(i);
        CHECK(w >= prev && w >= 0.0f && w <= 1.0f, "クロスフェードの重みは単調 (%u)", i);
        prev = w;
    }
    CHECK(cc::CrossfadeWeight(0) == 0.0f && cc::CrossfadeWeight(cc::kCrossfadeFrames) == 1.0f, "端点");
    CHECK(cc::EpicRollingDue(0.05f, 10, false), "Epic の走る太陽: 閾値超・待ち無し・間隔十分で開始");
    CHECK(!cc::EpicRollingDue(0.02f, 10, false), "Epic の走る太陽: 閾値内は開始しない");
    CHECK(!cc::EpicRollingDue(0.05f, 10, true), "Epic の走る太陽: 前の更新の待ちがあるうちは開始しない");
    CHECK(!cc::EpicRollingDue(0.05f, cc::kEpicFullPeriod - 1, false) && cc::EpicRollingDue(0.05f, cc::kEpicFullPeriod, false), "Epic の走る太陽: 4 フレームに償却");
    CHECK(cc::PickFullRedrawCascade(0, 0) == cc::kCascades, "待ちが無ければ無し");
    CHECK(cc::PickFullRedrawCascade(0b110, 0) == 1 && cc::PickFullRedrawCascade(0b110, 2) == 2 && cc::PickFullRedrawCascade(0b001, 5) == 0, "1 フレームに 1 本・先頭を回す");
    CHECK(!cc::IsStaticCaster(true, 119) && cc::IsStaticCaster(true, 120) && !cc::IsStaticCaster(false, 9999), "120 フレームで静的");
    CHECK(!cc::IsStaticGroup(true, 9999) && !cc::IsStaticGroup(false, 119) && cc::IsStaticGroup(false, 120), "群も 120 フレームのヒステリシス（moved の交互では静的にならない）");
    // 固定ステップ更新の群: moved が 1 フレームおきに true/false。false の側でも since < 120 なので静的にならない
    {
        u32 since = 0; bool everStatic = false;
        for (u32 f = 0; f < 600; ++f)
        {
            const bool moved = (f % 2) == 0;
            since = moved ? 0 : since + 1;
            everStatic = everStatic || cc::IsStaticGroup(moved, since);
        }
        CHECK(!everStatic, "低レートで更新される群は静的層へ入らない");
    }
    CHECK(cc::EpicRollingDue(0.3f, 10, false, cc::kSunStepDegrees) && !cc::EpicRollingDue(0.2f, 10, false, cc::kSunStepDegrees), "High の段階更新は 0.25° ごと");
    auto r = cc::SphereToTexelRect(10.0f, 20.0f, 3.0f);
    CHECK(r.x0 <= 7 && r.x1 >= 13 && r.y0 <= 17 && r.y1 >= 23, "球の矩形は保守的");
    std::vector<cc::Piece> out;
    cc::DirtyToPieces({-1000, -1000, 1000, 1000}, {10, 10}, 64, out);
    i64 area = 0; for (auto& p : out) area += p.px.Area();
    CHECK(area == 64 * 64, "汚れ矩形は窓へ切り詰められ、画素の全面になる");
    out.clear();
    cc::DirtyToPieces({5000, 5000, 5010, 5010}, {10, 10}, 64, out);
    CHECK(out.empty(), "窓の外の汚れは描かない");
}
} // namespace

int main()
{
    TestInvalidate(); TestScroll(); TestMatrixAndZ(); TestMisc();
    std::printf("CsmCacheTests: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
