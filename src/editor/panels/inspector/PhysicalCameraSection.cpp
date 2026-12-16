// インスペクターの節: PhysicalCamera（物理カメラ。W3-B6 / PI-04）。登録は InspectorSectionList.inc の lane-B ブロック。
//   センサ・焦点距離・F 値・シャッター・ISO から EV100 を出し、ポストの「露出モード: カメラ」・被写界深度・モーションブラーを駆動する。
//   付いていない / 無効なカメラは従来どおり（描画もシーンのバイト列も不変）。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/PhysicalCamera.h"
#include "renderer/PhysicalCameraMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace dx12e
{

bool InspPhysicalCameraApplies(const entt::registry& reg, const EditorContext& ctx)
{
    const entt::entity e = ctx.selectedEntity;
    if (e == entt::null || !reg.valid(e)) return false;
    return reg.all_of<PhysicalCameraComponent>(e) || reg.all_of<CameraComponent>(e);
}

void DrawPhysicalCamera(InspectorSectionCtx& c)
{
    entt::registry& reg = c.reg;
    EditorContext&  ctx = c.ctx;
    const entt::entity e = ctx.selectedEntity;
    if (e == entt::null || !reg.valid(e)) return;

    if (!reg.all_of<PhysicalCameraComponent>(e))
    {
        if (ui::v2::Button("物理カメラを付ける"))
        {
            reg.emplace<PhysicalCameraComponent>(e);
            ctx.undoSystem.PushCommand(std::make_unique<AddComponentCommand<PhysicalCameraComponent>>(&reg, e, PhysicalCameraComponent{}, "PhysicalCamera"));
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("センサ・焦点距離・F 値・シャッター・ISO を持たせる。ポストの露出モードを「カメラ」にすると EV100 がここから決まる");
        return;
    }

    static InspectorPanel::EditState<PhysicalCameraComponent> s_edit;
    const EditorUiIcons* ic = ctx.icons;
    static const char* const kHeader = "物理カメラ（PhysicalCamera）";
    const bool open = IconHeader(ic, ic ? ic->entCamera : 0, kHeader);
    const bool removed = ComponentRemoveMenu<PhysicalCameraComponent>(reg, ctx, e, "PhysicalCamera");
    if (!open || removed) return;

    BeginEdit(reg, e, s_edit);
    PhysicalCameraComponent& pc = reg.get<PhysicalCameraComponent>(e);
    bool changed = false, active = false;

    if (pg::Begin("PhysicalCamera"))
    {
        changed |= pg::Checkbox("有効 Enabled", &pc.enabled, "OFF（既定）のときは描画に一切影響しない");

        // センサ（プリセット）
        struct Sensor { const char* name; float w, h; };
        static const Sensor kSensors[] = { { "フルサイズ 36 x 24", 36.0f, 24.0f }, { "Super 35 24.89 x 18.66", 24.89f, 18.66f },
                                           { "APS-C 23.6 x 15.7", 23.6f, 15.7f }, { "マイクロフォーサーズ 17.3 x 13", 17.3f, 13.0f } };
        int sIdx = -1;
        for (int i = 0; i < 4; ++i)
            if (std::fabs(pc.sensorW - kSensors[i].w) < 0.01f && std::fabs(pc.sensorH - kSensors[i].h) < 0.01f) sIdx = i;
        static const char* const sNames[] = { kSensors[0].name, kSensors[1].name, kSensors[2].name, kSensors[3].name };
        int pick = (sIdx >= 0) ? sIdx : 0;
        if (pg::Combo(sIdx >= 0 ? "センサ Sensor" : "センサ Sensor（カスタム）", &pick, sNames, 4, "センサの大きさ。画角と被写界深度のボケの大きさに効く"))
        {
            pc.sensorW = kSensors[pick].w; pc.sensorH = kSensors[pick].h; changed = true;
        }
        changed |= pg::Float("センサ幅 mm", &pc.sensorW, 0.1f, 1.0f, 100.0f, "%.2f", &active);
        changed |= pg::Float("センサ高 mm", &pc.sensorH, 0.1f, 1.0f, 100.0f, "%.2f", &active);
        changed |= pg::Float("焦点距離 mm", &pc.focalMm, 0.5f, 4.0f, 1200.0f, "%.1f", &active);
        changed |= pg::Float("F 値", &pc.fStop, 0.05f, 0.7f, 64.0f, "%.1f", &active, "小さいほど明るく、ボケが大きい");
        // シャッターは 1/N 秒で入力（N を動かす）
        float denom = 1.0f / (std::max)(pc.shutterS, 1e-6f);
        if (pg::Float("シャッター 1/N 秒", &denom, 1.0f, 0.1f, 32000.0f, "1/%.0f", &active, "1/60 なら N = 60。長いほど明るく、動きのブラーが強い"))
        {
            pc.shutterS = 1.0f / (std::max)(denom, 0.1f); changed = true;
        }
        changed |= pg::Float("ISO", &pc.iso, 10.0f, 6.0f, 409600.0f, "%.0f", &active);
        changed |= pg::Float("合焦距離 m", &pc.focusDist, 0.05f, 0.05f, 100000.0f, "%.2f", &active, "ビュー距離（カメラからの前方向の距離）");
        changed |= pg::Checkbox("露出を駆動", &pc.driveExposure, "ポストの露出モードが「カメラ」のとき、EV100 をここから決める");
        changed |= pg::Checkbox("被写界深度を駆動", &pc.driveDof, "F 値・焦点距離・センサ高・合焦距離をポストの被写界深度へ渡す（DoF の ON / OFF はポスト側）");
        changed |= pg::Checkbox("モーションブラーを駆動", &pc.driveMotionBlur, "強度 = シャッター秒 x fps（180 度 = 0.5）");
        pg::End();
    }

    // 画角と EV100（読み取り）
    const double vfov = pcam::VFovRad(pc.sensorH, pc.focalMm) * 180.0 / pcam::kPi;
    const double hfov = 2.0 * std::atan(pc.sensorW / (2.0 * pc.focalMm)) * 180.0 / pcam::kPi;
    const double ev = pcam::Ev100(pc.fStop, pc.shutterS, pc.iso);
    ImGui::Text("EV100 = %.2f   画角 垂直 %.1f° / 水平 %.1f°", ev, vfov, hfov);
    // EV メーター（-6〜24 の帯。色は無彩色〜青系だけ。黄色は使わない）
    {
        const float t = static_cast<float>(std::clamp((ev + 6.0) / 30.0, 0.0, 1.0));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = ui::PxF(6.0f);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImGuiCol_FrameBg), h * 0.5f);
        dl->AddRectFilled(p, ImVec2(p.x + w * t, p.y + h), ImGui::GetColorU32(ImGuiCol_SliderGrab), h * 0.5f);
        ImGui::Dummy(ImVec2(w, h + ui::PxF(4.0f)));
    }
    if (reg.all_of<CameraComponent>(e))
    {
        if (ImGui::SmallButton("画角を CameraComponent へ反映"))
        {
            CameraComponent& cam = reg.get<CameraComponent>(e);
            cam.fovDegrees = static_cast<float>(vfov);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("カメラの視野角（垂直 FOV）を、このセンサと焦点距離から出した値にする。一度だけ書き込む（常時の連動はしない）");
    }
    EndEdit(reg, ctx, e, s_edit, changed, active, "PhysicalCamera");
}

} // namespace dx12e
