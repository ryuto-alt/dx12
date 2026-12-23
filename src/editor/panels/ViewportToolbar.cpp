#include "editor/panels/ViewportToolbar.h"
#include "editor/QualityPresetUi.h"
#include "renderer/QualityPreset.h"

#include "core/AtomicFile.h"
#include "core/Logger.h"
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/UiWidgets.h"
#include "editor/UiV2Editor.h"
#include "editor/UiMotion.h"    // アクティブツールの下線のスライド（kToolUnderline）
#include "editor/EditorCommandTable.h"
#include "gui/VirtualInputImGui.h"   // dx12_imgui_find 用アンカー
#include "ecs/components/GridPlane.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "renderer/Camera.h"
#include "scene/Scene.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui_internal.h>
#pragma warning(pop)

#include <algorithm>
#include <format>
#include <string>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace dx12e
{

namespace th = dx12e::theme;
using namespace DirectX;

namespace
{
constexpr const char* kViewModeLabels[] = {
    "ライティング", "デプス", "法線", "ラフネス", "メタリック", "AO", "ワイヤ", "ライト複雑度", "クラスタ境界",
};
constexpr int kViewModeCount = static_cast<int>(sizeof(kViewModeLabels) / sizeof(kViewModeLabels[0]));
static_assert(kViewModeCount == vp::kViewModeCount, "ビューモードのラベル表と ViewportLogic.h の個数が食い違っている");

ImU32 U32(const ImVec4& c) { return ImGui::GetColorU32(c); }
ImU32 U32A(const ImVec4& c, float a) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * a)); }

// ポップオーバーの共通スタイル（Begin の前に Push / End の後に Pop）
void PushPopoverStyle()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ui::Px(12.0f, 10.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ui::Px(6.0f, 7.0f));
}
void PopPopoverStyle() { ImGui::PopStyleVar(2); }

// ポップオーバー内の見出し行（淡い小さな文字）
void PopoverLabel(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

XMFLOAT3 WorldPosOf(entt::registry& reg, entt::entity e)
{
    XMFLOAT3 p{ 0, 0, 0 };
    if (reg.valid(e) && reg.all_of<Transform>(e))
        XMStoreFloat3(&p, ComputeWorldMatrix(reg, e).r[3]);
    return p;
}
} // namespace

f32 ViewportToolbar::HeightPx(const EditorContext& ctx)
{
    if (ui::v2e::On()) return ctx.vpPrefs.barVisible ? th::Px(ui::v2e::v2::Metrics().tabH) : 0.0f;   // UI v2: 帯 = タブ帯と同じ高さ（42 / 詰め 36）
    return ctx.vpPrefs.barVisible ? th::Px(kBarHeight) : 0.0f;
}

namespace
{
// ドックに入っていない浮き窓（設定・ノードグラフなど）が操作中か。そのとき viewport の浮きパーツは最前面へ出ない（窓の上に被らないように）。
bool FloatingToolWindowFocused()
{
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImGuiWindow* w = g.NavWindow ? g.NavWindow->RootWindow : nullptr;
    if (!w || !w->WasActive) return false;
    if (w->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_ChildMenu | ImGuiWindowFlags_NoNav)) return false;
    return w->DockNode == nullptr && !w->DockIsActive;
}

// ---------------------------------------------------------------------------
// UI v2: シーンビューの上に重ねる表示（定規・Play 中の黄の枠と「Play 中」の札）。入力は取らない（NoInputs）。
//   定規 = 上辺と左辺の 22px の帯。目盛りは「カメラの注視点が地面（y=0）と交わる点」を原点にして、地面の X / Z を 1 / 5 / 10 m… 刻みで写したもの
//   （正確な測量ではなく、見ている範囲の大きさを知る目安。正射 / 2D でも同じ式で点を投影するだけ）。
// ---------------------------------------------------------------------------
void DrawViewportOverlayV2(const EditorContext& ctx, const Camera* camera, bool isPlaying)
{
    namespace v2e = ui::v2e;
    if (ctx.viewportW < 8.0f || ctx.viewportH < 8.0f) return;
    const ImVec2 pos(ctx.viewportX, ctx.viewportY), size(ctx.viewportW, ctx.viewportH);   // 16:9 の絵（定規・Play の枠はこの矩形）
    // 窓はパネル全体（帯を含む）。座標の札を帯の中へ置けるようにする。
    const bool havePanel = ctx.panelW > 0.0f && ctx.panelH > 0.0f;
    const ImVec2 ppos = havePanel ? ImVec2(ctx.panelX, ctx.panelY) : pos, psize = havePanel ? ImVec2(ctx.panelW, ctx.panelH) : size;
    ImGui::SetNextWindowPos(ppos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(psize, ImGuiCond_Always);
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##ViewportHud", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    if (!FloatingToolWindowFocused() && !ui::v2e::FloatingToolOpen()) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());   // シーンのパネルをクリックしても定規が隠れないように（浮き窓の上には出ない）
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 mx(pos.x + size.x, pos.y + size.y);

    if (isPlaying)
    {
        // 黄の外枠 2px + 札「Play 中」（左上）+ FPS の札（右上）。一時停止中は枠を弱い色に。
        const bool paused = ctx.paused;
        const float t = v2e::PF(2.0f);
        const ImU32 fc = paused ? v2e::U(v2e::tok::kWarn) : v2e::U(v2e::tok::kAcc);
        v2e::paint::StrokeRRect(dl, v2e::R(pos, mx), v2e::paint::Corners{}, t, v2e::paint::StrokeAlign::Inside, fc);
        const char* tag = paused ? "一時停止" : "Play 中";
        ui::PushBold();
        const ImVec2 ts = ImGui::CalcTextSize(tag);
        const float pad = v2e::PF(10.0f), h = v2e::PF(26.0f);
        const ImVec2 tmn(pos.x + t, pos.y + t), tmx(pos.x + t + pad * 2.0f + ts.x, pos.y + t + h);
        dl->AddRectFilled(tmn, tmx, fc, 0.0f);
        dl->AddText(ImVec2(tmn.x + pad, std::floor((tmn.y + tmx.y - ts.y) * 0.5f + 0.5f)), v2e::U(v2e::tok::kOnAcc), tag);
        ui::PopBold();
        const std::string fbStr = std::format("{:.0f} FPS  {:.1f} ms", static_cast<double>(ImGui::GetIO().Framerate),
                      ImGui::GetIO().Framerate > 0.0f ? static_cast<double>(1000.0f / ImGui::GetIO().Framerate) : 0.0);
        const char* fb = fbStr.c_str();
        ui::PushMono();
        const ImVec2 fs = ImGui::CalcTextSize(fb);
        const ImVec2 fmn(mx.x - t - v2e::PF(12.0f) - fs.x - v2e::PF(12.0f), pos.y + t + v2e::PF(8.0f)), fmx(mx.x - t - v2e::PF(12.0f), fmn.y + v2e::PF(26.0f));
        v2e::Plate(dl, fmn, fmx, 6.0f, v2e::tok::kS1, v2e::tok::kLineHair, 0.9f);
        dl->AddText(ImVec2(fmn.x + v2e::PF(12.0f), std::floor((fmn.y + fmx.y - fs.y) * 0.5f + 0.5f)), v2e::U(v2e::tok::kT2), fb);
        ui::PopMono();
        ImGui::End();
        ImGui::PopStyleVar(3);
        return;
    }

    if (camera)
    {
        const bool ortho = camera->IsOrthographic();
        const float rh = ortho ? v2e::PF(22.0f) : 0.0f;   // 定規は平行投影（2D / 上・前・横）だけ。透視では出さない（目盛りが不等間隔になって壊れて見えるため）
        const XMFLOAT3 cp = camera->GetPosition();
        ui::PushMono();
        if (ortho)
        {
            const ImU32 bg = v2e::UA(0x1F2328FF, 0.92f), line = v2e::U(0x3A424CFF), txt = v2e::U(0x9AA6B3FF);
            dl->AddRectFilled(pos, ImVec2(mx.x, pos.y + rh), bg);
            dl->AddRectFilled(pos, ImVec2(pos.x + rh, mx.y), bg);
            dl->AddLine(ImVec2(pos.x, pos.y + rh), ImVec2(mx.x, pos.y + rh), line);
            dl->AddLine(ImVec2(pos.x + rh, pos.y), ImVec2(pos.x + rh, mx.y), line);

            // 平行投影では世界の長さ → 画面の長さが一様。カメラ位置とそこから各軸へ 1 進めた点を写して、
            // 横方向・縦方向に最も効く世界軸（X / Y / Z）を選び、等間隔の目盛りを引く。
            const XMMATRIX vp = camera->GetViewProjMatrix();
            auto screenOf = [&](const XMFLOAT3& w, float& sx, float& sy)
            {
                const XMVECTOR c = XMVector4Transform(XMVectorSet(w.x, w.y, w.z, 1.0f), vp);
                const float iw = XMVectorGetW(c) != 0.0f ? 1.0f / XMVectorGetW(c) : 1.0f;
                sx = pos.x + (XMVectorGetX(c) * iw * 0.5f + 0.5f) * size.x;
                sy = pos.y + (0.5f - XMVectorGetY(c) * iw * 0.5f) * size.y;
            };
            float ox, oy;
            screenOf(cp, ox, oy);
            float dxA[3], dyA[3];
            for (int a = 0; a < 3; ++a)
            {
                XMFLOAT3 q = cp;
                (&q.x)[a] += 1.0f;
                float qx, qy;
                screenOf(q, qx, qy);
                dxA[a] = qx - ox;
                dyA[a] = qy - oy;
            }
            int hAxis = 0;
            for (int a = 1; a < 3; ++a) if (std::fabs(dxA[a]) > std::fabs(dxA[hAxis])) hAxis = a;
            int vAxis = (hAxis == 0) ? 1 : 0;
            for (int a = 0; a < 3; ++a) if (a != hAxis && std::fabs(dyA[a]) > std::fabs(dyA[vAxis])) vAxis = a;
            // 1-2-5 の刻み。隣り合う目盛りが 72px 以上離れる最小のもの
            auto niceStep = [&](float pxPerUnit)
            {
                const float want = v2e::PF(72.0f) / std::max(pxPerUnit, 1e-6f);
                const float p10 = std::pow(10.0f, std::floor(std::log10(want)));
                for (const float m : {1.0f, 2.0f, 5.0f, 10.0f}) if (m * p10 >= want) return m * p10;
                return 10.0f * p10;
            };
            auto fmt = [](char* b, size_t n, float v) { *std::format_to_n(b, static_cast<std::ptrdiff_t>(n) - 1, "{:g}", static_cast<double>(std::fabs(v) < 1e-6f ? 0.0f : v)).out = '\0'; };

            if (std::fabs(dxA[hAxis]) > 1e-4f)
            {
                const float ppu = std::fabs(dxA[hAxis]), step = niceStep(ppu), base = (&cp.x)[hAxis];
                const float v0 = base + (pos.x + rh - ox) / dxA[hAxis], v1 = base + (mx.x - ox) / dxA[hAxis];
                const float lo = std::min(v0, v1), hi = std::max(v0, v1);
                dl->PushClipRect(ImVec2(pos.x + rh, pos.y), ImVec2(mx.x, pos.y + rh), true);
                for (float v = std::ceil(lo / step) * step; v <= hi && hi - lo < step * 400.0f; v += step)
                {
                    const float sx = std::floor(ox + (v - base) * dxA[hAxis]) + 0.5f;
                    dl->AddLine(ImVec2(sx, pos.y + rh * 0.55f), ImVec2(sx, pos.y + rh), line);
                    char nb[16];
                    fmt(nb, sizeof(nb), v);
                    dl->AddText(ImVec2(sx + v2e::PF(3.0f), pos.y + std::floor((rh * 0.5f - ImGui::GetTextLineHeight()) * 0.5f)), txt, nb);
                }
                dl->PopClipRect();
            }
            if (std::fabs(dyA[vAxis]) > 1e-4f)
            {
                const float ppu = std::fabs(dyA[vAxis]), step = niceStep(ppu), base = (&cp.x)[vAxis];
                const float v0 = base + (pos.y + rh - oy) / dyA[vAxis], v1 = base + (mx.y - oy) / dyA[vAxis];
                const float lo = std::min(v0, v1), hi = std::max(v0, v1);
                dl->PushClipRect(ImVec2(pos.x, pos.y + rh), ImVec2(pos.x + rh, mx.y), true);
                for (float v = std::ceil(lo / step) * step; v <= hi && hi - lo < step * 400.0f; v += step)
                {
                    const float sy = std::floor(oy + (v - base) * dyA[vAxis]) + 0.5f;
                    dl->AddLine(ImVec2(pos.x + rh * 0.55f, sy), ImVec2(pos.x + rh, sy), line);
                    char nb[16];
                    fmt(nb, sizeof(nb), v);
                    dl->AddText(ImVec2(pos.x + v2e::PF(2.0f), sy + v2e::PF(2.0f)), txt, nb);
                }
                dl->PopClipRect();
            }
            // 左上の角（定規の交点）
            dl->AddRectFilled(pos, ImVec2(pos.x + rh, pos.y + rh), v2e::U(0x2A3037FF));
        }
        // 左下: カメラ位置の札
        const std::string cbStr = std::format("X {:.1f}   Y {:.1f}   Z {:.1f}", static_cast<double>(cp.x), static_cast<double>(cp.y), static_cast<double>(cp.z));
        const char* cb = cbStr.c_str();
        const ImVec2 cs = ImGui::CalcTextSize(cb);
        // 帯が十分あれば帯の中（絵を隠さない）。無ければ絵の左下。パネルが狭くてカメラ速度の塊と並べないときは出さない。
        const float plateH = v2e::PF(26.0f), plateW = cs.x + v2e::PF(24.0f);
        const float botBand = (ppos.y + psize.y) - (pos.y + size.y);
        const bool inBand = vp::FitsInBand(botBand, plateH);
        const float cx0 = inBand ? ppos.x + v2e::PF(12.0f) : pos.x + rh + v2e::PF(12.0f);
        const float cy0 = inBand ? (pos.y + size.y) + std::floor((botBand - plateH) * 0.5f) : mx.y - v2e::PF(12.0f) - plateH;
        const bool roomy = psize.x >= plateW + v2e::PF(12.0f) * 3.0f + v2e::PF(150.0f);
        const ImVec2 cmn(cx0, cy0), cmx(cmn.x + plateW, cmn.y + plateH);
        if (roomy)
        {
            v2e::Plate(dl, cmn, cmx, 6.0f, v2e::tok::kS1, v2e::tok::kLineHair, 0.9f);
            dl->AddText(ImVec2(cmn.x + v2e::PF(12.0f), std::floor((cmn.y + cmx.y - cs.y) * 0.5f + 0.5f)), v2e::U(v2e::tok::kT2), cb);
        }
        ui::PopMono();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
}
} // namespace

// ---------------------------------------------------------------------------
// カメラ姿勢・ブックマーク
// ---------------------------------------------------------------------------
vp::CameraPose ViewportToolbar::CurrentPose(const Camera* camera) const
{
    vp::CameraPose p;
    const XMFLOAT3 pos = camera->GetPosition();
    p.pos[0] = pos.x; p.pos[1] = pos.y; p.pos[2] = pos.z;
    p.yaw = camera->GetYaw();
    p.pitch = camera->GetPitch();
    return p;
}

void ViewportToolbar::ApplyPose(Camera* camera, const vp::CameraPose& p)
{
    camera->SetPosition(XMFLOAT3(p.pos[0], p.pos[1], p.pos[2]));
    camera->SetYaw(p.yaw);        // 呼ぶ順は SetYaw → SetPitch（Camera.h の注記）
    camera->SetPitch(p.pitch);
}

void ViewportToolbar::SetAssetsDir(const std::string& assetsDir)
{
    namespace fs = std::filesystem;
    std::string s = assetsDir;
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    m_bookmarkPath.clear();
    m_bookmarksLoaded = false;
    m_bookmarks = vp::BookmarkSet{};
    if (s.empty()) return;
    const fs::path root = fs::path(s).parent_path();
    if (root.empty()) return;
    m_bookmarkPath = (root / ".dx12" / "viewport_bookmarks.txt").string();
}

void ViewportToolbar::LoadBookmarksIfNeeded()
{
    if (m_bookmarksLoaded) return;
    m_bookmarksLoaded = true;
    if (m_bookmarkPath.empty()) return;
    try
    {
        std::ifstream f(m_bookmarkPath);
        if (!f) return;
        std::stringstream ss;
        ss << f.rdbuf();
        m_bookmarks.Parse(ss.str());
    }
    catch (...) {}
}

void ViewportToolbar::PersistBookmarks() const
{
    if (m_bookmarkPath.empty()) return;
    try
    {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(m_bookmarkPath).parent_path(), ec);
        const auto wr = dx12e::atomicfile::WriteFile(std::filesystem::path(m_bookmarkPath), m_bookmarks.Serialize());
        if (!wr) Logger::Warn("ビューポートのブックマークの保存に失敗しました: {}", wr.error);
    }
    catch (...) {}
}

void ViewportToolbar::Hud(EditorContext& ctx, const std::string& text, f32 seconds) const
{
    ctx.vpHudText = text;
    ctx.vpHudTimer = seconds;
}

void ViewportToolbar::SaveBookmark(EditorContext& ctx, Camera* camera, int slot)
{
    if (slot < 1 || slot > vp::kBookmarkCount || !camera) return;
    LoadBookmarksIfNeeded();
    vp::Bookmark& b = m_bookmarks.slot[slot - 1];
    b.used = true;
    b.pose = CurrentPose(camera);
    b.fovDeg = ctx.vpPrefs.fovDeg;
    PersistBookmarks();
    ctx.Notify(ui::ToastKind::Success, "カメラブックマーク " + std::to_string(slot) + " に保存しました");
}

void ViewportToolbar::JumpBookmark(EditorContext& ctx, Camera* camera, int slot)
{
    if (slot < 1 || slot > vp::kBookmarkCount || !camera) return;
    LoadBookmarksIfNeeded();
    const vp::Bookmark& b = m_bookmarks.slot[slot - 1];
    if (!b.used)
    {
        ctx.Notify(ui::ToastKind::Info, "ブックマーク " + std::to_string(slot) + " は未保存です（Ctrl+" + std::to_string(slot) + " で保存）");
        return;
    }
    ctx.vpPrefs.fovDeg = b.fovDeg;
    m_tween.Start(CurrentPose(camera), b.pose, 0.42f);
    Hud(ctx, "ブックマーク " + std::to_string(slot));
}

// ---------------------------------------------------------------------------
// 毎フレームの更新
// ---------------------------------------------------------------------------
void ViewportToolbar::Update(EditorContext& ctx, Camera* camera, Scene* /*scene*/, bool isPlaying, f32 dt)
{
    if (ctx.vpHudTimer > 0.0f) ctx.vpHudTimer = std::max(0.0f, ctx.vpHudTimer - dt);
    if (isPlaying || !camera)
    {
        m_tween.Cancel();
        ctx.pendingBookmarkJump = ctx.pendingBookmarkSet = 0;
        m_haveLast = false;
        return;
    }

    if (ctx.pendingBookmarkSet)  { SaveBookmark(ctx, camera, ctx.pendingBookmarkSet);  ctx.pendingBookmarkSet = 0; }
    if (ctx.pendingBookmarkJump) { JumpBookmark(ctx, camera, ctx.pendingBookmarkJump); ctx.pendingBookmarkJump = 0; }

    // 手動のカメラ操作（右ドラッグ / 中ドラッグ / Alt オービット / ビュー上のホイール / 2D ビュー）が始まったら補間を止める
    const ImGuiIO& io = ImGui::GetIO();
    if (m_tween.running)
    {
        const bool manual = io.MouseDown[ImGuiMouseButton_Right] || io.MouseDown[ImGuiMouseButton_Middle]
                         || (io.KeyAlt && io.MouseDown[ImGuiMouseButton_Left])
                         || (io.MouseWheel != 0.0f && ctx.IsCursorInViewport(io.MousePos.x, io.MousePos.y))
                         || ctx.view2D || ctx.flyMode;
        if (manual) m_tween.Cancel();
        else ApplyPose(camera, m_tween.Step(dt));
    }

    // スナップ量・カメラ速度の変化 → 帯の右に一時表示（ゲーム絵に重ねず、帯の中で見せる）
    const f32 speed = camera->GetMoveSpeed();
    if (m_haveLast)
    {
        char buf[96];
        if (std::fabs(speed - m_lastSpeed) > 1e-4f)
        {
            std::snprintf(buf, sizeof(buf), "カメラ速度 %.1f m/s", static_cast<double>(speed));
            Hud(ctx, buf, 1.4f);
        }
        else if (ctx.snapTranslate != m_lastSnapT)
            Hud(ctx, "位置スナップ " + vp::FormatSnap(0, ctx.snapTranslate));
        else if (ctx.snapRotateDeg != m_lastSnapR)
            Hud(ctx, "回転スナップ " + vp::FormatSnap(1, ctx.snapRotateDeg));
        else if (ctx.snapScale != m_lastSnapS)
            Hud(ctx, "スケールスナップ " + vp::FormatSnap(2, ctx.snapScale));
        else if (ctx.snapAlways != m_lastSnapAlways)
            Hud(ctx, ctx.snapAlways ? "スナップ: 常に ON" : "スナップ: Ctrl 押下中だけ");
    }
    m_lastSpeed = speed;
    m_lastSnapT = ctx.snapTranslate; m_lastSnapR = ctx.snapRotateDeg; m_lastSnapS = ctx.snapScale;
    m_lastSnapAlways = ctx.snapAlways;
    m_haveLast = true;
}

// ---------------------------------------------------------------------------
// ビューキューブ
// ---------------------------------------------------------------------------
void ViewportToolbar::GoToFace(EditorContext& ctx, Camera* camera, Scene* scene, vp::CubeFace face)
{
    if (!camera || ctx.view2D) return;
    // 中心 = 選択の平均位置（無ければ今の視線の 10m 先）。距離は今のまま（近すぎ / 遠すぎは丸める）
    float pivot[3];
    float dist = 10.0f;
    const XMFLOAT3 cp = camera->GetPosition();
    const XMFLOAT3 fw = camera->GetForward();
    bool haveSel = false;
    if (scene && ctx.HasSelection())
    {
        auto& reg = scene->GetRegistry();
        XMFLOAT3 sum{ 0, 0, 0 };
        int n = 0;
        for (entt::entity e : ctx.selectedEntities)
        {
            if (!reg.valid(e) || !reg.all_of<Transform>(e)) continue;
            const XMFLOAT3 w = WorldPosOf(reg, e);
            sum.x += w.x; sum.y += w.y; sum.z += w.z;
            ++n;
        }
        if (n > 0)
        {
            pivot[0] = sum.x / n; pivot[1] = sum.y / n; pivot[2] = sum.z / n;
            const float dx = cp.x - pivot[0], dy = cp.y - pivot[1], dz = cp.z - pivot[2];
            dist = std::clamp(std::sqrt(dx * dx + dy * dy + dz * dz), 3.0f, 200.0f);
            haveSel = true;
        }
    }
    if (!haveSel)
    {
        pivot[0] = cp.x + fw.x * dist; pivot[1] = cp.y + fw.y * dist; pivot[2] = cp.z + fw.z * dist;
    }
    const vp::ViewAngles a = vp::LookAnglesFromFace(face, camera->GetYaw());
    m_tween.Start(CurrentPose(camera), vp::PoseLookingAt(pivot, dist, a.yaw, a.pitch), 0.35f);
    Hud(ctx, std::string(vp::CubeFaceLabel(face)) + " ビュー", 1.2f);
}

void ViewportToolbar::DrawViewCube(EditorContext& ctx, Camera* camera, Scene* scene, ImVec2 cubeMin, f32 size)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 center(cubeMin.x + size * 0.5f, cubeMin.y + size * 0.5f);
    // 立方体の半辺: 斜めから見たとき（対角がいちばん広い）でも枠内に収まるよう 0.30 倍
    const f32 scale = size * 0.33f;

    ImGui::SetCursorScreenPos(cubeMin);
    ImGui::InvisibleButton("##viewCube", ImVec2(size, size));
    vinput_gui::AnchorLastItem("button", "ビューキューブ");
    const bool hov = ImGui::IsItemHovered();

    vp::CubeQuad q[vp::kCubeFaceCount];
    vp::ProjectCube(camera->GetYaw(), camera->GetPitch(), scale, q);

    m_hoverFace = -1;
    if (hov)
    {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        m_hoverFace = vp::HitCubeFace(q, mp.x - center.x, mp.y - center.y);
    }

    // 奥 → 手前の順に描く（見えている面だけなので重ならないが、念のため）
    int order[vp::kCubeFaceCount];
    for (int i = 0; i < vp::kCubeFaceCount; ++i) order[i] = i;
    std::sort(order, order + vp::kCubeFaceCount, [&](int a, int b) { return q[a].depth > q[b].depth; });
    for (int oi = 0; oi < vp::kCubeFaceCount; ++oi)
    {
        const vp::CubeQuad& f = q[order[oi]];
        if (!f.visible) continue;
        const bool isHot = (m_hoverFace == order[oi]);
        ImVec2 pts[4];
        for (int k = 0; k < 4; ++k) pts[k] = ImVec2(center.x + f.x[k], center.y + f.y[k]);
        // 面の向きで明るさを変える（真上 / 前 / 横で階調が付く）。色の主張はしない（節度）
        const ImVec4 base = th::Bg3;
        const float shade = (f.face == vp::CubeFace::PosY) ? 1.25f : (f.face == vp::CubeFace::NegY) ? 0.8f : 1.0f;
        const ImVec4 fill = isHot ? th::WithAlpha(th::SelectionActive, 0.95f) : ImVec4(std::min(1.0f, base.x * shade), std::min(1.0f, base.y * shade), std::min(1.0f, base.z * shade), 0.97f);
        dl->AddConvexPolyFilled(pts, 4, U32(fill));
        dl->AddPolyline(pts, 4, U32(isHot ? th::Text : th::BorderStrong), ImDrawFlags_Closed, th::PxF(1.0f));
        // ラベル（面の大きさに合わせた小さな字。小さすぎる面には出さない）
        float minX = pts[0].x, maxX = pts[0].x, minY = pts[0].y, maxY = pts[0].y;
        for (int k = 1; k < 4; ++k) { minX = std::min(minX, pts[k].x); maxX = std::max(maxX, pts[k].x); minY = std::min(minY, pts[k].y); maxY = std::max(maxY, pts[k].y); }
        const float minDim = std::min(maxX - minX, maxY - minY);
        if (minDim > th::Px(11.0f))
        {
            const char* lb = vp::CubeFaceLabel(f.face);
            const float fs = std::clamp(minDim * 0.62f, th::Px(9.0f), th::Px(13.0f));
            ImFont* font = ImGui::GetFont();
            const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, lb);
            const ImVec2 c((minX + maxX) * 0.5f, (minY + maxY) * 0.5f);
            dl->AddText(font, fs, ImVec2(std::floor(c.x - ts.x * 0.5f + 0.5f), std::floor(c.y - ts.y * 0.5f + 0.5f)),
                        U32(isHot ? th::Text : th::TextMid), lb);
        }
    }

    if (hov && m_hoverFace >= 0)
    {
        ImGui::SetTooltip("%s ビュー（%s 側から見る）", vp::CubeFaceLabel(static_cast<vp::CubeFace>(m_hoverFace)),
                          m_hoverFace == 0 ? "+X" : m_hoverFace == 1 ? "-X" : m_hoverFace == 2 ? "+Y" : m_hoverFace == 3 ? "-Y" : m_hoverFace == 4 ? "+Z" : "-Z");
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && m_hoverFace >= 0)
        GoToFace(ctx, camera, scene, static_cast<vp::CubeFace>(m_hoverFace));
}

// ---------------------------------------------------------------------------
// 帯の描画
// ---------------------------------------------------------------------------
void ViewportToolbar::Render(EditorContext& ctx, Camera* camera, Scene* scene, bool& physicsDebugDraw, bool isPlaying,
                             ImVec2 nodePos, f32 nodeW, f32 barH)
{
    if (ui::v2e::On()) DrawViewportOverlayV2(ctx, camera, isPlaying);
    if (!ctx.vpPrefs.barVisible || barH <= 0.0f || nodeW < 8.0f) return;
    LoadBookmarksIfNeeded();

    const ImGuiViewport* mainVp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(nodePos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(nodeW, barH), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(mainVp->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ui::Px(6.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ui::Px(2.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, th::Bg1);
    ImGui::Begin("##ViewportBar", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    // 下端の区切り（3D の絵との境目）と、既定テーマでは光の線
    dl->AddLine(ImVec2(wp.x, wp.y + barH - 1.0f), ImVec2(wp.x + nodeW, wp.y + barH - 1.0f), U32(th::Border));
    ui::deco::EdgeLine(dl, ImVec2(wp.x, wp.y + barH - th::PxF(1.0f)), ImVec2(wp.x + nodeW, wp.y + barH - th::PxF(1.0f)), th::Text, 0.12f);

    const f32 btn = th::Px(th::size::kToolbarBtn);
    const f32 topPad = std::floor((barH - btn) * 0.5f);
    ImGui::SetCursorPosY(topPad);

    // ---- Play 中: 帯は同じ高さのまま、操作は出さない（Editor ⇄ Play で 3D の矩形を揺らさない）----
    if (isPlaying && ui::v2e::On())
    {
        // UI v2: 帯はタブ「03 ゲーム」だけ（黄の枠と「Play 中」の札は DrawViewportOverlayV2 が 3D の上に出す）。
        const float ty = wp.y + std::floor((barH - ImGui::GetTextLineHeight()) * 0.5f + 0.5f);
        ui::PushMono();
        dl->AddText(ImVec2(wp.x + ui::Px(18.0f), ty), ui::v2e::U(ui::v2e::tok::kT3), "03");
        ui::PopMono();
        ui::PushBold();
        dl->AddText(ImVec2(wp.x + ui::Px(46.0f), ty), ui::v2e::U(ui::v2e::tok::kT1), "ゲーム");
        ui::PopBold();
        ImGui::Dummy(ImVec2(ui::Px(46.0f) + ImGui::CalcTextSize("ゲーム").x, btn));   // SetCursorPosY の後に項目を置く（置かないと ImGui がエラーを出す）
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(4);
        return;
    }
    if (isPlaying)
    {
        ImGui::SetCursorPosY(std::floor((barH - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::SetCursorPosX(ui::Px(10.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, th::Good);
        ImGui::TextUnformatted(ICON_PLAY);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, ui::Px(8.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
        ImGui::TextUnformatted(ctx.paused ? "Play 中（一時停止）: 右ドラッグ + WASD でシーンビューを動かせます  ·  F1 で再開" : "Play 中");
        ImGui::PopStyleColor();
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(4);
        return;
    }

    bool compact = (nodeW < th::Px(980.0f));   // 狭いときはラベルを畳んでアイコンだけに（UI v2 の浮かぶ塊は下で幅から選び直す）
    // floatMode = UI v2 のシーン上に浮かぶ塊の中（SetCursorPos を使わず、区切り線も描かない。ポップオーバーは塊の端に揃えて開く）
    bool floatMode = false, popRight = false, popAbove = false;
    auto sameLine = [&](float gap = 2.0f) { ImGui::SameLine(0.0f, ui::Px(gap)); if (!floatMode) ImGui::SetCursorPosY(topPad); };
    auto sep = [&]()
    {
        if (floatMode) { ImGui::SameLine(0.0f, ui::Px(8.0f)); return; }
        ImGui::SameLine(0.0f, ui::Px(7.0f));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddLine(ImVec2(p.x, wp.y + barH * 0.5f - ui::Px(9.0f)), ImVec2(p.x, wp.y + barH * 0.5f + ui::Px(9.0f)), U32(th::BorderStrong));
        ImGui::SameLine(0.0f, ui::Px(9.0f));
        ImGui::SetCursorPosY(topPad);
    };
    // ポップオーバーを直前のボタンの真下に開く
    auto openUnder = [&](const char* popupId)
    {
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float gap = ui::Px(3.0f);
        ImGui::SetNextWindowPos(ImVec2(popRight ? mx.x : mn.x, popAbove ? mn.y - gap : mx.y + gap), ImGuiCond_Always,
                                ImVec2(popRight ? 1.0f : 0.0f, popAbove ? 1.0f : 0.0f));
        (void)popupId;
    };
    ImGui::SetCursorPosX(ui::Px(8.0f));

    // ===== 変形（移動 / 回転 / 拡縮 / 空間）=====
    // UI v2: 変形ツールは上のツールバー左の塊へ移した（見本の配置）。帯は「シーン」タブ + 表示系だけ。
    if (ui::v2e::On())
    {
        // タブ「02 シーン」（選択中）。ゲームタブは別のドックの窓なのでここでは出さない。
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ui::PushBold();
        const float tw = ImGui::CalcTextSize("シーン").x;
        ui::PopBold();
        ui::PushMono();
        dl->AddText(ImVec2(p.x + ui::Px(6.0f), wp.y + std::floor((barH - ImGui::GetTextLineHeight()) * 0.5f + 0.5f)), ui::v2e::U(ui::v2e::tok::kT3), "02");
        ui::PopMono();
        ui::PushBold();
        dl->AddText(ImVec2(p.x + ui::Px(34.0f), wp.y + std::floor((barH - ImGui::GetTextLineHeight()) * 0.5f + 0.5f)), ui::v2e::U(ui::v2e::tok::kT1), "シーン");
        ui::PopBold();
        ImGui::Dummy(ImVec2(ui::Px(34.0f) + tw + ui::Px(12.0f), btn));   // 次の部品が SameLine で続けられるよう、幅を持つ項目にする
    }
    else
    {
    // Graphite: 3 ツールの下線は 1 本が選択中のボタンへスライドする（kToolUnderline 160ms。ToolbarPanel と同じ）。ボタンごとの下線は描かせない。
    const bool slideUnderline = th::CurrentVariant() == th::Variant::Graphite;
    ui::anim::SetToolUnderlineHosted(slideUnderline);
    ImVec2 ulMin(0.0f, 0.0f), ulMax(0.0f, 0.0f);
    bool   ulHas = false;
    auto noteActive = [&](bool active)
    {
        if (!active) return;
        ulMin = ImGui::GetItemRectMin(); ulMax = ImGui::GetItemRectMax(); ulHas = true;
    };
    if (ui::IconButton("vpMove", ICON_MOVE, "移動  (W)", ctx.gizmoMode == GizmoMode::Translate, nullptr, btn))
        ctx.gizmoMode = GizmoMode::Translate;
    vinput_gui::AnchorLastItem("button", "ビュー:移動");
    noteActive(ctx.gizmoMode == GizmoMode::Translate);
    sameLine();
    if (ui::IconButton("vpRotate", ICON_ROTATE, "回転  (E)", ctx.gizmoMode == GizmoMode::Rotate, nullptr, btn))
        ctx.gizmoMode = GizmoMode::Rotate;
    vinput_gui::AnchorLastItem("button", "ビュー:回転");
    noteActive(ctx.gizmoMode == GizmoMode::Rotate);
    sameLine();
    if (ui::IconButton("vpScale", ICON_SCALE, "拡大縮小  (R)", ctx.gizmoMode == GizmoMode::Scale, nullptr, btn))
        ctx.gizmoMode = GizmoMode::Scale;
    vinput_gui::AnchorLastItem("button", "ビュー:拡縮");
    noteActive(ctx.gizmoMode == GizmoMode::Scale);
    ui::anim::SetToolUnderlineHosted(false);
    if (slideUnderline && ulHas)
    {
        const float x0 = ui::anim::AnimatePx(ImGui::GetID("##vpToolUnderlineX0"), ulMin.x + ui::Px(4.0f), ui::anim::dur::kToolUnderline);
        const float x1 = ui::anim::AnimatePx(ImGui::GetID("##vpToolUnderlineX1"), ulMax.x - ui::Px(4.0f), ui::anim::dur::kToolUnderline);
        ui::deco::NeedleBar(dl, ImVec2(x0, ulMax.y - th::AccentPx()), ImVec2(x1, ulMax.y), U32(th::Accent));
    }
    sameLine();
    if (ui::IconButton("vpSpace", ctx.gizmoLocalSpace ? ICON_SPACE_LOCAL : ICON_SPACE_WORLD,
                       ctx.gizmoLocalSpace ? "ローカル空間  (T で切替)" : "ワールド空間  (T で切替)", false, nullptr, btn))
        ctx.gizmoLocalSpace = !ctx.gizmoLocalSpace;
    vinput_gui::AnchorLastItem("button", "ビュー:空間");
    }   // else（従来の変形ボタン）

    // ===== スナップ =====
    auto blkSnap = [&]()
    {
        const int kind = ctx.gizmoMode == GizmoMode::Rotate ? 1 : ctx.gizmoMode == GizmoMode::Scale ? 2 : 0;
        const float cur = kind == 1 ? ctx.snapRotateDeg : kind == 2 ? ctx.snapScale : ctx.snapTranslate;
        const std::string val = vp::FormatSnap(kind, cur);
        if (ui::LabelDropdownButton("vpSnap", ICON_MAGNET, nullptr,
                                    ctx.snapAlways ? "スナップ（常に ON）: 量を変える" : "スナップ: Ctrl を押しながらドラッグで有効。量を変える",
                                    ctx.snapAlways, btn, val.c_str()))
            ImGui::OpenPopup("##vpSnapPop");
        vinput_gui::AnchorLastItem("button", "ビュー:スナップ");
        openUnder("##vpSnapPop");
        PushPopoverStyle();
        if (ImGui::BeginPopup("##vpSnapPop"))
        {
            PopoverLabel("位置スナップ（m）");
            for (int i = 0; i < vp::kSnapTranslateCount; ++i)
            {
                if (i) ImGui::SameLine();
                char id[24], lb[24];
                std::snprintf(id, sizeof(id), "t%d", i);
                std::snprintf(lb, sizeof(lb), "%g", static_cast<double>(vp::kSnapTranslate[i]));
                if (ui::Chip(id, lb, std::fabs(ctx.snapTranslate - vp::kSnapTranslate[i]) < 1e-5f, ui::Px(38.0f))) ctx.snapTranslate = vp::kSnapTranslate[i];
            }
            PopoverLabel("回転スナップ（度）");
            for (int i = 0; i < vp::kSnapRotateCount; ++i)
            {
                if (i) ImGui::SameLine();
                char id[24], lb[24];
                std::snprintf(id, sizeof(id), "r%d", i);
                std::snprintf(lb, sizeof(lb), "%g", static_cast<double>(vp::kSnapRotate[i]));
                if (ui::Chip(id, lb, std::fabs(ctx.snapRotateDeg - vp::kSnapRotate[i]) < 1e-5f, ui::Px(38.0f))) ctx.snapRotateDeg = vp::kSnapRotate[i];
            }
            PopoverLabel("スケールスナップ（倍率）");
            for (int i = 0; i < vp::kSnapScaleCount; ++i)
            {
                if (i) ImGui::SameLine();
                char id[24], lb[24];
                std::snprintf(id, sizeof(id), "s%d", i);
                std::snprintf(lb, sizeof(lb), "%g", static_cast<double>(vp::kSnapScale[i]));
                if (ui::Chip(id, lb, std::fabs(ctx.snapScale - vp::kSnapScale[i]) < 1e-5f, ui::Px(38.0f))) ctx.snapScale = vp::kSnapScale[i];
            }
            ImGui::Separator();
            ui::Checkbox("常にスナップ（Ctrl を押さなくても）##snapAlways", &ctx.snapAlways);
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // ===== ビューモード =====
    auto blkViewMode = [&]()
    {
        const int vm = std::clamp(ctx.vpPrefs.viewMode, 0, kViewModeCount - 1);
        if (ui::LabelDropdownButton("vpViewMode", ICON_SCAN_EYE, compact ? nullptr : kViewModeLabels[vm],
                                    "ビューモード（ライティング / デプス / 法線 / ワイヤ…。エディタ専用の表示で、ゲームの絵は変わらない）",
                                    vm != 0, btn))
            ImGui::OpenPopup("##vpViewModePop");
        vinput_gui::AnchorLastItem("button", "ビュー:モード");
        openUnder("##vpViewModePop");
        PushPopoverStyle();
        if (ImGui::BeginPopup("##vpViewModePop"))
        {
            const bool gbuf = scene && (scene->GetTaaSettings().enabled || scene->GetSsrSettings().enabled || scene->GetSsgiSettings().enabled);
            const bool ao = scene && scene->GetSSAOSettings().enabled;
            for (int i = 0; i < kViewModeCount; ++i)
            {
                bool ok = true;
                const char* need = nullptr;
                if (i >= 2 && i <= 4 && !gbuf) { ok = false; need = "TAA / SSR / SSGI のどれかを有効にすると使えます（G-Buffer が要る）"; }
                if (i == 5 && !ao) { ok = false; need = "SSAO を有効にすると使えます"; }
                ImGui::BeginDisabled(!ok);
                if (ImGui::Selectable(kViewModeLabels[i], vm == i, 0, ImVec2(ui::Px(180.0f), 0)))
                {
                    ctx.vpPrefs.viewMode = i;
                    ctx.clusterDebugMode = vp::ViewModeToClusterDebug(i);   // ライト複雑度 / クラスタ境界は既存のクラスタ診断へ（他のモードでは 0）
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndDisabled();
                if (!ok && need && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", need);
            }
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextFaint);
            ImGui::TextUnformatted("アンリットは未対応（描画にその切替が無い）");
            ImGui::PopStyleColor();
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // ===== 表示フラグ =====
    auto blkShow = [&]()
    {
        if (ui::LabelDropdownButton("vpShow", ICON_EYE, compact ? nullptr : "表示", "表示するもの（グリッド / ギズモ / アイコン / コリジョン…）", false, btn))
            ImGui::OpenPopup("##vpShowPop");
        vinput_gui::AnchorLastItem("button", "ビュー:表示");
        openUnder("##vpShowPop");
        PushPopoverStyle();
        if (ImGui::BeginPopup("##vpShowPop"))
        {
            {
                // W2-A5: 床グリッド。表示は設定（vpPrefs.grid.enabled）と GridPlane の有効の両方に効かせる（旧の経路と共通）。
                bool gridOn = ctx.vpPrefs.grid.enabled;
                if (scene)
                {
                    auto& reg = scene->GetRegistry();
                    for (auto [e, gp] : reg.view<GridPlane>().each()) { gridOn = gridOn && gp.enabled; break; }
                }
                if (ui::Checkbox("グリッド##vpGrid", &gridOn))
                {
                    ctx.vpPrefs.grid.enabled = gridOn;
                    if (scene)
                        for (auto [e, gp] : scene->GetRegistry().view<GridPlane>().each()) gp.enabled = gridOn;
                }
                ImGui::BeginDisabled(!gridOn);
                ui::Checkbox("線の間隔をスナップに合わせる##vpGridSnap", &ctx.vpPrefs.grid.snapLinked);
                PopoverLabel("グリッドの濃さ");
                ImGui::SetNextItemWidth(ui::Px(230.0f));
                ui::SliderFloat("##vpGridOpacity", &ctx.vpPrefs.grid.opacity, 0.0f, 1.0f, "%.2f");
                ImGui::EndDisabled();
            }
            ui::Checkbox("変形ギズモ##vpGizmo", &ctx.vpPrefs.showGizmo);
            ui::Checkbox("ライト・カメラのアイコン##vpIcons", &ctx.vpPrefs.showIcons);
            ui::Checkbox("ライトのハンドル##vpLH", &ctx.vpPrefs.showLightHandles);
            ui::Checkbox("バウンディングボックス（選択メッシュ）##vpBounds", &ctx.vpPrefs.showBounds);
            ui::Checkbox("コリジョン（物理のワイヤ）##vpColl", &physicsDebugDraw);
            if (scene)
            {
                bool nav = scene->GetNavDebugDraw();
                if (ui::Checkbox("ナビメッシュのワイヤ##vpNav", &nav)) scene->SetNavDebugDraw(nav);
            }
            ImGui::Separator();
            ui::Checkbox("選択アウトライン##vpOutline", &ctx.vpPrefs.outline);
            ui::Checkbox("ホバーの強調##vpHover", &ctx.vpPrefs.hoverHighlight);
            ui::Checkbox("ビューキューブ##vpCube", &ctx.vpPrefs.showViewCube);
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextFaint);
            ImGui::TextUnformatted("ここの設定はエディタの表示だけ。ゲームの絵には影響しません。");
            ImGui::PopStyleColor();
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // ===== カメラ（速度・視野角）=====
    auto blkCamera = [&]()
    {
        char val[32];
        std::snprintf(val, sizeof(val), "%.1f", static_cast<double>(camera ? camera->GetMoveSpeed() : 0.0f));
        if (ui::LabelDropdownButton("vpCamera", ICON_CAMERA, nullptr, "カメラの速度・視野角（右ドラッグ中にホイールでも速度を変えられる）", false, btn, val))
            ImGui::OpenPopup("##vpCameraPop");
        vinput_gui::AnchorLastItem("button", "ビュー:カメラ");
        openUnder("##vpCameraPop");
        PushPopoverStyle();
        if (camera && ImGui::BeginPopup("##vpCameraPop"))
        {
            PopoverLabel("移動速度");
            f32 speed = camera->GetMoveSpeed();
            ImGui::SetNextItemWidth(ui::Px(230.0f));
            if (ui::SliderFloat("##vpSpeed", &speed, 0.2f, 200.0f, "%.1f m/s", ImGuiSliderFlags_Logarithmic)) camera->SetMoveSpeed(speed);
            struct Preset { const char* label; f32 speed; };
            static const Preset presets[] = { {"精密 1", 1.0f}, {"標準 5", 5.0f}, {"広域 20", 20.0f}, {"最速 80", 80.0f} };
            for (int i = 0; i < 4; ++i)
            {
                if (i) ImGui::SameLine();
                if (ui::Chip(presets[i].label, presets[i].label, std::fabs(speed - presets[i].speed) < 1e-3f, ui::Px(54.0f))) camera->SetMoveSpeed(presets[i].speed);
            }
            PopoverLabel("視野角（縦・度）");
            ImGui::BeginDisabled(ctx.view2D);
            ImGui::SetNextItemWidth(ui::Px(230.0f));
            ui::SliderFloat("##vpFov", &ctx.vpPrefs.fovDeg, 20.0f, 120.0f, "%.0f°");
            for (int i = 0; i < 4; ++i)
            {
                static const float kFov[4] = { 30.0f, 45.0f, 60.0f, 90.0f };
                char id[16], lb[16];
                std::snprintf(id, sizeof(id), "fov%d", i);
                std::snprintf(lb, sizeof(lb), "%.0f°", static_cast<double>(kFov[i]));
                if (i) ImGui::SameLine();
                if (ui::Chip(id, lb, std::fabs(ctx.vpPrefs.fovDeg - kFov[i]) < 0.5f, ui::Px(54.0f))) ctx.vpPrefs.fovDeg = kFov[i];
            }
            ImGui::EndDisabled();
            PopoverLabel("マウス感度");
            f32 sens = camera->GetMouseSensitivity();
            ImGui::SetNextItemWidth(ui::Px(230.0f));
            if (ui::SliderFloat("##vpSens", &sens, 0.0005f, 0.02f, "%.4f")) camera->SetMouseSensitivity(sens);
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // ===== アスペクト =====
    auto blkAspect = [&]()
    {
        const int ai = std::clamp(ctx.vpPrefs.aspectIndex, 0, vp::kAspectCount - 1);
        if (ui::LabelDropdownButton("vpAspect", ICON_RATIO, nullptr, "ビューポートのアスペクト比（Play 中も同じ。既定 16:9。余りは帯）", ai != vp::kAspectDefault, btn, vp::kAspects[ai].label))
            ImGui::OpenPopup("##vpAspectPop");
        vinput_gui::AnchorLastItem("button", "ビュー:アスペクト");
        openUnder("##vpAspectPop");
        PushPopoverStyle();
        if (ImGui::BeginPopup("##vpAspectPop"))
        {
            for (int i = 0; i < vp::kAspectCount; ++i)
            {
                if (i == vp::kAspectFit) continue;   // 「フィット」は出さない（どんな大きさでも目標比 16:9 を保つ）
                if (ImGui::Selectable(vp::kAspects[i].label, ai == i, 0, ImVec2(ui::Px(120.0f), 0)))
                {
                    ctx.vpPrefs.aspectIndex = i;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // ===== ブックマーク =====
    auto blkBookmarks = [&]()
    {
        if (ui::LabelDropdownButton("vpBookmarks", ICON_BOOKMARK, nullptr, "カメラブックマーク（1〜9 で移動 / Ctrl+1〜9 で保存）", false, btn))
            ImGui::OpenPopup("##vpBookmarkPop");
        vinput_gui::AnchorLastItem("button", "ビュー:ブックマーク");
        openUnder("##vpBookmarkPop");
        PushPopoverStyle();
        if (camera && ImGui::BeginPopup("##vpBookmarkPop"))
        {
            for (int i = 0; i < vp::kBookmarkCount; ++i)
            {
                ImGui::PushID(i);
                const vp::Bookmark& b = m_bookmarks.slot[i];
                ImGui::PushStyleColor(ImGuiCol_Text, b.used ? th::AccentHover : th::TextFaint);
                ui::PushMono();
                ImGui::Text("%d", i + 1);
                ui::PopMono();
                ImGui::PopStyleColor();
                ImGui::SameLine(ui::Px(22.0f));
                if (b.used)
                {
                    char pos[80];
                    std::snprintf(pos, sizeof(pos), "%.0f, %.0f, %.0f", static_cast<double>(b.pose.pos[0]), static_cast<double>(b.pose.pos[1]), static_cast<double>(b.pose.pos[2]));
                    ImGui::PushStyleColor(ImGuiCol_Text, th::TextMid);
                    ui::PushMono();
                    ImGui::TextUnformatted(pos);
                    ui::PopMono();
                    ImGui::PopStyleColor();
                }
                else
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, th::TextFaint);
                    ImGui::TextUnformatted("未保存");
                    ImGui::PopStyleColor();
                }
                ImGui::SameLine(ui::Px(150.0f));
                if (ui::Chip("save", "保存", false, ui::Px(44.0f))) SaveBookmark(ctx, camera, i + 1);
                ImGui::SameLine();
                ImGui::BeginDisabled(!b.used);
                if (ui::Chip("go", "移動", false, ui::Px(44.0f))) { JumpBookmark(ctx, camera, i + 1); ImGui::CloseCurrentPopup(); }
                ImGui::SameLine();
                if (ui::Chip("del", "消去", false, ui::Px(44.0f)))
                {
                    m_bookmarks.slot[i] = vp::Bookmark{};
                    PersistBookmarks();
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // ===== 品質プリセット（W1-A8 RM-C3ui。Application が QualityPresetUi() を渡したときだけ）=====
    auto blkQuality = [&]()
    {
        const QualityPresetUiHook& qh = QualityPresetUi();
        const int cur = qh.get();
        const bool curOk = cur >= 0 && cur < static_cast<int>(QualityPresetId::Count);
        const QualityPreset* curP = curOk ? &GetPreset(static_cast<QualityPresetId>(cur)) : nullptr;
        const std::vector<std::string> degraded = qh.degrades ? qh.degrades() : std::vector<std::string>{};
        const QualityAutoUi autoUi = qh.autoInfo ? qh.autoInfo() : QualityAutoUi{};
        // 縮退中の「品質」はボタンを active にして気づけるようにする（本文は下のポップオーバー）。
        if (ui::LabelDropdownButton("vpQuality", ICON_GAUGE, compact ? nullptr : "品質",
                                    "品質プリセット: 自動 / Low 〜 Cinematic（選ぶと設定がまとめて変わる。Ctrl+Z で 1 回で戻る）",
                                    !degraded.empty(), btn, autoUi.on ? "自動" : curP ? curP->label : "-"))
            ImGui::OpenPopup("##vpQualityPop");
        vinput_gui::AnchorLastItem("button", "ビュー:品質");
        openUnder("##vpQualityPop");
        PushPopoverStyle();
        if (ImGui::BeginPopup("##vpQualityPop"))
        {
            if (qh.setAuto)
            {
                if (ImGui::Selectable("自動##qpauto", autoUi.on, 0, ImVec2(ui::Px(200.0f), 0)))
                {
                    if (!autoUi.on) qh.setAuto();
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", autoUi.reason.c_str());
                ImGui::SameLine(ui::Px(92.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, th::TextFaint);
                ImGui::TextUnformatted(autoUi.tier.c_str());
                ImGui::PopStyleColor();
                ImGui::Separator();
            }
            for (int i = 0; i < static_cast<int>(QualityPresetId::Count); ++i)
            {
                const QualityPreset& p = GetPreset(static_cast<QualityPresetId>(i));
                char lb[48];
                std::snprintf(lb, sizeof(lb), "%s##qp%d", p.label, i);
                if (ImGui::Selectable(lb, i == cur && !autoUi.on, 0, ImVec2(ui::Px(200.0f), 0)))
                {
                    if (i != cur || autoUi.on) qh.set(i);
                    ImGui::CloseCurrentPopup();
                }
                // 右に目標の出力（予算の行があるプリセットだけ。数値は生成表から）
                if (p.hasBudget)
                {
                    char det[32];
                    std::snprintf(det, sizeof(det), "%up / %.0ffps", p.outH, static_cast<double>(p.targetFps));
                    ImGui::SameLine(ui::Px(92.0f));
                    ImGui::PushStyleColor(ImGuiCol_Text, th::TextFaint);
                    ui::PushMono();
                    ImGui::TextUnformatted(det);
                    ui::PopMono();
                    ImGui::PopStyleColor();
                }
            }
            if (!degraded.empty())
            {
                ImGui::Separator();
                ImGui::PushStyleColor(ImGuiCol_Text, th::Warn);
                ImGui::TextUnformatted("この PC では縮退して動きます");
                ImGui::PopStyleColor();
                ImGui::PushStyleColor(ImGuiCol_Text, th::TextDim);
                for (const std::string& d : degraded) ImGui::BulletText("%s", d.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::EndPopup();
        }
        PopPopoverStyle();
    };

    // 従来の帯: 上の帯にすべて並べる。UI v2: 帯はタブだけで、下の浮かぶ塊（ImGui::End の後）に置く。
    const bool qualityOn = QualityPresetUi().Available();
    if (!ui::v2e::On())
    {
        sep();
        blkSnap();
        sameLine(4.0f); blkViewMode();
        sameLine(2.0f); blkShow();
        sep();          blkCamera();
        sameLine(2.0f); blkAspect();
        sameLine(2.0f); blkBookmarks();
        if (qualityOn) { sep(); blkQuality(); }
    }

    // ===== 右端: 一時表示 + ビューキューブ =====
    const f32 cubeSize = barH - th::Px(6.0f);
    const bool showCube = ctx.vpPrefs.showViewCube && !ctx.view2D && camera != nullptr;
    const f32 cubeX = nodeW - cubeSize - th::Px(8.0f);
    // UI v2: 右上の解像度の札（シーンの絵の大きさ。物理 px）。ビューキューブの左。
    f32 resW = 0.0f;
    if (ui::v2e::On() && !compact)
    {
        const std::string rbStr = std::format("{} \xC3\x97 {}", static_cast<int>(ctx.viewportW + 0.5f), static_cast<int>(ctx.viewportH + 0.5f));
        const char* rb = rbStr.c_str();
        ui::PushMono();
        const ImVec2 rs = ImGui::CalcTextSize(rb);
        const f32 rx = wp.x + (showCube ? cubeX : nodeW - th::Px(8.0f)) - rs.x - th::Px(14.0f);
        dl->AddText(ImVec2(rx, wp.y + std::floor((barH - rs.y) * 0.5f + 0.5f)), ui::v2e::U(ui::v2e::tok::kT2), rb);
        ui::PopMono();
        resW = rs.x + th::Px(14.0f);
    }
    if (ctx.vpHudTimer > 0.0f && !ctx.vpHudText.empty() && !compact)
    {
        const f32 a = std::clamp(ctx.vpHudTimer / 0.5f, 0.0f, 1.0f);   // 最後の 0.5 秒でフェード
        ui::PushMono();
        const ImVec2 ts = ImGui::CalcTextSize(ctx.vpHudText.c_str());
        const f32 hx = wp.x + (showCube ? cubeX : nodeW - th::Px(8.0f)) - resW - ts.x - th::Px(16.0f);
        const ImVec2 p0(hx - th::Px(8.0f), wp.y + (barH - ts.y) * 0.5f - th::Px(3.0f));
        const ImVec2 p1(hx + ts.x + th::Px(8.0f), wp.y + (barH + ts.y) * 0.5f + th::Px(3.0f));
        dl->AddRectFilled(p0, p1, U32A(th::Bg3, a), th::Px(3.0f));
        dl->AddRect(p0, p1, U32A(th::BorderStrong, a), th::Px(3.0f), 0, th::PxF(1.0f));
        dl->AddText(ImVec2(hx, wp.y + (barH - ts.y) * 0.5f), U32A(th::Text, a), ctx.vpHudText.c_str());
        ui::PopMono();
    }
    if (showCube)
        DrawViewCube(ctx, camera, scene, ImVec2(wp.x + cubeX, wp.y + th::Px(3.0f)), cubeSize);

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);

    // ===== UI v2: シーンの上に浮かぶ塊（見本の配置）=====
    //   左上 = 品質・ビューモード（シェーディング）・表示（グリッド など）・アスペクト・ブックマーク / 右上 = スナップ / 右下 = カメラ速度。
    //   定規（平行投影のときだけ出る 22px の帯）にかぶらないよう、その内側から 12px あける。
    //   v3.8.3: 基準は帯を含むパネル全体。上下の帯が塊の高さ以上あれば帯の中へ置いて絵を隠さない。狭いときはラベルを畳み、それでも入らなければ右の塊を 2 行目へ。
    if (ui::v2e::On() && ctx.viewportW > 160.0f && ctx.viewportH > 120.0f)
    {
        namespace v2e = ui::v2e;
        const bool ortho = camera && camera->IsOrthographic();
        const f32 rul = ortho ? v2e::PF(22.0f) : 0.0f, m = v2e::PF(12.0f);
        const f32 vx = ctx.viewportX, vy = ctx.viewportY, vw = ctx.viewportW, vh = ctx.viewportH;   // 16:9 の絵
        const bool havePanel = ctx.panelW > 0.0f && ctx.panelH > 0.0f;
        const f32 px = havePanel ? ctx.panelX : vx, py = havePanel ? ctx.panelY : vy;
        const f32 pw = havePanel ? ctx.panelW : vw, ph = havePanel ? ctx.panelH : vh;
        const f32 topBand = vy - py, botBand = (py + ph) - (vy + vh);
        const f32 tbH = btn + ui::Px(8.0f) + 2.0f;   // 浮かぶ塊の高さ（ボタン + 上下の余白 + 枠）
        const bool anyPopup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        auto beginFloat = [&](const char* name, ImVec2 at, ImVec2 pivot)
        {
            ImGui::SetNextWindowPos(at, ImGuiCond_Always, pivot);
            ImGui::SetNextWindowViewport(mainVp->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ui::Px(4.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, v2e::PF(8.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ui::Px(2.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(v2e::UA(v2e::tok::kS1, 0.92f)));
            ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(v2e::U(v2e::tok::kLineHair)));
            ImGui::Begin(name, nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize |
                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
            if (!anyPopup && !FloatingToolWindowFocused() && !v2e::FloatingToolOpen()) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());   // シーンのパネルをクリックしても塊が隠れない
        };
        auto endFloat = [&]()
        {
            ImGui::End();
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(4);
        };
        floatMode = true;

        // ---- 幅の計算（LabelDropdownButton と同じ式）。左の塊 = ラベルあり / 畳み、右の塊 = スナップ ----
        const f32 boxPad = ui::Px(4.0f) * 2.0f + 2.0f;   // 塊の窓の余白 + 枠
        std::string qVal;
        if (qualityOn)
        {
            const QualityPresetUiHook& qh = QualityPresetUi();
            const int cur = qh.get();
            qVal = (cur >= 0 && cur < static_cast<int>(QualityPresetId::Count)) ? GetPreset(static_cast<QualityPresetId>(cur)).label : "-";
            if (qh.autoInfo && qh.autoInfo().on) qVal = "自動";
        }
        const int vmI = std::clamp(ctx.vpPrefs.viewMode, 0, kViewModeCount - 1);
        const int aspI = std::clamp(ctx.vpPrefs.aspectIndex, 0, vp::kAspectCount - 1);
        auto widthTL = [&](bool cmp)
        {
            f32 w = boxPad + ui::Px(qualityOn ? 4.0f + 2.0f * 3.0f : 2.0f * 3.0f);
            if (qualityOn) w += ui::LabelDropdownButtonWidth(cmp ? nullptr : "品質", qVal.c_str(), btn);
            w += ui::LabelDropdownButtonWidth(cmp ? nullptr : kViewModeLabels[vmI], nullptr, btn);
            w += ui::LabelDropdownButtonWidth(cmp ? nullptr : "表示", nullptr, btn);
            w += ui::LabelDropdownButtonWidth(nullptr, vp::kAspects[aspI].label, btn);
            w += ui::LabelDropdownButtonWidth(nullptr, nullptr, btn);
            return w;
        };
        const int snapKind = ctx.gizmoMode == GizmoMode::Rotate ? 1 : ctx.gizmoMode == GizmoMode::Scale ? 2 : 0;
        const std::string snapVal = vp::FormatSnap(snapKind, snapKind == 1 ? ctx.snapRotateDeg : snapKind == 2 ? ctx.snapScale : ctx.snapTranslate);
        const f32 widthTR = boxPad + ui::LabelDropdownButtonWidth(nullptr, snapVal.c_str(), btn);
        const vp::TopRowLayout lay = vp::ChooseTopRow(pw - 2.0f * m, widthTL(false), widthTL(true), widthTR, v2e::PF(8.0f));
        compact = lay.compact;

        // ---- 縦の置き場所: 帯が塊の高さ以上あれば帯の中、無ければ絵の上端 / 下端（定規の内側）----
        const bool topInBand = vp::FitsInBand(topBand, tbH);
        const bool botInBand = vp::FitsInBand(botBand, tbH);
        const f32 xL = px + m + ((!topInBand && vx - px < rul) ? rul : 0.0f);
        const f32 xR = px + pw - m;
        const f32 yTop = topInBand ? py + std::floor((topBand - tbH) * 0.5f) : vy + rul + m;
        const f32 gapV = ui::Px(4.0f);
        const bool row2InBand = topInBand && topBand >= tbH * 2.0f + gapV + 2.0f;
        const f32 yRow2 = row2InBand ? yTop + tbH + gapV : (topInBand ? vy + rul + m : yTop + tbH + gapV);

        // 左上（品質・ビューモード・表示・アスペクト・ブックマーク）
        beginFloat("##ViewportFloatTL", ImVec2(xL, yTop), ImVec2(0.0f, 0.0f));
        if (qualityOn) { blkQuality(); sameLine(4.0f); }
        blkViewMode();
        sameLine(2.0f); blkShow();
        sameLine(2.0f); blkAspect();
        sameLine(2.0f); blkBookmarks();
        endFloat();

        // 右上（スナップ。ビューキューブは上の帯に残す。左と並べられないときは 2 行目）
        popRight = true;
        beginFloat("##ViewportFloatTR", ImVec2(xR, lay.stackRight ? yRow2 : yTop), ImVec2(1.0f, 0.0f));
        blkSnap();
        endFloat();

        // 右下（カメラ速度。ポップオーバーは上へ開く）
        popAbove = true;
        const f32 yBot = botInBand ? (vy + vh) + std::floor((botBand + tbH) * 0.5f) : vy + vh - m;
        beginFloat("##ViewportFloatBR", ImVec2(xR, yBot), ImVec2(1.0f, 1.0f));
        blkCamera();
        endFloat();
    }
}

} // namespace dx12e
