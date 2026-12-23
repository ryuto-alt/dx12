#include "editor/panels/inspector/InspectorCommon.h"
#include "scene/DefaultPrimitiveLook.h"
#include "editor/UiWidgets.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/PrefabLink.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/Tag.h"
#include "editor/UiTokens.h"
#include "editor/panels/inspector/InspectorEditOps.h"
#include "editor/WindowIdMigrate.h"
#include "editor/panels/PhysicsLayersPanel.h"
#include "editor/panels/InputActionsPanel.h"
#include "editor/panels/SettingsWindowV2.h"
#include "editor/UiV2Editor.h"
#include "core/PathResolver.h"

namespace
{

using dx12e::inspcommon::g_ui;
using dx12e::inspcommon::FinishHeader;

// 節（コンポーネント 1 個ぶんの UI）。Render が「登録」し、RunInspectorBlocks が表示順に実行する。
struct InspBlock
{
    const char*           key;
    std::function<void()> fn;
};

// 登録された節を（ユーザー指定 → 既定の並びの順で）実行し、「上へ / 下へ」の要求を反映する。
void RunInspectorBlocks(std::vector<InspBlock>& blocks)
{
    const std::vector<size_t> ord = dx12e::insp::EffectiveOrder(
        blocks.size(), [&](size_t i) { return blocks[i].key; }, g_ui.order);

    g_ui.drawn.clear();
    for (size_t i : ord)
    {
        // 前の節の検索状態を持ち越さない（見出しを持たない節 = Physics が、前の節の「一致」を引きずらないように）
        FinishHeader();
        g_ui.hiddenNow = false;
        dx12e::pg::SetFilterBypass(false);
        dx12e::pg::ResetRowStats();
        g_ui.curBlockKey = blocks[i].key;
        blocks[i].fn();
    }
    FinishHeader();
    g_ui.curBlockKey = nullptr;

    if (g_ui.moveDir != 0 && !g_ui.moveKey.empty())
    {
        // 今の実効順を全部書き出してから、描いた節どうしで 1 つ入れ替える（描いていない節は動かさない）
        std::vector<std::string> cur;
        for (size_t i : ord) cur.push_back(blocks[i].key);
        const auto& d = g_ui.drawnPrev;
        const auto it = std::find(d.begin(), d.end(), g_ui.moveKey);
        if (it != d.end())
        {
            const auto nb = (g_ui.moveDir < 0) ? (it == d.begin() ? d.end() : it - 1)
                                               : (it + 1 == d.end() ? d.end() : it + 1);
            if (nb != d.end())
            {
                const auto a = std::find(cur.begin(), cur.end(), g_ui.moveKey);
                const auto b = std::find(cur.begin(), cur.end(), *nb);
                if (a != cur.end() && b != cur.end()) std::iter_swap(a, b);
            }
        }
        g_ui.order = cur;
        dx12e::prefs::SetString("insp.order", dx12e::insp::JoinList(g_ui.order));
        g_ui.moveKey.clear();
        g_ui.moveDir = 0;
    }
    g_ui.drawnPrev = g_ui.drawn;
}


} // anonymous namespace

namespace dx12e
{

bool InspectorPanel::RevealMatches(const std::string& shaderPath) const
{
    if (m_revealShaderKey.empty() || shaderPath.empty()) return false;
    return shaderdiag::NormalizeKey(shaderPath) == m_revealShaderKey;
}


// タグのチップ行（単独選択のときだけ）。チップを押すと外す。「＋ タグ」で入力 + 既存タグのサジェスト。
void InspectorPanel::RenderTags(entt::registry& reg, EditorContext& ctx, entt::entity e)
{
    const float gap = ui::Px(4.0f);
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    const Tag* tag = reg.try_get<Tag>(e);
    std::string toRemove;

    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextFaint);
    ImGui::TextUnformatted("タグ");
    ImGui::PopStyleColor();
    const float left = ImGui::GetCursorScreenPos().x;
    float x = ImGui::GetItemRectMax().x;
    auto place = [&](float w)
    {
        // 横に収まれば同じ行へ。収まらなければ次の行の頭から（ImGui は SameLine しなければ改行される）
        if (x + gap * 2.0f + w <= right) ImGui::SameLine(0.0f, gap * 2.0f);
        else x = left;
    };
    if (tag)
        for (const std::string& t : tag->tags)
        {
            const std::string label = t + "  " ICON_CLOSE;
            const float w = ImGui::CalcTextSize(label.c_str()).x + ui::Px(14.0f);
            place(w);
            if (ui::Chip((std::string("##tag_") + t).c_str(), label.c_str(), false, w)) toRemove = t;
            vinput_gui::AnchorLastItem("button", ("インスペクタ:タグ:" + t).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("クリックでタグ「%s」を外す", t.c_str());
            x = ImGui::GetItemRectMax().x;
        }
    {
        const char* addLabel = ICON_PLUS " タグ";
        const float w = ImGui::CalcTextSize(addLabel).x + ui::Px(14.0f);
        place(w);
        if (ui::Chip("##tagadd", addLabel, false, w))
        {
            ImGui::OpenPopup("##AddTagPopup");
            m_tagBuf[0] = '\0';
        }
        vinput_gui::AnchorLastItem("button", "インスペクタ:タグを追加");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("タグを追加（対象指定・検索に使う名札）");
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + ui::Px(2.0f)), ImGuiCond_Appearing);
    }
    if (ImGui::BeginPopup("##AddTagPopup"))
    {
        bool add = false;
        std::string pick;
        ImGui::SetNextItemWidth(ui::Px(220.0f));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ui::InputTextWithHint("##tagname", "タグ名（Enter で追加）", m_tagBuf, sizeof(m_tagBuf), ImGuiInputTextFlags_EnterReturnsTrue))
            add = true;
        std::vector<std::string> all;
        for (auto [ent, t] : reg.view<const Tag>().each())
            all.insert(all.end(), t.tags.begin(), t.tags.end());
        const std::vector<std::string> existing = tag ? tag->tags : std::vector<std::string>{};
        const std::vector<std::string> sug = insp::SuggestTags(all, existing, m_tagBuf);
        if (!sug.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::TextFaint);
            ImGui::TextUnformatted("シーン内のタグ");
            ImGui::PopStyleColor();
            for (const std::string& s : sug)
                if (ImGui::Selectable(s.c_str())) pick = s;
        }
        if (!pick.empty())
        {
            EditTags(reg, ctx, e, true, pick);
            ImGui::CloseCurrentPopup();
        }
        else if (add)
        {
            EditTags(reg, ctx, e, true, m_tagBuf);
            m_tagBuf[0] = '\0';
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (!toRemove.empty()) EditTags(reg, ctx, e, false, toRemove);
}

// 上部ヘッダ: [有効] [種別アイコン] [名前........] [固定] / タグ / 検索。複数選択・固定中の案内もここ。
void InspectorPanel::RenderHeader(entt::registry& reg, EditorContext& ctx)
{
    const entt::entity e = ctx.selectedEntity;
    const bool multi = ctx.selectedEntities.size() > 1;
    const float gap = ui::Px(6.0f);
    const float btn = ui::Px(24.0f);

    // ---- 固定中の案内 ----
    if (m_pinned != entt::null)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::AccentHover);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(ICON_PIN);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("固定中: 選択を変えても、この表示は切り替わりません");
        ImGui::SameLine();
        if (ImGui::SmallButton("解除"))
            m_pinned = entt::null;
    }
    if (multi)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, theme::AccentHover);
        ImGui::Text("%zu 件を編集中", ctx.selectedEntities.size());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ctx.selectedEntities.size() > insp::kMaxMultiEdit)
            ImGui::TextDisabled("（%zu 件を超える選択は一括編集できません）", insp::kMaxMultiEdit);
        else
            ImGui::TextDisabled("（共通の項目だけ表示）");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("全員が持ち、一括編集できるコンポーネントだけを表示します。\n「—」は値がバラバラの項目。触った項目だけが全員に書かれます。");
    }

    // ---- 行 1: 有効 / アイコン / 名前 / 固定 ----
    {
        bool en = !eflags::Self<EntityDisabled>(reg, e);
        if (ui::Checkbox("##EntEnabled", &en))
            SetDisabledOnSelection(reg, ctx, !en);
        vinput_gui::AnchorLastItem("button", "インスペクタ:有効");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("有効\nOFF にすると描画・スクリプト・ライト・物理から外れます（Play にも効きます）");
        ImGui::SameLine(0.0f, gap);

        NameTag* tag = reg.try_get<NameTag>(e);
        const EntityGlyph g = PickEntityGlyph(reg, e, false);
        ImGui::AlignTextToFramePadding();
        ui::Icon(g.glyph, *g.tint);
        // 右クリックで ID / GUID をコピー
        if (ImGui::BeginPopupContextItem("##EntIdCtx"))
        {
            char buf[40];
            if (const EntityGuid* gu = reg.try_get<EntityGuid>(e))
            {
                std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(gu->value));
                if (ui::MenuItem(ICON_COPY, "GUID をコピー"))
                    ImGui::SetClipboardText(buf);
            }
            std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(entt::to_integral(e)));
            if (ui::MenuItem(ICON_COPY, "エンティティ ID をコピー"))
                ImGui::SetClipboardText(buf);
            ImGui::EndPopup();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("右クリックで ID / GUID をコピー");
        ImGui::SameLine(0.0f, gap);

        const float nameW = (std::max)(ImGui::GetContentRegionAvail().x - btn - gap, ui::Px(60.0f));
        if (tag && !multi)
        {
            // 外から名前が変わった（ヒエラルキーの改名 / Undo）時は、編集中でなければ追従する
            if (m_nameEntity != e || (!ImGui::IsAnyItemActive() && tag->name != m_nameBuf))
            {
                std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", tag->name.c_str());
                m_nameEntity = e;
            }
            ImGui::SetNextItemWidth(nameW);
            ui::PushBold();
            ui::InputText("##EntName", m_nameBuf, sizeof(m_nameBuf), ImGuiInputTextFlags_AutoSelectAll);
            ui::PopBold();
            vinput_gui::AnchorLastItem("input", "インスペクタ:名前");
            {
                // 名前の欄は記入線（GG §4.2。編集中は黄 2px = 予算 05。旧テーマは何も描かない）
                const ImVec2 nmin = ImGui::GetItemRectMin(), nmax = ImGui::GetItemRectMax();
                const ui::State ns = ImGui::IsItemActive() ? ui::State::Focus : ImGui::IsItemHovered() ? ui::State::Hover : ui::State::Default;
                ui::deco::InkLine(ImGui::GetWindowDrawList(), ImVec2(nmin.x, nmax.y), nmax.x - nmin.x, ns, false);
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                if (m_nameBuf[0] != '\0' && tag->name != m_nameBuf)
                    PushInspectorRename(reg, ctx, e, *tag, m_nameBuf);
                else
                    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", tag->name.c_str());   // 空にした / 変わらない = 元へ
            }
        }
        else
        {
            ImGui::AlignTextToFramePadding();
            ui::PushBold();
            if (tag) ImGui::Text("%s ほか %zu 件", tag->name.c_str(), ctx.selectedEntities.size() - 1);
            else     ImGui::TextUnformatted("（名前なし）");
            ui::PopBold();
            ImGui::SameLine(ImGui::GetContentRegionMax().x - btn);
        }
        ImGui::SameLine(0.0f, gap);
        if (ui::IconButton("##pinInspector", m_pinned != entt::null ? ICON_PIN_OFF : ICON_PIN,
                           m_pinned != entt::null ? "固定を解除（選択に追従）" : "この表示を固定（選択を変えても切り替わらない）",
                           m_pinned != entt::null, nullptr, btn, ui::Px(15.0f)))
            m_pinned = (m_pinned != entt::null) ? entt::null : e;
        vinput_gui::AnchorLastItem("button", "インスペクタ:固定");
    }

    // ---- 行 2: タグ（単独選択のときだけ）----
    if (!multi) RenderTags(reg, ctx, e);

    // ---- 行 3: プロパティ検索 + 全展開 / 全折りたたみ ----
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && io.KeyCtrl && !io.KeyShift && !io.KeyAlt
            && ImGui::IsKeyPressed(ImGuiKey_F, false))
            m_focusFilter = true;
        if (m_focusFilter)
        {
            ImGui::SetKeyboardFocusHere();
            m_focusFilter = false;
        }
        ImGui::SetNextItemWidth((std::max)(ImGui::GetContentRegionAvail().x - btn * 2.0f - gap * 2.0f, ui::Px(60.0f)));
        const bool changed = ui::SearchField("##InspSearch", m_filterBuf, sizeof(m_filterBuf), "プロパティを検索（Ctrl+F）");
        vinput_gui::AnchorLastItem("input", "インスペクタ:プロパティ検索");
        if (changed)
        {
            g_ui.noMatch.clear();
            g_ui.filter = m_filterBuf;
            pg::SetFilter(m_filterBuf);
        }
        ImGui::SameLine(0.0f, gap);
        if (ui::IconButton("##foldAllInsp", ICON_FOLD_ALL, "すべて折りたたむ", false, nullptr, btn, ui::Px(15.0f)))
            g_ui.foldAll = -1;
        vinput_gui::AnchorLastItem("button", "インスペクタ:すべて折りたたむ");
        ImGui::SameLine(0.0f, ui::Px(2.0f));
        if (ui::IconButton("##unfoldAllInsp", ICON_UNFOLD_ALL, "すべて展開", false, nullptr, btn, ui::Px(15.0f)))
            g_ui.foldAll = +1;
        vinput_gui::AnchorLastItem("button", "インスペクタ:すべて展開");
    }
}

// Add Component: 検索付きポップアップ（カテゴリ見出し + 1 行説明 + 最近使った + ↑↓ Enter Esc）。
// 選択が複数のときは「全員に付ける」（既に持っている人は飛ばす）。Undo は 1 エントリ。
void InspectorPanel::RenderAddComponent(entt::registry& reg, EditorContext& ctx)
{
    ImGui::Separator();
    // ✚ コンポーネント追加
    bool addClicked;
    if (theme::CurrentSpec().gg)
    {
        // Graphite: 下端のゴーストボタン「コンポーネントを追加  Ctrl T」（枠だけ・背景なし。ショートカットは右端に淡く）
        ImGui::PushStyleColor(ImGuiCol_Button, ui::tok::V(ui::tok::K::Clear));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        addClicked = ui::v2::Button("コンポーネントを追加###AddComponent", ImVec2(-1, 0));
        ImGui::PopStyleColor(2);
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const char* hint = "Ctrl T";
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        ImGui::GetWindowDrawList()->AddText(ImVec2(mx.x - ts.x - ui::PxF(8.0f), mn.y + (mx.y - mn.y - ts.y) * 0.5f),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
        // Ctrl T で開く（このパネルにフォーカスがあり、文字入力中でないとき）
        if (!addClicked && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput
            && ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyAlt
            && ImGui::IsKeyPressed(ImGuiKey_T, false))
            addClicked = true;
    }
    else
        addClicked = ui::v2::Button(ICON_PLUS " コンポーネント追加###AddComponent", ImVec2(-1, 0));
    if (addClicked)
    {
        ImGui::OpenPopup("AddComponentPopup");
        m_addQuery[0] = '\0';
        m_addSel = 0;
        m_addFocus = true;
    }
    vinput_gui::AnchorLastItem("button", "インスペクタ:コンポーネント追加");
    const float popupW = ui::Px(400.0f);
    ImGui::SetNextWindowSizeConstraints(ImVec2(popupW, 0.0f), ImVec2(popupW, ui::Px(560.0f)));
    if (!ImGui::BeginPopup("AddComponentPopup"))
        return;

    // ---- 検索欄（開いた瞬間に自動フォーカス）----
    if (m_addFocus)
    {
        ImGui::SetKeyboardFocusHere();
        m_addFocus = false;
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ui::SearchField("##AddSearch", m_addQuery, sizeof(m_addQuery), "コンポーネントを検索（名前・カテゴリ・別名）"))
        m_addSel = 0;
    vinput_gui::AnchorLastItem("input", "インスペクタ:コンポーネント検索");

    // 全員が持っているものは候補に出さない（1 人でも持っていなければ「付ける」対象がある）
    auto owned = [&](const char* id)
    {
        const AddOp* op = FindAddOp(id);
        if (!op) return true;
        for (entt::entity t : ctx.selectedEntities)
            if (reg.valid(t) && !op->has(reg, t)) return false;
        return !ctx.selectedEntities.empty();   // 全員が持っている = 候補に出さない
    };
    int recentN = 0;
    const std::vector<int> ranked = insp::RankCatalog(m_addQuery, m_addRecent, owned, &recentN);
    const int count = static_cast<int>(ranked.size());
    m_addSel = count > 0 ? std::clamp(m_addSel, 0, count - 1) : 0;

    // ---- キーボード ----
    bool moved = false, activate = false;
    if (count > 0)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) { m_addSel = (std::min)(m_addSel + 1, count - 1); moved = true; }
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))   { m_addSel = (std::max)(m_addSel - 1, 0);         moved = true; }
        if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) activate = true;
    }

    int pick = -1;   // 目録の添字
    const float listH = ui::Px(380.0f);
    ImGui::BeginChild("##addList", ImVec2(0.0f, listH), false);
    {
        const float rowH = ui::Px(42.0f);
        const bool noQuery = (m_addQuery[0] == '\0');
        std::string lastCat;
        auto sectionLabel = [](const char* text)
        {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, theme::TextFaint);
            ImGui::TextUnformatted(text);
            ImGui::PopStyleColor();
        };
        for (int k = 0; k < count; ++k)
        {
            const insp::ComponentInfo& c = insp::kCatalog[ranked[static_cast<size_t>(k)]];
            if (noQuery)
            {
                if (k == 0 && recentN > 0) sectionLabel("最近使った");
                if (k >= recentN && lastCat != c.category)
                {
                    lastCat = c.category;
                    sectionLabel(c.category);
                }
            }
            ImGui::PushID(c.id);
            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.12f));
            const bool clicked = ImGui::Selectable(c.label, k == m_addSel, ImGuiSelectableFlags_None, ImVec2(0.0f, rowH));
            ImGui::PopStyleVar();
            const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
            if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f))
                m_addSel = k;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float lineH = ImGui::GetTextLineHeight();
            dl->PushClipRect(mn, mx, true);
            dl->AddText(ImVec2(mn.x + ui::Px(8.0f), std::floor(mn.y + rowH * 0.5f + ui::Px(1.0f))),
                        ImGui::GetColorU32(theme::TextDim), c.desc);
            if (!noQuery)
            {
                const ImVec2 cs = ImGui::CalcTextSize(c.category);
                dl->AddText(ImVec2(mx.x - cs.x - ui::Px(8.0f), std::floor(mn.y + (rowH * 0.5f - lineH) * 0.5f)),
                            ImGui::GetColorU32(theme::TextFaint), c.category);
            }
            dl->PopClipRect();
            if (moved && k == m_addSel) ImGui::SetScrollHereY(0.5f);
            if (clicked) pick = ranked[static_cast<size_t>(k)];
            ImGui::PopID();
        }
        if (count == 0)
        {
            ImGui::Spacing();
            ImGui::TextDisabled(m_addQuery[0] ? "一致するコンポーネントがありません" : "追加できるコンポーネントはありません");
        }
    }
    ImGui::EndChild();
    if (activate && pick < 0 && count > 0) pick = ranked[static_cast<size_t>(m_addSel)];

    ImGui::Separator();
    // コピーしたコンポーネントの値を、選択の全員へ貼り付ける（持っていない人には追加する）
    if (g_compClip.applyTo)
    {
        const std::string lbl = "コピーしたコンポーネントを貼り付け: " + g_compClip.name;
        if (ui::MenuItem(ICON_PASTE, lbl.c_str()))
        {
            auto composite = std::make_unique<CompositeCommand>("コンポーネント貼り付け");
            for (entt::entity t : ctx.selectedEntities)
                if (reg.valid(t)) g_compClip.applyTo(reg, t, *composite);
            if (!composite->Empty()) ctx.undoSystem.PushCommand(std::move(composite));
            ImGui::CloseCurrentPopup();
        }
    }
    // スクリプト（.lua）をクリックでアタッチ — ドラッグ不要
    if (ImGui::BeginMenu("\xe3\x82\xb9\xe3\x82\xaf\xe3\x83\xaa\xe3\x83\x97\xe3\x83\x88"))  // スクリプト
    {
        ScriptPicker(ctx, ctx.selectedEntity, m_assetsDir);
        ImGui::EndMenu();
    }

    if (pick >= 0)
    {
        const insp::ComponentInfo& c = insp::kCatalog[pick];
        if (const AddOp* op = FindAddOp(c.id))
        {
            auto composite = std::make_unique<CompositeCommand>(c.label);
            for (entt::entity t : ctx.selectedEntities)
                if (reg.valid(t) && !op->has(reg, t))
                    op->add(reg, t, *composite, c.label);
            if (!composite->Empty()) ctx.undoSystem.PushCommand(std::move(composite));
            insp::PushRecent(m_addRecent, c.id);
            prefs::SetString("insp.recentComponents", insp::JoinList(m_addRecent));
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void InspectorPanel::Render(entt::registry& reg,
                            EditorContext& ctx,
                            Scene* scene)
{
    // ---- コンソールのシェーダーエラー行から飛んできた場合の受け口 ----
    // そのシェーダーを使っているエンティティを選び直し、該当セクションを開く指示を
    // このフレームだけ立てる（開く/スクロールは各セクションの描画箇所で行う）。
    m_revealShaderKey.clear();
    if (!ctx.revealShaderIssue.empty())
    {
        m_revealShaderKey = ctx.revealShaderIssue;
        ctx.revealShaderIssue.clear();

        // 既に選んでいるエンティティがそのシェーダーを使っているなら選択は動かさない
        // （複数が同じシェーダーを共有している時に選択が飛び回るのを避ける）。
        auto usesIt = [&](entt::entity e)
        {
            if (e == entt::null || !reg.valid(e)) return false;
            if (auto* mr = reg.try_get<MeshRenderer>(e))
                if (RevealMatches(mr->shaderPath)) return true;
            if (auto* sp = reg.try_get<Sprite2D>(e))
                if (RevealMatches(sp->shaderPath)) return true;
            if (auto* cc = reg.try_get<CameraComponent>(e))
                if (RevealMatches(cc->screenShaderPath)) return true;
            return false;
        };
        if (!usesIt(ctx.selectedEntity))
        {
            entt::entity found = entt::null;
            for (auto [e, mr] : reg.view<MeshRenderer>().each())
                if (RevealMatches(mr.shaderPath)) { found = e; break; }
            if (found == entt::null)
                for (auto [e, sp] : reg.view<Sprite2D>().each())
                    if (RevealMatches(sp.shaderPath)) { found = e; break; }
            if (found == entt::null)
                for (auto [e, cc] : reg.view<CameraComponent>().each())
                    if (RevealMatches(cc.screenShaderPath)) { found = e; break; }
            if (found != entt::null) ctx.Select(found);
            else m_revealShaderKey.clear();   // 誰も使っていない＝開く先が無い
        }
    }

    ImGui::Begin("\xe3\x82\xa4\xe3\x83\xb3\xe3\x82\xb9\xe3\x83\x9a\xe3\x82\xaf\xe3\x82\xbf\xe3\x83\xbc");  // Inspector

    // ---- 固定（ロック）と、検索 / 折りたたみの状態（フェーズ 1b）----
    if (!m_prefsLoaded)
    {
        m_prefsLoaded = true;
        g_ui.fold   = insp::DecodeFold(prefs::GetString("insp.fold"));
        m_addRecent = insp::SplitList(prefs::GetString("insp.recentComponents"));
        g_ui.order  = insp::SplitList(prefs::GetString("insp.order"));
    }
    if (m_pinned != entt::null && !reg.valid(m_pinned)) m_pinned = entt::null;   // 固定先が消えたら自動で解除
    // 固定中は Render の間だけ ctx の選択を差し替える（各セクションは ctx.selectedEntity だけ見ればよい）。終わりに戻す。
    const entt::entity savedPrimary = ctx.selectedEntity;
    const std::vector<entt::entity> savedList = ctx.selectedEntities;
    const entt::entity pinnedAtStart = m_pinned;
    const bool pinSwap = (m_pinned != entt::null);
    if (pinSwap)
    {
        ctx.selectedEntity = m_pinned;
        ctx.selectedEntities.assign(1, m_pinned);
    }
    // Lua プロパティのドラッグ確定。固定を反映した後の「描くエンティティ」で比べる（固定中に別を選んでも毎フレーム積まない）
    FlushLuaPropDragIfStale(reg, ctx, ctx.selectedEntities.size() <= 1 ? ctx.selectedEntity : entt::null);
    // 選択 / 検索語が変わったら「一致行なし」の記録を捨てる（1 フレームだけ全見出しを出して取り直す）
    if (ctx.selectedEntity != m_lastSelected || g_ui.filter != m_filterBuf)
    {
        g_ui.noMatch.clear();
        m_lastSelected = ctx.selectedEntity;
    }
    g_ui.active    = true;
    g_ui.filter    = m_filterBuf;
    g_ui.foldAll   = 0;
    g_ui.hiddenNow = false;
    g_ui.curHeader.clear();
    pg::SetFilter(m_filterBuf);
    pg::SetFixedLabelColumn(true);
    pg::ResetRowStats();
    pg::ClearComponent();
    pg::SetInternalClipboardOnly(guard::TestRunActive().load() || vinput::Enabled());   // テスト / 仮想入力中は OS のクリップボードを触らない
    ctx.inspectorPinned = m_pinned;   // 固定中のエンティティ（テスト / 他パネル向けの鏡）

    // --- Selected Entity properties ---
    if (ctx.selectedEntity != entt::null && reg.valid(ctx.selectedEntity))
    {
        // 上部ヘッダ: 有効 / 名前 / 固定 / タグ / 検索（複数選択・固定中の案内もここ）
        RenderHeader(reg, ctx);

        ImGui::Separator();

        // --- プレハブインスタンス（PrefabLink 持ちのルートだけ）---
        // 変更点の一覧と 適用 / 元に戻す を最上段に出す。Unity のプレハブヘッダー相当で、
        // 「今どのプレハブの実体を触っているのか」を触る前に分からせるのが狙い。
        pg::SetPrefabOverrides(false);
        if (scene && ctx.selectedEntities.size() <= 1 && reg.all_of<PrefabLink>(ctx.selectedEntity))
        {
            RenderPrefabHeader(reg, ctx, *scene, ctx.selectedEntity);
            // Graphite: ルート（entityIndex 0）の上書きを、描く節 / 行へ当てる（行頭の「[」と 500 t1 のラベル）
            std::vector<std::pair<std::string, std::string>> ovr;
            if (m_prefabDiffOk)
                for (const auto& o : m_prefabDiff)
                    if (o.entityIndex == 0) ovr.emplace_back(o.component, o.field);
            pg::SetPrefabOverrides(m_prefabDiffOk, ovr);
        }

        // 種別専用インスペクター（ライト/オーディオは専用UIを最前面に。共通部品はこの下）
        if (Common<PointLight>(reg, ctx) || Common<DirectionalLight>(reg, ctx) || Common<SpotLight>(reg, ctx))
            RenderLightHero(reg, ctx, ctx.selectedEntity);
        if (Common<AudioSource>(reg, ctx))
            RenderAudioHero(reg, ctx, ctx.selectedEntity);

        // ---- 各コンポーネントの節は「登録 → 表示順に実行」。見出しの右クリック「上へ / 下へ」で順序を変えられる（prefs "insp.order"）----
        // 表は InspectorSectionList.inc（InspectorSections()。defaultOrder の昇順）。defaultOrder が kInspectorOrderableBelow 未満の節だけが
        // 並べ替えの対象で、それ以降（LuaScript と、各レーンが足す新しい節）は並べ替えずに続けて描く。
        std::vector<InspBlock> blocks;
        blocks.reserve(64);
        for (const InspectorSectionDesc& sec : InspectorSections())
        {
            if (sec.defaultOrder >= insp::kInspectorOrderableBelow) break;
            blocks.push_back({sec.id, [&]() {
                if (sec.applies && !sec.applies(reg, ctx)) return;
                InspectorSectionCtx sc{reg, ctx, scene, *this};
                sec.draw(sc);
            }});
        }

        RunInspectorBlocks(blocks);

        // 並べ替えの対象外の節（LuaScript = 複数選択のときは出さない、各レーンの新しい節）。
        for (const InspectorSectionDesc& sec : InspectorSections())
        {
            if (sec.defaultOrder < insp::kInspectorOrderableBelow) continue;
            if (sec.applies && !sec.applies(reg, ctx)) continue;
            InspectorSectionCtx sc{reg, ctx, scene, *this};
            sec.draw(sc);
        }

        pg::SetPrefabOverrides(false);

        // --- Add Component（検索付きポップアップ。実体は RenderAddComponent）---
        RenderAddComponent(reg, ctx);
    }
    else
    {
        ImGui::TextDisabled("\xe3\x82\xa8\xe3\x83\xb3\xe3\x83\x86\xe3\x82\xa3\xe3\x83\x86\xe3\x82\xa3\xe3\x82\x92\xe9\x81\xb8\xe6\x8a\x9e\xe3\x81\x97\xe3\x81\xa6\xe3\x81\x8f\xe3\x81\xa0\xe3\x81\x95\xe3\x81\x84");  // Select an entity
    }

    // Inspector ウィンドウ全体を .lua とテクスチャのドロップ先にする（どこにドロップしても付く）。
    // 個別スロット(テクスチャ上書きUI等)の上では小さいターゲットが優先される(ImGui は面積最小を採用)。
    if (ctx.HasSelection())
    {
        ImGuiWindow* win = ImGui::GetCurrentWindow();
        if (win && ImGui::BeginDragDropTargetCustom(win->Rect(), win->ID))
        {
            namespace fs = std::filesystem;
            // ドロップパスを assets 相対へ（.lua/テクスチャ共通）
            auto toAssetsRel = [this](const char* pathCStr) {
                auto abs  = fs::path(pathCStr).lexically_normal().string();
                auto base = fs::path(m_assetsDir).lexically_normal().string();
                std::replace(abs.begin(),  abs.end(),  '\\', '/');
                std::replace(base.begin(), base.end(), '\\', '/');
                return (abs.rfind(base, 0) == 0) ? abs.substr(base.size()) : abs;
            };

            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("DND_SCRIPT"))
            {
                std::string rel = toAssetsRel(static_cast<const char*>(payload->Data));
                for (auto ent : ctx.selectedEntities)
                    ctx.pendingScriptAttachments.push_back({ent, rel});
            }

            // テクスチャ: 選択エンティティの Albedo に割当（全サブメッシュ、Undo対応）。
            // スロットに正確に落とさなくても「オブジェクトを選んで Inspector に投げる」だけで貼れる。
            if (const ImGuiPayload* payload =
                    ImGui::AcceptDragDropPayload(AssetBrowserPanel::kDragDropPayloadType))
            {
                const char* pathCStr = static_cast<const char*>(payload->Data);
                std::string ext = fs::path(pathCStr).extension().string();
                for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (AssetBrowserPanel::ClassifyExtension(ext) == AssetBrowserPanel::AssetType::Texture)
                {
                    std::string rel = toAssetsRel(pathCStr);
                    for (auto ent : ctx.selectedEntities)
                    {
                        auto* mr = reg.try_get<MeshRenderer>(ent);
                        if (!mr) continue;
                        MeshRenderer before = *mr;
                        const u32 n = mr->meshes.empty() ? 1u : static_cast<u32>(mr->meshes.size());
                        for (u32 smi = 0; smi < n; ++smi)
                            MeshRenderer::SetOverride(mr->overrideAlbedoTexture, smi, rel);
                        ReleaseDefaultPrimitiveTint(*mr);
                        ctx.undoSystem.PushCommand(std::make_unique<ComponentEditCommand<MeshRenderer>>(
                            &reg, ent, before, *mr, "Material Texture"));
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
    }

    // ---- 後始末（検索 / 文脈 / 固定の差し替えを戻す）----
    FinishHeader();
    ctx.inspectorPinned = m_pinned;
    g_ui.active = false;
    g_ui.hiddenNow = false;
    pg::SetFilter("");
    pg::SetFixedLabelColumn(false);
    pg::ClearComponent();
    if (g_ui.foldDirty)
    {
        g_ui.foldDirty = false;
        prefs::SetString("insp.fold", insp::EncodeFold(g_ui.fold));
    }
    if (pinSwap)
    {
        // Render の中で選択が変わっていなければ（= 固定のままの表示だった）元の選択へ戻す
        const bool untouched = ctx.selectedEntity == pinnedAtStart && ctx.selectedEntities.size() == 1
                            && ctx.selectedEntities[0] == pinnedAtStart;
        if (untouched)
        {
            ctx.selectedEntity   = savedPrimary;
            ctx.selectedEntities = savedList;
        }
    }

    ImGui::End();
}

// グローバルなエンジン設定（カメラ速度/シャドウ/オーディオ/VSync/ビルド）。
// Inspector から分離して独立ウィンドウ「エンジン設定」に描く（下ドックに置く）。
// ── ライト専用インスペクター（明るさ/色/距離/コーン/方向）。種別を判定して該当UIを出す ──
void InspectorPanel::RenderPrefabHeader(entt::registry& reg, EditorContext& ctx, Scene& scene,
                                        entt::entity e)
{
    const auto& link = reg.get<PrefabLink>(e);

    // 差分キャッシュの更新（選択が変わった時 + 0.3 秒ごと）
    m_prefabDiffTimer -= ImGui::GetIO().DeltaTime;
    if (m_prefabDiffEntity != e || m_prefabDiffTimer <= 0.0f)
    {
        m_prefabDiffEntity = e;
        m_prefabDiffTimer  = 0.3f;
        m_prefabDiffOk = SceneSerializer::ComputePrefabOverrides(scene, e, m_assetsDir, m_prefabDiff);
    }

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::tok::V(ui::tok::K::PrefabBannerBg));
    ImGui::BeginChild("##PrefabHeader", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders);

    ImGui::TextColored(ui::tok::V(ui::tok::K::TextPrefab), "プレハブ");
    ImGui::SameLine();
    ImGui::TextWrapped("%s", link.sourcePath.c_str());

    if (!m_prefabDiffOk)
    {
        ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnG),
                           "元の .prefab が見つかりません（移動/削除された？）");
    }

    const bool dirty = m_prefabDiffOk && !m_prefabDiff.empty();

    // ★Play 中は全部無効化する。これらのボタンは pending キューへ積むだけで、
    //   消化側（ApplicationRender）が Editor モードでしか回らない。押せてしまうと
    //   要求は誰にも読まれずログにもエラーにも出ないまま消える（MCP 側は ModeConflict）。
    if (ctx.isPlaying)
        ImGui::TextColored(ui::tok::V(ui::tok::K::TextWarnF),
                           "Play 中はプレハブを編集できません（Stop してください）");

    if (!m_prefabDiffOk || ctx.isPlaying) ImGui::BeginDisabled();
    if (ui::v2::Button("適用 Apply"))
        ctx.pendingPrefabApply.push_back(e);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("このインスタンスの今の姿を元の .prefab へ書き戻し、同じプレハブの\n"
                          "他のインスタンスへも反映する。各インスタンスの手直し（置いた位置、\n"
                          "差し替えたマテリアル、手で足した子）はそのまま残る");
    ImGui::SameLine();
    if (ui::v2::Button("元に戻す Revert"))
        ctx.pendingPrefabRevert.push_back(e);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("元の .prefab の状態へ戻す（外側の親だけ維持。この操作は作り直しなので\n"
                          "エンティティ ID が変わる）");
    ImGui::SameLine();
    if (ui::v2::Button("他を強制リセット"))
        ctx.pendingPrefabPropagate.push_back(e);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("同じ .prefab から作った他のインスタンスを、保存済みの .prefab の内容で\n"
                          "まるごと作り直す。★各インスタンスの手直しは消える。\n"
                          ".prefab をエディタの外で直接編集したときの手動リセット用。\n"
                          "普通に直して配りたいだけなら「適用」を押せばよい（手直しが残る）");
    ImGui::SameLine();
    if (ui::v2::Button("リンクを外す"))
    {
        // ★Undo に積む。以前はその場で remove していたので、隣の「他を強制リセット」と
        //   押し間違えると Ctrl+Z でも戻せず、シーン JSON を手で直すしかなかった。
        if (auto* pl = reg.try_get<PrefabLink>(e))
        {
            ctx.undoSystem.PushCommand(
                std::make_unique<RemoveComponentCommand<PrefabLink>>(
                    &reg, e, *pl, "Unlink Prefab"));
            reg.remove<PrefabLink>(e);
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("ただのコピーに戻す（以後 適用/元に戻す は出ません）");
    if (!m_prefabDiffOk || ctx.isPlaying) ImGui::EndDisabled();

    if (dirty)
    {
        char label[96];
        std::snprintf(label, sizeof(label), "変更点 %d 件###PrefabOverrides",
                      static_cast<int>(m_prefabDiff.size()));
        if (ImGui::TreeNode(label))
        {
            // 件数が多い時に Inspector を占領しないよう、スクロール枠に閉じ込める
            ImGui::BeginChild("##OvrList", ImVec2(0.0f, ui::Px(120.0f)), ImGuiChildFlags_Borders);
            for (const auto& o : m_prefabDiff)
                ImGui::BulletText("[%s] %s . %s", o.entityName.c_str(), o.component.c_str(),
                                  o.field.c_str());
            ImGui::EndChild();
            ImGui::TreePop();
        }
    }
    else if (m_prefabDiffOk)
    {
        ImGui::TextDisabled("元の .prefab と同じ状態");
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::Separator();
}

void InspectorPanel::RenderLightHero(entt::registry& reg, EditorContext& ctx, entt::entity e)
{
    // ヘッダ（アイコン + 「ライト」 + 種別名）
    ImGui::AlignTextToFramePadding();
    ui::Icon(reg.all_of<DirectionalLight>(e) ? ICON_T_SUN : ICON_T_LIGHT, theme::TypeLight);
    ImGui::SameLine(0.0f, ui::Px(8.0f));
    ui::PushBold();
    ImGui::TextUnformatted("ライト");
    ui::PopBold();
    ImGui::SameLine(0.0f, ui::Px(8.0f));
    ImGui::TextDisabled("%s",
        reg.all_of<DirectionalLight>(e) ? "Directional — 太陽光（全体を照らす）" :
        reg.all_of<SpotLight>(e)        ? "Spot — スポット（円錐状）"          :
                                          "Point — 点光源（全方向）");

    ImGui::Spacing();

    if (reg.all_of<PointLight>(e))
    {
        BeginEdit(reg, e, m_plEdit);
        auto& pl = reg.get<PointLight>(e);
        bool changed = false, active = false;
        SetPgContext<PointLight>(reg, ctx, e);
        if (pg::Begin("PointLight"))
        {
            changed |= pg::Color3("色 Color", &pl.color.x, ImGuiColorEditFlags_NoInputs);
            active  |= ImGui::IsItemActive();
            changed |= pg::SliderFloat("明るさ Brightness", &pl.intensity, 0.0f, 20.0f, "%.2f", &active);
            changed |= pg::SliderFloat("距離 Range", &pl.range, 0.1f, 100.0f, "%.1f", &active,
                "位置は Transform で決まります");
            changed |= pg::Checkbox("影を落とす Shadows", &pl.castShadows,
                "同時に影を落とせるポイントライトは最大2灯（カメラに近い順で優先）。\n"
                "超えた分は影なしにフォールバックします。");
            pg::End();
        }
        EndEdit(reg, ctx, e, m_plEdit, changed, active, "PointLight");
    }
    if (reg.all_of<DirectionalLight>(e))
    {
        BeginEdit(reg, e, m_dlEdit);
        auto& dl = reg.get<DirectionalLight>(e);
        bool changed = false, active = false;
        SetPgContext<DirectionalLight>(reg, ctx, e);
        if (pg::Begin("DirectionalLight"))
        {
            changed |= pg::Color3("色 Color", &dl.color.x, ImGuiColorEditFlags_NoInputs);
            active  |= ImGui::IsItemActive();
            changed |= pg::SliderFloat("明るさ Brightness", &dl.intensity, 0.0f, 10.0f, "%.2f", &active);
            changed |= pg::SliderFloat("環境光 Ambient", &dl.ambient, 0.0f, 1.0f, "%.2f", &active);
            pg::End();
        }
        changed |= DirectionEditor("dlDir", dl.direction, active);
        ImGui::TextDisabled("このライトの向きが影の向きになります");
        EndEdit(reg, ctx, e, m_dlEdit, changed, active, "DirectionalLight");
    }
    if (reg.all_of<SpotLight>(e))
    {
        BeginEdit(reg, e, m_slEdit);
        auto& sl = reg.get<SpotLight>(e);
        bool changed = false, active = false;
        SetPgContext<SpotLight>(reg, ctx, e);
        if (pg::Begin("SpotLight"))
        {
            changed |= pg::Color3("色 Color", &sl.color.x, ImGuiColorEditFlags_NoInputs);
            active  |= ImGui::IsItemActive();
            changed |= pg::SliderFloat("明るさ Brightness", &sl.intensity, 0.0f, 30.0f, "%.2f", &active);
            changed |= pg::SliderFloat("距離 Range", &sl.range, 0.1f, 100.0f, "%.1f", &active);
            changed |= pg::SliderFloat("内側コーン Inner", &sl.innerConeDeg, 1.0f, 80.0f, "%.0f°", &active);
            changed |= pg::SliderFloat("外側コーン Outer", &sl.outerConeDeg, 1.0f, 89.0f, "%.0f°", &active);
            if (sl.innerConeDeg > sl.outerConeDeg) sl.innerConeDeg = sl.outerConeDeg;
            changed |= pg::Checkbox("影を落とす Shadows", &sl.castShadows,
                "同時に影を落とせるスポットライトは最大4灯（カメラに近い順で優先）。\n"
                "超えた分は影なしにフォールバックします。");
            // UE の Light Function / IES プロファイル相当。空 = 無効。同梱: engine/light/*.png, *.ies
            {
                char buf[256] = {};
                size_t n = sl.cookiePath.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("クッキー Cookie", buf, sizeof(buf), 0, &active,
                                  "assets 相対の 2D 画像（例: engine/light/flashlight_a.png）。スポット軸から見た投影で乗算します。\n"
                                  "外側コーンの縁が画像の端。グレースケールでも色でも可。空 = 無効。"))
                { sl.cookiePath = buf; changed = true; }
                n = sl.iesPath.copy(buf, sizeof(buf) - 1);
                buf[n] = '\0';
                if (pg::InputText("IES プロファイル", buf, sizeof(buf), 0, &active,
                                  "assets 相対の .ies（例: engine/light/flashlight.ies）。縦角ごとの光度を、最大 1.0 に正規化して\n"
                                  "明るさ（物理単位では cd）の倍率として掛けます。空 = 無効。"))
                { sl.iesPath = buf; changed = true; }
                if (!sl.cookiePath.empty())
                {
                    changed |= pg::SliderFloat("クッキーの強さ", &sl.cookieStrength, 0.0f, 1.0f, "%.2f", &active);
                    changed |= pg::SliderFloat("クッキーの回転", &sl.cookieRotationDeg, -180.0f, 180.0f, "%.0f°", &active);
                }
            }
            pg::End();
        }
        changed |= DirectionEditor("slDir", sl.direction, active);
        ImGui::TextDisabled("位置は Transform、向きは上の方向で決まります");
        EndEdit(reg, ctx, e, m_slEdit, changed, active, "SpotLight");
    }

    ImGui::Separator();
}

// ── オーディオ専用インスペクター（クリップ/音量/再生/空間化） ──
void InspectorPanel::RenderAudioHero(entt::registry& reg, EditorContext& ctx, entt::entity e)
{
    auto& as = reg.get<AudioSource>(e);

    // ヘッダ（アイコン + 「オーディオ」 + 2D/3D 種別）
    ImGui::AlignTextToFramePadding();
    ui::Icon(ICON_T_AUDIO, theme::TypeAudio);
    ImGui::SameLine(0.0f, ui::Px(8.0f));
    ui::PushBold();
    ImGui::TextUnformatted("オーディオ");
    ui::PopBold();
    ImGui::SameLine(0.0f, ui::Px(8.0f));
    ImGui::TextDisabled("%s", as.spatial ? "3D 空間音" : "2D サウンド");

    ImGui::Spacing();

    BeginEdit(reg, e, m_audioEdit);
    bool changed = false, active = false;
    SetPgContext<AudioSource>(reg, ctx, e);

    if (pg::Begin("AudioSource"))
    {
        char buf[256] = {};
        size_t n = as.clipPath.copy(buf, sizeof(buf) - 1);
        buf[n] = '\0';
        if (pg::InputText("クリップ Clip", buf, sizeof(buf), 0, &active))
        { as.clipPath = buf; changed = true; }

        changed |= pg::SliderFloat("音量 Volume", &as.volume, 0.0f, 1.0f, "%.2f", &active);

        pg::Group("再生");
        changed |= pg::Checkbox("開始時に再生 Play On Start", &as.playOnStart);
        changed |= pg::Checkbox("ループ Loop", &as.loop);

        pg::Group("ミキサー");
        changed |= pg::InputTextStr("バス Bus", as.bus, &active,
            "送り先のミキサーバス。空 = sfx。既定: master / music / sfx / ambience / voice / ui。"
            "Lua の audio:createBus で作ったバス名も書ける（無い名前は sfx で鳴らして警告）。");
        changed |= pg::Int("優先度 Priority", &as.priority, 1.0f, 0, 255, &active,
            "0..255（大きいほど大事）。同時発音数の上限に達したら、低い方から仮想化（音を止めて"
            "位置だけ進める）されるか止められる。既定 128。");

        pg::Group("空間化");
        changed |= pg::Checkbox("3D 空間音にする Spatial", &as.spatial,
            "空間化はモノラル wav のみ。位置は Transform。");
        if (as.spatial)
        {
            changed |= pg::Float("最小距離 Min", &as.minDistance, 0.1f, 0.0f, 1000.0f, "%.1f", &active);
            changed |= pg::Float("最大距離 Max", &as.maxDistance, 0.5f, 0.1f, 5000.0f, "%.1f", &active);
        }
        pg::End();
    }

    EndEdit(reg, ctx, e, m_audioEdit, changed, active, "Audio Source");
    ImGui::Separator();
}

void InspectorPanel::RenderEngineSettings(EditorContext& ctx,
                                          Camera* camera,
                                          AudioSystem* audioSystem,
                                          PhysicsDebugRenderer* physicsDebugRenderer,
                                          bool& physicsDebugDraw,
                                          bool& useVsync,
                                          i32& shadowQualityIndex,
                                          u32& shadowMapSize,
                                          bool& shadowMapDirty,
                                          f32& cascadeSplitLambda,
                                          f32& cascadeBlendBand,
                                          bool& showCascadeDebug,
                                          GameClock* /*clock*/)  // ビルド節を移設して未使用に
{
    // UI v2: 3 カラムの設定窓（エンジン / プロジェクト）。OFF のときは下の従来の窓のまま
    if (ui::v2e::On())
    {
        dx12e::settingsv2::Binds b;
        b.camera = camera;
        b.audio = audioSystem;
        b.physics = physicsDebugRenderer;
        b.physicsDebugDraw = &physicsDebugDraw;
        b.useVsync = &useVsync;
        b.shadowQualityIndex = &shadowQualityIndex;
        b.shadowMapSize = &shadowMapSize;
        b.shadowMapDirty = &shadowMapDirty;
        b.cascadeSplitLambda = &cascadeSplitLambda;
        b.cascadeBlendBand = &cascadeBlendBand;
        b.showCascadeDebug = &showCascadeDebug;
        dx12e::settingsv2::Draw(ctx, b);
        return;
    }
    // エンジン設定（旧名は ### 無しの "エンジン設定"。保存済みの位置・ドックを引き継ぐ）
    ui::MigrateLegacyWindowSettings("エンジン設定", "エンジン設定###エンジン設定");
    ImGui::Begin("エンジン設定###エンジン設定");

    // --- Camera ---
    if (IconHeader(ctx.icons, ctx.icons ? ctx.icons->entCamera : 0,
                   "\xe3\x82\xab\xe3\x83\xa1\xe3\x83\xa9", ImGuiTreeNodeFlags_DefaultOpen))  // Camera
    {
        if (pg::Begin("EngineCam"))
        {
            auto camPos = camera->GetPosition();
            pg::Text("位置", "%.1f, %.1f, %.1f", camPos.x, camPos.y, camPos.z);
            f32 moveSpeed = camera->GetMoveSpeed();
            if (pg::SliderFloat("移動速度", &moveSpeed, 1.0f, 50.0f, "%.1f"))
                camera->SetMoveSpeed(moveSpeed);
            pg::End();
        }
    }

    // --- Gizmo ---
    // ギズモのスナップ量。従来は SceneViewPanel にハードコード（移動1.0 / 回転15 / スケール0.1）
    // だったのでここに出す。既定値は同じなので、触らなければ挙動は変わらない。
    if (IconHeader(nullptr, 0, "ギズモ"))
    {
        if (pg::Begin("EngineGizmo"))
        {
            pg::Float("移動スナップ", &ctx.snapTranslate, 0.05f, 0.001f, 1000.0f, "%.3f m",
                      nullptr, "Ctrl ドラッグ中に位置がこの刻みへ吸着する");
            pg::Float("回転スナップ", &ctx.snapRotateDeg, 0.5f, 0.1f, 180.0f, "%.1f deg",
                      nullptr, "Ctrl ドラッグ中に角度がこの刻みへ吸着する");
            pg::Float("スケールスナップ", &ctx.snapScale, 0.01f, 0.001f, 100.0f, "%.3f",
                      nullptr, "Ctrl ドラッグ中に倍率がこの刻みへ吸着する");
            pg::Checkbox("常にスナップ", &ctx.snapAlways,
                         "ON にすると Ctrl を押さなくても常にスナップする");
            pg::End();
        }
    }

    // --- 物理レイヤー（名前 32 個 + 衝突の表。assets/physics_layers.json）---
    if (IconHeader(nullptr, 0, "物理レイヤー"))
        editor::DrawPhysicsLayersEditor(PathResolver::AssetsDir());

    // --- 入力アクション（アクションごとの割り当て。input_bindings.json）---
    if (ctx.actionMap && IconHeader(nullptr, 0, "入力アクション"))
        editor::DrawInputActionsEditor(*ctx.actionMap, ctx.saveActionBindings);

    // --- スクリプトエディタ（E-10 / D-9）---
    // コンソール・Inspector のエラーの file:line をクリックしたときに開く外部エディタ。
    // 既定は「自動」（VS Code があれば code -g、無ければ既定のアプリ）。設定は prefs の script.editor / script.editorCmd。
    if (IconHeader(nullptr, 0, "スクリプトエディタ"))
    {
        if (pg::Begin("EngineScriptEditor"))
        {
            static const char* const kEditorLabels[] = {
                "自動（VS Code があれば優先）", "VS Code", "Rider", "Notepad++", "既定のアプリ", "カスタムコマンド" };
            int editorIdx = static_cast<int>(scripteditor::GetKind());
            if (pg::Combo("エディタ", &editorIdx, kEditorLabels, 6,
                          "エラーの file:line をクリックしたとき、その行を開くエディタ（VS Code は code -g、Rider は --line、Notepad++ は -n）。"
                          "既定のアプリは行を指定できない"))
                scripteditor::SetKind(static_cast<scripteditor::Kind>(editorIdx));
            if (static_cast<scripteditor::Kind>(editorIdx) == scripteditor::Kind::Custom)
            {
                std::string cmd = scripteditor::GetCustomCommand();
                if (pg::InputTextStr("コマンド", cmd, nullptr,
                                     "実行ファイルと引数。{file} がファイルの絶対パス、{line} が行番号に置き換わる。"
                                     "例: \"C:\\Tools\\ed.exe\" --goto \"{file}:{line}\""))
                    scripteditor::SetCustomCommand(cmd);
            }
            const scripteditor::Found& fd = scripteditor::DetectEditors();
            pg::Text("見つかったもの", "VS Code: %s / Rider: %s / Notepad++: %s",
                     fd.vscode.empty() ? "なし" : "あり", fd.rider.empty() ? "なし" : "あり",
                     fd.notepadpp.empty() ? "なし" : "あり");
            pg::End();
        }
    }

    // --- Performance ---
    // 「常にリアルタイム」（prefs perf.alwaysRealtime）。ON で裏に回ったとき・無操作時の間引き（editor/FrameThrottle.h）を止める。
    // Application のメインループが毎フレーム prefs から読むので、切り替えは即時に効く。
    if (IconHeader(nullptr, 0, "パフォーマンス"))
    {
        if (pg::Begin("EnginePerf"))
        {
            bool alwaysRealtime = prefs::GetBool("perf.alwaysRealtime", false);
            if (pg::Checkbox("常にリアルタイム", &alwaysRealtime,
                             "ON にすると、窓が裏に回っても無操作でも描画を間引かない（既定は OFF）"))
                prefs::SetBool("perf.alwaysRealtime", alwaysRealtime);
            pg::End();
        }
    }

    // --- Shadow quality ---
    if (IconHeader(nullptr, 0, "シャドウ"))
    {
        const char* qualities[] = {"1024 (Low)", "2048 (Medium)", "4096 (High)", "8192 (Ultra)"};
        const u32 sizes[] = {1024, 2048, 4096, 8192};
        if (pg::Begin("EngineShadow"))
        {
            if (pg::Combo("解像度", &shadowQualityIndex, qualities, 4))
            {
                shadowMapSize = sizes[shadowQualityIndex];
                shadowMapDirty = true;
            }
            pg::Text("実サイズ", "%ux%u", shadowMapSize, shadowMapSize);

            pg::Group("CSM (4分割)");
            pg::SliderFloat("分割λ", &cascadeSplitLambda, 0.0f, 1.0f, "%.2f");
            pg::SliderFloat("境界ブレンド", &cascadeBlendBand, 0.0f, 5.0f, "%.2f");
            pg::Checkbox("カスケード可視化", &showCascadeDebug);
            pg::End();
        }
    }

    // --- Audio ---
    if (IconHeader(ctx.icons, ctx.icons ? ctx.icons->entAudio : 0,
                   "\xe3\x82\xaa\xe3\x83\xbc\xe3\x83\x87\xe3\x82\xa3\xe3\x82\xaa"))  // Audio
    {
        f32 masterVol = audioSystem->GetMasterVolume();
        f32 bgmVol    = audioSystem->GetBGMVolume();
        f32 sfxVol    = audioSystem->GetSFXVolume();
        if (pg::Begin("EngineAudio"))
        {
            if (pg::SliderFloat("マスター", &masterVol, 0.0f, 1.0f, "%.2f"))
                audioSystem->SetMasterVolume(masterVol);
            if (pg::SliderFloat("BGM", &bgmVol, 0.0f, 1.0f, "%.2f"))
                audioSystem->SetBGMVolume(bgmVol);
            if (pg::SliderFloat("SE", &sfxVol, 0.0f, 1.0f, "%.2f"))
                audioSystem->SetSFXVolume(sfxVol);
            pg::End();
        }

        const auto& bgmList = audioSystem->GetBGMList();
        for (const auto& bgm : bgmList)
        {
            std::string fn = std::filesystem::path(bgm).filename().string();
            ImGui::PushID(bgm.c_str());
            if (ui::v2::Button("\xe2\x96\xb6")) audioSystem->PlayBGM(bgm);
            ImGui::SameLine(); ImGui::Text("%s", fn.c_str());
            ImGui::PopID();
        }
        if (!bgmList.empty() && ui::v2::Button("BGM \xe5\x81\x9c\xe6\xad\xa2"))
            audioSystem->StopBGM();

        const auto& sfxList = audioSystem->GetSFXList();
        for (const auto& sfx : sfxList)
        {
            std::string fn = std::filesystem::path(sfx).filename().string();
            ImGui::PushID(sfx.c_str());
            if (ui::v2::Button("\xe2\x96\xb6")) audioSystem->PlaySFX(sfx);
            ImGui::SameLine(); ImGui::Text("%s", fn.c_str());
            ImGui::PopID();
        }
        if (!sfxList.empty() && ui::v2::Button("SE \xe5\x85\xa8\xe5\x81\x9c\xe6\xad\xa2"))
            audioSystem->StopAllSFX();
    }

    // --- Settings ---
    if (IconHeader(nullptr, 0, "設定"))
    {
        if (pg::Begin("EngineMisc"))
        {
            pg::Checkbox("VSync", &useVsync);

            // 新しい見た目（UI v2 / A+。v3.8.0 から既定 ON）。OFF にすると旧い見た目（1 版だけ残す）。次回の起動から反映される。
            {
                bool v2on = prefs::GetBool("ui.v2", true);
                if (pg::Checkbox("新しい見た目", &v2on, "OFF にすると旧い見た目（1 版だけ残す）。次回の起動から反映される。"))
                    prefs::SetBool("ui.v2", v2on);
                if (v2on)
                {
                    bool dense = prefs::GetBool("ui.v2.dense", false);
                    if (pg::Checkbox("詰めた表示", &dense, "新しい見た目の行と部品を低くして、一度に多く表示する。次回の起動から反映される。"))
                        prefs::SetBool("ui.v2.dense", dense);
                }
            }

            // 起動音（エディタ起動画面の効果音）。プロジェクトに依らない設定なので editor_state.json に保存する。
            // 読むのは表示中の一度だけ（ディスクを毎フレーム叩かない）。
            {
                static bool s_startupSound = false, s_startupSoundLoaded = false;
                if (!s_startupSoundLoaded) { s_startupSound = SplashScreen::GetStartupSoundSetting(); s_startupSoundLoaded = true; }
                if (pg::Checkbox("起動音", &s_startupSound,
                        "エディタの起動画面で鳴る効果音。次回の起動から反映される。"
                        "音量はシステムの音量に従う（--no-splash-sound でも切れる）"))
                    SplashScreen::SetStartupSoundSetting(s_startupSound);
            }

            // Play 中の変更（E1）: Stop したときの扱い。既定は毎回聞く
            {
                int pol = playkeep::PolicyToInt(playkeep::PolicyFromInt(prefs::GetInt("play.keepPolicy", 0)));
                const char* pols[] = { playkeep::PolicyLabel(playkeep::Policy::Ask), playkeep::PolicyLabel(playkeep::Policy::Keep),
                                       playkeep::PolicyLabel(playkeep::Policy::Discard) };
                if (pg::Combo("Play 中の変更", &pol, pols, IM_ARRAYSIZE(pols),
                        "Inspector やギズモで Play 中に変えた値を、Stop したときにどうするか。"
                        "毎回聞く / 常に残す / 常に捨てる。残した値は 1 回の Undo で戻せる"))
                    prefs::SetInt("play.keepPolicy", pol);
            }

            bool debugDraw = physicsDebugRenderer->IsEnabled();
            if (pg::Checkbox("当たり判定を表示", &debugDraw,
                    "コライダーとトリガーの形をワイヤーで重ねる。"
                    "★描かれる形は実際の判定と同じ規約で作っているので、"
                    "線からはみ出したら当たらない/線の中なら当たる、で読んでよい"))
            {
                physicsDebugRenderer->SetEnabled(debugDraw);
                physicsDebugDraw = debugDraw;
            }
            if (debugDraw)
            {
                // ★全部出すと壁と床の線で画面が埋まって読めない。まず範囲で絞る。
                auto& flt = physicsDebugRenderer->Filter();
                int scope = static_cast<int>(flt.scope);
                const char* scopes[] = { "すべて", "選択中のみ（子も）", "カメラの近くだけ" };
                if (pg::Combo("表示範囲", &scope, scopes, IM_ARRAYSIZE(scopes),
                        "『選択中のみ』が一番使いやすい。調べたいオブジェクトを Hierarchy で"
                        "選ぶと、それと子だけが出る"))
                    flt.scope = static_cast<dx12e::DebugDrawFilter::Scope>(scope);
                if (flt.scope == dx12e::DebugDrawFilter::Scope::NearCamera)
                    pg::Float("距離 (m)", &flt.maxDistance, 0.5f, 1.0f, 500.0f, "%.0f");
            }
            pg::End();
        }
        // 色の意味。デバッグ表示は「何色が何か」が分からないと読めない。
        if (physicsDebugRenderer->IsEnabled())
        {
            ImGui::Indent();
            // ★凡例そのものをチェックボックスにする。色を見て「これ邪魔」と思ったら
            //   その場で消せる＝設定を探しに行かなくていい。
            auto& flt = physicsDebugRenderer->Filter();
            auto swatch = [](ImVec4 c, const char* label, bool* on, const char* tip)
            {
                // ★ImGui の ID はラベル文字列から作られる。色見本とチェックボックスに
                //   同じ label を渡すと【同じ ID になって衝突し、クリックが色見本側に
                //   取られてチェックボックスが反応しなくなる】。
                //   PushID で行ごとに名前空間を切り、色見本は無名(##)にして分ける。
                ImGui::PushID(label);
                ImGui::ColorButton("##swatch", c,
                                   ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                                   ui::Px(12.0f, 12.0f));
                ImGui::SameLine();
                ui::Checkbox(label, on);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
                ImGui::PopID();
            };
            swatch(ui::tok::V(ui::tok::K::SwatchDynamic),"動く (Dynamic)", &flt.showDynamic, "物理で動くコライダー");
            swatch(ui::tok::V(ui::tok::K::SwatchStatic),"動かない (Static)", &flt.showStatic, "床や壁。★数が多くて線が埋まる原因はたいていこれ。まず切ってみるとよい");
            swatch(ui::tok::V(ui::tok::K::SwatchKinematic),"Kinematic", &flt.showKinematic, "スクリプトが位置を決めるコライダー");
            swatch(ui::tok::V(ui::tok::K::SwatchCharacter),"CharacterController", &flt.showCharacter, "接地中は緑、空中はオレンジ");
            swatch(ui::tok::V(ui::tok::K::SwatchTrigger),"トリガー", &flt.showTriggers, "入っている間は白く光る");
            swatch(ui::tok::V(ui::tok::K::SwatchOrphan),"★当たらない", &flt.showOrphans,
                   "コライダーはあるが RigidBody が無い＝物理に登録されていない。\n"
                   "「コライダーを付けたのにすり抜ける」の一番多い原因");
            ImGui::Unindent();
        }
    }

    // --- Build ---
    if (IconHeader(ctx.icons, ctx.icons ? ctx.icons->build : 0,
                   "\xe3\x83\x93\xe3\x83\xab\xe3\x83\x89"))  // Build
    {
        // ビルドは専用の「ビルド設定」パネルで構成・開始シーン・出力先を決めてから実行する。
        if (ui::v2::Button("ビルド設定を開く"))
            ctx.showBuildSettings = true;
    }

    ImGui::End();
}

} // namespace dx12e

