// 時間方向アップスケーラ（DLSS）の純関数テスト（renderer/UpscalerMath.h。GPU 不要）。
//
// 守る不変条件:
//   (A) ジッタの位相数は 8 ×（出力/内部）²（DLAA 8 / Quality 18 / Performance 32）で、下限 8・上限 72（W2: UltraPerf 3.0 倍の 72 位相）。
//   (B) テクスチャのミップバイアスは log2(内部/出力) - 1.0（DLAA でも -1.0。適用は DLSS のフレームだけ）。
//   (C) NDC のジッタ → 内部解像度のピクセルへの変換が TaaJitter.h の規約（jx = 2*hx/W, jy = -2*hy/H）の逆になっている。
//   (D) 品質モードの公称倍率と文字列の往復。
// 実行: ctest --output-on-failure

#include "renderer/UpscalerMath.h"
#include "renderer/TaauMath.h"
#include "renderer/TaaSettings.h"
#include "renderer/TaaJitter.h"

#include <cmath>
#include <cstdio>

using namespace dx12e;

namespace
{
int g_failures = 0;
int g_checks   = 0;

void Check(bool ok, const char* what)
{
    ++g_checks;
    if (!ok) { ++g_failures; std::printf("FAIL: %s\n", what); }
}
bool feq(float a, float b, float tol = 1e-4f) { return std::fabs(a - b) <= tol; }
} // namespace

int main()
{
    using namespace dx12e::upscale;

    // (A) 位相数
    Check(JitterPhaseCount(1920, 1920) == 8,  "DLAA は 8 位相");
    Check(JitterPhaseCount(1280, 1920) == 18, "Quality(1.5x) は 18 位相");
    Check(JitterPhaseCount(960, 1920) == 32,  "Performance(2x) は 32 位相");
    Check(JitterPhaseCount(1114, 1920) >= 23 && JitterPhaseCount(1114, 1920) <= 24, "Balanced(≒1.72x) は 24 前後");
    Check(JitterPhaseCount(640, 1920) == 72,  "UltraPerf(3.0x) は 72 位相（上限に届く）");
    Check(JitterPhaseCount(400, 1920) == 72,  "上限 72");
    Check(JitterPhaseCount(0, 1920) == 8,     "0 除算しない");

    // (B) ミップバイアス
    {
        const float p0[3] = {1, 2, 3}, f0[3] = {0, 0, 1}, p1[3] = {1, 2, 12.9f}, p2[3] = {1, 2, 13.1f};
        const float f30[3] = {0.5f, 0, 0.8660254f}, f45[3] = {0.7071068f, 0, 0.7071068f};
        Check(!IsCameraCut(p0, f0, p1, f30), "9.9m と 30 度はカットではない");
        Check(IsCameraCut(p0, f0, p2, f0) && IsCameraCut(p0, f0, p0, f45), "10m 超 / 40 度超はカット");
    }
    Check(feq(TextureMipBias(1920, 1920), -1.0f), "DLAA は -1.0");
    Check(feq(TextureMipBias(1280, 1920), -1.585f, 1e-3f), "Quality(1.5x) は -1.585");
    Check(feq(TextureMipBias(1114, 1920), -1.786f, 2e-3f), "Balanced は -1.786");
    Check(feq(TextureMipBias(960, 1920), -2.0f), "Performance は -2.0");
    Check(feq(TextureMipBias(3840, 1920), 0.0f), "2x スーパーサンプリングは log2(2)-1 = 0（clamp しない）");
    Check(TextureMipBias(0, 1920) == 0.0f && TextureMipBias(1920, 0) == 0.0f, "0 除算しない");

    // (C) ジッタのピクセル変換は ComputeTaaJitterNdc の逆
    for (u32 i = 0; i < 32; ++i)
    {
        const u32 w = 1280, h = 720;
        const TaaJitterNdc j = ComputeTaaJitterNdc(i, w, h, 1.0f);
        const JitterPx p = NdcJitterToPixels(j.x, j.y, w, h);
        const float hx = HaltonRadicalInverse(i + 1, 2) - 0.5f;
        const float hy = HaltonRadicalInverse(i + 1, 3) - 0.5f;
        Check(feq(p.x, hx) && feq(p.y, hy), "NDC → ピクセルはハルトン値（-0.5..0.5）に戻る");
        Check(p.x >= -0.5f && p.x <= 0.5f && p.y >= -0.5f && p.y <= 0.5f, "ジッタは ±0.5px 以内");
    }

    // (D) 品質モード
    u32 rw = 0, rh = 0;
    NominalRenderSize(1920, 1080, DlssQuality::Quality, rw, rh);
    Check(rw == 1280 && rh == 720, "Quality 1080p → 1280x720");
    NominalRenderSize(1920, 1080, DlssQuality::Performance, rw, rh);
    Check(rw == 960 && rh == 540, "Performance 1080p → 960x540");
    NominalRenderSize(1920, 1080, DlssQuality::Dlaa, rw, rh);
    Check(rw == 1920 && rh == 1080, "DLAA は等倍");
    NominalRenderSize(20, 20, DlssQuality::Performance, rw, rh);
    Check(rw == 16 && rh == 16, "最小 16px");
    for (int q = 0; q < 4; ++q)
    {
        DlssQuality back{};
        Check(ParseQuality(QualityName(static_cast<DlssQuality>(q)), back) && static_cast<int>(back) == q, "名前の往復");
    }
    DlssQuality dummy{};
    Check(!ParseQuality("ultra", dummy), "知らない名前は false");
    Check(ClampQuality(9) == DlssQuality::Performance && ClampQuality(-3) == DlssQuality::Dlaa, "範囲外は丸める");

    // (E) W2-BD-B0: Kind::Taau と PlanRenderSizes（Application::ComputeRenderSizes と同じ結果）
    Check(static_cast<int>(Kind::Taa) == 0 && static_cast<int>(Kind::Dlss) == 1 && static_cast<int>(Kind::Taau) == 2, "Kind の値");
    {
        RenderPlanIn in;
        in.dispW = 1920; in.dispH = 1080;
        // 空間スケール（ComputeRenderSizes の非 DLSS の枝）
        in.kind = Kind::Taa; in.renderScale = 1.0f;
        RenderPlanOut o = PlanRenderSizes(in);
        Check(o.renderW == 1920 && o.renderH == 1080 && o.postW == 1920 && o.postH == 1080, "renderScale=1 は等倍");
        in.renderScale = 0.5f;
        o = PlanRenderSizes(in);
        Check(o.renderW == 960 && o.renderH == 540 && o.postW == 960 && o.postH == 540, "空間スケールはポスト = 内部");
        in.renderScale = 0.01f;   // 0.25 へ clamp
        o = PlanRenderSizes(in);
        Check(o.renderW == 480 && o.renderH == 270, "renderScale の下限 0.25");
        in.renderScale = 5.0f;    // 1.0 へ clamp
        o = PlanRenderSizes(in);
        Check(o.renderW == 1920 && o.renderH == 1080, "renderScale の上限 1.0");
        in.dispW = 20; in.dispH = 20; in.renderScale = 0.25f;
        o = PlanRenderSizes(in);
        Check(o.renderW == 16 && o.renderH == 16, "内部の最小 16");
        in.dispW = 0; in.dispH = 0;
        o = PlanRenderSizes(in);
        Check(o.renderW == 16 && o.postW == 16, "0 は 1 に丸めて最小 16");
        // DLSS: ポスト = 表示、内部 = NGX の答え
        in = RenderPlanIn{};
        in.dispW = 1920; in.dispH = 1080; in.kind = Kind::Dlss; in.dlssRenderW = 1280; in.dlssRenderH = 720; in.renderScale = 0.5f;
        o = PlanRenderSizes(in);
        Check(o.renderW == 1280 && o.renderH == 720 && o.postW == 1920 && o.postH == 1080, "DLSS は空間スケールを使わない");
        in.dlssRenderW = 4; in.dlssRenderH = 4;
        o = PlanRenderSizes(in);
        Check(o.renderW == 16 && o.renderH == 16, "DLSS の内部も最小 16");
        // TAAU: ポスト = 表示、内部 = 表示 × taauScale
        in = RenderPlanIn{};
        in.dispW = 1920; in.dispH = 1080; in.kind = Kind::Taau; in.taauScale = 0.67f; in.renderScale = 0.5f;
        o = PlanRenderSizes(in);
        Check(o.renderW == 1286 && o.renderH == 724 && o.postW == 1920 && o.postH == 1080, "TAAU 0.67 → 1286x724（renderScale は使わない）");
        in.taauScale = 9.0f;
        o = PlanRenderSizes(in);
        Check(o.renderW == 1920 && o.renderH == 1080, "TAAU は表示を超えない");
        // 既定の TaaV2 は quality 0 / 実体は 44 バイトでパディング無し（SceneSettingsHash が pod で畳む）
        const TaaV2 v2{};
        Check(v2.quality == 0 && v2.taauScale == 0.67f && sizeof(TaaV2) == 44, "TaaV2 の既定と大きさ");
        Check(PlanRenderSizes(RenderPlanIn{}).renderW == 16, "既定の入力でも落ちない");
    }

    std::printf("UpscalerMathTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
