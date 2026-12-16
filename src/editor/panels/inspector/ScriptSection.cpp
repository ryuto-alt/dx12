// インスペクターの Lua スクリプトの節（W2-A8a。InspectorPanel.cpp の無名名前空間にあった LuaScript の描画と、プロパティの Undo の道具を移した）。
// 本体は移す前のまま。ScriptPropertyUndo.* の呼び出しもここ。
#include "editor/panels/inspector/InspectorCommon.h"
#include "editor/UiWidgets.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "editor/UiTokens.h"
#include "editor/panels/WatchPanel.h"   // D5-3: ウォッチに追加
#include "editor/ScriptEditorOpen.h"   // エラーの file:line から外部エディタを開く（E-10）
#include "scripting/ScriptErrorInfo.h"
#include "core/PathResolver.h"

namespace
{

using dx12e::inspcommon::IconHeader;
using dx12e::inspcommon::g_ui;

// assets 配下の .lua（= スクリプトコンポーネント候補）を列挙する。
// game.lua は除外。戻り値は assets 相対パス（スラッシュ区切り、例 "components/Spike.lua"）。
// メニュー/ポップアップが開いている間だけ呼ばれる想定（開いてる時しか走らないので軽い）。
std::vector<std::string> ScanScriptComponents(const std::string& assetsDir)
{
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    std::error_code ec;
    fs::path base(assetsDir);
    if (base.empty() || !fs::exists(base, ec)) return out;
    for (auto it = fs::recursive_directory_iterator(base, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (ec) break;
        const auto& p = it->path();
        if (!fs::is_regular_file(p, ec)) continue;
        if (p.extension() != ".lua") continue;
        if (p.filename() == "game.lua") continue;
        std::string rel = fs::relative(p, base, ec).generic_string();
        if (!rel.empty()) out.push_back(rel);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// スクリプト選択 UI。assets の .lua を列挙し、クリックで pendingScriptAttachments に積む
// （フレーム境界で Undo 付きアタッチ）。選んだら true。
bool ScriptPicker(dx12e::EditorContext& ctx, entt::entity e, const std::string& assetsDir)
{
    bool picked = false;
    auto scripts = ScanScriptComponents(assetsDir);
    if (scripts.empty())
    {
        ImGui::TextDisabled("assets/components に .lua がありません");
        ImGui::TextDisabled("（AssetBrowser の「新規スクリプト」で作成）");
        return false;
    }
    for (const auto& rel : scripts)
    {
        if (ImGui::Selectable(rel.c_str()))
        {
            ctx.pendingScriptAttachments.push_back({ e, rel });
            picked = true;
        }
    }
    return picked;
}

// スキーマに合わせて ls.props を並べ替え/補完する（既存値は名前で引き継ぎ、
// 宣言から消えたプロパティは捨てる）。これで Inspector は常にスキーマ通りに描ける。
void SyncScriptProps(dx12e::LuaScript& ls, const std::vector<dx12e::ScriptPropDef>& schema)
{
    std::vector<dx12e::ScriptProp> next;
    next.reserve(schema.size());
    for (const auto& d : schema)
    {
        dx12e::ScriptProp p;
        p.name = d.name;
        p.type = d.type;
        const dx12e::ScriptProp* old = nullptr;
        for (auto& ex : ls.props)
            if (ex.name == d.name && ex.type == d.type) { old = &ex; break; }
        if (old) { p.num = old->num; p.b = old->b; p.str = old->str; p.vec = old->vec; p.guid = old->guid; }
        else     { p.num = d.def.num; p.b = d.def.b; p.str = d.def.str; p.vec = d.def.vec; }
        next.push_back(std::move(p));
    }
    ls.props = std::move(next);
}

// Lua プロパティのドラッグ中の状態（アクティブになった時点の値を覚えて、離したときに 1 件で積む）
struct LuaPropDrag
{
    bool           active = false;
    entt::entity   entity = entt::null;
    std::string    name;
    dx12e::ScriptProp before;
};

LuaPropDrag s_luaDrag;   // 同時に掴めるのは 1 つだけ

void PushLuaPropUndo(entt::registry& reg, dx12e::EditorContext& ctx, entt::entity e, const std::string& name,
                     const dx12e::ScriptProp& before, const dx12e::ScriptProp& after)
{
    dx12e::ScriptPropertyChange c;
    if (dx12e::MakeScriptPropertyChange(reg, e, name, before, after, c))
        ctx.undoSystem.PushCommand(std::make_unique<dx12e::ScriptPropertyUndo>(&reg, std::move(c)));
}

// 掴んでいる途中の編集を、旧エンティティの現在値で 1 件に確定して s_luaDrag を空にする。
// 旧エンティティが無効 / LuaScript が無い / 同名のプロパティが無い場合は、何も積まずに捨てる。
void CommitLuaPropDrag(entt::registry& reg, dx12e::EditorContext& ctx)
{
    const LuaPropDrag d = s_luaDrag;
    s_luaDrag = LuaPropDrag{};
    if (!d.active || !reg.valid(d.entity)) return;
    const auto* ls = reg.try_get<dx12e::LuaScript>(d.entity);
    if (!ls) return;
    for (const auto& p : ls->props)
        if (p.name == d.name) { PushLuaPropUndo(reg, ctx, d.entity, d.name, d.before, p); return; }
}

// 掴んだまま選択が変わった/外れた/削除された場合に、旧エンティティの現在値で確定する。
// （次のフレームで Inspector がそのエンティティの節を描かないと、確定が永久に来ないため）
// drawn は「固定を反映した後」の、これから節を描くエンティティ。
// 同じエンティティでも、LuaScript やそのプロパティが消えていたら（ホットリロード / MCP）捨てる。
void FlushLuaPropDragIfStale(entt::registry& reg, dx12e::EditorContext& ctx, entt::entity drawn)
{
    if (!s_luaDrag.active) return;
    if (s_luaDrag.entity != drawn) { CommitLuaPropDrag(reg, ctx); return; }
    const auto* ls = reg.valid(drawn) ? reg.try_get<dx12e::LuaScript>(drawn) : nullptr;
    bool found = false;
    if (ls) for (const auto& p : ls->props) if (p.name == s_luaDrag.name) { found = true; break; }
    if (!found) s_luaDrag = LuaPropDrag{};
}

void DrawLuaScriptSection(entt::registry& reg,
                          entt::entity e,
                          dx12e::EditorContext& ctx,
                          dx12e::ScriptEngine* scriptEngine,
                          const std::string& assetsDir)
{
    const bool hasLua = reg.all_of<dx12e::LuaScript>(e);

    bool open = IconHeader(nullptr, 0, "Lua Script",
        ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);

    // ヘッダ右の状態表示: 付いてたら緑、無ければグレー（テキスト幅から右寄せ位置を計算）
    {
        const char* status = hasLua ? "ATTACHED" : "(none)";
        ImGui::SameLine(ImGui::GetWindowWidth()
                        - ImGui::CalcTextSize(status).x
                        - ImGui::GetStyle().WindowPadding.x - dx12e::theme::Px(24.0f));
        if (hasLua)
            ImGui::TextColored(dx12e::theme::Good, "%s", status);
        else
            ImGui::TextDisabled("%s", status);
    }

    if (!open) return;

    if (!hasLua)
    {
        if (dx12e::ui::v2::Button(ICON_PLUS " スクリプトを付ける", ImVec2(-1, 0)))
            ImGui::OpenPopup("PickScriptPopup");
        ImGui::TextDisabled("または AssetBrowser から .lua をドラッグ");
        if (ImGui::BeginPopup("PickScriptPopup"))
        {
            ImGui::TextDisabled("付けるスクリプトを選ぶ:");
            ImGui::Separator();
            if (ScriptPicker(ctx, e, assetsDir)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        return;
    }

    auto& ls = reg.get<dx12e::LuaScript>(e);

    // Script path (read-only)
    char pathBuf[256];
    std::memset(pathBuf, 0, sizeof(pathBuf));
    strncpy_s(pathBuf, sizeof(pathBuf), ls.scriptPath.c_str(), _TRUNCATE);
    if (dx12e::pg::Begin("LuaScriptHead"))
    {
        dx12e::pg::InputText("Script", pathBuf, sizeof(pathBuf), ImGuiInputTextFlags_ReadOnly);
        dx12e::pg::Label("有効 Enabled");
        // ★戻り値を捨てていたので Undo にも積まれず未保存フラグも立たなかった。
        //   ls.enabled はシリアライズされるのに、切り替えてもタイトルに `*` が出ず、
        //   閉じる/別シーンを開くと確認も無しに元へ戻っていた。
        {
            const bool before = ls.enabled;
            if (dx12e::ui::Checkbox("##lsEnabled", &ls.enabled))
            {
                dx12e::LuaScript snapshot = ls;
                snapshot.enabled = before;
                ctx.undoSystem.PushCommand(std::make_unique<dx12e::ComponentEditCommand<dx12e::LuaScript>>(
                    &reg, e, snapshot, ls, "Script Enabled"));
            }
        }
        ImGui::SameLine();
        ImGui::TextColored(
            dx12e::ui::tok::V(ls.started ? dx12e::ui::tok::K::ScriptRunning : dx12e::ui::tok::K::ScriptIdle),
            ls.started ? "RUNNING" : "IDLE");
        dx12e::pg::End();
    }

    if (dx12e::ui::v2::Button("Reload##LuaScript"))
    {
        if (scriptEngine) scriptEngine->ReloadScript(e);
    }
    ImGui::SameLine();
    if (dx12e::ui::v2::Button("Open in Editor##LuaScript"))
    {
        namespace fs = std::filesystem;
        fs::path abs = fs::path(assetsDir) / ls.scriptPath;
        dx12e::guard::ShellExecuteGuarded(nullptr, "open", abs.string().c_str(),
                      nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    if (dx12e::ui::v2::Button("\xe5\xa4\x89\xe6\x9b\xb4##LuaScript"))  // 変更（別スクリプトへ差し替え）
        ImGui::OpenPopup("ChangeScriptPopup");
    if (ImGui::BeginPopup("ChangeScriptPopup"))
    {
        ImGui::TextDisabled("\xe5\x88\xa5\xe3\x81\xae\xe3\x82\xb9\xe3\x82\xaf\xe3\x83\xaa\xe3\x83\x97\xe3\x83\x88\xe3\x81\xb8\xe5\xa4\x89\xe6\x9b\xb4:");  // 別のスクリプトへ変更:
        ImGui::Separator();
        if (ScriptPicker(ctx, e, assetsDir)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (dx12e::ui::v2::Button("Detach##LuaScript"))
    {
        // ★Undo を積んでいなかった。押すと LuaScript が公開プロパティごと消え、
        //   Ctrl+Z で戻らない（しかも代わりに 1 つ前の別操作が巻き戻る）。
        //   DetachScriptCommand は前から定義済みなのにどこからも使われていなかった。
        ctx.undoSystem.PushCommand(std::make_unique<dx12e::DetachScriptCommand>(
            &reg, e, ls.scriptPath, ls.enabled, ls.props));
        if (scriptEngine) scriptEngine->DetachScriptFromEntity(e);
        return;
    }

    if (ls.loadError)
    {
        // errorMessage は sol2 の traceback 込み。ログを見に行かせず、ここで本文を出す。
        // 長いので折り返し + コピーボタン（そのまま AI に貼れるように）。
        ImGui::TextColored(dx12e::ui::tok::V(dx12e::ui::tok::K::TextBadD), "Lua エラー");
        if (!ls.errorMessage.empty())
        {
            // E-10: エラーの位置（file:line）をボタンにして、押すと外部エディタでその行を開く
            //（VS Code があれば code -g、無ければ既定のアプリ。エンジン設定 > スクリプトエディタで変更）
            const dx12e::scripterr::Info errInfo = dx12e::scripterr::Parse(ls.errorMessage);
            if (!errInfo.file.empty())
            {
                const std::string loc = dx12e::scripterr::Location(errInfo);
                if (ImGui::SmallButton((loc + "##LuaErrLoc").c_str()))
                {
                    const auto res = dx12e::scripteditor::OpenAt(errInfo.file, errInfo.line, assetsDir, dx12e::PathResolver::BaseDir());
                    if (!res.launched && !res.reason.empty())
                        ctx.Notify(dx12e::ui::ToastKind::Warn, res.reason, 4.0f);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("クリックで外部エディタのこの行を開く");
            }
            ImGui::PushStyleColor(ImGuiCol_Text, dx12e::ui::tok::V(dx12e::ui::tok::K::TextBadE));
            ImGui::TextWrapped("%s", ls.errorMessage.c_str());
            ImGui::PopStyleColor();
            if (ImGui::SmallButton("エラーをコピー##LuaScript"))
                ImGui::SetClipboardText(ls.errorMessage.c_str());
            ImGui::SameLine();
        }
        ImGui::TextDisabled(".lua を保存し直すと自動で読み直します");
    }

    else if (scriptEngine && !scriptEngine->GetReloadError(ls.scriptPath).empty())
    {
        // 状態を保つホットリロードの失敗: 旧版が動き続けている。直して保存し直すと反映される。
        const std::string& rmsg = scriptEngine->GetReloadError(ls.scriptPath);
        ImGui::TextColored(dx12e::ui::tok::V(dx12e::ui::tok::K::TextBadD), "リロードでエラー（下の文を確認）");
        const dx12e::scripterr::Info errInfo = dx12e::scripterr::Parse(rmsg);
        if (!errInfo.file.empty())
        {
            const std::string loc = dx12e::scripterr::Location(errInfo);
            if (ImGui::SmallButton((loc + "##LuaReloadErrLoc").c_str()))
            {
                const auto res = dx12e::scripteditor::OpenAt(errInfo.file, errInfo.line, assetsDir, dx12e::PathResolver::BaseDir());
                if (!res.launched && !res.reason.empty())
                    ctx.Notify(dx12e::ui::ToastKind::Warn, res.reason, 4.0f);
            }
        }
        ImGui::PushStyleColor(ImGuiCol_Text, dx12e::ui::tok::V(dx12e::ui::tok::K::TextBadE));
        ImGui::TextWrapped("%s", rmsg.c_str());
        ImGui::PopStyleColor();
        if (ImGui::SmallButton("エラーをコピー##LuaReload"))
            ImGui::SetClipboardText(rmsg.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("直して保存し直すと反映されます");
    }

    // --- 公開プロパティ（.lua の properties 宣言からスキーマ駆動で自動生成）---
    // ここを編集すると各エンティティ個別の値としてシーンに保存され、Play 時に
    // self.<name> としてスクリプトへ注入される（巨大コントローラ不要の部品化）。
    if (scriptEngine)
    {
        const auto& schema = scriptEngine->GetPropertySchema(ls.scriptPath);
        if (!schema.empty())
        {
            SyncScriptProps(ls, schema);
            ImGui::SeparatorText("プロパティ");
            // ★Lua の公開プロパティはシーン JSON に保存されるのに、この経路は
            //   Undo も MarkEdited も呼んでいなかった。UndoSystem.h の MarkEdited は
            //   「Undo を積まない変更経路（Lua プロパティ等）から呼ぶ」契約なのに
            //   その呼び出しが無く、**編集しても未保存フラグが立たない**＝
            //   確認ダイアログ無しで閉じると消える。まず契約に合わせる。
            bool propsEdited = false;
            if (dx12e::pg::Begin("LuaProps"))
            {
                for (size_t i = 0; i < schema.size(); ++i)
                {
                    const auto& d = schema[i];
                    auto& p = ls.props[i];
                    const dx12e::ScriptProp pre = p;   // このフレームの編集前（Undo の「変更前」）
                    bool act = false;                  // このウィジェットを掴んでいる間 true（pg の active 出力）
                    const char* lbl = d.label.empty() ? d.name.c_str() : d.label.c_str();
                    ImGui::PushID(static_cast<int>(i));
                    // D5-3: 数値 / bool の行は右クリックで「ウォッチに追加」（Play 中の self.<name> を追う）
                    dx12e::WatchInstallInspectorHook(reg, ctx);
                    if (d.type == dx12e::ScriptPropType::Float || d.type == dx12e::ScriptPropType::Int || d.type == dx12e::ScriptPropType::Bool)
                        dx12e::pg::Watch().path = "self." + d.name;
                    switch (d.type)
                    {
                    case dx12e::ScriptPropType::Float:
                    {
                        float v = static_cast<float>(p.num);
                        bool ch = d.hasRange ? dx12e::pg::SliderFloat(lbl, &v, d.minVal, d.maxVal, "%.3f", &act)
                                             : dx12e::pg::Float(lbl, &v, 0.01f, 0.0f, 0.0f, "%.3f", &act);
                        if (ch) { p.num = v; propsEdited = true; }
                        break;
                    }
                    case dx12e::ScriptPropType::Int:
                    {
                        int v = static_cast<int>(p.num);
                        bool ch = d.hasRange ? dx12e::pg::SliderInt(lbl, &v, static_cast<int>(d.minVal), static_cast<int>(d.maxVal), &act)
                                             : dx12e::pg::Int(lbl, &v, 1.0f, 0, 0, &act);
                        if (ch) { p.num = v; propsEdited = true; }
                        break;
                    }
                    case dx12e::ScriptPropType::Bool:
                        if (dx12e::pg::Checkbox(lbl, &p.b)) propsEdited = true;
                        break;
                    case dx12e::ScriptPropType::String:
                    {
                        char buf[256];
                        std::memset(buf, 0, sizeof(buf));
                        strncpy_s(buf, sizeof(buf), p.str.c_str(), _TRUNCATE);
                        if (dx12e::pg::InputText(lbl, buf, sizeof(buf), 0, &act))
                        { p.str = buf; propsEdited = true; }
                        break;
                    }
                    case dx12e::ScriptPropType::Vec3:
                        if (dx12e::pg::Float3(lbl, &p.vec.x, 0.01f, 0.0f, 0.0f, "%.3f", &act)) propsEdited = true;
                        break;
                    case dx12e::ScriptPropType::Color:
                        // Color3 は active を返さない。変化したフレーム、または掴み続けている間は「操作中」とみなす。
                        if (dx12e::pg::Color3(lbl, &p.vec.x)) { propsEdited = true; act = ImGui::IsAnyItemActive(); }
                        else act = ImGui::IsAnyItemActive() && s_luaDrag.active && s_luaDrag.entity == e && s_luaDrag.name == d.name;
                        break;
                    case dx12e::ScriptPropType::Entity:
                    {
                        // シーン内のエンティティから選ぶコンボ。
                        // ★参照の正は guid。名前だけ書き換えると古い guid が勝って
                        //   コンボの操作が黙って無視されるので、必ず両方を同時に書く。
                        const auto setEntRef = [&reg](entt::entity picked, dx12e::ScriptProp& pp) {
                            if (picked == entt::null) { pp.str.clear(); pp.guid = 0; return; }
                            const auto* n = reg.try_get<dx12e::NameTag>(picked);
                            pp.str = n ? n->name : std::string{};
                            const auto* g = reg.try_get<dx12e::EntityGuid>(picked);
                            pp.guid = g ? g->value : 0;   // 保存前なら 0（次の保存で付く）
                        };
                        const char* cur = p.str.empty() ? "(なし)" : p.str.c_str();
                        dx12e::pg::Label(lbl);
                        if (dx12e::ui::BeginCombo("##ent", cur))
                        {
                            if (ImGui::Selectable("(なし)", p.str.empty()))
                            { setEntRef(entt::null, p); propsEdited = true; }
                            auto nameView = reg.view<dx12e::NameTag>();
                            for (auto ne : nameView)
                            {
                                const auto& nm = nameView.get<dx12e::NameTag>(ne).name;
                                if (nm.empty()) continue;
                                if (ImGui::Selectable(nm.c_str(), nm == p.str))
                                { setEntRef(ne, p); propsEdited = true; }
                            }
                            ImGui::EndCombo();
                        }
                        break;
                    }
                    }
                    dx12e::pg::Watch().path.clear();   // D5-3
                    // ── Undo（W05-14）──
                    // ドラッグは「アクティブになった時点の値」→「離した時点の値」で 1 件。毎フレームは積まない。
                    // Entity のコンボはウィジェットが 1 つではないので、選んだ瞬間に 1 件積む。
                    {
                        const bool isEntity = d.type == dx12e::ScriptPropType::Entity;
                        const bool mine = s_luaDrag.active && s_luaDrag.entity == e && s_luaDrag.name == d.name;
                        if (isEntity || d.type == dx12e::ScriptPropType::Bool)
                        {
                            // 1 クリックで確定する種別: その場で 1 件
                            if (!(pre.str == p.str && pre.guid == p.guid && pre.b == p.b))
                                PushLuaPropUndo(reg, ctx, e, d.name, pre, p);
                        }
                        else if (act && !mine)
                        {
                            if (s_luaDrag.active) CommitLuaPropDrag(reg, ctx);       // 別の欄へ直接移った: 先に編集中の分を確定
                            s_luaDrag = LuaPropDrag{true, e, d.name, pre};          // 掴んだ時点の値を覚える
                        }
                        else if (mine && !act)
                        {
                            PushLuaPropUndo(reg, ctx, e, d.name, s_luaDrag.before, p);   // 離した時点で 1 件
                            s_luaDrag = LuaPropDrag{};
                        }
                        else if (!mine && !act)
                            PushLuaPropUndo(reg, ctx, e, d.name, pre, p);           // 掴まずに 1 フレームで変わった（キー操作など）
                    }
                    ImGui::PopID();
                }
                dx12e::pg::End();
            }
            if (ImGui::SmallButton("既定値に戻す"))
            {
                const std::vector<dx12e::ScriptProp> propsBefore = ls.props;
                for (size_t i = 0; i < schema.size(); ++i)
                {
                    auto& p = ls.props[i]; const auto& d = schema[i];
                    p.num = d.def.num; p.b = d.def.b; p.str = d.def.str; p.vec = d.def.vec;
                    p.guid = 0;   // Entity 参照は guid が優先されるので、必ず消す（既定値に guid は無い）
                }
                propsEdited = true;   // 1 クリックで全プロパティが変わる。ここが一番失いやすい
                // 全プロパティを 1 件の複合コマンドにする（Ctrl+Z 1 回で全部戻る）
                if (auto cmd = dx12e::MakeScriptPropertiesResetCommand(reg, e, propsBefore))
                    ctx.undoSystem.PushCommand(std::move(cmd));
            }
            if (propsEdited) ctx.undoSystem.MarkEdited();
        }
        else
        {
            ImGui::TextDisabled("properties = {...} を書くとここに編集欄が出ます");
        }
    }
}

} // anonymous namespace

namespace dx12e
{

namespace inspcommon
{
void FlushLuaPropDragIfStale(entt::registry& reg, EditorContext& ctx, entt::entity drawn)
{
    ::FlushLuaPropDragIfStale(reg, ctx, drawn);
}
bool ScriptPicker(EditorContext& ctx, entt::entity e, const std::string& assetsDir)
{
    return ::ScriptPicker(ctx, e, assetsDir);
}
} // namespace inspcommon

bool InspLuaScriptApplies(const entt::registry&, const EditorContext& ctx)
{
    // 複数選択のときは出さない: スクリプトの中身は全員へは伝わらない
    return ctx.selectedEntities.size() <= 1;
}

void InspectorPanel::SecLuaScript(entt::registry& reg, EditorContext& ctx, Scene*)
{
    DrawLuaScriptSection(reg, ctx.selectedEntity, ctx, m_scriptEngine, m_assetsDir);
}
INSPECTOR_LEGACY_DRAW(LuaScript)

} // namespace dx12e
