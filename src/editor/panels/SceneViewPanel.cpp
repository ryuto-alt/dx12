#include "editor/panels/SceneViewPanel.h"
#include "scene/SceneSerializer.h"
#include "editor/EditorContext.h"
#include "editor/ScenePick.h"
#include "editor/UiEditUtil.h"
#include "editor/TransformMath.h"
#include "editor/UiWidgets.h"
#include "editor/EditorCommands.h"
#include "editor/UndoSystem.h"
#include "editor/ViewportLogic.h"   // 矩形選択のしきい値・判定
#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"
#include "editor/viewport/SelectionMarks.h"   // W2-A7
#include "core/CpuScope.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIText.h"
#include <entt/entt.hpp>
#include "ecs/EditorFlags.h"   // [H] ロック / 非表示（ビューポートで選択・ギズモの対象外）
#include "renderer/Camera.h"
#include "renderer/Mesh.h"
#include "scene/Scene.h"
#include "ui/UISystem.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

#include "gui/ImGuizmo.h"
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dx12e
{

using namespace DirectX;

namespace
{
    // ギズモ/親替えが共有する行列<->TRS 変換は editor/TransformMath.h（GetWorldMatrix と無損失に往復する）
    using xform::DecomposeWorldToRPY;
    using xform::ApplyMatrixToTransform;

    // ギズモのドラッグ増分をマウス脇に小さく表示する。
    // 注: 引数なし GetBackgroundDrawList() は「カレントウィンドウのビューポート」の
    // 背景リストを返すため、マルチビューポートで別 OS ウィンドウ側に描かれて見えなくなる。
    // 必ずメインビューポートを明示すること（RenderUiPreview と同じ理由）。
    void DrawGizmoDeltaOverlay(const char* text)
    {
        ImDrawList* dl = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const ImVec2 pos(mp.x + ui::Px(18.0f), mp.y + ui::Px(18.0f));
        const ImVec2 ts = ImGui::CalcTextSize(text);
        const ImVec2 bmin(pos.x - ui::Px(6.0f), pos.y - ui::Px(4.0f));
        const ImVec2 bmax(pos.x + ts.x + ui::Px(6.0f), pos.y + ts.y + ui::Px(4.0f));
        dl->AddRectFilled(bmin, bmax, IM_COL32(18, 20, 26, 225), ui::Px(4.0f));
        dl->AddRect(bmin, bmax, ImGui::ColorConvertFloat4ToU32(theme::gg::kViewport.dimLine), ui::Px(4.0f));   // 縁は寸法線の色（黄にしない。GG §5.5）
        dl->AddText(pos, IM_COL32(255, 255, 255, 255), text);
    }

    // 開始時スケールに対する倍率（0 割り回避）
    float ScaleRatio(float now, float start)
    {
        return (std::abs(start) > 1e-6f) ? (now / start) : 1.0f;
    }

    // ---- UI 編集モード（HandleUiEditing）----
    // m_uiDragEdges の値: リサイズ中はエッジ bit の組み合わせ（四隅は 2bit）
    constexpr int kUiDragNone = -1;   // 非ドラッグ
    constexpr int kUiDragMove = 0;    // 移動ドラッグ
    constexpr int kUiEdgeL = 1, kUiEdgeR = 2, kUiEdgeT = 4, kUiEdgeB = 8;

    // DPI: 論理 px。使う側で ui::Px() を通す
    constexpr f32 kUiHandleHalf    = 4.0f;   // リサイズハンドル矩形の半径（描画、スクリーン px）
    constexpr f32 kUiHandleHitHalf = 6.0f;   // ハンドルの当たり判定半径（掴みやすく描画より広め）

    // 選択アウトライン / ハンドルの色（テーマの Accent 0x4c8dff に合わせる）
    inline ImU32 UiSelCol() { return ImGui::ColorConvertFloat4ToU32(theme::gg::kViewport.selOutline); }   // UI 編集の選択枠・ハンドルの縁（GG §5.5。accent / 黄にしない）
    constexpr ImU32 kUiHandleCol    = IM_COL32(255, 255, 255, 255);
    inline ImU32 UiHandleHotCol() { return ImGui::ColorConvertFloat4ToU32(theme::gg::kAxis.hot); }   // ImGuizmo の SELECTION と同じ axis.hot
}

void SceneViewPanel::RenderUiPreview(entt::registry& reg,
                                     EditorContext& ctx,
                                     f32 vpX, f32 vpY, f32 vpW, f32 vpH,
                                     ResourceManager* resources,
                                     DescriptorHeap* srvHeap,
                                     ID3D12GraphicsCommandList* cmdList)
{
    if (!ctx.uiEditMode || vpW <= 0.0f || vpH <= 0.0f)
        return;

    // ギズモ（RenderGizmo）と同じ背景 DrawList に描く: 全 ImGui ウィンドウより先に
    // 描かれるため、バックバッファ直描きの 3D シーンの上・各パネルの下に自然に重なる。
    // レターボックス帯や UICanvas 外へのはみ出しがビューポート外に掛からないよう、
    // ##GameUI 経路の PushClipRect と同様にビューポート矩形でクリップする。
    // 注: 引数なし GetBackgroundDrawList() は「カレントウィンドウのビューポート」の背景リストを
    // 返す(imgui 1.92+)。マルチビューポートでパネルが分離していると別OSウィンドウ側に描かれて
    // 見えなくなるため、必ずメインビューポートを明示する。
    ImDrawList* dl = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
    dl->PushClipRect(ImVec2(vpX, vpY), ImVec2(vpX + vpW, vpY + vpH), true);
    UISystem::RenderPreview(reg, dl, vpX, vpY, vpW, vpH, resources, srvHeap, cmdList);
    dl->PopClipRect();
}

void SceneViewPanel::RenderGizmo(entt::registry& reg,
                                 EditorContext& ctx,
                                 Camera* camera,
                                 f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    if (ctx.selectedEntity == entt::null)
        return;

    if (!reg.valid(ctx.selectedEntity) || !reg.all_of<Transform>(ctx.selectedEntity))
        return;

    // UI 編集モード中は UIRect 持ちの選択に 3D ギズモを出さない
    // （HandleUiEditing の矩形アウトライン + 8 ハンドルが移動/リサイズを担う）。
    if (ctx.uiEditMode && reg.all_of<UIRect>(ctx.selectedEntity))
        return;

    // [H] ロック中（祖先のロック含む）のエンティティにはギズモを出さない＝ビューポートで誤って動かさない。
    //     ヒエラルキー / インスペクタからは選べる・編集できる。複数選択ではロックされた物だけを変形の対象から外す（下の isMovable）。
    // フォルダ（整理専用。Transform は常に単位）も同じ: 動かせない。
    if (eflags::IsLocked(reg, ctx.selectedEntity) || eflags::Self<EditorFolder>(reg, ctx.selectedEntity))
    {
        m_gizmoWasUsing = false;
        m_gizmoStartGroup.clear();
        return;
    }
    auto isMovable = [&reg](entt::entity e) { return !eflags::IsLocked(reg, e) && !eflags::Self<EditorFolder>(reg, e); };

    // 計測（perf_stats の cpuScopeMs "gizmo"）。editorUi にも同じ時間が入る二重計上だが、
    // 「エディタUIが重い」の内訳としてギズモを名指しするのが目的。
    CpuScopeTimer _tGizmo(ctx.cpuScopeMs ? &ctx.cpuScopeMs[CpuGizmo] : nullptr);

    auto& transform = reg.get<Transform>(ctx.selectedEntity);

    XMFLOAT4X4 viewF, projF;
    XMStoreFloat4x4(&viewF, camera->GetViewMatrix());
    XMStoreFloat4x4(&projF, camera->GetProjectionMatrix());

    // 親階層込みのワールド行列でギズモを表示
    bool hasParent = (transform.parent != entt::null && reg.valid(transform.parent));
    XMFLOAT4X4 worldF;
    XMStoreFloat4x4(&worldF, hasParent ? ComputeWorldMatrix(reg, ctx.selectedEntity)
                                       : transform.GetWorldMatrix());

    ImGuizmo::SetOrthographic(ctx.view2D);   // 2D ビューモードは正射ギズモ
    // メインビューポート明示必須(引数なしはカレントウィンドウ依存で、ImGuizmo の "gizmo" 窓が
    // 独立ビューポート化していると見えない別OSウィンドウにギズモが描かれる)
    ImGuizmo::SetDrawlist(ImGui::GetBackgroundDrawList(ImGui::GetMainViewport()));
    ImGuizmo::SetRect(vpX, vpY, vpW, vpH);

    // ImGuizmo は既定で「カメラに近い側」に軸を反転表示する(AllowAxisFlip)。
    // カメラを動かすたびに軸の向きが入れ替わって見えて操作方向が分からなくなるため無効化し、
    // 軸の向きをカメラ位置に関係なく常に固定する。
    ImGuizmo::AllowAxisFlip(false);

    // 軸が奥を向くと ImGuizmo は軸を反転(flip)させ、その印として黒い破線(ハッチング)を
    // 矢印上に重ねて描く。これが X/Z 矢印に黒い線が走るように見える原因なので、太さ 0 にして
    // 描画を抑止する（反転自体は掴みやすさのため残す）。GetStyle はグローバル状態なので毎フレーム設定で良い。
    ImGuizmo::GetStyle().HatchedAxisLineThickness = 0.0f;

    ImGuizmo::OPERATION op = ImGuizmo::TRANSLATE;
    if (ctx.gizmoMode == GizmoMode::Rotate) op = ImGuizmo::ROTATE;
    if (ctx.gizmoMode == GizmoMode::Scale)  op = ImGuizmo::SCALE;

    // 回転ギズモが「細くて暗くて小さい」と、どの輪を掴んでるか分からず変な軸で回してしまう。
    // 線を太く・色を鮮やかに・サイズを大きくして、どの軸の輪か一目で分かるようにする。
    //
    // さらにホバー中は線をもう一段太く・SELECTION をより明るくして「今どれを掴めるか」を
    // 押す前に見せる。ImGuizmo には GetHoveredHandleType() が無い版があるため（vcpkg の
    // バージョンは今回上げない方針）、IsOver(OPERATION) で代用する。IsOver は直前の
    // Manipulate 時の当たり判定を見るので 1 フレーム遅れるが、強調表示なので実用上問題ない。
    const bool gizmoHovered = ImGuizmo::IsUsing() || ImGuizmo::IsOver(op);
    {
        ImGuizmo::Style& gz = ImGuizmo::GetStyle();
        // GG §5.5: 太さ・矢じり・中心は Style の値（TranslationLineThickness 2.2 / ArrowSize 6.5 / CenterCircleSize 4.5 /
        // RotationOuterLineThickness 1.5。すべて × scale）。ホバー中の軸だけ 2.2 → 3px（Style は全軸共通なので、ホバー中は全体を 3/2.2 倍）。
        const float boost = gizmoHovered ? (3.0f / 2.2f) : 1.0f;
        gz.RotationLineThickness      = ui::PxF(2.2f) * boost;   // 軸リング
        gz.RotationOuterLineThickness = ui::PxF(1.5f) * boost;   // 外周のスクリーン回転円
        gz.TranslationLineThickness   = ui::PxF(2.2f) * boost;
        gz.ScaleLineThickness         = ui::PxF(2.2f) * boost;
        gz.CenterCircleSize           = ui::PxF(4.5f);
        gz.TranslationLineArrowSize   = ui::PxF(6.5f);   // DPI: 矢じり
        gz.ScaleLineCircleSize        = ui::PxF(6.0f);
        ImGuizmo::SetScreenScale(ui::Scale());           // DPI: 当たり判定の許容距離・小円の半径など
        // 軸色は GG の axis.x / y / z、掴める / 掴んでいる強調（SELECTION）は axis.hot（黄のアクセントにしない。GG §5.5 の黄の移行）。
        namespace gg = theme::gg;
        gz.Colors[ImGuizmo::DIRECTION_X] = gg::kAxis.x;
        gz.Colors[ImGuizmo::DIRECTION_Y] = gg::kAxis.y;
        gz.Colors[ImGuizmo::DIRECTION_Z] = gg::kAxis.z;
        gz.Colors[ImGuizmo::PLANE_X] = gg::kAxis.planeX;
        gz.Colors[ImGuizmo::PLANE_Y] = gg::kAxis.planeY;
        gz.Colors[ImGuizmo::PLANE_Z] = gg::kAxis.planeZ;
        gz.Colors[ImGuizmo::SELECTION] = gg::kAxis.hot;
    }
    ImGuizmo::SetGizmoSizeClipSpace(0.15f);   // 既定0.1より大きく＝掴みやすく・見やすく

    ImGuizmo::MODE mode = ctx.gizmoLocalSpace ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

    // 回転ギズモは常にワールド軸（まっすぐ）で表示・操作する。
    // ローカルにするとオブジェクトの現在の回転にリングが追従して傾き、
    // 「オブジェクトごとに向きが変わる」状態になるため、回転はワールド固定にする。
    if (ctx.gizmoMode == GizmoMode::Rotate)
        mode = ImGuizmo::WORLD;

    // スナップ量はエディタ設定（EditorContext）から。既定値は従来のハードコードと同じ。
    float snapValues[3] = {ctx.snapTranslate, ctx.snapTranslate, ctx.snapTranslate};
    if (ctx.gizmoMode == GizmoMode::Rotate)
        snapValues[0] = snapValues[1] = snapValues[2] = ctx.snapRotateDeg;
    else if (ctx.gizmoMode == GizmoMode::Scale)
        snapValues[0] = snapValues[1] = snapValues[2] = ctx.snapScale;
    // ImGui 経由＝ウィンドウがフォーカスされている時だけ。常時スナップも設定で選べる。
    const bool useSnap = ctx.snapAlways || ImGui::GetIO().KeyCtrl;

    // ---- Undo の before スナップショット ----
    // ImGuizmo が掴みを開始できるのは CanActivate() == ImGui::IsMouseClicked(0) のフレームだけ。
    // そこで「押した瞬間のフレーム」に限り Manipulate の前に全選択の Transform を控える。
    // （旧実装は IsUsing() を Manipulate の前に読んでおり、掴んだ初フレームぶんの変更が
    //   before 側に混ざる＝Undo が 1 フレーム足りない状態になっていた）
    if (!m_gizmoWasUsing && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        m_gizmoStartGroup.clear();
        for (auto e : ctx.selectedEntities)
        {
            if (reg.valid(e) && reg.all_of<Transform>(e) && isMovable(e))
                m_gizmoStartGroup.push_back({e, reg.get<Transform>(e)});
        }
    }

    // ---- マルチ選択の仮想ピボット ----
    // 選択群の中心（各エンティティのワールド位置の平均）に平行移動だけの行列を置き、
    // それを Manipulate に渡す。返ってきた行列との差分を各エンティティのワールドへ
    // 右から掛けることで、Translate だけでなく Rotate/Scale も群全体へ効く。
    // ※ ImGuizmo の deltaMatrix は操作ごとに意味が違う（移動=ワールド平行移動 /
    //    回転=ローカル基準 / スケール=ドラッグ開始からの絶対値）ので使わない。
    //    自前の「前フレームとの差分」なら 3 操作とも同じ 1 本の式で済む。
    const bool multi = ctx.selectedEntities.size() > 1;
    XMFLOAT4X4 gizmoM = worldF;
    if (multi)
    {
        if (!m_gizmoWasUsing)
        {
            // 非ドラッグ中は毎フレーム置き直す（選択の増減にも追従）。
            // ドラッグ中は前フレームの値を持ち越して差分の基準にする。
            XMVECTOR sum = XMVectorZero();
            int count = 0;
            for (auto e : ctx.selectedEntities)
            {
                if (!reg.valid(e) || !reg.all_of<Transform>(e) || !isMovable(e)) continue;
                const auto& t = reg.get<Transform>(e);
                const XMMATRIX w = (t.parent != entt::null && reg.valid(t.parent))
                    ? ComputeWorldMatrix(reg, e) : t.GetWorldMatrix();
                sum = XMVectorAdd(sum, w.r[3]);
                ++count;
            }
            const XMMATRIX pivot = (count > 0)
                ? XMMatrixTranslationFromVector(
                      XMVectorScale(sum, 1.0f / static_cast<float>(count)))
                : XMMatrixIdentity();
            XMStoreFloat4x4(&m_gizmoPivot, pivot);
        }
        gizmoM = m_gizmoPivot;
        // ピボットは平行移動のみ＝軸は常にワールド向き。マルチ選択で LOCAL にすると
        // 代表 1 個の姿勢に群全体が引っ張られて直感に反するため WORLD 固定にする。
        mode = ImGuizmo::WORLD;
    }
    const XMFLOAT4X4 gizmoBefore = gizmoM;

    const bool manipulated = ImGuizmo::Manipulate(
            &viewF._11, &projF._11,
            op, mode,
            &gizmoM._11, nullptr,
            useSnap ? snapValues : nullptr);

    // IsUsing() は Manipulate の「後」に読む＝掴んだフレームの状態が今フレームで確定する。
    const bool isUsing = ImGuizmo::IsUsing();

    if (manipulated)
    {
        if (multi)
        {
            // W = inv(操作前ピボット) * 操作後ピボット ＝ ワールド空間で群に掛ける変換。
            // 各選択は worldNew = worldOld * W（行ベクトル規約）。回転/スケールは
            // ピボット中心での回転・拡大になり、平行移動は従来と同じ挙動に一致する。
            XMVECTOR det = XMVectorZero();
            const XMMATRIX invBefore = XMMatrixInverse(&det, XMLoadFloat4x4(&gizmoBefore));
            if (std::abs(XMVectorGetX(det)) > 1e-12f)
            {
                const XMMATRIX W = invBefore * XMLoadFloat4x4(&gizmoM);
                // ★祖先も選択されている子は除外する（TopmostRoots）。
                //   子は親の変換で既に動くので、そのうえで自分にも W を掛けると
                //   **2 回ぶん動く**（`local_C · world_P · W · W`）。しかも m_gizmoPivot は
                //   毎フレーム取り直すので、ドラッグしている間ずっと誤差が積み上がる。
                //   ヒエラルキーの範囲選択（Shift+クリック）は親子を一緒に掴むのが普通なので、
                //   「グループを選んで動かす」という一番自然な操作で必ず踏んでいた。
                //   コピー/複製の経路は既に SceneSerializer::TopmostRoots で同じ二重適用を
                //   防いでいる（あちらは Scene& を要るのでここでは registry だけで同じ判定をする）。
                const auto& sel = ctx.selectedEntities;
                auto ancestorAlsoSelected = [&](entt::entity e) {
                    const Transform* t = reg.try_get<Transform>(e);
                    for (int guard = 0; t && t->parent != entt::null && guard < 256; ++guard)
                    {
                        if (!reg.valid(t->parent)) break;
                        if (std::find(sel.begin(), sel.end(), t->parent) != sel.end()) return true;
                        t = reg.try_get<Transform>(t->parent);
                    }
                    return false;
                };
                for (auto e : sel)
                {
                    if (ancestorAlsoSelected(e)) continue;
                    if (!reg.valid(e) || !reg.all_of<Transform>(e) || !isMovable(e)) continue;
                    auto& t = reg.get<Transform>(e);
                    const bool childHasParent =
                        (t.parent != entt::null && reg.valid(t.parent));
                    const XMMATRIX oldWorld = childHasParent
                        ? ComputeWorldMatrix(reg, e) : t.GetWorldMatrix();
                    XMMATRIX newLocal = oldWorld * W;
                    if (childHasParent)
                        newLocal = newLocal
                                 * XMMatrixInverse(nullptr, ComputeWorldMatrix(reg, t.parent));
                    ApplyMatrixToTransform(t, newLocal);
                }
            }
            m_gizmoPivot = gizmoM;   // 次フレームの差分基準
        }
        else
        {
            // 親がいる場合: 操作後のワールド行列を親の逆行列でローカルに戻す
            XMMATRIX local = XMLoadFloat4x4(&gizmoM);
            if (hasParent)
                local = local * XMMatrixInverse(nullptr, ComputeWorldMatrix(reg, transform.parent));
            ApplyMatrixToTransform(transform, local);
            // ライトの向きは Transform 回転に追従（Application 側で direction に反映）するので
            // ここでは特別扱い不要。回転ギズモを回せば光の向きも変わる。
        }
    }

    // ---- ドラッグ中の増分を数値でオーバーレイ表示（代表エンティティ基準）----
    if (isUsing && !m_gizmoStartGroup.empty() && reg.all_of<Transform>(ctx.selectedEntity))
    {
        const Transform* start = nullptr;
        for (const auto& entry : m_gizmoStartGroup)
            if (entry.first == ctx.selectedEntity) { start = &entry.second; break; }

        if (start)
        {
            const Transform& now = reg.get<Transform>(ctx.selectedEntity);
            char buf[128];
            switch (ctx.gizmoMode)
            {
            case GizmoMode::Rotate:
                std::snprintf(buf, sizeof(buf), "R  X %+.1f  Y %+.1f  Z %+.1f",
                              now.rotation.x - start->rotation.x,
                              now.rotation.y - start->rotation.y,
                              now.rotation.z - start->rotation.z);
                break;
            case GizmoMode::Scale:
                std::snprintf(buf, sizeof(buf), "S  X %.3f  Y %.3f  Z %.3f",
                              ScaleRatio(now.scale.x, start->scale.x),
                              ScaleRatio(now.scale.y, start->scale.y),
                              ScaleRatio(now.scale.z, start->scale.z));
                break;
            case GizmoMode::Translate:
            default:
                std::snprintf(buf, sizeof(buf), "T  X %+.3f  Y %+.3f  Z %+.3f",
                              now.position.x - start->position.x,
                              now.position.y - start->position.y,
                              now.position.z - start->position.z);
                break;
            }
            DrawGizmoDeltaOverlay(buf);
        }
    }

    // ギズモ操作終了を検出して Undo コマンドを push（全選択を 1 コマンドに集約）
    if (!isUsing && m_gizmoWasUsing)
    {
        auto composite = std::make_unique<CompositeCommand>("Transform");
        for (auto& [e, before] : m_gizmoStartGroup)
        {
            if (!reg.valid(e) || !reg.all_of<Transform>(e)) continue;
            const auto& after = reg.get<Transform>(e);
            bool changed =
                before.position.x != after.position.x ||
                before.position.y != after.position.y ||
                before.position.z != after.position.z ||
                before.rotation.x != after.rotation.x ||
                before.rotation.y != after.rotation.y ||
                before.rotation.z != after.rotation.z ||
                before.scale.x    != after.scale.x ||
                before.scale.y    != after.scale.y ||
                before.scale.z    != after.scale.z;
            if (changed)
                composite->Add(std::make_unique<TransformCommand>(&reg, e, before, after));
        }

        if (!composite->Empty())
            ctx.undoSystem.PushCommand(std::move(composite));
        m_gizmoStartGroup.clear();
    }
    m_gizmoWasUsing = isUsing;
}

// UI 編集モードの UI 要素編集（クリック選択 + ドラッグ移動 + 8 ハンドルリサイズ + Undo）。
// EditorLayer が RenderGizmo（ImGuizmo の当たり判定確定）の後・HandlePicking の前に呼ぶ。
// UI 要素にヒットしたクリックは m_uiClickConsumed に記録し、HandlePicking が 3D ピッキングを
// スキップする（ヒット無しなら従来どおり 3D ピッキングへフォールスルー）。
void SceneViewPanel::HandleUiEditing(entt::registry& reg,
                                     EditorContext& ctx,
                                     f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    // ビューポートツール（地形ブラシ等）が消費したクリックは UI 編集にも 3D ピックにも渡さない
    m_uiClickConsumed = m_toolConsumed;

    if (!ctx.uiEditMode || vpW <= 0.0f || vpH <= 0.0f)
    {
        m_uiDragEdges = kUiDragNone;
        return;
    }

    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mousePos = io.MousePos;
    const bool inViewport = !ctx.floatingToolWindowHovered
        && mousePos.x >= vpX && mousePos.x < vpX + vpW
        && mousePos.y >= vpY && mousePos.y < vpY + vpH;

    // ---- ドラッグ継続 / 終了（開始済みドラッグはビュー外に出てもボタンを離すまで追従）----
    if (m_uiDragEdges != kUiDragNone)
    {
        m_uiClickConsumed = true;   // ドラッグ中は 3D ピッキングへ一切渡さない

        if (!reg.valid(m_uiDragEntity) || !reg.all_of<UIRect>(m_uiDragEntity))
        {
            m_uiDragEdges = kUiDragNone;   // ドラッグ中に対象が消えた（削除等）
        }
        else if (!io.MouseDown[ImGuiMouseButton_Left])
        {
            // ドラッグ終了: 変化があれば Undo コマンドを push（ギズモドラッグと同じ定型）
            const UIRect& before = m_uiDragStartRect;
            const UIRect& after  = reg.get<UIRect>(m_uiDragEntity);
            bool changed =
                before.offsetMin.x != after.offsetMin.x ||
                before.offsetMin.y != after.offsetMin.y ||
                before.offsetMax.x != after.offsetMax.x ||
                before.offsetMax.y != after.offsetMax.y;
            if (changed)
                ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<UIRect>>(
                    &reg, m_uiDragEntity, before, after, "UI Rect"));
            m_uiDragEdges = kUiDragNone;
        }
        else
        {
            // 「開始スナップショット + 総移動量」の絶対値方式で更新（増分方式のドリフト防止）。
            // スクリーンΔ → キャンバス px は canvasScale で割るだけ（Inspector と同じ換算）。
            const f32 scale = (m_uiDragCanvasScale > 1e-6f) ? m_uiDragCanvasScale : 1.0f;
            const f32 dxC = (mousePos.x - m_uiDragStartMouse.x) / scale;
            const f32 dyC = (mousePos.y - m_uiDragStartMouse.y) / scale;

            auto& rect = reg.get<UIRect>(m_uiDragEntity);
            rect = m_uiDragStartRect;

            if (m_uiDragEdges == kUiDragMove)
            {
                rect.offsetMin.x += dxC; rect.offsetMax.x += dxC;
                rect.offsetMin.y += dyC; rect.offsetMax.y += dyC;
            }
            else
            {
                // エッジ移動 = 該当 offset に Δcanvas を加算。解決式
                // （rectMin = parentMin + parentSize*anchorMin + offsetMin）が offset に対して
                // 線形・係数 1 なので、アンカー一致（pos/size 意味論）でもストレッチ
                // （余白 px 意味論）でも同じ式で成立し、Inspector の表示と一貫する。
                // 最小サイズガード: 幅/高さをキャンバス空間 1px 未満・反転にしない。
                constexpr f32 kMinSizePx = 1.0f;
                const f32 startW = (m_uiDragStartMax.x - m_uiDragStartMin.x) / scale;
                const f32 startH = (m_uiDragStartMax.y - m_uiDragStartMin.y) / scale;
                if (m_uiDragEdges & kUiEdgeL) rect.offsetMin.x += (std::min)(dxC, startW - kMinSizePx);
                if (m_uiDragEdges & kUiEdgeR) rect.offsetMax.x += (std::max)(dxC, kMinSizePx - startW);
                if (m_uiDragEdges & kUiEdgeT) rect.offsetMin.y += (std::min)(dyC, startH - kMinSizePx);
                if (m_uiDragEdges & kUiEdgeB) rect.offsetMax.y += (std::max)(dyC, kMinSizePx - startH);
            }
        }
    }

    // ---- 解決済み UI 矩形（描画順 = 奥→手前）。ドラッグ反映後に解決するので今フレームの位置 ----
    std::vector<UiResolvedRect> rects;
    UISystem::ResolveRects(reg, vpX, vpY, vpW, vpH, rects);

    auto findRect = [&rects](entt::entity e) -> const UiResolvedRect* {
        if (e == entt::null) return nullptr;
        for (const auto& rr : rects)
            if (rr.e == e) return &rr;
        return nullptr;
    };

    // 8 ハンドル（四隅 + 四辺中点）。配列順 = 当たり判定の優先順（角が先）。
    struct UiHandle { f32 x, y; int edges; ImGuiMouseCursor cursor; };
    auto makeHandles = [](const UiResolvedRect& rr, UiHandle out[8]) {
        const f32 midX = (rr.min.x + rr.max.x) * 0.5f;
        const f32 midY = (rr.min.y + rr.max.y) * 0.5f;
        out[0] = {rr.min.x, rr.min.y, kUiEdgeL | kUiEdgeT, ImGuiMouseCursor_ResizeNWSE};
        out[1] = {rr.max.x, rr.min.y, kUiEdgeR | kUiEdgeT, ImGuiMouseCursor_ResizeNESW};
        out[2] = {rr.min.x, rr.max.y, kUiEdgeL | kUiEdgeB, ImGuiMouseCursor_ResizeNESW};
        out[3] = {rr.max.x, rr.max.y, kUiEdgeR | kUiEdgeB, ImGuiMouseCursor_ResizeNWSE};
        out[4] = {midX,     rr.min.y, kUiEdgeT,            ImGuiMouseCursor_ResizeNS};
        out[5] = {midX,     rr.max.y, kUiEdgeB,            ImGuiMouseCursor_ResizeNS};
        out[6] = {rr.min.x, midY,     kUiEdgeL,            ImGuiMouseCursor_ResizeEW};
        out[7] = {rr.max.x, midY,     kUiEdgeR,            ImGuiMouseCursor_ResizeEW};
    };

    // 選択中エンティティの解決済み矩形（UIRect 持ちで可視ツリー内なら見つかる）。
    // 回転/スキュー中（hasXform）はリサイズハンドルを出さない（軸平行前提のため）。
    const UiResolvedRect* selRect = findRect(ctx.selectedEntity);
    UiHandle handles[8] = {};
    if (selRect && !selRect->hasXform)
        makeHandles(*selRect, handles);

    // ホバー中のハンドル（非ドラッグ時のみ。カーソル形状と色変化に使う）
    int hoveredHandle = -1;
    if (selRect && !selRect->hasXform && m_uiDragEdges == kUiDragNone && inViewport && !io.KeyAlt)
    {
        for (int i = 0; i < 8; ++i)
        {
            if (std::abs(mousePos.x - handles[i].x) <= ui::Px(kUiHandleHitHalf)
                && std::abs(mousePos.y - handles[i].y) <= ui::Px(kUiHandleHitHalf))
            {
                hoveredHandle = i;
                break;
            }
        }
    }

    // ---- カーソル形状（ハンドル = リサイズ向き / 矩形内 = 移動）----
    if (m_uiDragEdges > kUiDragMove)
    {
        for (int i = 0; selRect && i < 8; ++i)
            if (handles[i].edges == m_uiDragEdges) { ImGui::SetMouseCursor(handles[i].cursor); break; }
    }
    else if (m_uiDragEdges == kUiDragMove)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }
    else if (hoveredHandle >= 0)
    {
        ImGui::SetMouseCursor(handles[hoveredHandle].cursor);
    }
    else if (selRect && inViewport && !io.KeyAlt
             && uiedit::ResolvedRectContains(*selRect, ImVec2(mousePos.x, mousePos.y)))
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }

    // ---- クリック: ハンドル > UI 要素（手前優先） > 3D ピッキングへフォールスルー ----
    // gizmoBlocking は HandlePicking と同条件。ただし UIRect 持ちを選択中は RenderGizmo が
    // ギズモを抑制しており、Manipulate が呼ばれず ImGuizmo::IsOver() がステイルになるため除外。
    const bool uiRectSelected = ctx.selectedEntity != entt::null
        && reg.valid(ctx.selectedEntity) && reg.all_of<UIRect>(ctx.selectedEntity);
    const bool gizmoBlocking = ctx.HasSelection() && !uiRectSelected
        && (ImGuizmo::IsUsing() || ImGuizmo::IsOver());
    if (m_uiDragEdges == kUiDragNone && !m_uiClickConsumed
        && inViewport && !io.KeyAlt && !gizmoBlocking
        && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        if (hoveredHandle >= 0)
        {
            // リサイズ開始（選択中エンティティ。selRect が今フレーム解決済み = UIRect 保有保証）
            m_uiDragEntity      = ctx.selectedEntity;
            m_uiDragStartRect   = reg.get<UIRect>(ctx.selectedEntity);
            m_uiDragStartMouse  = {mousePos.x, mousePos.y};
            m_uiDragStartMin    = {selRect->min.x, selRect->min.y};
            m_uiDragStartMax    = {selRect->max.x, selRect->max.y};
            m_uiDragCanvasScale = selRect->canvasScale;
            m_uiDragEdges       = handles[hoveredHandle].edges;
            m_uiClickConsumed   = true;
        }
        else
        {
            // 後方走査 = 描画順の逆 = 最前面優先で UI 要素をヒットテスト
            // （回転/スキュー要素は逆写像で判定）
            const UiResolvedRect* hit = nullptr;
            for (auto it = rects.rbegin(); it != rects.rend(); ++it)
            {
                if (uiedit::ResolvedRectContains(*it, ImVec2(mousePos.x, mousePos.y)))
                {
                    hit = &(*it);
                    break;
                }
            }
            if (hit)
            {
                // クリック = 最外殻のウィジェット（ボタン本体など）を選択、ダブルクリックで 1 段
                // 深掘り（Figma / UMG 方式。ラベル(子 UIText)だけ掴んで「文字だけ動く」のを防ぐ）
                const bool dbl = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                const entt::entity target =
                    uiedit::ResolveClickTarget(reg, hit->e, ctx.selectedEntity, dbl);
                if (target != entt::null)
                {
                    if (io.KeyCtrl)
                    {
                        ctx.ToggleSelection(target);   // 3D ピッキングと同じマルチ選択
                    }
                    else
                    {
                        ctx.Select(target);
                        // 選択と同時に移動ドラッグ開始（Unity 同様、掴んでそのまま動かせる）
                        if (const UiResolvedRect* tr = findRect(target))
                        {
                            m_uiDragEntity      = target;
                            m_uiDragStartRect   = reg.get<UIRect>(target);
                            m_uiDragStartMouse  = {mousePos.x, mousePos.y};
                            m_uiDragStartMin    = {tr->min.x, tr->min.y};
                            m_uiDragStartMax    = {tr->max.x, tr->max.y};
                            m_uiDragCanvasScale = tr->canvasScale;
                            m_uiDragEdges       = kUiDragMove;
                        }
                    }
                }
                m_uiClickConsumed = true;
                // 選択が変わったので描画用に引き直す（ホバー状態は旧選択のものなので破棄）
                selRect = findRect(ctx.selectedEntity);
                if (selRect && !selRect->hasXform)
                    makeHandles(*selRect, handles);
                hoveredHandle = -1;
            }
            // ヒット無し → 消費しない = HandlePicking の 3D ピッキングへフォールスルー
        }
    }

    // ---- 選択中 UI 要素のアウトライン + 8 ハンドル描画（プレビューと同じ背景 DrawList）----
    if (selRect)
    {
        ImDrawList* dl = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
        dl->PushClipRect(ImVec2(vpX, vpY), ImVec2(vpX + vpW, vpY + vpH), true);
        uiedit::DrawResolvedOutline(dl, *selRect, UiSelCol(), ui::PxF(2.0f));
        for (int i = 0; !selRect->hasXform && i < 8; ++i)
        {
            const bool hot = (m_uiDragEdges > kUiDragMove)
                ? (handles[i].edges == m_uiDragEdges)
                : (i == hoveredHandle);
            const ImVec2 hmin(handles[i].x - ui::Px(kUiHandleHalf), handles[i].y - ui::Px(kUiHandleHalf));
            const ImVec2 hmax(handles[i].x + ui::Px(kUiHandleHalf), handles[i].y + ui::Px(kUiHandleHalf));
            dl->AddRectFilled(hmin, hmax, hot ? UiHandleHotCol() : kUiHandleCol);
            dl->AddRect(hmin, hmax, UiSelCol());
        }
        dl->PopClipRect();
    }
}

void SceneViewPanel::HandlePicking(entt::registry& reg,
                                   EditorContext& ctx,
                                   Camera* camera,
                                   f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    // ※ WantCaptureMouse には依存しない（PassthruCentralNode の挙動次第で
    //   中央ノード上でも true になり得るため）。クリックがビュー矩形内かは下で判定。
    //
    // ギズモによるブロックは「選択がある＝ギズモが実際に描画されている」ときだけ有効にする。
    // 選択が無いと RenderGizmo が Manipulate を呼ばず、ImGuizmo::IsOver() が直前に選択して
    // いたエンティティ位置の当たり判定を保持（ステイル）するため、同じ場所を再クリックしても
    // IsOver()==true で弾かれて再選択できない不具合になる（選択→解除→同じ物を再選択できない）。
    // UI 編集モードで UIRect 持ちを選択中も同じ理屈（RenderGizmo がギズモを抑制して
    // Manipulate が呼ばれない）で IsOver() がステイルになるため、ブロック判定から除外する。
    // 矩形選択の進行（空所クリックから始まったドラッグを追う。クリックの分岐より前に毎フレーム回す）
    UpdateMarquee(reg, ctx, camera, vpX, vpY, vpW, vpH);

    bool uiRectSelected = ctx.uiEditMode && ctx.selectedEntity != entt::null
        && reg.valid(ctx.selectedEntity) && reg.all_of<UIRect>(ctx.selectedEntity);
    // ★ギズモを隠している間は Manipulate が呼ばれず IsOver() がステイルになる（uiRectSelected と同じ理屈）ので見ない。
    // [H] 主選択がロック中ならギズモを出さない（Manipulate が呼ばれず IsOver() がステイルになる）ので同様に見ない。
    const bool primaryLocked = ctx.selectedEntity != entt::null
        && (eflags::IsLocked(reg, ctx.selectedEntity) || (reg.valid(ctx.selectedEntity) && eflags::Self<EditorFolder>(reg, ctx.selectedEntity)));
    bool gizmoBlocking = ctx.HasSelection() && !uiRectSelected && !primaryLocked && ctx.vpPrefs.showGizmo
        && (ImGuizmo::IsUsing() || ImGuizmo::IsOver());
    if (ImGui::GetIO().KeyAlt                 // Alt+左ドラッグはオービット操作なのでピッキングしない
        || gizmoBlocking
        || m_toolConsumed                     // ビューポートツール（地形ブラシ等）が消費済み
        || m_uiClickConsumed                  // UI 編集（HandleUiEditing）がこのクリックを消費済み
        || ctx.floatingToolWindowHovered      // フローティングツール窓の上のクリックは背後のシーンを選択しない
        || !ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        return;

    if (!camera) return;

    const ImVec2 mousePos = ImGui::GetIO().MousePos;

    if (mousePos.x < vpX || mousePos.x >= vpX + vpW
        || mousePos.y < vpY || mousePos.y >= vpY + vpH)
        return;

    // 計測（perf_stats の cpuScopeMs "picking"）。editorUi の内数（二重計上）。
    CpuScopeTimer _tPick(ctx.cpuScopeMs ? &ctx.cpuScopeMs[CpuPicking] : nullptr);

    // 三角形単位の精密ピッキング（ScenePick）。ブロードフェーズに Application の描画リストを
    // 使うので、旧実装のように 10 万体ぶんの ComputeWorldMatrix を回し直すことはもう無い。
    // アイコンの当たり半径は描画（光輪の半径 13 論理 px × DPI）と同じ定数から出す（W2-A6。ScenePick.h の IconPickRadiusPx）
    ScenePickOptions pickOpt;
    pickOpt.iconPixelRadius = IconPickRadiusPx(ui::Scale());
    const std::vector<ScenePickHit> hits = RaycastScene(
        reg, ctx.drawItems, *camera, vpX, vpY, vpW, vpH, mousePos.x, mousePos.y, pickOpt);

    // ヒットをエンティティ単位に畳む（同一エンティティの複数サブメッシュは 1 件扱い）。
    // 順序は距離（アイコン優先）そのままなので「手前 → 奥」の並びになる。
    // [H] ロックされた物（祖先のロック含む）と非表示の物は素通り（奥の物を選べる）。1 個も立っていないシーンでは判定ごと省く。
    const bool anyLock = eflags::AnyOf<EditorLocked>(reg), anyHide = eflags::AnyOf<EditorHidden>(reg);
    std::vector<entt::entity> chain;
    chain.reserve(hits.size());
    for (const ScenePickHit& h : hits)
    {
        if (anyLock && eflags::IsLocked(reg, h.entity)) continue;
        if (anyHide && eflags::IsHidden(reg, h.entity)) continue;
        if (std::find(chain.begin(), chain.end(), h.entity) == chain.end())
            chain.push_back(h.entity);
    }

    const bool ctrl = ImGui::GetIO().KeyCtrl;

    // ---- 重なりの循環選択（Unity と同じ）----
    // 同じ画面座標（数 px 以内）を短時間に連続クリックすると、手前 → 奥へ選択が進む。
    // 重なり列が前回と一致していることも条件にする（カメラを動かして中身が変わったら先頭へ戻す）。
    // Ctrl+クリック（トグル選択）中は循環させず常に最前面を対象にする
    //   ＝「奥のを意図せず足す/外す」が起きない＝マルチ選択の操作感を壊さない。
    const f32        kCycleRadius   = ui::Px(4.0f);  // 4px(論理) 以内は同じ場所とみなす
    const f32        kCycleRadiusSq = kCycleRadius * kCycleRadius;
    constexpr double kCycleTimeout  = 1.2;           // 秒。空くと先頭へリセット
    const double nowSec = ImGui::GetTime();
    const f32 mdx = mousePos.x - m_cyclePos.x;
    const f32 mdy = mousePos.y - m_cyclePos.y;

    int index = 0;
    if (!ctrl && chain.size() > 1
        && (mdx * mdx + mdy * mdy) <= kCycleRadiusSq
        && (nowSec - m_cycleTime) <= kCycleTimeout
        && chain == m_cycleChain)
    {
        index = (m_cycleIndex + 1) % static_cast<int>(chain.size());
    }

    m_cyclePos   = {mousePos.x, mousePos.y};
    m_cycleTime  = nowSec;
    m_cycleChain = chain;
    m_cycleIndex = index;

    const entt::entity picked =
        chain.empty() ? entt::null : chain[static_cast<size_t>(index)];

    if (ctrl)
    {
        if (picked != entt::null)
            ctx.ToggleSelection(picked);
    }
    else
    {
        ctx.Select(picked);
    }

    // 何も無い所を押した → ドラッグになれば矩形選択（離した時に確定）。クリックだけなら従来どおり選択解除で終わり。
    if (picked == entt::null && !ctx.uiEditMode)
    {
        m_mqDown   = true;
        m_mqActive = false;
        m_mqAdd    = ctrl || ImGui::GetIO().KeyShift;
        m_mqStart  = {mousePos.x, mousePos.y};
    }
}

// 矩形選択: 空所で押して 4px 以上ドラッグすると矩形を描き、離した時に矩形へ完全に収まる物を選ぶ。
//   ・メッシュ = 投影した AABB が矩形に収まる（巨大な床は矩形が全部を覆わない限り選ばれない）
//   ・ライト / カメラ等アイコン = Transform の投影位置が矩形の中
//   ・Ctrl / Shift で開始したら今の選択に足す（無ければ置き換え）
// 矩形の見た目は背景 DrawList のうっすらしたアクセント（ギズモと同じ層。ゲームの絵には写らない）。
void SceneViewPanel::UpdateMarquee(entt::registry& reg, EditorContext& ctx, Camera* camera,
                                   f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    ctx.marqueeActive = false;
    if (!m_mqDown) return;
    ImGuiIO& io = ImGui::GetIO();
    const bool cancel = io.KeyAlt || m_toolConsumed || !camera || ctx.floatingToolWindowHovered || ctx.uiEditMode;
    const ImVec2 mp = io.MousePos;
    if (cancel || (!io.MouseDown[ImGuiMouseButton_Left] && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)))
    {
        m_mqDown = m_mqActive = false;
        return;
    }
    const f32 dx = mp.x - m_mqStart.x, dy = mp.y - m_mqStart.y;
    if (!m_mqActive && std::sqrt(dx * dx + dy * dy) > ui::Px(vp::kMarqueeThresholdPx))
        m_mqActive = true;

    const vp::MarqueeRect m = vp::MakeMarquee(m_mqStart.x, m_mqStart.y,
        std::clamp(mp.x, vpX, vpX + vpW), std::clamp(mp.y, vpY, vpY + vpH));

    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        if (m_mqActive)
        {
            // 投影して矩形に収まるものを集める
            const XMMATRIX viewProj = camera->GetViewProjMatrix();
            auto project = [&](const XMVECTOR& p, float& sx, float& sy) -> bool
            {
                const XMVECTOR h = XMVector4Transform(XMVectorSetW(p, 1.0f), viewProj);
                const float w = XMVectorGetW(h);
                if (w <= 1e-4f) return false;
                sx = vpX + (XMVectorGetX(h) / w * 0.5f + 0.5f) * vpW;
                sy = vpY + (1.0f - (XMVectorGetY(h) / w * 0.5f + 0.5f)) * vpH;
                return true;
            };
            std::vector<entt::entity> hits;
            const bool anyLock = eflags::AnyOf<EditorLocked>(reg), anyHide = eflags::AnyOf<EditorHidden>(reg);
            auto consider = [&](entt::entity e)
            {
                if (anyLock && eflags::IsLocked(reg, e)) return;   // [H] ロックは矩形選択の対象外
                if (anyHide && eflags::IsHidden(reg, e)) return;
                if (std::find(hits.begin(), hits.end(), e) == hits.end()) hits.push_back(e);
            };
            if (ctx.drawItems)
            {
                for (const DrawItem& it : *ctx.drawItems)
                {
                    if (!it.renderer || !reg.valid(it.e) || reg.all_of<GridPlane>(it.e)) continue;
                    float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
                    bool ok = true;
                    for (int i = 0; i < 8 && ok; ++i)
                    {
                        const XMVECTOR c = XMVectorSet((i & 1) ? it.aabbMax.x : it.aabbMin.x, (i & 2) ? it.aabbMax.y : it.aabbMin.y,
                                                       (i & 4) ? it.aabbMax.z : it.aabbMin.z, 1.0f);
                        float sx, sy;
                        if (!project(c, sx, sy)) { ok = false; break; }
                        minX = std::min(minX, sx); maxX = std::max(maxX, sx);
                        minY = std::min(minY, sy); maxY = std::max(maxY, sy);
                    }
                    if (!ok) continue;
                    if (minX >= m.x0 && maxX <= m.x1 && minY >= m.y0 && maxY <= m.y1) consider(it.e);
                }
            }
            for (auto [e, tf] : reg.view<Transform>().each())
            {
                (void)tf;
                if (reg.all_of<MeshRenderer>(e)) continue;
                if (!(reg.all_of<DirectionalLight>(e) || reg.all_of<PointLight>(e) || reg.all_of<SpotLight>(e) || reg.all_of<CameraComponent>(e))) continue;
                const XMVECTOR wp = ComputeWorldMatrix(reg, e).r[3];
                float sx, sy;
                if (project(wp, sx, sy) && sx >= m.x0 && sx <= m.x1 && sy >= m.y0 && sy <= m.y1) consider(e);
            }
            if (!m_mqAdd) ctx.ClearSelection();
            for (entt::entity e : hits) ctx.AddToSelection(e);
        }
        m_mqDown = m_mqActive = false;
        return;
    }

    if (m_mqActive)
    {
        ctx.marqueeActive = true;
        ctx.marqueeX0 = m.x0; ctx.marqueeY0 = m.y0; ctx.marqueeX1 = m.x1; ctx.marqueeY1 = m.y1;
        ImDrawList* dl = ImGui::GetBackgroundDrawList(ImGui::GetMainViewport());
        const ImVec2 a(m.x0, m.y0), b(m.x1, m.y1);
        dl->AddRectFilled(a, b, ImGui::GetColorU32(theme::WithAlpha(ImVec4(theme::gg::kViewport.selOutline.x, theme::gg::kViewport.selOutline.y, theme::gg::kViewport.selOutline.z, 1.0f), 0.10f)));
        dl->AddRect(a, b, ImGui::GetColorU32(theme::WithAlpha(ImVec4(theme::gg::kViewport.selOutline.x, theme::gg::kViewport.selOutline.y, theme::gg::kViewport.selOutline.z, 1.0f), 0.85f)), 0.0f, 0, ui::PxF(1.0f));
    }
}

void SceneViewPanel::UpdateHover(entt::registry& reg, EditorContext& ctx, Camera* camera,
                                 f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    // W2-A7: 選択マーク（トンボ・寸法線・札）。エディタのシーンビューの分岐（EditorLayer の !isPlaying）からしか呼ばれない＝ゲームビューには描かない。
    selmarks::DrawInViewport(reg, ctx, camera, vpX, vpY, vpW, vpH, m_toolConsumed);

    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mp = io.MousePos;
    const bool anyDown = io.MouseDown[0] || io.MouseDown[1] || io.MouseDown[2];
    const bool blocked = !ctx.vpPrefs.hoverHighlight || !camera || anyDown || io.KeyAlt || ctx.marqueeActive
        || ctx.floatingToolWindowHovered || ctx.uiEditMode || ctx.flyMode
        || (ctx.vpPrefs.showGizmo && ctx.HasSelection() && !(ctx.selectedEntity != entt::null && (eflags::IsLocked(reg, ctx.selectedEntity) || (reg.valid(ctx.selectedEntity) && eflags::Self<EditorFolder>(reg, ctx.selectedEntity))))
            && (ImGuizmo::IsUsing() || ImGuizmo::IsOver()))
        || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)
        || !ctx.IsCursorInViewport(mp.x, mp.y)
        || mp.x < vpX || mp.x >= vpX + vpW || mp.y < vpY || mp.y >= vpY + vpH;
    if (blocked)
    {
        ctx.hoveredEntity = entt::null;
        m_hoverAge = 0;
        m_hoverMouse = {-1e9f, -1e9f};
        return;
    }
    // マウスが 1px 以上動いたか、8 フレームに 1 回（動かないカメラ / 動くオブジェクトの追従）だけ引き直す
    const f32 dx = mp.x - m_hoverMouse.x, dy = mp.y - m_hoverMouse.y;
    if (dx * dx + dy * dy < 1.0f && ++m_hoverAge < 8) return;
    m_hoverAge = 0;
    m_hoverMouse = {mp.x, mp.y};
    CpuScopeTimer _tHover(ctx.cpuScopeMs ? &ctx.cpuScopeMs[CpuPicking] : nullptr);
    ScenePickOptions opt;
    opt.includeNonMesh = false;   // 輪郭はメッシュだけ（アイコンには出さない）
    opt.maxCandidates = 32;
    const std::vector<ScenePickHit> hits = RaycastScene(reg, ctx.drawItems, *camera, vpX, vpY, vpW, vpH, mp.x, mp.y, opt);
    ctx.hoveredEntity = entt::null;
    for (const ScenePickHit& h : hits)   // [H] ロックされた物は強調しない（クリックでも選べないので）
    {
        if (eflags::IsLocked(reg, h.entity) || eflags::IsHidden(reg, h.entity)) continue;
        ctx.hoveredEntity = h.entity;
        break;
    }
}

bool SceneViewPanel::RunViewportTools(EditorContext& ctx,
                                      Camera* camera,
                                      f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    m_toolConsumed = false;
    if (ctx.viewportToolHandlers.empty() || !camera || vpW <= 0.0f || vpH <= 0.0f)
        return false;

    const ImGuiIO& io = ImGui::GetIO();

    ViewportInput in;
    in.mouseX   = io.MousePos.x;
    in.mouseY   = io.MousePos.y;
    in.vpX      = vpX;
    in.vpY      = vpY;
    in.vpW      = vpW;
    in.vpH      = vpH;
    in.camera   = camera;
    in.inViewport = !ctx.floatingToolWindowHovered
        && in.mouseX >= vpX && in.mouseX < vpX + vpW
        && in.mouseY >= vpY && in.mouseY < vpY + vpH;
    in.pressed  = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    in.dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f);
    in.released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    ScreenRay(*camera, vpX, vpY, vpW, vpH, in.mouseX, in.mouseY, in.rayOrigin, in.rayDir);

    for (auto& handler : ctx.viewportToolHandlers)
    {
        if (handler && handler(in)) { m_toolConsumed = true; break; }
    }
    return m_toolConsumed;
}

SubmeshPickResult SceneViewPanel::PickEntityAndSubmesh(entt::registry& reg,
                                                       EditorContext& ctx,
                                                       Camera* camera,
                                                       f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    SubmeshPickResult result;
    if (!camera) return result;

    const ImVec2 mousePos = ImGui::GetIO().MousePos;
    if (mousePos.x < vpX || mousePos.x >= vpX + vpW
        || mousePos.y < vpY || mousePos.y >= vpY + vpH)
        return result;

    CpuScopeTimer _tPick(ctx.cpuScopeMs ? &ctx.cpuScopeMs[CpuPicking] : nullptr);

    // マテリアル適用先の特定なのでメッシュ限定（アイコン/ワールドスプライトは拾わない）。
    // 床グリッドの除外は RaycastScene 側で済んでいる（描画リストが GridPlane を含まない／
    // フォールバック経路も exclude<GridPlane>）。これが無いと巨大な床平面が最近ヒットを奪い、
    // D&D したマテリアルがグリッドに吸われて「適用したのに何も変わらない」状態になる。
    ScenePickOptions opt;
    opt.includeNonMesh = false;

    const std::vector<ScenePickHit> hits = RaycastScene(
        reg, ctx.drawItems, *camera, vpX, vpY, vpW, vpH, mousePos.x, mousePos.y, opt);
    if (!hits.empty())
    {
        result.entity       = hits.front().entity;
        result.submeshIndex = hits.front().submeshIndex;
    }
    return result;
}

// ビューポートの右クリックメニュー（選択対象のコンテキストメニュー）。
// ★以前は「テクスチャを外す」1 項目（しかも大半は無効）だけの実質空のメニューだった。
//   対象（クリック位置のエンティティ）に応じて フォーカス / 複製 / 削除 / 親から外す / テクスチャを外す を出す。
//   何も無い所を右クリックしたときは出さない（右ドラッグのフライカメラと競合して邪魔になるため）。
//   右ボタンを押した位置から 6px 以上動かした（＝フライカメラで視点を回した）ときも出さない。
void SceneViewPanel::HandleTextureContextMenu(entt::registry& reg,
                                              EditorContext& ctx,
                                              Camera* camera,
                                              f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    ImGuiIO& io = ImGui::GetIO();

    // 押下位置からの移動量がこれ未満なら「ドラッグでない普通のクリック」とみなす。
    // フライカメラ(右クリック長押し+視点回転)は Application::Update が GetAsyncKeyState で
    // 独自に処理しており、ここでの ImGui 側クリック/ドラッグ判定とは完全に独立(同じ物理入力を
    // 両方が見ているだけなので、実際に視点を動かした操作はこの距離チェックで自然に弾かれる)。
    const float kClickDragThresholdSq = ui::Px(6.0f) * ui::Px(6.0f);  // DPI

    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        ImVec2 mp = io.MousePos;
        bool inViewport = !ctx.floatingToolWindowHovered
            && mp.x >= vpX && mp.x < vpX + vpW && mp.y >= vpY && mp.y < vpY + vpH;
        m_textureCtxTarget = {};
        if (inViewport && camera)
        {
            // メッシュに限らずライト/カメラのアイコンも対象にする（左クリックの選択と同じ当たり判定）
            ScenePickOptions pickOpt;   // アイコンの当たり半径 = 光輪の半径 × DPI + 余裕（左クリックの選択と同じ定数）
            pickOpt.iconPixelRadius = IconPickRadiusPx(ui::Scale());
            const std::vector<ScenePickHit> hits = RaycastScene(
                reg, ctx.drawItems, *camera, vpX, vpY, vpW, vpH, mp.x, mp.y, pickOpt);
            if (!hits.empty())
            {
                m_textureCtxTarget.entity       = hits.front().entity;
                m_textureCtxTarget.submeshIndex = hits.front().submeshIndex;
            }
        }
    }

    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && m_textureCtxTarget.entity != entt::null)
    {
        ImVec2 downPos = io.MouseClickedPos[ImGuiMouseButton_Right];
        ImVec2 upPos = io.MousePos;
        float dx = upPos.x - downPos.x, dy = upPos.y - downPos.y;
        if (dx * dx + dy * dy <= kClickDragThresholdSq && reg.valid(m_textureCtxTarget.entity))
        {
            // 対象が選択に入っていなければ選び直す（右クリックした物に対する操作にする）
            if (!ctx.IsSelected(m_textureCtxTarget.entity))
                ctx.Select(m_textureCtxTarget.entity);
            ImGui::OpenPopup("SceneViewTextureCtxMenu");
        }
    }

    ui::PushMenuStyle();
    if (ImGui::BeginPopup("SceneViewTextureCtxMenu"))
    {
        const entt::entity e = m_textureCtxTarget.entity;
        const u32 smi = m_textureCtxTarget.submeshIndex;
        if (e == entt::null || !reg.valid(e))
        {
            ImGui::CloseCurrentPopup();
        }
        else
        {
            const NameTag* nt = reg.try_get<NameTag>(e);
            ImGui::TextDisabled("%s", nt ? nt->name.c_str() : "(名前なし)");
            if (ctx.selectedEntities.size() > 1)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("ほか %zu 件", ctx.selectedEntities.size() - 1);
            }
            ImGui::Separator();

            if (ImGui::MenuItem("選択にフォーカス", cmd::ShortcutText("edit.focus")))
                ctx.pendingFocusSelection = true;
            if (ImGui::MenuItem("複製", cmd::ShortcutText("edit.duplicate")))
                for (auto s : ctx.selectedEntities) ctx.pendingDuplications.push_back(s);
            if (ImGui::MenuItem("削除", cmd::ShortcutText("edit.delete")))
            {
                // Undo コマンドは Application の遅延削除処理で積まれる
                for (auto s : ctx.selectedEntities) if (reg.valid(s)) ctx.pendingDeletions.push_back(s);
                ctx.ClearSelection();
            }

            const Transform* tf = reg.try_get<Transform>(e);
            if (tf && tf->parent != entt::null)
            {
                ImGui::Separator();
                if (ImGui::MenuItem("親から外す"))
                {
                    // ワールド位置は保つ（外した瞬間に物が飛ばない）
                    Transform before = reg.get<Transform>(e);
                    if (xform::Reparent(reg, e, entt::null, /*keepWorld=*/true))
                        ctx.undoSystem.PushCommand(std::make_unique<TransformCommand>(
                            &reg, e, before, reg.get<Transform>(e)));
                }
            }

            // テクスチャを差し替えている面だけに出す（無ければ項目ごと出さない）
            if (reg.all_of<MeshRenderer>(e) && reg.get<MeshRenderer>(e).HasAnyTextureOverride(smi))
            {
                ImGui::Separator();
                if (ImGui::MenuItem("テクスチャを外す"))
                {
                    auto& mr = reg.get<MeshRenderer>(e);
                    MeshRenderer before = mr;
                    MeshRenderer::SetOverride(mr.overrideAlbedoTexture, smi, "");
                    MeshRenderer::SetOverride(mr.overrideNormalTexture, smi, "");
                    MeshRenderer::SetOverride(mr.overrideMetalRoughnessTexture, smi, "");
                    MeshRenderer::SetOverride(mr.overrideEmissiveTexture, smi, "");
                    ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<MeshRenderer>>(
                        &reg, e, before, mr, "Material Texture"));
                }
            }
        }
        ImGui::EndPopup();
    }
    ui::PopMenuStyle();
}

void SceneViewPanel::HandleCameraNavigation(entt::registry& reg,
                                            EditorContext& ctx,
                                            Camera* camera,
                                            f32 vpX, f32 vpY, f32 vpW, f32 vpH)
{
    ImGuiIO& io = ImGui::GetIO();

    ImVec2 m = io.MousePos;
    bool inViewport = !ctx.floatingToolWindowHovered
                   && m.x >= vpX && m.x < vpX + vpW
                   && m.y >= vpY && m.y < vpY + vpH;

    // ギズモ操作中、またはカーソルがビュー外なら以降のカメラ操作はしない
    if (ImGuizmo::IsUsing() || !inViewport)
        return;

    // --- 2D ビューモード: パン（中ドラッグ）＋ズーム（ホイール）のみ。回転/ドリーなし ---
    // カメラの正射化・向き固定は Application 側で毎フレーム適用。ここでは x/y パンとズーム量だけ動かす。
    if (ctx.view2D)
    {
        // 回転は 0 固定なので MoveRight/MoveUp はそのままワールド X/Y 平行移動になる。
        // タッチパッド二本指（中ボタンの無い端末向け）: 横=左右パン, SHIFT+縦=上下パン, 縦=ズーム。
        // 上のヒント表示と一致させる。パン量はズーム（=見えてる世界サイズ）に比例。
        f32 panStep = (std::max)(0.5f, ctx.view2DZoom) * 0.2f;

        if (io.MouseWheel != 0.0f)
        {
            if (io.KeyShift)
                camera->MoveUp(io.MouseWheel * panStep);          // SHIFT+縦: 上下パン
            else
            {
                f32 factor = (io.MouseWheel > 0.0f) ? 0.9f : (1.0f / 0.9f);
                ctx.view2DZoom = std::clamp(ctx.view2DZoom * factor, 0.2f, 1000.0f);  // 縦: ズーム
            }
        }
        if (io.MouseWheelH != 0.0f)
            camera->MoveRight(-io.MouseWheelH * panStep);         // 横: 左右パン（符号は 3D 側と統一）

        // 中ドラッグ: パン（マウス用）。画面ピクセル → 世界量は「ビュー縦 = 2*zoom」をビュー高で割って換算。
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
        {
            f32 worldPerPixel = (2.0f * ctx.view2DZoom) / (std::max)(1.0f, vpH);
            camera->MoveRight(-io.MouseDelta.x * worldPerPixel);
            camera->MoveUp(io.MouseDelta.y * worldPerPixel);
        }
        return;
    }

    // --- ホイール/パンの基準距離を毎フレーム更新 ---
    // m_orbitDistance は元々 Alt オービット中(下の 1 箇所)でしか更新されず、
    // オービットを一度もしなければ初期値 10.0 のままだった。その結果ホイールの
    // step が max(0.5, 10*0.15)=1.5 に固定され、カメラを遠くへ引くほど 1 ノッチの
    // 移動量が相対的に小さくなり「引いても距離が変わらない」ように見えていた。
    // 注視点(選択物、無ければ原点)までの実距離を毎フレーム入れて、距離に比例した
    // 指数的なズーム感にする(Unity/Blender と同じ挙動)。パン量も同じ距離を使う。
    if (!(io.KeyAlt && io.MouseDown[ImGuiMouseButton_Left]))   // オービット中は確定済みの距離を維持
    {
        XMFLOAT3 pivot{0, 0, 0};
        if (ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity)
            && reg.all_of<Transform>(ctx.selectedEntity))
        {
            const auto& t = reg.get<Transform>(ctx.selectedEntity);
            pivot = t.position;
            if (t.parent != entt::null && reg.valid(t.parent))
            {
                XMFLOAT4X4 wf;
                XMStoreFloat4x4(&wf, ComputeWorldMatrix(reg, ctx.selectedEntity));
                pivot = {wf._41, wf._42, wf._43};
            }
        }
        XMFLOAT3 camPosNow = camera->GetPosition();
        XMVECTOR d = XMLoadFloat3(&camPosNow) - XMLoadFloat3(&pivot);
        m_orbitDistance = std::clamp(XMVectorGetX(XMVector3Length(d)), 0.5f, 1000.0f);
    }

    // --- タッチパッド/ホイール ナビゲーション ---
    //   縦スワイプ(二本指)        : 前後
    //   SHIFT + 縦スワイプ          : 上下
    //   Ctrl + 縦スワイプ / ピンチ  : ズーム
    //   横スワイプ(二本指)        : 左右ストレイフ
    //   右ドラッグ中の縦スワイプ    : フライ移動速度の増減
    {
        const f32 step = (std::max)(0.5f, m_orbitDistance * 0.15f);

        // マウスカーソルを通るレイ方向へカメラをドリーする＝カーソル位置を中心にズーム。
        // ピッキングと同じ NDC→ワールドのレイ計算を流用。amount 正でズームイン（カーソルへ前進）。
        auto zoomTowardCursor = [&](f32 amount)
        {
            f32 ndcX = ((m.x - vpX) / vpW) * 2.0f - 1.0f;
            f32 ndcY = 1.0f - ((m.y - vpY) / vpH) * 2.0f;

            XMMATRIX invProj = XMMatrixInverse(nullptr, camera->GetProjectionMatrix());
            XMMATRIX invView = XMMatrixInverse(nullptr, camera->GetViewMatrix());

            XMVECTOR rayClip = XMVectorSet(ndcX, ndcY, 1.0f, 1.0f);
            XMVECTOR rayEye  = XMVector4Transform(rayClip, invProj);
            rayEye = XMVectorSetZ(rayEye, 1.0f);
            rayEye = XMVectorSetW(rayEye, 0.0f);
            XMVECTOR rayDir  = XMVector3Normalize(XMVector4Transform(rayEye, invView));

            XMFLOAT3 camPosF = camera->GetPosition();
            XMVECTOR pos = XMVectorAdd(XMLoadFloat3(&camPosF), XMVectorScale(rayDir, amount));
            XMFLOAT3 outPos;
            XMStoreFloat3(&outPos, pos);
            camera->SetPosition(outPos);
        };

        if (io.MouseWheel != 0.0f)
        {
            if (io.MouseDown[ImGuiMouseButton_Right])
            {
                f32 speed = camera->GetMoveSpeed();
                speed *= (io.MouseWheel > 0.0f) ? 1.15f : (1.0f / 1.15f);
                camera->SetMoveSpeed(std::clamp(speed, 0.2f, 200.0f));
            }
            else if (io.KeyShift)
            {
                camera->MoveUp(io.MouseWheel * step);              // 上下
            }
            else if (io.KeyCtrl)
            {
                zoomTowardCursor(io.MouseWheel * step * 1.6f);     // ズーム（ピンチ・カーソル中心）
            }
            else
            {
                camera->MoveForward(io.MouseWheel * step);         // 前後（移動）
            }
        }

        // 横スワイプ（二本指 左右）: ストレイフ。右ドラッグ中は速度調整を優先して無効。
        if (io.MouseWheelH != 0.0f && !io.MouseDown[ImGuiMouseButton_Right])
        {
            camera->MoveRight(-io.MouseWheelH * step);             // 左右（符号反転）
        }
    }

    // --- 中ボタンドラッグ: パン ---
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
    {
        f32 panScale = 0.0015f * (std::max)(1.0f, m_orbitDistance);
        camera->MoveRight(-io.MouseDelta.x * panScale);
        camera->MoveUp(io.MouseDelta.y * panScale);
    }

    // --- Alt + 左ドラッグ: 選択物（無ければ前方点）を中心にオービット ---
    if (io.KeyAlt && io.MouseDown[ImGuiMouseButton_Left])
    {
        // ドラッグ開始フレームで pivot と距離を確定
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            XMFLOAT3 camPos = camera->GetPosition();
            XMFLOAT3 fwd    = camera->GetForward();
            XMFLOAT3 pivot  = {camPos.x + fwd.x * 10.0f,
                               camPos.y + fwd.y * 10.0f,
                               camPos.z + fwd.z * 10.0f};

            if (ctx.HasSelection() && reg.valid(ctx.selectedEntity)
                && reg.all_of<Transform>(ctx.selectedEntity))
            {
                const auto& t = reg.get<Transform>(ctx.selectedEntity);
                pivot = t.position;
                if (t.parent != entt::null && reg.valid(t.parent))
                {
                    XMFLOAT4X4 wf;
                    XMStoreFloat4x4(&wf, ComputeWorldMatrix(reg, ctx.selectedEntity));
                    pivot = {wf._41, wf._42, wf._43};
                }
            }

            m_orbitPivot = pivot;
            XMVECTOR p = XMLoadFloat3(&pivot);
            XMVECTOR c = XMLoadFloat3(&camPos);
            m_orbitDistance = (std::max)(0.001f, XMVectorGetX(XMVector3Length(c - p)));
        }

        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
        {
            f32 sens = camera->GetMouseSensitivity();
            camera->Rotate(io.MouseDelta.x * sens, -io.MouseDelta.y * sens);

            // pivot から距離を保って再配置（forward は Rotate で更新済み）
            XMFLOAT3 fwd = camera->GetForward();
            XMVECTOR p = XMLoadFloat3(&m_orbitPivot);
            XMVECTOR f = XMLoadFloat3(&fwd);
            XMFLOAT3 np;
            XMStoreFloat3(&np, p - f * m_orbitDistance);
            camera->SetPosition(np);
        }
    }
}

void SceneViewPanel::HandleDeleteKey(entt::registry& reg,
                                     EditorContext& ctx,
                                     Scene* /*scene*/,
                                     f32 /*vpX*/, f32 /*vpY*/, f32 /*vpW*/, f32 /*vpH*/)
{
    if (!ctx.HasSelection()) return;
    // 文字入力中は反応しない。※ WantCaptureKeyboard は NavEnableKeyboard 有効だと「どこかの窓にフォーカスが
    //   あるだけ」で true になるので使わない（EditorCommands.cpp の Typing の注記を参照）。
    if (ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive()) return;
    // ★フォーカスのあるパネルだけが Del に反応する。ヒエラルキー / アセットブラウザ等にフォーカスがある間は
    //   ここ（ビューポート）は反応しない。以前は WantCaptureKeyboard しか見ておらず、アセットの削除確認と
    //   エンティティ削除が同時に走り得た。focusedPanel==None は「ビューポートが最後にクリックされた」状態。
    if (ctx.focusedPanel != EditorContext::Panel::None) return;

    // ビューポートの右クリックはフライカメラ専用にしたので、削除は Del キーで行う
    // （右クリック削除は Hierarchy パネルのコンテキストメニューで担保）。
    // ImGui::IsKeyPressed は WndProc 経由＝ウィンドウがフォーカスされている時だけ true になるので、
    // 別アプリ作業中の Del がエンティティを消すのを防げる（GetAsyncKeyState はフォーカス無関係）。
    bool deletePressed = ImGui::IsKeyPressed(ImGuiKey_Delete, false);

    if (deletePressed)
    {
        // マルチ選択の全エンティティを削除
        // Undo コマンドは Application の遅延削除処理で積まれる
        for (auto e : ctx.selectedEntities)
        {
            if (!reg.valid(e)) continue;
            ctx.pendingDeletions.push_back(e);
        }
        ctx.ClearSelection();
    }
}

} // namespace dx12e
