// インスペクターの節: FoliageLayer, InstanceGroup, GridPlane, Gimmick, Trigger（W2-A8a。InspectorPanel.cpp のラムダだった節の本体を、そのまま member 関数へ移したもの）。
// 登録は InspectorSectionList.inc。状態（m_*Edit など）が InspectorPanel の member なので、節は InspectorPanel::Sec<名前> として定義する。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "renderer/foliage/FoliageMath.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/FoliageLayer.h"
#include "ecs/components/Gimmick.h"
#include "ecs/components/GridPlane.h"
#include "ecs/components/InstanceGroupComp.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Trigger.h"

namespace dx12e
{

// FoliageLayer（植生 F1。1 コンポーネント = N 個のインスタンス）
void InspectorPanel::SecFoliageLayer(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<FoliageLayer>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Foliage Layer");
        bool removed = ComponentRemoveMenu<FoliageLayer>(reg, ctx, ctx.selectedEntity, "FoliageLayer");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_foliageLayerEdit);
            auto& l = reg.get<FoliageLayer>(ctx.selectedEntity);
            bool changed = false, active = false;
            if (pg::Begin("FoliageLayer"))
            {
                changed |= pg::Checkbox("有効 Enabled", &l.enabled);
                pg::Group("モデル（種別ごとの LOD チェーン）");
                changed |= pg::InputTextStr("種別 0", l.variant0, &active, "「;」区切りで LOD0..3（assets 相対）。例: foliage/tree_lod0.glb;foliage/tree_lod1.glb;foliage/tree_lod2.glb");
                changed |= pg::InputTextStr("種別 1", l.variant1, &active, "インスタンスの type バイトが 1 のもの用（空なら種別 0 を使う）");
                changed |= pg::InputTextStr("種別 2", l.variant2, &active);
                changed |= pg::InputTextStr("種別 3", l.variant3, &active);
                pg::Group("距離 m");
                changed |= pg::Float("LOD0 → 1", &l.lodDist0, 0.5f, 0.5f, 5000.0f, "%.1f", &active);
                changed |= pg::Float("LOD1 → 2", &l.lodDist1, 0.5f, 0.5f, 5000.0f, "%.1f", &active);
                changed |= pg::Float("LOD2 → 3", &l.lodDist2, 0.5f, 0.5f, 5000.0f, "%.1f", &active);
                changed |= pg::Float("描画の最大距離", &l.cullDistance, 1.0f, 1.0f, 20000.0f, "%.0f", &active, "これより遠くは描かない");
                changed |= pg::SliderFloat("間引き開始", &l.thinStart, 0.0f, 0.99f, "%.2f", &active, "最大距離のこの割合から密度を落とす");
                changed |= pg::SliderFloat("LOD ディザ幅", &l.lodFade, 0.0f, 0.45f, "%.2f", &active, "切替距離 ±この割合でスクリーンドアのクロスフェード（0 = オフ）");
                pg::Group("影");
                changed |= pg::Checkbox("影を落とす", &l.castShadow);
                changed |= pg::Float("影の距離", &l.shadowDistance, 1.0f, 1.0f, 2000.0f, "%.0f", &active);
                changed |= pg::Int("影を落とす最遠 LOD", &l.shadowMaxLod, 1.0f, 0, 3, &active, "遠い LOD（クロスカード等）は影を落とさない");
                pg::Group("見た目");
                changed |= pg::Color3("色", &l.tint.x);
                changed |= pg::SliderFloat("AO の効き", &l.aoStrength, 0.0f, 1.0f, "%.2f", &active, "頂点色 A（焼き込み AO）をどれだけ暗さに使うか");
                pg::Group("風（シーンの風は植生ツール窓 / MCP set_wind）");
                changed |= pg::Checkbox("風を受ける", &l.windEnabled);
                changed |= pg::Float("幹の曲げ", &l.windBend, 0.02f, 0.0f, 20.0f, "%.2f", &active, "1 = 標準。頂点色 B が曲げの重み");
                changed |= pg::Float("葉のはばたき m", &l.windFlutter, 0.005f, 0.0f, 2.0f, "%.3f", &active, "頂点色 R が振幅の重み・G が位相。0 = オフ");
                changed |= pg::Float("曲げの指数", &l.windBendExp, 0.05f, 0.1f, 8.0f, "%.2f", &active, "大きいほど先端だけが曲がる");
                pg::Group("カリング");
                changed |= pg::Checkbox("HZB 遮蔽カリング", &l.hzbCulling, "前フレームの Hi-Z ピラミッドで隠れたインスタンスを落とす（オクルージョンカリングが有効なとき）");
                int mv = static_cast<int>(l.maxVisible);
                if (pg::Int("list 容量", &mv, 1024.0f, 1024, 4194304, &active, "LOD ごとの描画バッファの容量（超えた分は描かれない）")) { l.maxVisible = static_cast<u32>(mv); changed = true; }
                pg::End();
            }
            const u32 fn = dx12e::foliage::InstanceCount(l);
            ImGui::TextDisabled("インスタンス %u 個 / %.1f MB（.dxfoliage: %s）", fn, static_cast<double>(fn) * 32.0 / (1024.0 * 1024.0),
                                l.instancePath.empty() ? "未保存" : l.instancePath.c_str());
            if (l.variant0.empty()) WarnText("種別 0 のモデルが空です（何も描かれません）");
            else if (fn == 0 && l.instancePath.empty()) WarnText("インスタンスがありません（植生ツールで散布するか MCP foliage_scatter）");
            if (ImGui::SmallButton("植生ツール（散布・ブラシ・風）を開く")) ctx.showFoliageTool = true;
            EndEdit(reg, ctx, ctx.selectedEntity, m_foliageLayerEdit, changed, active, "FoliageLayer");
        }
    }
}
INSPECTOR_LEGACY_DRAW(FoliageLayer)

// InstanceGroup（同じモデル・同じ材質の静的配置 N 個を 1 エンティティにまとめた圧縮表現）
void InspectorPanel::SecInstanceGroup(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<InstanceGroup>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Instance Group");
        bool removed = ComponentRemoveMenu<InstanceGroup>(reg, ctx, ctx.selectedEntity, "InstanceGroup");
        if (open && !removed)
        {
            const auto& g = reg.get<InstanceGroup>(ctx.selectedEntity);
            const u32 n = g._set ? g._set->Count() : 0u;
            const auto* mr = reg.try_get<MeshRenderer>(ctx.selectedEntity);
            if (pg::Begin("InstanceGroup"))
            {
                pg::Group("内容");
                ImGui::TextDisabled("モデル"); ImGui::SameLine();
                {
                    // 長い絶対パスは見切れるので、ファイル名だけを出してツールチップに全体を置く
                    const std::string full = mr ? mr->modelPath : std::string();
                    const std::string leaf = full.empty() ? std::string("（なし）") : std::filesystem::path(full).filename().string();
                    ImGui::TextUnformatted(leaf.c_str());
                    if (!full.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
                }
                ImGui::TextDisabled("個数"); ImGui::SameLine();
                ImGui::Text("%u 個（%.1f KB）", n, static_cast<double>(n) * sizeof(instgroup::InstanceTRS) / 1024.0);
                if (mr) { ImGui::TextDisabled("サブメッシュ"); ImGui::SameLine(); ImGui::Text("%d", static_cast<int>(mr->meshes.size())); }
                ImGui::TextDisabled("当たり判定"); ImGui::SameLine();
                ImGui::TextUnformatted(reg.all_of<MeshCollider>(ctx.selectedEntity) ? "メッシュ（静的）" : "なし");
                pg::End();
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("材質・シェーダ・コライダーは全インスタンスで共通です（このエンティティの MeshRenderer などで編集）。");
            ImGui::TextWrapped("インスタンスの座標は <シーン名>.inst/<guid>.jsonl（1 行 1 個）。個別の移動は MCP の instance_group（set / add / remove）。");
            ImGui::PopStyleColor();
            if (mr && (mr->uvScaleU != 1.0f || mr->uvScaleV != 1.0f))
                WarnText("UV タイリングは頂点を書き換えるため、群（共有メッシュ）では使えません");
            if (ui::v2::Button("展開（個別エンティティへ戻す）"))
                ctx.pendingExplodeInstanceGroup = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%u 個のエンティティに戻します（Undo できます）", n);
        }
    }
}
INSPECTOR_LEGACY_DRAW(InstanceGroup)

// GridPlane
void InspectorPanel::SecGridPlane(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<GridPlane>(reg, ctx))
    {
        if (IconHeader(ic, ic ? ic->entEmpty : 0, "GridPlane"))
        {
            auto& gp = reg.get<GridPlane>(ctx.selectedEntity);
            if (pg::Begin("GridPlane"))
            {
                pg::Checkbox("有効 Enabled", &gp.enabled);
                pg::End();
            }
        }
    }
}
INSPECTOR_LEGACY_DRAW(GridPlane)

// ライト（Point / Directional / Spot）は上部の専用ヒーローカード（RenderLightHero）で編集する。
// Gimmick（ステージギミック: 時間で動く/塞ぐ部品。動きは Lua が駆動）
void InspectorPanel::SecGimmick(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<Gimmick>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entMesh : 0, "Gimmick");
        bool removed = ComponentRemoveMenu<Gimmick>(reg, ctx, ctx.selectedEntity, "Gimmick");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_gimmickEdit);
            auto& gm = reg.get<Gimmick>(ctx.selectedEntity);
            bool changed = false, active = false;
            const char* kinds[] = { "Static Wall（動かない壁）", "Spike Pulse（上下するトゲ）",
                                    "Slide X（左右に動く）", "Slide Z（前後に動く）" };
            if (pg::Begin("Gimmick"))
            {
                changed |= pg::Combo("種類 Kind", &gm.kind, kinds, IM_ARRAYSIZE(kinds));
                if (gm.kind < 0) gm.kind = 0; if (gm.kind > 3) gm.kind = 3;
                if (gm.kind != 0)  // Static 以外は動きパラメータを表示
                {
                    changed |= pg::Float("周期 Period(s)", &gm.period, 0.05f, 0.2f, 30.0f, "%.2f", &active);
                    changed |= pg::SliderFloat("位相 Phase", &gm.phase, 0.0f, 1.0f, "%.2f", &active);
                    changed |= pg::Float("振幅 Amplitude", &gm.amplitude, 0.05f, 0.0f, 30.0f, "%.2f", &active);
                }
                if (gm.kind == 1)  // SpikePulse 固有
                {
                    changed |= pg::SliderFloat("塞ぐ閾値 Threshold", &gm.threshold, 0.0f, 1.0f, "%.2f", &active);
                    changed |= pg::Checkbox("直撃死 Deadly", &gm.deadly);
                }
                changed |= pg::Checkbox("当たり判定 Solid", &gm.solid);
                pg::End();
            }
            ImGui::TextDisabled("基準位置=Transform。動き/早送りはゲーム側が駆動します");
            EndEdit(reg, ctx, ctx.selectedEntity, m_gimmickEdit, changed, active, "Gimmick");
        }
    }
}
INSPECTOR_LEGACY_DRAW(Gimmick)

// Trigger（イベント: 範囲に入る/出る/居る で宣言アクションを実行）
void InspectorPanel::SecTrigger(entt::registry& reg, EditorContext& ctx, Scene*)
{
    const EditorUiIcons* ic = ctx.icons;
    if (Common<Trigger>(reg, ctx))
    {
        bool open = IconHeader(ic, ic ? ic->entEmpty : 0, "Trigger");
        bool removed = ComponentRemoveMenu<Trigger>(reg, ctx, ctx.selectedEntity, "Trigger");
        if (open && !removed)
        {
            BeginEdit(reg, ctx.selectedEntity, m_triggerEdit);
            auto& tr = reg.get<Trigger>(ctx.selectedEntity);
            const char* shapes[] = { "Box", "Sphere" };
            // ★参照は guid が正。名前だけ書き換えると古い guid が勝って
            //   コンボの操作が黙って無視されるので、必ず両方を同時に書く。
            //   まだ guid が振られていないエンティティ（保存前）は 0 のままにし、
            //   次の保存で付いた値を読み込み時の昇格が拾う。
            const auto setRef = [&reg](entt::entity picked, std::string& name, uint64_t& guid) {
                if (picked == entt::null) { name.clear(); guid = 0; return; }
                const auto* n = reg.try_get<dx12e::NameTag>(picked);
                name = n ? n->name : std::string{};
                const auto* g = reg.try_get<dx12e::EntityGuid>(picked);
                guid = g ? g->value : 0;
            };
            if (pg::Begin("Trigger"))
            {
                pg::Combo("形 Shape", &tr.shape, shapes, IM_ARRAYSIZE(shapes));
                if (tr.shape == 0) pg::Float3("半径 HalfExtents", &tr.halfExtents.x, 0.05f, 0.0f, 1000.0f, "%.2f");
                else               pg::Float("半径 Radius", &tr.radius, 0.05f, 0.0f, 1000.0f, "%.2f");
                pg::Float3("オフセット Offset", &tr.offset.x, 0.05f, 0, 0, "%.2f");
                {
                    const char* cur = tr.filter.empty() ? "Player（既定）" : tr.filter.c_str();
                    pg::Label("対象 Filter");
                    if (ui::BeginCombo("##trFilter", cur))
                    {
                        if (ImGui::Selectable("Player（既定）", tr.filter.empty()))
                            setRef(entt::null, tr.filter, tr.filterGuid);
                        auto nv = reg.view<dx12e::NameTag>();
                        for (auto ne : nv)
                        { const auto& nm = nv.get<dx12e::NameTag>(ne).name; if (nm.empty()) continue;
                          if (ImGui::Selectable(nm.c_str(), nm == tr.filter))
                              setRef(ne, tr.filter, tr.filterGuid); }
                        ImGui::EndCombo();
                    }
                }
                pg::Checkbox("一度だけ Once", &tr.once);
                pg::End();
            }
            ImGui::SeparatorText("アクション");
            int removeIdx = -1;
            for (size_t i = 0; i < tr.actions.size(); ++i)
            {
                ImGui::PushID(static_cast<int>(i));
                auto& a = tr.actions[i];
                if (pg::Begin("TriggerAction"))
                {
                    const char* whens[] = { "入った時 Enter", "出た時 Exit", "居る間 Stay" };
                    pg::Combo("いつ When", &a.when, whens, IM_ARRAYSIZE(whens));
                    const char* types[] = { "Enable", "Disable", "Destroy", "Move", "PlayEffect",
                                            "StopEffect", "PlaySound", "LoadScene", "FadeToScene",
                                            "SetProperty", "EmitEvent",
                                            "SetShaderParam", "AnimShaderParam" };
                    pg::Combo("何を Type", &a.type, types, IM_ARRAYSIZE(types));
                    {
                        const char* cur = a.target.empty() ? "(なし=Filter対象)" : a.target.c_str();
                        pg::Label("対象 Target");
                        if (ui::BeginCombo("##actTarget", cur))
                        {
                            if (ImGui::Selectable("(なし=Filter対象)", a.target.empty()))
                                setRef(entt::null, a.target, a.targetGuid);
                            auto nv = reg.view<dx12e::NameTag>();
                            for (auto ne : nv)
                            { const auto& nm = nv.get<dx12e::NameTag>(ne).name; if (nm.empty()) continue;
                              if (ImGui::Selectable(nm.c_str(), nm == a.target))
                                  setRef(ne, a.target, a.targetGuid); }
                            ImGui::EndCombo();
                        }
                    }
                    char buf[256];
                    if (a.type == 3) pg::Float3("移動量 Vec", &a.vec.x, 0.05f, 0, 0, "%.2f");
                    if (a.type == 7 || a.type == 8)
                    { std::memset(buf, 0, sizeof(buf)); strncpy_s(buf, sizeof(buf), a.str.c_str(), _TRUNCATE);
                      if (pg::InputText("シーン Path", buf, sizeof(buf))) a.str = buf; }
                    if (a.type == 8)
                    { float d = static_cast<float>(a.num); if (pg::Float("秒 Dur", &d, 0.05f, 0.0f, 10.0f, "%.2f")) a.num = d; }
                    if (a.type == 9 || a.type == 10)
                    { std::memset(buf, 0, sizeof(buf)); strncpy_s(buf, sizeof(buf), a.str.c_str(), _TRUNCATE);
                      const char* hint = a.type == 9 ? "プロパティ名 Prop" : "イベント名 Event";
                      if (pg::InputText(hint, buf, sizeof(buf))) a.str = buf;
                      float v = static_cast<float>(a.num); if (pg::Float("値 Value", &v, 0.05f)) a.num = v; }
                    // カスタムシェーダーの名前付きパラメーターを動かす 2 種。
                    // 名前は対象のシェーダーの宣言から選ぶ（DrawShaderParamPicker）。
                    if (a.type == 11 || a.type == 12)
                    {
                        const entt::entity at = (a.targetGuid == 0 && a.target.empty())
                            ? entt::null
                            : dx12e::ResolveEntityRef(reg, a.targetGuid, a.target);
                        DrawShaderParamPicker(reg, at, a.str);
                        if (a.type == 11)
                        {
                            float v = static_cast<float>(a.num);
                            if (pg::Float("値 Value", &v, 0.01f)) a.num = v;
                        }
                        else
                        {
                            float from = static_cast<float>(a.num);
                            if (pg::Float("開始値 From", &from, 0.01f, 0.0f, 0.0f, "%.3f", nullptr,
                                          "発火した瞬間に書き込まれる値")) a.num = from;
                            pg::Float("終了値 To", &a.vec.x, 0.01f, 0.0f, 0.0f, "%.3f", nullptr,
                                      "Duration 秒かけてここへ向かう");
                            pg::Float("秒数 Duration", &a.vec.y, 0.01f, 0.0f, 10.0f, "%.2f", nullptr,
                                      "0 なら即座に終了値になります");
                            int ease = std::clamp(static_cast<int>(a.vec.z), 0, 3);
                            const char* eases[] = { "等速 linear", "減速 out", "加速 in", "両端ゆるめ inOut" };
                            if (pg::Combo("イージング Easing", &ease, eases, IM_ARRAYSIZE(eases),
                                          "フラッシュが引くときは『減速 out』が定番"))
                                a.vec.z = static_cast<float>(ease);
                        }
                    }
                    pg::End();
                }
                if (ImGui::SmallButton("このアクションを削除")) removeIdx = static_cast<int>(i);
                ImGui::Separator();
                ImGui::PopID();
            }
            if (removeIdx >= 0) tr.actions.erase(tr.actions.begin() + removeIdx);
            if (ui::v2::Button("＋ アクション追加")) tr.actions.push_back(dx12e::TriggerAction{});
            ImGui::TextDisabled("Play 中に評価。Target 空のアクションは Filter 対象に作用");

            // ★この節はウィジェットが多く changed を全部拾うと差分が大きいので、
            //   スナップショットとの比較そのものを changed として渡す（operator== がある）。
            //   ドラッグ中は active が優先されるので、離した時に 1 エントリだけ積まれる。
            const bool trChanged = !(m_triggerEdit.snapshot == tr);
            EndEdit(reg, ctx, ctx.selectedEntity, m_triggerEdit,
                    trChanged, ImGui::IsAnyItemActive(), "Trigger");
        }
    }
}
INSPECTOR_LEGACY_DRAW(Trigger)

} // namespace dx12e
