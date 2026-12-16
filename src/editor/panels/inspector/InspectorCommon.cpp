// インスペクターの節で共有する部品の本体（W2-A8a。InspectorPanel.cpp の無名名前空間にあったものを移した）。
#include "editor/panels/inspector/InspectorCommon.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/MeshRenderer.h"
#include "editor/UiWidgetsGg.h"
#include "editor/UiTokens.h"

namespace dx12e
{

bool InspAlways(const entt::registry&, const EditorContext&) { return true; }

namespace inspcommon
{


// 「この項目は今の設定では効かない」を出す注記行（pg テーブルの中で使う）。
//
// ★ImGui::TextColored の 1 行では**パネル幅で右端が切れて読めない**（実際に切れていた）。
//   値セル側（col 1）は幅が広く、そこで折り返せば全文が出る。ラベル列は空にする。
// ★色はこの用途で既に使っていた橙（1.0, 0.65, 0.2）に統一。
static void WarnTextV(const char* fmt, va_list args)
{
    ImGui::PushStyleColor(ImGuiCol_Text, dx12e::theme::Warn);
    ImGui::PushTextWrapPos(0.0f);   // 現在の作業矩形の右端で折り返す
    ImGui::TextV(fmt, args);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// pg テーブルの中で使う（値セル側は幅が広いので col 1 に置く）。
void WarnRow(const char* fmt, ...)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(1);
    va_list args; va_start(args, fmt); WarnTextV(fmt, args); va_end(args);
}

// pg::End() の後（テーブル外）で使う。
void WarnText(const char* fmt, ...)
{
    va_list args; va_start(args, fmt); WarnTextV(fmt, args); va_end(args);
}


// ===== カスタムシェーダーの「名前付きパラメーター」を描く =====
//
// HLSL の cbuffer b0 の自由枠(オフセット 128..159 = float 8 個)に書かれた変数を、
// DXIL リフレクションで拾った【本人が付けた名前】のまま並べる（resource/ShaderParams.h）。
//
//     float  _Glow;        // @range(0,4)   → 0..4 のスライダー「_Glow」
//     float3 _TintColor;   // @color        → カラーピッカー「_TintColor」（名前でも自動判定）
//
// 値の置き場は従来と同じ MeshRenderer の 8 float（CustomParamBase() が先頭）なので、
// ルート定数もシーン JSON も変わらない。リフレクションが取れないとき（未コンパイル /
// 配布ビルドで .cso しか無い等）は false を返し、呼び出し側が従来の固定 2 行へ落ちる。
// outChanged / outActive は Undo 用（呼び出し側が EndEdit に渡す）。
// MeshRenderer 側はスナップショット比較で拾うので渡さなくてよいが、CameraComponent 側は
// changed フラグでしか Undo を積まないので、渡さないと「編集したのに戻せない」になる。
bool DrawNamedShaderParams(const std::string& shaderRel, float* base,
                           dx12e::shaderparams::Space space,
                           bool* outChanged, bool* outActive)
{
    // この無名 namespace は dx12e の外なので、エンジン側の名前は明示的に引く。
    namespace sp = dx12e::shaderparams;
    namespace pg = dx12e::pg;

    // ★space で絞る。メッシュ用と画面用でオフセットの意味も書き込み先も違うので、
    //   混ぜて描くと別の枠へ書き込んでしまう。
    const std::vector<sp::Param> params =
        sp::GetIn(dx12e::shaderdiag::NormalizeKey(shaderRel), space);
    if (params.empty()) return false;

    for (const sp::Param& p : params)
    {
        float* v = base + p.Index();
        const char* label = p.name.c_str();
        // どの宣言から生えた行なのかが一目で分かるようにしておく（HLSL を見に行かなくて済む）。
        char tip[192];
        std::snprintf(tip, sizeof(tip), "HLSL: %s %s;  (cbuffer b0 の +%u バイト)",
                      p.typeName.empty() ? "?" : p.typeName.c_str(), label, p.offset);

        const float mn = p.hasRange ? p.minV : 0.0f;
        const float mx = p.hasRange ? p.maxV : 0.0f;   // mn==mx==0 で DragFloat は無制限になる
        bool ch = false;
        switch (p.kind)
        {
        case sp::Kind::Float:
            if (p.hasRange) ch = pg::SliderFloat(label, v, p.minV, p.maxV, "%.3f", outActive, tip);
            else            ch = pg::Float(label, v, 0.005f, 0.0f, 0.0f, "%.3f", outActive, tip);
            break;
        case sp::Kind::Float2: ch = pg::Float2(label, v, 0.01f, mn, mx, "%.3f", outActive, tip); break;
        case sp::Kind::Float3: ch = pg::Float3(label, v, 0.01f, mn, mx, "%.3f", outActive, tip); break;
        case sp::Kind::Float4: ch = pg::Float4(label, v, 0.01f, mn, mx, "%.3f", outActive, tip); break;
        case sp::Kind::Color3: ch = pg::Color3(label, v); break;
        case sp::Kind::Color4: ch = pg::Color4(label, v); break;
        default:
            // int / bool / 行列 / 配列。値の実体が float なので編集させない（黙って壊すより出す）。
            pg::Text(label, "%s は編集非対応（float / float2 / float3 / float4 のみ）",
                     p.typeName.empty() ? "この型" : p.typeName.c_str());
            break;
        }
        if (ch && outChanged) *outChanged = true;
    }
    return true;
}

// シェーダー選択コンボの中身。契約（メッシュ用 / スプライト用 / 画面用）でふるいに
// かけてから、グループ見出しでまとめて並べる。
//
// ★契約が違うシェーダーは【割り当てても必ず PSO 生成に失敗する】。頂点レイアウトと
//   ルートシグネチャが別物だから。だから「選べたのに赤い枠が出る」のではなく
//   そもそも候補に出さない。判定できないもの（Unknown = まだコンパイルしていない /
//   配布ビルドで .cso しか無い）は従来どおり出す＝黙って消えることはない。
//
// グループ名は `// @group イベント` があればそれ、無ければフォルダ名、
// それも無ければ「その他」。用途で分けたいのは書いた人にしか分からないので申告制、
// ただし何も書かなくてもフォルダで勝手に分かれる。
// 戻り値: current が書き換わったら true。
bool DrawShaderPicker(const std::vector<std::string>& options,
                      dx12e::shaderparams::Contract want, std::string& current)
{
    namespace sp = dx12e::shaderparams;

    // グループ名 → そのグループのパス一覧。std::map で見出しが名前順に安定する。
    std::map<std::string, std::vector<const std::string*>> groups;
    int hidden = 0;
    for (const std::string& opt : options)
    {
        const std::string key = dx12e::shaderdiag::NormalizeKey(opt);
        const sp::Contract c  = sp::GetContract(key);
        // 判定できたうえで違う契約のものだけ隠す。
        if (c != sp::Contract::Unknown && c != want) { ++hidden; continue; }

        std::string g = sp::GetGroup(key);
        if (g.empty())
        {
            const size_t slash = opt.rfind('/');
            g = (slash == std::string::npos) ? std::string("その他") : opt.substr(0, slash);
        }
        groups[g].push_back(&opt);
    }

    bool changed = false;
    for (const auto& [name, list] : groups)
    {
        // グループが 1 つしか無いなら見出しは邪魔なだけなので出さない。
        if (groups.size() > 1) ImGui::SeparatorText(name.c_str());
        for (const std::string* opt : list)
        {
            if (ImGui::Selectable(opt->c_str(), *opt == current)) { current = *opt; changed = true; }
        }
    }

    if (groups.empty())
        ImGui::TextDisabled("(この用途に使えるシェーダーがありません)");
    if (hidden > 0)
    {
        ImGui::Separator();
        ImGui::TextDisabled("他の用途のシェーダー %d 本は非表示", hidden);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("頂点レイアウトが違うため、割り当てても必ず失敗します\n"
                              "（%s のシェーダーだけを出しています）", sp::ContractLabel(want));
    }
    return changed;
}

// トリガーの SetShaderParam / AnimShaderParam 用の「パラメーター名」コンボ。
// ★対象のシェーダーが実際に宣言している名前だけを出す。手打ちのタイポで
//   「トリガーは動いているのに何も起きない」が起きないようにするためのもの。
//   候補の出どころは ListShaderParams() で、実行時に名前を解決するのと同じ関数。
// 対象が決まらない（Target 空 = 実行時の Filter 対象）ときは手打ちの入力欄へ落とす。
void DrawShaderParamPicker(const entt::registry& reg, entt::entity target, std::string& name)
{
    namespace pg = dx12e::pg;
    namespace sp = dx12e::shaderparams;

    const std::vector<sp::Param> avail =
        (target == entt::null) ? std::vector<sp::Param>{} : dx12e::ListShaderParams(reg, target);

    if (avail.empty())
    {
        char buf[128] = {};
        strncpy_s(buf, sizeof(buf), name.c_str(), _TRUNCATE);
        if (pg::InputText("パラメーター名 Param", buf, sizeof(buf), 0, nullptr,
                          "対象を選ぶと、そのシェーダーが宣言している名前から選べます"))
            name = buf;
        return;
    }

    pg::Label("パラメーター名 Param",
              "対象のシェーダーが宣言している名前。HLSL に変数を足して保存すれば候補が増えます");
    ImGui::PushID("shaderParamPick");
    if (dx12e::ui::BeginCombo("##v", name.empty() ? "(未選択)" : name.c_str()))
    {
        for (const sp::Param& p : avail)
        {
            // ベクトル型は先頭成分だけ動かすので、それが分かる形で出す。
            std::string label = p.name;
            if (p.ComponentCount() > 1)          label += "  (.x)";
            if (p.space == sp::Space::Screen)     label += "  [画面シェーダー]";
            if (!p.IsAnimatable())                label += "  ※型が非対応";
            if (ImGui::Selectable(label.c_str(), p.name == name)) name = p.name;
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

// ===== カスタムシェーダーの「なぜ効かないか」をその場に出す =====
//
// ★従来はコンパイルエラーも PSO 生成失敗も dx12_engine.log にしか出ず、シェーダーを
//   割り当てた本人には「割り当てたのに何も起きない」としか見えなかった。
//   割り当てた場所（Inspector）に、原因と使えるレジスタ＝書式をそのまま出す。
//
// shaderRel が空なら何も描かない。issue はエンジン側（ShaderManager / PSO 生成）が積む。
void ShaderIssueBox(const std::string& shaderRel, const char* contractId, const char* idSuffix)
{
    namespace sd = dx12e::shaderdiag;

    const std::string issue = shaderRel.empty() ? std::string() : sd::GetIssue(shaderRel);
    const std::string help  = sd::GetHelp(contractId);
    if (issue.empty() && help.empty()) return;

    if (!issue.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::tok::V(ui::tok::K::TextBadC));
        ImGui::TextUnformatted("このシェーダーは効いていません（既定の描画に戻しています）");
        ImGui::PopStyleColor();

        // ★読み取り専用の複数行テキストにする＝マウスでドラッグ選択して Ctrl+C できる。
        //   （TextUnformatted だと目で読むしかなく、行番号やレジスタ名を写経する羽目になる）
        //   バッファは ImGui が書き換えないので const_cast で渡してよい（コンソールの
        //   詳細ペインと同じ流儀）。
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ui::tok::V(ui::tok::K::IssueWellBg));
        const float h = ImGui::GetTextLineHeightWithSpacing() * 12.0f;
        ImGui::InputTextMultiline((std::string("##shaderIssue") + idSuffix).c_str(),
                                  const_cast<char*>(issue.c_str()), issue.size() + 1,
                                  ImVec2(-1.0f, h), ImGuiInputTextFlags_ReadOnly);
        ImGui::PopStyleColor();

        if (ui::v2::Button((std::string("全文をコピー##") + idSuffix).c_str()))
            ImGui::SetClipboardText(issue.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("上の枠内はドラッグで部分選択 → Ctrl+C でもコピーできます");
        if (!help.empty()) ImGui::SameLine();
    }

    if (help.empty()) return;

    const std::string popupId = std::string("シェーダーの書式##") + idSuffix;
    if (ui::v2::Button((std::string("書式を見る##") + idSuffix).c_str()))
        ImGui::OpenPopup(popupId.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("このシェーダーで宣言してよいレジスタと約束事の一覧");

    ImGui::SetNextWindowSize(dx12e::theme::Px(720.0f, 520.0f), ImGuiCond_Appearing);
    if (ui::BeginModal(popupId.c_str(),ImGuiWindowFlags_NoSavedSettings))
    {
        // ここも読み取り専用テキスト＝レジスタ名をそのまま選択コピーして HLSL へ貼れる。
        ImGui::InputTextMultiline("##helpBody", const_cast<char*>(help.c_str()), help.size() + 1,
                                  ImVec2(-1.0f, -ImGui::GetFrameHeightWithSpacing()),
                                  ImGuiInputTextFlags_ReadOnly);
        if (ui::v2::Button("全文をコピー", dx12e::theme::Px(140.0f, 0.0f)))
            ImGui::SetClipboardText(help.c_str());
        ImGui::SameLine();
        if (ui::v2::Button("閉じる", dx12e::theme::Px(120.0f, 0.0f)))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

namespace
{

// コンポーネントの見出し帯（Bg2 の帯 + 開閉 chevron + 種別アイコン + 太字の名前）。実体は ui::SectionHeader。
// アイコンは Lucide グリフ + 種別ごとの控えめな色。旧来の呼び出し（tex に ic->entMesh 等を渡す）は
// そのまま使えるよう、名前 → tex の同一性の順にグリフを引く（tex==0 は「アイコン無し」= 従来どおり）。
struct HeaderIcon { const char* glyph; const ImVec4* tint; };
HeaderIcon HeaderIconFor(const dx12e::EditorUiIcons* ic, dx12e::u64 tex, const char* label)
{
    namespace th = dx12e::theme;
    if (tex == 0) return { nullptr, nullptr };
    // 名前の完全一致（editor/IconTable.h）。"UI" を含むだけの名前を UI アイコンにしない。表に無い名前は下の tex の同一性へ落ちる。
    bool found = false;
    const dx12e::icons::KindVisual kv = dx12e::icons::ForComponent(label, &found);
    if (found) return { kv.glyph, kv.tint };
    if (ic)
    {
        if (tex == ic->entMesh)     return { ICON_T_MESH,     &th::TypeMesh };
        if (tex == ic->entUi)       return { ICON_T_UI,       &th::TypeUi };
        if (tex == ic->entAudio)    return { ICON_T_AUDIO,    &th::TypeAudio };
        if (tex == ic->entCamera)   return { ICON_T_CAMERA,   &th::TypeCamera };
        if (tex == ic->entCollider) return { ICON_T_COLLIDER, &th::TypePhysics };
        if (tex == ic->entPhysics)  return { ICON_T_PHYSICS,  &th::TypePhysics };
        if (tex == ic->entLight)    return { ICON_T_LIGHT,    &th::TypeLight };
        if (tex == ic->build)       return { ICON_HAMMER,     &th::TypeEmpty };
    }
    return { ICON_T_EMPTY, &th::TypeEmpty };
}


} // namespace

InspUiState g_ui;

// 直前の見出しの「表の行が 1 つも出なかった」判定を確定する。
void FinishHeader()
{
    if (g_ui.curHeader.empty()) return;
    const bool none = dx12e::pg::TablesBegun() > 0 && dx12e::pg::RowsShown() == 0;
    if (none) g_ui.noMatch.insert(g_ui.curHeader);
    else      g_ui.noMatch.erase(g_ui.curHeader);
    g_ui.curHeader.clear();
}

bool IconHeader(const dx12e::EditorUiIcons* ic, dx12e::u64 tex, const char* label,
                ImGuiTreeNodeFlags flags)
{
    const HeaderIcon hi = HeaderIconFor(ic, tex, label);
    const bool filtering = g_ui.active && !g_ui.filter.empty();
    if (g_ui.active)
    {
        FinishHeader();
        g_ui.hiddenNow = false;
        dx12e::pg::ResetRowStats();
        if (filtering)
        {
            // コンポーネント名が一致していれば配下の全行を出す。一致せず、かつ行も無いと分かった見出しは隠す。
            const bool nameMatch = dx12e::insp::PropertyMatches(g_ui.filter, label);
            dx12e::pg::SetFilterBypass(nameMatch);
            if (!nameMatch && g_ui.noMatch.count(label) != 0)
            {
                g_ui.hiddenNow = true;
                return false;
            }
            ImGui::SetNextItemOpen(true, ImGuiCond_Always);
        }
        else
        {
            dx12e::pg::SetFilterBypass(false);
            if (g_ui.foldAll != 0)
                ImGui::SetNextItemOpen(g_ui.foldAll > 0, ImGuiCond_Always);
            else if (const int f = dx12e::insp::GetFold(g_ui.fold, label); f >= 0)
                ImGui::SetNextItemOpen(f == 1, ImGuiCond_Once);   // 前回の開閉で始める（ユーザーの操作にはその後従う）
        }
        g_ui.curHeader = label;
    }
    const bool open = dx12e::ui::SectionHeader(label, hi.glyph, hi.tint, flags);
    dx12e::vinput_gui::AnchorLastItem("header", label);   // dx12_imgui_find 用（コンポーネントの見出し）
    if (g_ui.active && !filtering && (ImGui::IsItemToggledOpen() || g_ui.foldAll != 0))
    {
        dx12e::insp::SetFold(g_ui.fold, label, g_ui.foldAll != 0 ? g_ui.foldAll > 0 : open);
        g_ui.foldDirty = true;
    }
    return open;
}


// ── 光の照らす方向を編集する UI（DragFloat3 + プリセット + 正規化） ──
// changed を返し、ドラッグ中は active を立てる（Undo 追跡用）。
bool DirectionEditor(const char* id, DirectX::XMFLOAT3& dir, bool& active)
{
    bool changed = false;
    ImGui::PushID(id);
    ImGui::TextUnformatted("照らす方向 Direction");
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ui::DragFloat3("##dir", &dir.x, 0.01f, -1.0f, 1.0f, "%.2f");
    active  |= ImGui::IsItemActive();

    struct Preset { const char* label; float x, y, z; };
    static const Preset presets[] = {
        {"真下", 0.0f, -1.0f,  0.0f},
        {"斜め", -0.4f, -1.0f, -0.4f},
        {"横",   1.0f,  0.0f,  0.0f},
        {"前",   0.0f,  0.0f,  1.0f},
    };
    for (int i = 0; i < 4; ++i)
    {
        if (i > 0) ImGui::SameLine();
        if (ImGui::SmallButton(presets[i].label))
        {
            dir = {presets[i].x, presets[i].y, presets[i].z};
            changed = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("正規化"))
    {
        DirectX::XMVECTOR v = DirectX::XMVector3Normalize(DirectX::XMLoadFloat3(&dir));
        DirectX::XMStoreFloat3(&dir, v);
        changed = true;
    }
    ImGui::PopID();
    return changed;
}


} // namespace inspcommon

} // namespace dx12e
