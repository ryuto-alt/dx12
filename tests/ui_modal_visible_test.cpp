// ui::BeginModal の確認画面が、動きを使う状態（人が普通に起動したとき）でも見えて押せるかの検査。窓も GPU も無し。
//   ToolbarPanel と同じ形: 閉じている確認画面の BeginModal も毎フレーム呼ばれ、そのうち 1 つだけが開く。
//   開く動きの状態を全モーダルで共用していたとき、閉じている側が毎フレーム 0 へ引き戻し、開いた画面は透明のまま入力だけを止めていた
//   （2026-12-24 の「開いたけど UI が反応しない」）。--background と仮想入力は動きを使わないので、UI テストでは出ない。
//
// 実行: ctest --output-on-failure -R UiModalVisible

#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.h"
#include "editor/UiMotion.h"
#include "editor/UiWidgetsGg.h"
#include "gui/UiClock.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#include <imgui_internal.h>
#pragma warning(pop)

#include <cstdio>

using namespace dx12e;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond);        \
            std::printf(__VA_ARGS__);                                          \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

constexpr int kModalCount = 3;
const char* const kIds[kModalCount] = { "##UnsavedConfirm", "##SceneBackups", "##AutosaveRecovery" };

struct Harness
{
    int    want = -1;        // 開く確認画面（-1 = 無し）
    int    clicks = 0;
    ImVec2 button{};         // ボタンの中心
    bool   bodyDrawn = false;

    void Frame()
    {
        ui::clock::Advance();
        ImGui::NewFrame();
        ui::ModalScrimTick();
        bodyDrawn = false;
        for (int i = 0; i < kModalCount; ++i)
        {
            if (want == i && !ImGui::IsPopupOpen(kIds[i])) ImGui::OpenPopup(kIds[i]);
            if (!ui::BeginModal(kIds[i], ImGuiWindowFlags_AlwaysAutoResize)) continue;
            bodyDrawn = true;
            ImGui::TextUnformatted("body");
            if (ImGui::Button("restore", ImVec2(140, 30))) { ++clicks; want = -1; ImGui::CloseCurrentPopup(); }
            button = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                            (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            ImGui::EndPopup();
        }
        ImGui::Render();
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)   // バックエンド無しのテクスチャ更新
        {
            if (tex->Status == ImTextureStatus_WantCreate) { tex->SetTexID(static_cast<ImTextureID>(1)); tex->SetStatus(ImTextureStatus_OK); }
            else if (tex->Status == ImTextureStatus_WantUpdates) tex->SetStatus(ImTextureStatus_OK);
            else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0) { tex->SetTexID(ImTextureID_Invalid); tex->SetStatus(ImTextureStatus_Destroyed); }
        }
    }
    void Frames(int n) { for (int i = 0; i < n; ++i) Frame(); }
};

// 窓の描画リストにある、いちばん濃い頂点の不透明度（0..255）。Hidden の窓は 0。
int MaxAlpha(const char* name)
{
    const ImGuiWindow* w = ImGui::FindWindowByName(name);
    if (!w || !w->Active || w->Hidden) return 0;
    int a = 0;
    for (const ImDrawVert& v : w->DrawList->VtxBuffer) a = ImMax(a, static_cast<int>((v.col >> IM_COL32_A_SHIFT) & 0xFF));
    return a;
}

// warmup: 開く前に回すフレーム数（0 = 起動して最初のフレームから開いている）
void TestOpensVisible(int which, int warmup)
{
    ui::anim::Reset();
    Harness h;
    h.Frames(warmup);
    h.want = which;
    h.Frames(40);   // 0.67 秒。開く動き（パレットと同じ）より十分長い
    CHECK(ImGui::GetTopMostPopupModal() != nullptr, "%s: 入力を止めるモーダルが開いている（前提）", kIds[which]);
    CHECK(h.bodyDrawn, "%s warmup=%d: 中身が描かれていない（開いているのに見えない）", kIds[which], warmup);
    CHECK(MaxAlpha(kIds[which]) >= 250, "%s warmup=%d: 不透明度 %d / 255", kIds[which], warmup, MaxAlpha(kIds[which]));
    CHECK(ui::ModalScrimFactor() == 1.0f, "%s: 暗幕 %.2f", kIds[which], ui::ModalScrimFactor());

    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(h.button.x, h.button.y);
    h.Frames(2);
    io.AddMouseButtonEvent(0, true);
    h.Frames(2);
    io.AddMouseButtonEvent(0, false);
    h.Frames(3);
    CHECK(h.clicks == 1, "%s: ボタンが %d 回押された", kIds[which], h.clicks);
    CHECK(ImGui::GetTopMostPopupModal() == nullptr, "%s: 閉じていない", kIds[which]);
    ImGui::ClosePopupToLevel(0, false);
    io.AddMousePosEvent(-1.0f, -1.0f);
    h.want = -1;
    h.Frames(20);
}
} // namespace

int main()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = ImVec2(1600, 900);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    theme::RegisterGraphite();
    theme::SetVariant(theme::Variant::Graphite);
    theme::ApplyStyle(ImGui::GetStyle());
    CHECK(theme::CurrentSpec().gg != nullptr, "Graphite のテーマが入っていない（この検査が意味を持たない）");
    ui::clock::SetDeterministic(true);     // 時計はフレーム × 1/60 秒
    ui::anim::SetMotionOverride(0);        // 動きを使う（人が普通に起動したときと同じ）

    for (int which = 0; which < kModalCount; ++which)
    {
        TestOpensVisible(which, 30);
        TestOpensVisible(which, 0);
    }

    ImGui::DestroyContext();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
