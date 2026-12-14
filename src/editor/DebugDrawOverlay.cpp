// D5: debug.text / debug.text2d の重ね描き。中身は DebugDrawOverlay.h の冒頭を参照。
#include "editor/DebugDrawOverlay.h"

#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/LightMath.h"
#include "renderer/Camera.h"
#include "core/DebugDrawQueue.h"

#include <imgui.h>
#include <DirectXMath.h>

namespace dx12e
{

namespace lm = lightmath;

void DebugDrawOverlayFrame(EditorContext& ctx, Camera* camera)
{
    const DebugDrawQueue* q = ctx.debugDraw;
    if (!q || !q->Enabled() || q->texts().empty() || !camera) return;
    if (ctx.viewportW <= 1.0f || ctx.viewportH <= 1.0f) return;

    const float vpX = ctx.viewportX, vpY = ctx.viewportY, vpW = ctx.viewportW, vpH = ctx.viewportH;
    DirectX::XMFLOAT4X4 viewProj{};
    DirectX::XMStoreFloat4x4(&viewProj, camera->GetViewProjMatrix());
    ImDrawList* dl = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
    dl->PushClipRect(ImVec2(vpX, vpY), ImVec2(vpX + vpW, vpY + vpH), true);

    for (const DebugDrawQueue::Text& t : q->texts())
    {
        ImVec2 p;
        if (t.screen)
            p = ImVec2(vpX + theme::PxF(t.pos.x), vpY + theme::PxF(t.pos.y));   // DPI: 論理 px → 物理 px
        else
        {
            DirectX::XMFLOAT2 s{};
            if (!lm::WorldToScreen(viewProj, t.pos, vpX, vpY, vpW, vpH, s)) continue;
            p = ImVec2(s.x, s.y);
        }
        const ImU32 col = IM_COL32(static_cast<int>(t.color.x * 255.0f), static_cast<int>(t.color.y * 255.0f),
                                   static_cast<int>(t.color.z * 255.0f), 255);
        const ImVec2 sz = ImGui::CalcTextSize(t.msg.c_str());
        // 読みやすさのための影（背景に溶けないように 1px の黒）
        dl->AddRectFilled(ImVec2(p.x - 2.0f, p.y - 1.0f), ImVec2(p.x + sz.x + 2.0f, p.y + sz.y + 1.0f), IM_COL32(0, 0, 0, 120));
        dl->AddText(p, col, t.msg.c_str());
    }
    dl->PopClipRect();
}

} // namespace dx12e
