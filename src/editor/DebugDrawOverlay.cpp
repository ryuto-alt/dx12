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
        // 文字色は Lua が指定した値（内容を表す色）。不透明で描く。
        const ImU32 col = ImGui::ColorConvertFloat4ToU32(ImVec4(t.color.x, t.color.y, t.color.z, 1.0f));
        const ImVec2 sz = ImGui::CalcTextSize(t.msg.c_str());
        // 読みやすさのための影（背景に溶けないように、テーマの最背面色を半透明で敷く）
        ImVec4 shade = theme::Bg0;
        shade.w = 0.47f;
        dl->AddRectFilled(ImVec2(p.x - 2.0f, p.y - 1.0f), ImVec2(p.x + sz.x + 2.0f, p.y + sz.y + 1.0f), ImGui::ColorConvertFloat4ToU32(shade));
        dl->AddText(p, col, t.msg.c_str());
    }
    dl->PopClipRect();
}

} // namespace dx12e
