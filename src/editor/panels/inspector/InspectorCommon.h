#pragma once

// インスペクターの節で共有する部品（W2-A8a。InspectorPanel.cpp の無名名前空間にあったものを移した）。
//   ・非テンプレートの関数の本体は InspectorCommon.cpp。テンプレートはここ（節ごとの .cpp が include する）。
//   ・名前は dx12e::inspcommon に置き、dx12e へ using する（節の本体は InspectorPanel のメンバなので、移す前と同じ書き方で呼べる）。
//   ・節の描画関数の宣言（INSPECTOR_LEGACY_DRAW）もここ。

#include "editor/panels/InspectorPanel.h"
#include "editor/UiTokens.h"   // 直書き色の置き場（W2-A9）
#include "editor/InspectorSectionRegistry.h"   // 登録された節（W2-A1）
#include "core/VirtualGuard.h"   // 仮想入力モード中は ShellExecute / ダイアログを実行しない
#include "core/SplashScreen.h"   // 「起動音」設定（エンジン設定 > 設定）
#include "editor/EditorContext.h"
#include "ecs/MetaFields.h"          // E1: Play 中の変更を残す（部品名・項目名）
#include "editor/PropertyGrid.h"
#include "editor/InspectorLogic.h"   // Add Component の目録 / 検索 / 最近使った / タグ / Mixed（フェーズ 1b）
#include "editor/EditorPrefs.h"      // 折りたたみ・最近使ったの永続化
#include "editor/ScriptEditorOpen.h" // スクリプトエディタの設定（エンジン設定窓）とエラー位置からの起動（E-10）
#include "ecs/EditorFlags.h"         // EntityDisabled
#include "editor/UiWidgets.h"
#include "editor/EntityGlyph.h"
#include "editor/IconTable.h"
#include "gui/VirtualInputImGui.h"
#include "editor/UiEditUtil.h"
#include "editor/UndoSystem.h"
#include "editor/undo/ComponentEditTraits.h"   // Transform の汎用編集コマンドを禁止（TransformCommand を使う）
#include "editor/undo/ScriptPropertyUndo.h"   // Lua プロパティの Undo（W05-14）
#include "editor/AssetDrop.h"
#include "ecs/components/Brain.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include "ecs/components/UIRect.h"
#include <entt/entt.hpp>
#include "ecs/ParticleOneShot.h"   // ワンショットの寿命・再生（W1-A12）
#include "ecs/InstanceGroup.h"   // インスタンス群（Inspector）
#include "renderer/foliage/FoliageLayerOps.h"   // 植生 F1（Inspector の統計）
#include "ai/AiSystem.h"   // Brain の実行中の状態（得点の内訳）
#include "renderer/Camera.h"
#include "renderer/Material.h"
#include "renderer/Mesh.h"
#include "renderer/vg/VgEligibility.h"   // 仮想ジオメトリ P4: 対象外の警告
#include "audio/AudioSystem.h"
#include "physics/PhysicsDebugRenderer.h"
#include "physics/ColliderShape.h"   // collider::kDefaultBodyMass（Static→Dynamic 切替時の質量補正）
#include "core/GameClock.h"
#include "scene/Scene.h"
#include "animation/Skeleton.h"
#include "animation/AnimationClip.h"
#include "animation/Animator.h"
#include "animation/NodeGraph.h"
#include "animation/NodeAnimationClip.h"
#include "animation/NodeAnimator.h"
#include "animation/SkinningBuffer.h"
#include "animation/AnimGraphRuntime.h"
#include "scripting/ScriptEngine.h"
#include "resource/ShaderRegistry.h"
#include "resource/ShaderDiagnostics.h"
#include "resource/ShaderParams.h"
#include "scene/ShaderParamTween.h"   // トリガーのパラメーター名コンボ
#include "resource/MaterialAssetIO.h"
#include "editor/panels/AssetBrowserPanel.h"

#include <imgui_internal.h>   // BeginDragDropTargetCustom（ウィンドウ全体をドロップ先に）
#include <filesystem>
#include <any>
#include <set>
#include <typeindex>
#include <map>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

#pragma warning(push)
#pragma warning(disable: 4100)
#include <Windows.h>
#include <shellapi.h>
#pragma warning(pop)

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

#include <DirectXMath.h>

namespace dx12e
{
namespace inspcommon
{

// ── フェーズ 1b: インスペクタ内検索 / 折りたたみの保持（Inspector は 1 枚だけなのでパネル共有の状態でよい）──
//   ・検索中は全コンポーネントを開いて中身を描き、一致する行が 1 つも無い見出しは「次のフレームから」隠す
//     （見出しを描いてからでないと中身の行数が分からないため。検索語 / 選択が変わったら記録を捨てる＝1 フレームだけ全部出る）
//   ・見出しをユーザーが開閉したら記録し、次回起動でも同じ開閉で始める（prefs "insp.fold"）
//   ・「全展開 / 全折りたたみ」は 1 フレームだけ全見出しへ SetNextItemOpen(Always)
struct InspUiState
{
    bool        active = false;         // InspectorPanel::Render の最中だけ true（エンジン設定窓の IconHeader は対象外）
    std::string filter;                 // プロパティ検索（空 = 検索なし）
    int         foldAll = 0;            // +1 = 全展開 / -1 = 全折りたたみ（1 フレームだけ）
    dx12e::insp::FoldList fold;         // ユーザーが触った見出しの開閉（保存対象）
    bool        foldLoaded = false;
    bool        foldDirty  = false;
    std::string curHeader;              // 直前に描いた見出し（行数の集計先）
    std::set<std::string> noMatch;      // 検索で一致する行が無いと分かった見出し
    bool        hiddenNow = false;      // 直近の見出しは検索で隠した（続く「⋯」メニューも描かない）
    // コンポーネントの表示順（見出しメニューの「上へ / 下へ」）。キーは節の名前（"Transform" "BoxCollider" …）。
    std::vector<std::string> order;     // ユーザーが決めた順（保存対象。空 = 既定の並び）
    std::vector<std::string> drawn;     // 今フレームに実際に描いた節（メニューを持つもの）の順
    std::vector<std::string> drawnPrev; // 前フレームの drawn（「上へ / 下へ」が押せるかの判定に使う）
    const char* curBlockKey = nullptr;  // いま描いている節のキー（RunInspectorBlocks が設定）
    std::string moveKey;                // 移動要求（キー）と方向（-1 上 / +1 下）。フレーム末で反映
    int         moveDir = 0;
};
extern InspUiState g_ui;

// ── 警告・見出し・シェーダー欄の共通部品 ──
void WarnRow(const char* fmt, ...);
void WarnText(const char* fmt, ...);
bool DrawNamedShaderParams(const std::string& shaderRel, float* base,
                           dx12e::shaderparams::Space space,
                           bool* outChanged = nullptr, bool* outActive = nullptr);
bool DrawShaderPicker(const std::vector<std::string>& options,
                      dx12e::shaderparams::Contract want, std::string& current);
void DrawShaderParamPicker(const entt::registry& reg, entt::entity target, std::string& name);
void ShaderIssueBox(const std::string& shaderRel, const char* contractId, const char* idSuffix);
void FinishHeader();   // 直前の見出しの「行が 1 つも出なかった」判定
bool IconHeader(const dx12e::EditorUiIcons* ic, dx12e::u64 tex, const char* label,
                ImGuiTreeNodeFlags flags = 0);
bool DirectionEditor(const char* id, DirectX::XMFLOAT3& dir, bool& active);

// Lua プロパティのドラッグ確定（ScriptSection.cpp）。Render の頭で呼ぶ。
void FlushLuaPropDragIfStale(entt::registry& reg, EditorContext& ctx, entt::entity drawn);
// スクリプト（.lua）の選択メニュー（ScriptSection.cpp。Add Component から呼ぶ）。
bool ScriptPicker(EditorContext& ctx, entt::entity e, const std::string& assetsDir);


// 汎用の編集コマンドを作る。Transform だけは parent が entt の id なので TransformCommand（guid で持つ）にする
// （ComponentEditCommand<Transform> は undo/ComponentEditTraits.h で作れなくしてある。W2-A3）。
template<typename T>
std::unique_ptr<IUndoCommand> MakeEditCommand(entt::registry* reg, entt::entity e, const T& before, const T& after, const char* name)
{
    if constexpr (std::is_same_v<T, Transform>)
    {
        (void)name;
        return std::make_unique<TransformCommand>(reg, e, before, after);
    }
    else
        return std::make_unique<ComponentEditCommand<T>>(reg, e, before, after, name);
}

// ── コンポーネント編集 Undo 追跡ヘルパー ──
// 描画前に BeginEdit でスナップショットを取り、描画後に EndEdit で
// 「即時変更 (checkbox/combo)」または「ドラッグ終了」を検出して Undo に積む
template<typename T>
void BeginEdit(entt::registry& reg, entt::entity e, InspectorPanel::EditState<T>& state)
{
    if (!state.editing)
    {
        state.snapshot = reg.get<T>(e);
        // 新しい編集セッションの頭で一括編集の控えも捨てる。
        // 残したままだと、選択を変えた後の確定で「前の選択の相手」に対する
        // 出鱈目な Undo エントリが積まれる。
        state.othersBefore.clear();
    }
}

// ── 複数選択への一括編集 ──
//
// ★Inspector は ctx.selectedEntity（プライマリ）しか見ていなかったので、
//   「ライトを 40 灯選んで range を 1 回だけ動かす」ができず、40 回選び直して 40 回いじる
//   必要があった。レベルの明るさ調整はまさにその作業なので、実務では効いてくる。
//
// プライマリの【編集前スナップショット】と【現在値】をバイトで突き合わせ、
// **変わったバイトだけ**を他の選択へ写す。これで「range だけ変えたのに色まで揃う」を防げる
// （POD なら差分バイト = 触ったフィールドそのもの。詰め物バイトが混じっても誰も読まないので無害）。
//
// std::string / std::vector を持つコンポーネント（Trigger / LuaScript 等）は
// バイトコピーするとポインタを共有して壊れるので、is_trivially_copyable で
// **コンパイル時に丸ごと除外**する。除外された型は従来どおりプライマリだけが変わる。
template<typename T>
void PropagateEditToSelection(entt::registry& reg, EditorContext& ctx, entt::entity primary,
                              InspectorPanel::EditState<T>& state)
{
    if constexpr (std::is_trivially_copyable_v<T>)
    {
        if (ctx.selectedEntities.size() < 2) return;
        const T& cur = reg.get<T>(primary);
        const auto* src  = reinterpret_cast<const unsigned char*>(&cur);
        const auto* snap = reinterpret_cast<const unsigned char*>(&state.snapshot);

        for (entt::entity o : ctx.selectedEntities)
        {
            if (o == primary || !reg.valid(o) || !reg.all_of<T>(o)) continue;
            T& dst = reg.get<T>(o);

            // この編集でまだ触っていない相手なら、いまの値が「編集前」。
            bool known = false;
            for (const auto& kv : state.othersBefore)
                if (kv.first == o) { known = true; break; }
            if (!known) state.othersBefore.emplace_back(o, dst);

            auto* d = reinterpret_cast<unsigned char*>(&dst);
            for (size_t i = 0; i < sizeof(T); ++i)
                if (src[i] != snap[i]) d[i] = src[i];
        }
    }
    else
    {
        (void)reg; (void)ctx; (void)primary; (void)state;
    }
}

template<typename T>
void EndEdit(entt::registry& reg, EditorContext& ctx, entt::entity e,
             InspectorPanel::EditState<T>& state,
             bool changed, bool active, const char* name)
{
    // 値が動いたフレームで即座に写す＝ドラッグ中も選択全体が一緒に動いて見える。
    // Undo は確定時に 1 エントリでまとめる（下の push）。
    if (changed) PropagateEditToSelection<T>(reg, ctx, e, state);

    auto push = [&]()
    {
        const T& cur = reg.get<T>(e);
        // ★operator== があるならそちらを使う。std::string / std::vector を含む
        //   コンポーネント（Trigger 等）は memcmp が中身ではなくポインタを見るので、
        //   変わっていなくても「変わった」と判定して Undo エントリを量産する。
        bool same;
        if constexpr (requires (const T& a, const T& b) { { a == b } -> std::convertible_to<bool>; })
            same = (state.snapshot == cur);
        else
            same = (std::memcmp(&state.snapshot, &cur, sizeof(T)) == 0);
        // 一括編集した相手が居なければ従来どおり 1 コマンドを積む（挙動は完全に同じ）。
        if (state.othersBefore.empty())
        {
            if (!same)
            {
                ctx.undoSystem.PushCommand(MakeEditCommand<T>(
                    &reg, e, state.snapshot, cur, name));
            }
            return;
        }

        // ★一括編集は 1 回の操作なので Undo も 1 エントリにする。
        //   ばらばらに積むと 40 灯いじった後の Ctrl+Z を 40 回押す羽目になる。
        auto composite = std::make_unique<CompositeCommand>(name);
        if (!same)
            composite->Add(MakeEditCommand<T>(
                &reg, e, state.snapshot, cur, name));
        for (const auto& [other, before] : state.othersBefore)
        {
            if (!reg.valid(other) || !reg.all_of<T>(other)) continue;
            const T& oCur = reg.get<T>(other);
            bool oSame;
            if constexpr (requires (const T& a, const T& b) { { a == b } -> std::convertible_to<bool>; })
                oSame = (before == oCur);
            else
                oSame = (std::memcmp(&before, &oCur, sizeof(T)) == 0);
            if (!oSame)
                composite->Add(MakeEditCommand<T>(
                    &reg, other, before, oCur, name));
        }
        state.othersBefore.clear();
        if (!composite->Empty()) ctx.undoSystem.PushCommand(std::move(composite));
    };

    if (active)
    {
        state.editing = true;          // ドラッグ継続中
    }
    else if (changed)
    {
        push();                        // 即時変更 (checkbox/combo/単発編集)
        state.editing = false;
    }
    else if (state.editing && !ImGui::IsAnyItemActive())
    {
        push();                        // ドラッグ終了
        state.editing = false;
    }
}

// ── 複数選択: 全員が持つコンポーネントだけを描く ──
// 単独選択なら reg.all_of<T>(primary) と同じ。複数選択のときは「選択の全員が T を持ち、かつ編集が全員へ伝わる型」
// （trivially copyable。PropagateEditToSelection と同じ条件）の時だけ true。
// 持たない人が混じる型・全員へ伝わらない型（文字列やベクタを含む型）は表示しない＝効かない項目を出さない。
template<typename T>
bool Common(const entt::registry& reg, const EditorContext& ctx)
{
    const entt::entity p = ctx.selectedEntity;
    if (p == entt::null || !reg.all_of<T>(p)) return false;
    if (ctx.selectedEntities.size() > insp::kMaxMultiEdit) return false;   // 大量選択は一括編集しない（毎フレームの全員走査を避ける）
    if (ctx.selectedEntities.size() > 1 && !std::is_trivially_copyable_v<T>) return false;
    for (entt::entity o : ctx.selectedEntities)
        if (!reg.valid(o) || !reg.all_of<T>(o)) return false;
    return true;
}

// pg:: にコンポーネント文脈（既定値 / 他の選択の実体）を渡す。見出しの直後（ComponentRemoveMenu 内）で呼ぶ。
// ★Mixed 表示は「編集が全員へ伝わる型」= trivially copyable のときだけ（PropagateEditToSelection と同じ条件）。
template<typename T>
void SetPgContext(entt::registry& reg, const EditorContext& ctx, entt::entity e)
{
    static const T kDefault{};
    std::vector<const void*> others;
    if (ctx.selectedEntities.size() > 1)
        for (entt::entity o : ctx.selectedEntities)
            if (o != e && reg.valid(o))
                if (const T* p = reg.try_get<T>(o)) others.push_back(p);
    pg::SetComponent(&reg.get<T>(e), sizeof(T), &kDefault, others, std::is_trivially_copyable_v<T>);
}

// コンポーネントのコピー（メモリ内。型ごとに 1 つ）。別エンティティ / 複数選択へ値を貼り付けられる。
struct ComponentClip
{
    std::any        value;
    std::type_index type{typeid(void)};
    std::string     name;
    // 1 体へ「値を書く（持っていれば上書き / 無ければ追加）」。Undo は out へ足す。コピーした型の知識をここへ閉じ込める。
    std::function<void(entt::registry&, entt::entity, CompositeCommand&)> applyTo;
};
inline ComponentClip g_compClip;

// 実行時のハンドル（Jolt の bodyId など）はコピー / リセットで持ち越さない。
template<typename T>
void ClearRuntimeHandles(T& v)
{
    if constexpr (requires { v.bodyId = kInvalidBodyId; })
        v.bodyId = kInvalidBodyId;
    else
        (void)v;
}

// 選択の全員（T を持つ人）の T を newValue へ揃える。Undo は 1 エントリ。
template<typename T>
void SetComponentOnSelection(entt::registry& reg, EditorContext& ctx, entt::entity primary,
                             const T& newValue, const char* name)
{
    auto composite = std::make_unique<CompositeCommand>(name);
    auto apply = [&](entt::entity t)
    {
        if (!reg.valid(t) || !reg.all_of<T>(t)) return;
        const T before = reg.get<T>(t);
        T after = newValue;
        ClearRuntimeHandles(after);
        if constexpr (std::is_same_v<T, Transform>)
            after.parent = before.parent;   // 親子関係は貼り付け / リセットで変えない
        reg.get<T>(t) = after;
        composite->Add(MakeEditCommand<T>(&reg, t, before, after, name));
    };
    bool primaryDone = false;
    for (entt::entity o : ctx.selectedEntities)
    {
        apply(o);
        if (o == primary) primaryDone = true;
    }
    if (!primaryDone) apply(primary);
    if (!composite->Empty()) ctx.undoSystem.PushCommand(std::move(composite));
}

// ── コンポーネント見出しの右クリック / 「⋯」メニュー（Undo 対応）。削除したら true ──
//   コピー / 貼り付け（同じ型の値）/ 既定値へリセット / 削除。allowRemove=false は削除だけ出さない（Transform 等）。
//   ★pg:: のコンポーネント文脈（既定値・Mixed 判定）もここで設定する＝呼び出し側は無変更で全行が右クリック対応になる。
template<typename T>
bool ComponentRemoveMenu(entt::registry& reg, EditorContext& ctx,
                         entt::entity e, const char* name, bool allowRemove = true)
{
    if (g_ui.hiddenNow) return false;   // 検索で隠した見出しには何も重ねない
    SetPgContext<T>(reg, ctx, e);
    // E1: Play 中だけ、行の右クリックに「Stop 後も残す」を出す（項目名はラベルから当てる）
    const char* pkComp = ctx.isPlaying ? metafield::NameOf<T>() : nullptr;
    const EntityGuid* pkGuid = pkComp ? reg.try_get<EntityGuid>(e) : nullptr;
    if (pkComp && pkGuid)
    {
        pg::Pin().pin = [&ctx, pkComp, g = pkGuid->value](const std::string& label)
        {
            const std::string f = metafield::MatchFieldByLabel(pkComp, label);
            if (f.empty()) { ctx.Notify(ui::ToastKind::Info, "この項目は単独では残せません。部品の見出しの右クリックから「この部品の値を残す」を使ってください"); return; }
            ctx.playKeep.recorder.Pin(g, pkComp, f);
            ctx.Notify(ui::ToastKind::Info, std::string(pkComp) + "." + f + " を Stop 後も残します");
        };
    }
    pg::SetPrefabComponent(name);   // Graphite: プレハブの上書きをこのコンポーネントの行へ当てる
    if (g_ui.curBlockKey && (g_ui.drawn.empty() || g_ui.drawn.back() != g_ui.curBlockKey))
        g_ui.drawn.push_back(g_ui.curBlockKey);
    bool removed = false;
    ImGui::PushID(name);
    // 見出しの右クリックと、右端の「⋯」（同じメニューを左クリックで開く）。
    // ★HeaderMenuButton は自分の InvisibleButton を作る（直前の項目が「⋯」に替わる）ので、
    //   見出しのホバー判定は「⋯」を出す前に取る（従来の BeginPopupContextItem は「⋯」を対象にしていて、
    //   見出しの右クリックでは開かなかった）。
    const bool headerRightClicked = ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right);
    const bool menuBtn = ui::HeaderMenuButton();
    if (headerRightClicked) ImGui::OpenPopup("##RemoveComponent");
    ui::PushMenuStyle();
    if (ImGui::BeginPopup("##RemoveComponent"))
    {
        if (pkComp && pkGuid)
        {
            if (ui::MenuItem(ICON_PIN, "この部品の値を残す"))
            {
                ctx.playKeep.recorder.Pin(pkGuid->value, pkComp);
                ctx.Notify(ui::ToastKind::Info, std::string(name) + " の値を Stop 後も残します");
            }
            ImGui::Separator();
        }
        if (ui::MenuItem(ICON_COPY, "コンポーネントをコピー"))
        {
            g_compClip.value = reg.get<T>(e);
            g_compClip.type  = std::type_index(typeid(T));
            g_compClip.name  = name;
            g_compClip.applyTo = [v = reg.get<T>(e), name](entt::registry& r, entt::entity t, CompositeCommand& out)
            {
                T after = v;
                ClearRuntimeHandles(after);
                if (r.all_of<T>(t))
                {
                    const T before = r.get<T>(t);
                    if constexpr (std::is_same_v<T, Transform>)
                        after.parent = before.parent;
                    r.get<T>(t) = after;
                    out.Add(MakeEditCommand<T>(&r, t, before, after, name));
                }
                else
                {
                    r.emplace<T>(t, after);
                    out.Add(std::make_unique<AddComponentCommand<T>>(&r, t, after, name));
                }
            };
            ctx.Notify(ui::ToastKind::Info, std::string(name) + " をコピーしました");
        }
        const bool canPaste = g_compClip.value.has_value() && g_compClip.type == std::type_index(typeid(T));
        const std::string pasteLabel = std::string("値を貼り付け")
            + (ctx.selectedEntities.size() > 1 ? std::string("（選択の全員へ）") : std::string());
        if (ui::MenuItem(ICON_PASTE, pasteLabel.c_str(), nullptr, false, canPaste))
        {
            if (const T* v = std::any_cast<T>(&g_compClip.value))
                SetComponentOnSelection<T>(reg, ctx, e, *v, name);
        }
        if (ui::MenuItem(ICON_UNDO, "既定値へリセット"))
            SetComponentOnSelection<T>(reg, ctx, e, T{}, name);
        if (g_ui.curBlockKey)
        {
            // 表示順: 前フレームに描いた節どうしで 1 つ上 / 下と入れ替える（保存される）
            const auto& d = g_ui.drawnPrev;
            const auto it = std::find(d.begin(), d.end(), g_ui.curBlockKey);
            const bool canUp   = it != d.end() && it != d.begin();
            const bool canDown = it != d.end() && it + 1 != d.end();
            ImGui::Separator();
            if (ui::MenuItem(ICON_CHEVRON_UP, "上へ", nullptr, false, canUp))
            { g_ui.moveKey = g_ui.curBlockKey; g_ui.moveDir = -1; }
            if (ui::MenuItem(ICON_CHEVRON_DOWN, "下へ", nullptr, false, canDown))
            { g_ui.moveKey = g_ui.curBlockKey; g_ui.moveDir = +1; }
        }
        if (allowRemove)
        {
            ImGui::Separator();
            // コンポーネント削除
            if (ui::MenuItem(ICON_TRASH, "コンポーネント削除"))
            {
                ctx.undoSystem.PushCommand(std::make_unique<RemoveComponentCommand<T>>(
                    &reg, e, reg.get<T>(e), name));
                reg.remove<T>(e);
                removed = true;
            }
        }
        ImGui::EndPopup();
    }
    ui::PopMenuStyle();
    if (menuBtn) ImGui::OpenPopup("##RemoveComponent");
    ImGui::PopID();
    return removed;
}


// ── Add Component メニュー項目（未所持のものだけ表示、Undo 対応） ──
template<typename T>
void AddComponentMenuItem(entt::registry& reg, EditorContext& ctx,
                          entt::entity e, const char* label, const T& initial = T{})
{
    if (reg.all_of<T>(e)) return;
    if (ImGui::MenuItem(label))
    {
        reg.emplace<T>(e, initial);
        ctx.undoSystem.PushCommand(std::make_unique<AddComponentCommand<T>>(
            &reg, e, initial, label));
    }
}


// 直前に描いたウィジェットをアセットパスの D&D 受け口にする。
// wantExt（例 ".uianim"）に一致する拡張子だけ受理し、assets ルートからの相対パスへ直して書く。
// 一致しないものを無視するのは、ドロップ先を間違えた時に黙って壊れるのを防ぐため。
inline bool AcceptAssetPathDrop(std::string& outRelPath, const char* wantExt,
                                const std::string& assetsDir)
{
    if (!ImGui::BeginDragDropTarget()) return false;
    bool changed = false;
    if (const ImGuiPayload* payload =
            ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
    {
        namespace fs = std::filesystem;
        const char* dropped = static_cast<const char*>(payload->Data);
        std::string ext = fs::path(dropped).extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == wantExt)
        {
            std::string abs  = fs::path(dropped).lexically_normal().string();
            std::string base = fs::path(assetsDir).lexically_normal().string();
            std::replace(abs.begin(), abs.end(), '\\', '/');
            std::replace(base.begin(), base.end(), '\\', '/');
            outRelPath = (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;
            changed = true;
        }
    }
    ImGui::EndDragDropTarget();
    return changed;
}

// ※ UIRect の「親矩形」解決（ResolveUiParentRectPx）は SceneView / UIエディタと共用のため
//   editor/UiEditUtil.h（uiedit 名前空間）へ移設した。


} // namespace inspcommon

using namespace inspcommon;

// 条件の関数（常に出す / Lua は単独選択のときだけ）。本体は InspectorCommon.cpp / ScriptSection.cpp。
bool InspAlways(const entt::registry&, const EditorContext&);
bool InspLuaScriptApplies(const entt::registry&, const EditorContext&);

} // namespace dx12e

// 節の描画関数（InspectorSectionList.inc の draw）。InspectorPanel::Sec<Name> を呼ぶだけの薄い入口。dx12e の中で使う。
#define INSPECTOR_LEGACY_DRAW(Name) \
    void Draw##Name(InspectorSectionCtx& c) { c.panel.Sec##Name(c.reg, c.ctx, c.scene); }
