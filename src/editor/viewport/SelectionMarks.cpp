#include "editor/viewport/SelectionMarks.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"
#include "editor/UiMotion.h"
#include "editor/UiWidgets.h"
#include "renderer/Camera.h"
#include "renderer/Mesh.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>   // ImHashStr
#pragma warning(pop)

#include "gui/ImGuizmo.h"

using namespace DirectX;

namespace dx12e::selmarks
{
namespace gg = dx12e::theme::gg;

namespace
{

// ---- 1 エンティティの外接矩形 ------------------------------------------------------------------------------------------
struct Box
{
    bool   valid = false;       // メッシュの AABB を持ち、8 つの角が全部カメラの前にある
    XMFLOAT3 mn{}, mx{};        // ワールドの AABB
    V2     corner[8];           // 画面（物理 px）
    bool   ok[8] = {};
    Rect   rect;                // 8 つの角の画面上の外接矩形（物理 px）
};

// ワールドの AABB（メッシュ単位の AABB の 8 つの角を変換して合わせる。頂点は回さない）。持たない / 空なら false。
bool WorldAabb(const entt::registry& reg, entt::entity e, XMFLOAT3& outMin, XMFLOAT3& outMax)
{
    const auto* mr = reg.try_get<MeshRenderer>(e);
    if (!mr || mr->meshes.empty()) return false;
    const XMMATRIX world = ComputeWorldMatrix(reg, e);
    XMVECTOR mn = XMVectorReplicate(1e30f), mx = XMVectorReplicate(-1e30f);
    bool any = false;
    for (size_t mi = 0; mi < mr->meshes.size(); ++mi)
    {
        const Mesh* mesh = mr->meshes[mi];
        if (!mesh) continue;
        XMMATRIX mw = world;
        if (mi < mr->meshNodeTransforms.size()) mw = XMLoadFloat4x4(&mr->meshNodeTransforms[mi]) * world;
        const XMFLOAT3 lmn = mesh->GetAABBMin(), lmx = mesh->GetAABBMax();
        for (int i = 0; i < 8; ++i)
        {
            const XMVECTOR w = XMVector3TransformCoord(XMVectorSet((i & 1) ? lmx.x : lmn.x, (i & 2) ? lmx.y : lmn.y, (i & 4) ? lmx.z : lmn.z, 1.0f), mw);
            mn = XMVectorMin(mn, w); mx = XMVectorMax(mx, w); any = true;
        }
    }
    if (!any) return false;
    XMStoreFloat3(&outMin, mn); XMStoreFloat3(&outMax, mx);
    return std::isfinite(outMin.x + outMin.y + outMin.z + outMax.x + outMax.y + outMax.z);
}

Box BuildBox(const entt::registry& reg, entt::entity e, const XMMATRIX& viewProj, const FrameParams& fp)
{
    Box b;
    if (!reg.valid(e) || !WorldAabb(reg, e, b.mn, b.mx)) return b;
    bool allOk = true;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (int i = 0; i < 8; ++i)
    {
        const XMVECTOR c = XMVector4Transform(XMVectorSet((i & 1) ? b.mx.x : b.mn.x, (i & 2) ? b.mx.y : b.mn.y, (i & 4) ? b.mx.z : b.mn.z, 1.0f), viewProj);
        const float w = XMVectorGetW(c);
        b.ok[i] = w > 1e-3f;
        if (!b.ok[i]) { allOk = false; continue; }
        b.corner[i] = {fp.vpX + (XMVectorGetX(c) / w * 0.5f + 0.5f) * fp.vpW, fp.vpY + (0.5f - XMVectorGetY(c) / w * 0.5f) * fp.vpH};
        x0 = (std::min)(x0, b.corner[i].x); y0 = (std::min)(y0, b.corner[i].y);
        x1 = (std::max)(x1, b.corner[i].x); y1 = (std::max)(y1, b.corner[i].y);
    }
    // 角がカメラの後ろに回る（近づきすぎ・内側にいる）ときは外接矩形が定まらない → 描かない（輪郭だけ）
    b.valid = allOk && std::isfinite(x0 + y0 + x1 + y1);
    if (b.valid) b.rect = {x0, y0, x1, y1};
    return b;
}

// ---- 状態（フレームをまたぐのは段と、フェードの id だけ）------------------------------------------------------------------------
struct State
{
    Tier        tier = Tier::XS;
    bool        hasPrev = false;
    entt::entity key = entt::null;
    bool        multi = false;
    Stats       stats;
};
State g_state;

ImU32 Col(const ImVec4& c, float aMul)
{
    ImVec4 v = c;
    v.w *= std::clamp(aMul, 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(v);
}

ImVec2 ToIm(V2 v) { return ImVec2(v.x, v.y); }

// UTF-8 の文字の途中で切らずに maxBytes まで
std::string Truncate(const std::string& s, size_t maxBytes)
{
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "...";
}

// 札の大きさ（文字 + 余白）。中心を渡して矩形にする。
Rect LabelRect(const std::string& text, V2 center)
{
    const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
    const float padX = ui::PxF(5.0f), padY = ui::PxF(2.0f);
    const float w = ts.x + padX * 2.0f, h = ts.y + padY * 2.0f;
    return {center.x - w * 0.5f, center.y - h * 0.5f, center.x + w * 0.5f, center.y + h * 0.5f};
}

// 札: 地 dimLabelBg + 1px の暗い縁 dimLabelEdge（背景の輝度に関係なく常に付ける）+ 文字（Mono）。
void DrawLabel(ImDrawList* dl, const Rect& r, const std::string& text, float alpha)
{
    if (alpha <= 0.003f) return;
    const float one = ui::PxF(1.0f);
    dl->AddRectFilled(ToIm({r.x0, r.y0}), ToIm({r.x1, r.y1}), Col(gg::kViewport.labelBg, alpha));
    dl->AddRect(ToIm({r.x0 - one, r.y0 - one}), ToIm({r.x1 + one, r.y1 + one}), Col(gg::kChrome.playKeyline, alpha), 0.0f, 0, one);
    dl->AddText(ImVec2(r.x0 + ui::PxF(5.0f), r.y0 + ui::PxF(2.0f)), Col(gg::kGraphitePalette.text, alpha), text.c_str());
}

} // namespace

void ResetState()
{
    g_state = State{};
}

Stats LastStats()
{
    if (ImGui::GetCurrentContext() == nullptr) return Stats{};
    if (g_state.stats.frame < 0 || ImGui::GetFrameCount() - g_state.stats.frame > 2) return Stats{};
    return g_state.stats;
}

void Draw(entt::registry& reg, const EditorContext& ctx, const Camera& camera, const FrameParams& fp)
{
    namespace anim = ui::anim;
    State& s = g_state;
    Stats st;
    st.frame = ImGui::GetFrameCount();
    st.selected = static_cast<int>(ctx.selectedEntities.size());

    // フェードの id（ImGui の窓に属さない。状態は ui::anim が持つ）
    static const ImGuiID idTombo = ImHashStr("SelMarks.tombo"), idDim = ImHashStr("SelMarks.dim"), idEdgeLabel = ImHashStr("SelMarks.edgeLabel"),
                         idBelow = ImHashStr("SelMarks.belowLabel"), idName = ImHashStr("SelMarks.nameLabel"), idCount = ImHashStr("SelMarks.countLabel");
    auto fadeOut = [&]() {
        anim::Animate(idTombo, 0.0f, anim::dur::kTomboDraw.ms, anim::dur::kTomboDraw.curve);
        anim::Animate(idDim, 0.0f, anim::dur::kSelectionSlide.ms, anim::dur::kSelectionSlide.curve);
        anim::Animate(idEdgeLabel, 0.0f, anim::dur::kSelectionSlide.ms, anim::dur::kSelectionSlide.curve);
        anim::Animate(idBelow, 0.0f, anim::dur::kSelectionSlide.ms, anim::dur::kSelectionSlide.curve);
        anim::Animate(idName, 0.0f, anim::dur::kSelectionSlide.ms, anim::dur::kSelectionSlide.curve);
        anim::Animate(idCount, 0.0f, anim::dur::kSelectionSlide.ms, anim::dur::kSelectionSlide.curve);
    };
    auto finish = [&]() { s.stats = st; };

    const bool enabled = ctx.vpPrefs.selectionMarks && !fp.gameView;
    if (!enabled || ctx.selectedEntities.empty() || ctx.selectedEntity == entt::null || fp.vpW <= 1.0f || fp.vpH <= 1.0f)
    {
        s.hasPrev = false; s.key = entt::null;
        fadeOut();
        finish();
        return;
    }

    const XMMATRIX vpm = camera.GetViewProjMatrix();
    const float dpi = (std::max)(0.25f, ui::Scale());
    const bool multi = ctx.selectedEntities.size() >= 2;

    // 外接矩形: 単一 = 主の AABB の 8 角。複数 = 選択ぶんの外接矩形の和（上限あり。主は必ず入れる）。
    Box primary = BuildBox(reg, ctx.selectedEntity, vpm, fp);
    Rect comp = primary.rect;
    bool haveComp = primary.valid;
    if (multi)
    {
        int used = 0;
        for (entt::entity e : ctx.selectedEntities)
        {
            if (e == ctx.selectedEntity) continue;
            if (++used > kMaxCompositeEntities) break;
            const Box b = BuildBox(reg, e, vpm, fp);
            if (!b.valid) continue;
            if (!haveComp) { comp = b.rect; haveComp = true; }
            else { comp.x0 = (std::min)(comp.x0, b.rect.x0); comp.y0 = (std::min)(comp.y0, b.rect.y0); comp.x1 = (std::max)(comp.x1, b.rect.x1); comp.y1 = (std::max)(comp.y1, b.rect.y1); }
        }
    }
    if (!haveComp || (!multi && !primary.valid))
    {
        s.hasPrev = false; s.key = entt::null;   // 持たない（ライト・空など）/ カメラの後ろ: 輪郭（アイコンの輪）だけ
        fadeOut();
        finish();
        return;
    }

    // ---- 段 ----
    if (s.key != ctx.selectedEntity || s.multi != multi) s.hasPrev = false;
    const float shortLogical = ShortSide(comp) / dpi;
    s.tier = ClassifyTier(shortLogical, s.tier, s.hasPrev);
    s.hasPrev = true; s.key = ctx.selectedEntity; s.multi = multi;
    const Plan plan = MakePlan(static_cast<int>(ctx.selectedEntities.size()), s.tier, fp.hideLabels, true, fp.gameView);

    // ---- 寸法線（L のみ）----
    const float offPx = ui::PxF(static_cast<float>(gg::kGgSpec.deco.tomboSelOffset));
    EdgeChoice edge;
    if (!multi && primary.valid)
    {
        const float inset = ui::PxF(16.0f);
        const Rect fit{fp.vpX + inset, fp.vpY + inset, fp.vpX + fp.vpW - inset, fp.vpY + fp.vpH - inset};
        edge = ChooseDimEdge(primary.corner, primary.ok, fit, ui::PxF(32.0f));
    }
    // 辺の実寸（AABB の辺 = その軸の幅）。kBoxEdges は 4 本ずつ x / y / z の順
    float edgeLenM = 0.0f;
    if (edge.valid)
    {
        const int ax = EdgeAxis(edge.edge);
        edgeLenM = ax == 0 ? primary.mx.x - primary.mn.x : ax == 1 ? primary.mx.y - primary.mn.y : primary.mx.z - primary.mn.z;
    }
    const bool showDim = plan.dimLine && edge.valid;
    const bool showEdgeLabel = showDim && plan.dimLabel;
    const bool showBelowLabel = !multi && plan.dimLabel && !showDim;   // M、または L で収まる辺が無いとき

    st.tier = s.tier;
    st.shortSideLogical = shortLogical;
    st.tombo = plan.tombo ? 4 : 0;
    st.dimLines = showDim ? 1 : 0;
    st.dimLengthMeters = showDim ? edgeLenM : 0.0f;
    st.dimLabels = (showEdgeLabel || showBelowLabel) ? 1 : 0;
    st.nameLabels = (plan.nameLabel && primary.valid) ? 1 : 0;
    st.countLabels = plan.countLabel ? 1 : 0;

    // ---- フェード（段の切り替えは 120ms のクロスフェード、トンボの描き込みは 160ms）----
    const auto labelDur = [](bool on) { return on ? anim::dur::kTomboDraw.ms : anim::dur::kSelectionSlide.ms; };   // 戻すときは tomboDraw
    const float growth = anim::Animate(idTombo, plan.tombo ? 1.0f : 0.0f, anim::dur::kTomboDraw.ms, anim::dur::kTomboDraw.curve);
    const float aDim   = anim::Animate(idDim, showDim ? 1.0f : 0.0f, labelDur(showDim), anim::dur::kSelectionSlide.curve);
    const float aEdge  = anim::Animate(idEdgeLabel, showEdgeLabel ? 1.0f : 0.0f, labelDur(showEdgeLabel), anim::dur::kSelectionSlide.curve);
    const float aBelow = anim::Animate(idBelow, showBelowLabel ? 1.0f : 0.0f, labelDur(showBelowLabel), anim::dur::kSelectionSlide.curve);
    const float aName  = anim::Animate(idName, st.nameLabels ? 1.0f : 0.0f, labelDur(st.nameLabels != 0), anim::dur::kSelectionSlide.curve);
    const float aCount = anim::Animate(idCount, st.countLabels ? 1.0f : 0.0f, labelDur(st.countLabels != 0), anim::dur::kSelectionSlide.curve);

    ImDrawList* dl = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
    dl->PushClipRect(ImVec2(fp.vpX, fp.vpY), ImVec2(fp.vpX + fp.vpW, fp.vpY + fp.vpH), true);
    ui::PushMono();
    const float one = ui::PxF(1.0f);
    const float labelInset = ui::PxF(4.0f);
    const Rect labelBounds{fp.vpX + labelInset, fp.vpY + labelInset, fp.vpX + fp.vpW - labelInset, fp.vpY + fp.vpH - labelInset};

    // トンボ（予算 06）: 外接矩形の外へ 8、腕 10。ビューポートがフォーカス外なら accentDim。
    if (growth > 0.003f)
    {
        const bool focused = ctx.focusedPanel == EditorContext::Panel::None;
        const ImU32 colTombo = Col(focused ? gg::kGraphitePalette.accent : gg::kChrome.accentDim, 1.0f);
        TomboArm arms[4];
        MakeTombo(comp, offPx, ui::PxF(static_cast<float>(gg::kGgSpec.deco.tomboSelArm)), growth, arms);
        const float thick = ui::PxF(1.5f);
        for (const TomboArm& a : arms)
        {
            const ImVec2 pts[3] = {ToIm(a.alongX), ToIm(a.corner), ToIm(a.alongY)};
            dl->AddPolyline(pts, 3, colTombo, ImDrawFlags_None, thick);
        }
    }

    // 寸法線（45° の端記号）と札。札は常に画面に水平で、寸法線の中点から法線方向へ。
    if (!multi && primary.valid && edge.valid && (aDim > 0.003f || aEdge > 0.003f))
    {
        const V2 n = OutwardNormal(edge.p0, edge.p1, primary.rect.Center());
        const float dimOff = offPx + ui::PxF(static_cast<float>(gg::kGgSpec.deco.tomboSelOffset));   // トンボの腕（外 8）の外側へもう 8（トンボと重ならない）
        const V2 a = edge.p0 + n * dimOff, b = edge.p1 + n * dimOff;
        if (aDim > 0.003f)
        {
            const ImU32 colDim = Col(gg::kViewport.dimLine, aDim);
            const V2 d = (b - a) * (1.0f / (std::max)(1e-3f, Len(b - a)));
            const float ext = ui::PxF(3.0f), tick = ui::PxF(4.0f);
            dl->AddLine(ToIm(edge.p0 + n * ui::PxF(2.0f)), ToIm(a + n * ext), colDim, one);   // 補助線（辺から寸法線まで）
            dl->AddLine(ToIm(edge.p1 + n * ui::PxF(2.0f)), ToIm(b + n * ext), colDim, one);
            dl->AddLine(ToIm(a), ToIm(b), colDim, one);
            const V2 t = (d + n) * 0.70710678f;   // 45° の端記号
            dl->AddLine(ToIm(a - t * tick), ToIm(a + t * tick), colDim, one);
            dl->AddLine(ToIm(b - t * tick), ToIm(b + t * tick), colDim, one);
        }
        if (aEdge > 0.003f)
        {
            const float len = edgeLenM;
            char buf[48];
            std::snprintf(buf, sizeof(buf), len < 100.0f ? "%.2f m" : "%.0f m", static_cast<double>(len));
            const Rect probe = LabelRect(buf, {0.0f, 0.0f});
            const V2 c = LabelCenter((a + b) * 0.5f, n, probe.W(), probe.H(), ui::PxF(6.0f));
            DrawLabel(dl, ClampRectInto(LabelRect(buf, c), labelBounds), buf, aEdge);
        }
    }
    // 単一選択の寸法の札（辺に載らない段）: 外接矩形の下。幅 × 高さ × 奥行き（m）
    if (!multi && primary.valid && aBelow > 0.003f)
    {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%.2f x %.2f x %.2f m", static_cast<double>(primary.mx.x - primary.mn.x),
                      static_cast<double>(primary.mx.y - primary.mn.y), static_cast<double>(primary.mx.z - primary.mn.z));
        const Rect probe = LabelRect(buf, {0.0f, 0.0f});
        const V2 c{primary.rect.Center().x, primary.rect.y1 + offPx + ui::PxF(6.0f) + probe.H() * 0.5f};
        DrawLabel(dl, ClampRectInto(LabelRect(buf, c), labelBounds), buf, aBelow);
    }
    // 複数選択: 主の名前の札（主の外接矩形の左上の上）と、右下の件数の札「×N」
    if (multi)
    {
        if (primary.valid && aName > 0.003f)
        {
            const auto* nt = reg.try_get<NameTag>(ctx.selectedEntity);
            const std::string name = Truncate((nt && !nt->name.empty()) ? nt->name : std::string("Entity"), 40);
            const Rect probe = LabelRect(name, {0.0f, 0.0f});
            const V2 c{primary.rect.x0 + probe.W() * 0.5f, primary.rect.y0 - ui::PxF(4.0f) - probe.H() * 0.5f};
            DrawLabel(dl, ClampRectInto(LabelRect(name, c), labelBounds), name, aName);
        }
        if (aCount > 0.003f)
        {
            char buf[24];
            std::snprintf(buf, sizeof(buf), "\xC3\x97%d", static_cast<int>(ctx.selectedEntities.size()));   // ×N
            const Rect probe = LabelRect(buf, {0.0f, 0.0f});
            const V2 c{comp.x1 + offPx - probe.W() * 0.5f, comp.y1 + offPx + ui::PxF(4.0f) + probe.H() * 0.5f};
            DrawLabel(dl, ClampRectInto(LabelRect(buf, c), labelBounds), buf, aCount);
        }
    }
    ui::PopMono();
    dl->PopClipRect();
    finish();
}

void DrawInViewport(entt::registry& reg, const EditorContext& ctx, const Camera* camera, f32 vpX, f32 vpY, f32 vpW, f32 vpH, bool toolActive)
{
    if (!camera) return;
    const ImGuiIO& io = ImGui::GetIO();
    FrameParams fp;
    fp.vpX = vpX; fp.vpY = vpY; fp.vpW = vpW; fp.vpH = vpH;
    const bool cameraOp = io.MouseDown[ImGuiMouseButton_Right] || io.MouseDown[ImGuiMouseButton_Middle]
                          || (io.KeyAlt && io.MouseDown[ImGuiMouseButton_Left]) || ctx.flyMode;
    const bool sunDrag = ImGui::IsKeyDown(ImGuiKey_L) && !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift;   // LightHandles と同じ条件
    fp.hideLabels = cameraOp || sunDrag || toolActive || ImGuizmo::IsUsing();
    Draw(reg, ctx, *camera, fp);
}

} // namespace dx12e::selmarks
