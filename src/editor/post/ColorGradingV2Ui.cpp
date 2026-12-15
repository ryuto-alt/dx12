#include "editor/post/ColorGradingV2Ui.h"

#include "editor/PropertyGrid.h"
#include "editor/UiWidgets.h"
#include "editor/EditorTheme.h"

#include <imgui.h>

namespace dx12e::ui
{
namespace
{
// 1 項目 = R / G / B の 3 行。行の ID はラベル文字列なので、項目名 + 軸でラベルを変える。
bool Rgb3(const char* const labels[3], DirectX::XMFLOAT3& v, float mn, float mx, const char* fmt, const char* tip)
{
    bool ch = false;
    ch |= pg::SliderFloat(labels[0], &v.x, mn, mx, fmt, nullptr, tip);
    ch |= pg::SliderFloat(labels[1], &v.y, mn, mx, fmt, nullptr, nullptr);
    ch |= pg::SliderFloat(labels[2], &v.z, mn, mx, fmt, nullptr, nullptr);
    return ch;
}

void DrawRegion(const char* id, DirectX::XMFLOAT3& sat, DirectX::XMFLOAT3& con, DirectX::XMFLOAT3& gam,
                DirectX::XMFLOAT3& gain, DirectX::XMFLOAT3& off)
{
    if (!pg::Begin(id)) return;
    static const char* const kSat[3]  = { "彩度 R", "彩度 G", "彩度 B" };
    static const char* const kCon[3]  = { "コントラスト R", "コントラスト G", "コントラスト B" };
    static const char* const kGam[3]  = { "ガンマ R", "ガンマ G", "ガンマ B" };
    static const char* const kGain[3] = { "ゲイン R", "ゲイン G", "ゲイン B" };
    static const char* const kOff[3]  = { "オフセット R", "オフセット G", "オフセット B" };
    Rgb3(kSat, sat, 0.0f, 2.0f, "%.3f", "0 で無彩色、1 で変化なし（AP1 の輝度を軸に混ぜる）");
    Rgb3(kCon, con, 0.2f, 2.5f, "%.3f", "0.18（中間灰）を軸に傾ける");
    Rgb3(kGam, gam, 0.2f, 3.0f, "%.3f", "1 より大きいと明るい側へ寄る");
    Rgb3(kGain, gain, 0.0f, 3.0f, "%.3f", "掛け算");
    Rgb3(kOff, off, -0.2f, 0.2f, "%.4f", "足し算（シーンのリニア値）");
    pg::End();
}
} // namespace

void DrawColorGradingV2(PostProcessSettings& pp)
{
    if (!ui::CollapsingHeader("カラーグレーディング V2（Combine-LUT）", 0)) return;

    if (pg::Begin("##cgv2master"))
    {
        pg::Checkbox("有効", &pp.cgV2On, "オンにすると、白の補正・グレーディング・トーンマップを 32x32x32 の LUT にまとめて 1 回で適用する。"
                                          "既定の値のままなら絵は変わらない");
        static const char* const kWb[] = { "白の補正（光源の色を打ち消す）", "色温度（絵全体をその色へ寄せる）" };
        pg::Combo("色温度モード", &pp.wbMode, kWb, 2, "6500K・Tint 0 が変化なし");
        pg::SliderFloat("温度 K", &pp.wbTempK, 1500.0f, 15000.0f, "%.0f", nullptr, "ケルビン。6500 が基準");
        pg::SliderFloat("Tint", &pp.wbTint, -1.0f, 1.0f, "%.3f", nullptr, "＋でマゼンタ側、−で緑側");
        pg::End();
    }

    if (ImGui::BeginTabBar("##cgv2tabs"))
    {
        if (ImGui::BeginTabItem("Global"))
        {
            DrawRegion("##cgv2g", pp.ccGlobalSaturation, pp.ccGlobalContrast, pp.ccGlobalGamma, pp.ccGlobalGain, pp.ccGlobalOffset);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Shadows"))
        {
            DrawRegion("##cgv2s", pp.ccShadowsSaturation, pp.ccShadowsContrast, pp.ccShadowsGamma, pp.ccShadowsGain, pp.ccShadowsOffset);
            if (pg::Begin("##cgv2sw"))
            {
                pg::SliderFloat("影の上限", &pp.ccShadowsMax, 0.0f, 0.5f, "%.3f", nullptr, "この輝度より暗い所が Shadows（滑らかに切り替わる）");
                pg::End();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Midtones"))
        {
            DrawRegion("##cgv2m", pp.ccMidtonesSaturation, pp.ccMidtonesContrast, pp.ccMidtonesGamma, pp.ccMidtonesGain, pp.ccMidtonesOffset);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Highlights"))
        {
            DrawRegion("##cgv2h", pp.ccHighlightsSaturation, pp.ccHighlightsContrast, pp.ccHighlightsGamma, pp.ccHighlightsGain, pp.ccHighlightsOffset);
            if (pg::Begin("##cgv2hw"))
            {
                pg::SliderFloat("光の下限", &pp.ccHighlightsMin, 0.2f, 2.0f, "%.3f", nullptr, "この輝度から Highlights が効き始める");
                pg::SliderFloat("光の上限", &pp.ccHighlightsMax, 0.3f, 4.0f, "%.3f", nullptr, "この輝度で Highlights が全開");
                pg::End();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    if (ImGui::SmallButton("グレーディング V2 を既定へ戻す"))
    {
        PostProcessSettings d;
        pp.cgV2On = d.cgV2On; pp.wbMode = d.wbMode; pp.wbTempK = d.wbTempK; pp.wbTint = d.wbTint;
        pp.ccGlobalSaturation = d.ccGlobalSaturation; pp.ccGlobalContrast = d.ccGlobalContrast; pp.ccGlobalGamma = d.ccGlobalGamma;
        pp.ccGlobalGain = d.ccGlobalGain; pp.ccGlobalOffset = d.ccGlobalOffset;
        pp.ccShadowsSaturation = d.ccShadowsSaturation; pp.ccShadowsContrast = d.ccShadowsContrast; pp.ccShadowsGamma = d.ccShadowsGamma;
        pp.ccShadowsGain = d.ccShadowsGain; pp.ccShadowsOffset = d.ccShadowsOffset;
        pp.ccMidtonesSaturation = d.ccMidtonesSaturation; pp.ccMidtonesContrast = d.ccMidtonesContrast; pp.ccMidtonesGamma = d.ccMidtonesGamma;
        pp.ccMidtonesGain = d.ccMidtonesGain; pp.ccMidtonesOffset = d.ccMidtonesOffset;
        pp.ccHighlightsSaturation = d.ccHighlightsSaturation; pp.ccHighlightsContrast = d.ccHighlightsContrast; pp.ccHighlightsGamma = d.ccHighlightsGamma;
        pp.ccHighlightsGain = d.ccHighlightsGain; pp.ccHighlightsOffset = d.ccHighlightsOffset;
        pp.ccShadowsMax = d.ccShadowsMax; pp.ccHighlightsMin = d.ccHighlightsMin; pp.ccHighlightsMax = d.ccHighlightsMax;
    }
}
} // namespace dx12e::ui
