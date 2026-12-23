// SSILVB（可視性ビットマスク。W3-C5 / LS-07）の純関数 renderer/SsilvbMath.h の性質と、シェーダ・配線の静的検査。GPU / DXC 不要。
// 実行: ctest --output-on-failure -R SsilvbMath

#include "renderer/ShadingV2Math.h"
#include "renderer/SsilvbMath.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#ifndef DX12E_SOURCE_ROOT
#error DX12E_SOURCE_ROOT が必要
#endif

namespace lv = dx12e::ssilvb;

namespace
{
int g_fail = 0, g_checks = 0;
#define CHECK_MSG(cond, ...)                                  \
    do {                                                      \
        ++g_checks;                                           \
        if (!(cond)) { ++g_fail; std::printf("  NG  "); std::printf(__VA_ARGS__); std::printf("\n"); } \
    } while (0)

std::string ReadFile(const std::string& rel)
{
    std::ifstream f(std::string(DX12E_SOURCE_ROOT) + "/" + rel, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// セクタの区切り = コサイン加重の立体角（数値積分と一致）
void Test_Cdf()
{
    for (float n : {-1.2f, -0.6f, 0.0f, 0.3f, 1.1f})
    {
        const float lo = n - lv::kHalfPi, hi = n + lv::kHalfPi;
        const int   kN = 20000;
        double total = 0.0;
        for (int i = 0; i < kN; ++i)
        {
            const double t = lo + (hi - lo) * (i + 0.5) / kN;
            total += std::fabs(std::sin(t)) * std::cos(t - n) * (hi - lo) / kN;
        }
        CHECK_MSG(std::fabs(total - lv::ArcTotal(n)) < 1e-3, "スライス全体 n=%.1f: %.4f / %.4f", n, total, lv::ArcTotal(n));
        double acc = 0.0;
        int    k = 1;
        for (int i = 0; i < kN; ++i)
        {
            const double t = lo + (hi - lo) * (i + 0.5) / kN;
            acc += std::fabs(std::sin(t)) * std::cos(t - n) * (hi - lo) / kN;
            if (i == kN * k / 8)
            {
                const float c = lv::SectorCdf(static_cast<float>(t), n);
                CHECK_MSG(std::fabs(c - acc / total) < 2e-3, "CDF n=%.1f t=%.2f: %.4f / %.4f", n, t, c, acc / total);
                ++k;
            }
        }
        CHECK_MSG(lv::SectorCdf(lo - 1.0f, n) == 0.0f && lv::SectorCdf(hi + 1.0f, n) > 0.9999f, "範囲の外は 0 / 1");
    }
}

void Test_Mask()
{
    CHECK_MSG(lv::RangeMask(0.0f, 1.0f, 0.0f) == 0xFFFFFFFFu && lv::RangeMask(0.0f, 1.0f, 0.99f) == 0xFFFFFFFFu, "全範囲は 32 ビット");
    CHECK_MSG(lv::RangeMask(0.0f, 0.5f, 0.0f) == 0x0000FFFFu, "前半");
    CHECK_MSG(lv::RangeMask(0.5f, 1.0f, 0.0f) == 0xFFFF0000u, "後半");
    CHECK_MSG(lv::RangeMask(0.7f, 0.2f, 0.3f) == lv::RangeMask(0.2f, 0.7f, 0.3f), "順序に依らない");
    CHECK_MSG(lv::RangeMask(0.4f, 0.4f, 0.5f) == 0u, "幅 0 は何も立たない");
    // 1 セクタより細い範囲でも、乱数で平均すれば幅に等しい
    double sum = 0.0;
    for (int i = 0; i < 1000; ++i) sum += std::popcount(lv::RangeMask(0.333f, 0.345f, (i + 0.5f) / 1000.0f)) / 32.0;
    CHECK_MSG(std::fabs(sum / 1000.0 - 0.012) < 5e-4, "細い範囲の期待値: %.4f", sum / 1000.0);

    lv::Sector s;
    CHECK_MSG(s.Visibility() == 1.0f, "初めは全部見える");
    CHECK_MSG(s.Add(0x00FFu) == 0x00FFu, "新しいビット");
    CHECK_MSG(s.Add(0x0FF0u) == 0x0F00u, "重なりは 2 度数えない");
    CHECK_MSG(std::fabs(s.Visibility() - 20.0f / 32.0f) < 1e-6f, "可視率");
    // 薄い物の裏は見える（地平線方式なら裏も塞がる）: 薄い範囲だけ立ち、外側は空いたまま
    lv::Sector thin;
    thin.Add(lv::RangeMask(0.60f, 0.65f, 0.5f));
    CHECK_MSG(thin.Visibility() > 0.9f, "薄い遮蔽物の外側は空く: %.3f", thin.Visibility());
}

void Test_Misc()
{
    CHECK_MSG(std::fabs(lv::Thickness(0.3f, 0.01f, 10.0f) - 0.4f) < 1e-6f, "厚み = near + scale z");
    CHECK_MSG(lv::Thickness(0.0f, 0.0f, 1.0f) == 0.1f && lv::Thickness(0.3f, 0.01f, 1000.0f) == 0.8f, "0.1..0.8 に丸める");
    for (int i = 0; i < 500; ++i)
    {
        const float a = i * 2.399963f, z = 1.0f - 2.0f * (i + 0.5f) / 500.0f, r = std::sqrt(1.0f - z * z);
        const float v[3] = {r * std::cos(a), r * std::sin(a), z};
        float e[2], d[3];
        lv::OctEncode(v, e);
        // t8 は 8 ビットの UNORM
        for (float& c : e) c = std::round((c * 0.5f + 0.5f) * 255.0f) / 255.0f * 2.0f - 1.0f;
        lv::OctDecode(e, d);
        CHECK_MSG(v[0] * d[0] + v[1] * d[1] + v[2] * d[2] > 0.9998f, "八面体の往復（8 ビット）%d", i);
    }
    CHECK_MSG(lv::ConeCos(1.0f) == 0.0f && lv::ConeCos(0.0f) == 1.0f, "円錐: 全部見える = 90 度 / 何も見えない = 0 度");
    CHECK_MSG(lv::TemporalAlpha(0.0f, 0.92f) == 1.0f, "履歴が無ければ今の値だけ（カット直後に残光が出ない）");
    CHECK_MSG(std::fabs(lv::TemporalAlpha(3.0f, 0.92f) - 0.25f) < 1e-6f && std::fabs(lv::TemporalAlpha(100.0f, 0.92f) - 0.08f) < 1e-6f, "若い履歴は単純平均");
}

void Test_PrevSize()
{
    for (int full : {1280, 1281, 857, 33})
        for (int i = -3; i < full / 2 + 3; ++i)
        {
            const float q = static_cast<float>(i) + 0.37f;
            CHECK_MSG(lv::PrevHalfPixel(q, full, full) == q, "同じ大きさなら 1 ビットも変わらない（%d, %d）", full, i);
        }
    // 1.0 → 0.67 倍とその逆、奇数を含む。画面の同じ位置（uv）を指し、行って戻ると元の番号になる
    const int sizes[][2] = {{1280, 858}, {858, 1280}, {1280, 857}, {857, 1280}, {721, 483}, {483, 721}, {1281, 1280}};
    for (const auto& s : sizes)
        for (int i = 0; i < (s[0] + 1) / 2; ++i)
        {
            const float q = static_cast<float>(i) + 0.25f;
            const float r = lv::PrevHalfPixel(q, s[0], s[1]);
            const double uv0 = (2.0 * q + 0.5) / s[0], uv1 = (2.0 * r + 0.5) / s[1];
            CHECK_MSG(std::fabs(uv0 - uv1) < 1e-6, "uv が同じ %d -> %d, %d", s[0], s[1], i);
            CHECK_MSG(std::fabs(lv::PrevHalfPixel(r, s[1], s[0]) - q) < 1e-3f, "往復 %d -> %d, %d", s[0], s[1], i);
            CHECK_MSG(r > -0.5f && r < static_cast<float>((s[1] + 1) / 2), "範囲の中 %d -> %d, %d", s[0], s[1], i);
        }
}

void Test_Wiring()
{
    namespace sv2 = dx12e::shadingv2;
    CHECK_MSG(sv2::WithBentNormalAo(7u, true) == (7u | sv2::kFlagBentNormalAo) && sv2::WithBentNormalAo(0x7Fu, false) == 0x3Fu, "ビットの付け外し");
    CHECK_MSG((sv2::kFlagBentNormalAo & sv2::kFlagMask) != 0u, "シェーダが読むマスクの中");
    const std::string brdf = ReadFile("shaders/forward/BrdfV2.hlsli");
    CHECK_MSG(brdf.find("UNO_V2_FLAG_BENT_NORMAL_AO = 1u << 6") != std::string::npos, "HLSL のビット 6");
    const std::string hlsl = ReadFile("shaders/screenspace/SSILVB.hlsl");
    CHECK_MSG(hlsl.find("clamp(g_thick.x + g_thick.y * z, 0.1, 0.8)") != std::string::npos, "厚みの式が HLSL と同じ");
    CHECK_MSG(hlsl.find("0.25 * (cosN + 2.0 * h * sinN - cos(2.0 * h - n))") != std::string::npos, "積分の式が HLSL と同じ");
    CHECK_MSG(hlsl.find("q + (q + 0.25) * (float2(g_prevSize.xy - g_size.xy) / float2(g_size.xy))") != std::string::npos, "履歴の番号の式が HLSL と同じ");
    const std::string render = ReadFile("src/core/ApplicationRender.cpp");
    CHECK_MSG(render.find("&& viewSupportsScreenSpace && !useSsilvb") != std::string::npos, "SSILVB のフレームは GTAO を走らせない");
    CHECK_MSG(render.find("ssgiCfg.enabled && ssGiReady && !useSsilvb") != std::string::npos, "SSILVB のフレームは SSGI を走らせない");
}
} // namespace

int main()
{
    Test_Cdf();
    Test_Mask();
    Test_Misc();
    Test_PrevSize();
    Test_Wiring();
    std::printf("ssilvb_math_test: %d 件中 %d 件 失敗\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
