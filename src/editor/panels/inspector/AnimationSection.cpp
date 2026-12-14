// インスペクターの節: SkeletalAnimation, AnimatorController, FootIK, NodeAnimationComp（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/AnimatorController.h"
#include "ecs/components/FootIK.h"
#include "ecs/components/NodeAnimationComp.h"
#include "ecs/components/SkeletalAnimation.h"
#include "editor/UiTokens.h"

namespace dx12e
{

// SkeletalAnimation
void InspectorPanel::SecSkeletalAnimation(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<SkeletalAnimation>(reg, ctx))
    {
        auto& skelAnim = reg.get<SkeletalAnimation>(ctx.selectedEntity);
        if (skelAnim.animator && IconHeader(ic, ic ? ic->entMesh : 0, "SkeletalAnimation"))
        {
            if (pg::Begin("SkeletalAnimation"))
            {
                pg::Text("Bones", "%d",
                    static_cast<int>(skelAnim.skeleton ? skelAnim.skeleton->GetBoneCount() : 0));
                pg::Text("Clips", "%d", static_cast<int>(skelAnim.clips.size()));
                pg::End();
            }

            for (i32 i = 0; i < static_cast<i32>(skelAnim.clips.size()); ++i)
            {
                const auto& clip = skelAnim.clips[i];
                std::string label = clip->GetName().empty()
                    ? ("Clip " + std::to_string(i))
                    : clip->GetName();
                if (ImGui::Selectable(label.c_str()))
                    skelAnim.animator->CrossFadeTo(clip.get(), 0.3f);
            }
        }
    }
}
INSPECTOR_LEGACY_DRAW(SkeletalAnimation)

// AnimatorController（.animfsm ステートマシン）。
// 編集できるのはパスとパラメータだけ。グラフの構造は JSON アセット側にあるので
// ここは「現在の状態を見せるライブ表示」に徹する（決定 2: グラフエディタは作らない）。
void InspectorPanel::SecAnimatorController(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<AnimatorController>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "AnimatorController");
        bool removed = ComponentRemoveMenu<AnimatorController>(reg, ctx, ctx.selectedEntity,
                                                               "AnimatorController");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_animatorControllerEdit);
            auto& ac = reg.get<AnimatorController>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("AnimatorController"))
            {
                changed |= pg::InputTextStr("グラフ Graph", ac.graphPath, &active,
                    "assets 相対の .animfsm パス（例 animfsm/humanoid_locomotion.animfsm）。"
                    "中身はテキストエディタで編集する");
                changed |= AcceptAssetPathDrop(ac.graphPath, ".animfsm", m_assetsDir);
                changed |= pg::Checkbox("開始時に再生 Play On Start", &ac.playOnStart);
                changed |= pg::Float("速度 Speed", &ac.speed, 0.01f, 0.0f, 4.0f, "%.2f", &active,
                    "グラフ全体の再生速度倍率");
                changed |= pg::InputTextStr("イベント接頭辞 Event Channel", ac.eventChannel, &active,
                    "クリップイベント名の前に付ける文字列（空 = 素の名前で EventBus へ）");
                pg::End();
            }

            if (!reg.all_of<SkeletalAnimation>(ctx.selectedEntity))
                ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnA),
                                   "SkeletalAnimation が無いと動きません");

            // --- 読み取り専用のライブ表示 ---
            if (ac._failed)
            {
                ImGui::TextColored(ui::tok::V(ui::tok::K::TextBadA),
                                   ".animfsm の読み込みに失敗（ログを確認）");
            }
            else if (ac._state && ac._state->valid && reg.all_of<SkeletalAnimation>(ctx.selectedEntity))
            {
                auto& sa = reg.get<SkeletalAnimation>(ctx.selectedEntity);
                if (pg::Begin("実行状態 Runtime"))
                {
                    for (size_t li = 0; li < ac._state->layers.size(); ++li)
                    {
                        const auto& lr  = ac._state->layers[li];
                        const auto& def = ac._state->asset.layers[li];
                        const char* stateName =
                            (lr.curState >= 0 && lr.curState < static_cast<i32>(def.states.size()))
                            ? def.states[static_cast<size_t>(lr.curState)].name.c_str() : "-";
                        pg::Text(def.name.c_str(), "%s  (w=%.2f, t=%.2f)%s",
                                 stateName, lr.weight,
                                 anim_graph::NormalizedTime(*ac._state, static_cast<u32>(li), sa.clips),
                                 lr.inTransition ? "  →遷移中" : "");
                    }
                    for (const auto& [name, v] : ac._state->params)
                    {
                        if (v.type == AnimParamType::Float) pg::Text(name.c_str(), "%.3f", v.f);
                        else                                pg::Text(name.c_str(), "%s", v.b ? "true" : "false");
                    }
                    pg::End();
                }
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_animatorControllerEdit, changed, active,
                    "AnimatorController");
        }
    }
}
INSPECTOR_LEGACY_DRAW(AnimatorController)

// FootIK（接地補正）
void InspectorPanel::SecFootIK(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<FootIK>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "FootIK");
        bool removed = ComponentRemoveMenu<FootIK>(reg, ctx, ctx.selectedEntity, "FootIK");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_footIkEdit);
            auto& ik = reg.get<FootIK>(ctx.selectedEntity);
            bool changed = false, active = false;

            if (pg::Begin("FootIK"))
            {
                changed |= pg::Checkbox("有効 Enabled", &ik.enabled);
                changed |= pg::Float("効き Weight", &ik.weight, 0.01f, 0.0f, 1.0f, "%.2f", &active,
                    "0 で無効、1 で完全に接地補正する");
                changed |= pg::Float("足首の高さ Foot Height", &ik.footHeight, 0.005f, 0.0f, 0.5f,
                    "%.3f", &active, "レストポーズでの足首の地面からの高さ(m)");
                changed |= pg::Float("レイ開始オフセット Ray Up", &ik.rayUpOffset, 0.01f, 0.0f, 2.0f,
                    "%.2f", &active, "足首から何 m 上からレイを打つか");
                changed |= pg::Float("レイ長さ Ray Length", &ik.rayLength, 0.01f, 0.05f, 5.0f,
                    "%.2f", &active);
                changed |= pg::Float("腰下げ上限 Max Pelvis Drop", &ik.maxPelvisDrop, 0.01f, 0.0f, 2.0f,
                    "%.2f", &active, "これを超える段差は諦める(m)");
                changed |= pg::Checkbox("面法線に合わせる Align To Normal", &ik.alignToNormal,
                    "斜面で足を寝かせる");
                changed |= pg::Float("傾きの上限 Max Foot Pitch", &ik.maxFootPitchDeg, 1.0f, 0.0f, 90.0f,
                    "%.0f", &active, "急斜面で足が不自然にねじれるのを防ぐ(度)");
                changed |= pg::Float("平滑時間 Smooth Time", &ik.smoothTime, 0.005f, 0.0f, 0.5f,
                    "%.3f", &active, "段差でレイが飛ぶのをならす時定数(秒)");
                changed |= pg::Float("フェード時間 Fade Out", &ik.fadeOutTime, 0.005f, 0.0f, 1.0f,
                    "%.3f", &active, "非接地(ジャンプ中など)で IK を切る時間(秒)");
                pg::End();
            }

            if (pg::Begin("ボーン指定 Bones（空 = 自動推定）"))
            {
                changed |= pg::InputTextStr("左 股関節 L Hip",  ik.leftHipBone,  &active);
                changed |= pg::InputTextStr("左 膝 L Knee",     ik.leftKneeBone, &active);
                changed |= pg::InputTextStr("左 足首 L Foot",   ik.leftFootBone, &active);
                changed |= pg::InputTextStr("右 股関節 R Hip",  ik.rightHipBone,  &active);
                changed |= pg::InputTextStr("右 膝 R Knee",     ik.rightKneeBone, &active);
                changed |= pg::InputTextStr("右 足首 R Foot",   ik.rightFootBone, &active);
                changed |= pg::InputTextStr("腰 Pelvis",        ik.pelvisBone,    &active);
                pg::End();
            }

            if (!reg.all_of<SkeletalAnimation>(ctx.selectedEntity))
                ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnA),
                                   "SkeletalAnimation が無いと動きません");
            else if (ik._resolveFailed)
                ImGui::TextColored(ui::tok::V(ui::tok::K::TextBadA),
                                   "足ボーンを特定できません。上のボーン名を明示指定してください"
                                   "（候補はログに出ています）");

            // 読み取り専用のライブ表示（Play 中のみ動く）
            if (ik._resolved)
            {
                auto& sa = reg.get<SkeletalAnimation>(ctx.selectedEntity);
                auto boneName = [&](i32 b) -> const char* {
                    return (sa.skeleton && b >= 0 && static_cast<u32>(b) < sa.skeleton->GetBoneCount())
                         ? sa.skeleton->GetBone(static_cast<u32>(b)).name.c_str() : "-";
                };
                if (pg::Begin("解決結果 / 実行状態"))
                {
                    pg::Text("左脚", "%s / %s / %s",
                             boneName(ik._lHip), boneName(ik._lKnee), boneName(ik._lFoot));
                    pg::Text("右脚", "%s / %s / %s",
                             boneName(ik._rHip), boneName(ik._rKnee), boneName(ik._rFoot));
                    pg::Text("腰", "%s", boneName(ik._pelvis));
                    pg::Text("接地", "L=%s(w %.2f)  R=%s(w %.2f)",
                             ik._lContact ? "○" : "×", ik._lWeight,
                             ik._rContact ? "○" : "×", ik._rWeight);
                    pg::Text("補正量", "L %+.3fm  R %+.3fm  腰 %+.3fm",
                             ik._lLift, ik._rLift, ik._pelvisDrop);
                    pg::End();
                }
                ImGui::TextDisabled("※ Play 中のみ動きます（物理ボディが要るため）");
            }
            EndEdit(reg, ctx, ctx.selectedEntity, m_footIkEdit, changed, active, "FootIK");
        }
    }
}
INSPECTOR_LEGACY_DRAW(FootIK)

// NodeAnimation
void InspectorPanel::SecNodeAnimationComp(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<NodeAnimationComp>(reg, ctx))
    {
        auto& nodeAnim = reg.get<NodeAnimationComp>(ctx.selectedEntity);
        if (nodeAnim.nodeAnimator && IconHeader(ic, ic ? ic->entMesh : 0, "NodeAnimation"))
        {
            ImGui::Text("Clips: %d", static_cast<int>(nodeAnim.clips.size()));
            for (i32 i = 0; i < static_cast<i32>(nodeAnim.clips.size()); ++i)
            {
                const auto& clip = nodeAnim.clips[i];
                std::string label = clip->GetName().empty()
                    ? ("Clip " + std::to_string(i))
                    : clip->GetName();
                if (ImGui::Selectable(label.c_str()))
                    nodeAnim.nodeAnimator->CrossFadeTo(clip.get(), 0.3f);
            }
        }
    }
}
INSPECTOR_LEGACY_DRAW(NodeAnimationComp)

} // namespace dx12e
