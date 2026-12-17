#include "editor/UiWidgets.h"
#include "editor/UiTokens.h"
#include "editor/UiV2Editor.h"
#include "editor/panels/ConsolePanel.h"
#include "editor/panels/LuaProfileView.h"
#include "editor/ScriptEditorOpen.h"    // file:line クリックで外部エディタの該当行を開く（E-10）
#include "scripting/ScriptErrorInfo.h"
#include "core/PathResolver.h"
#include "editor/EditorContext.h"
#include "editor/EditorCommands.h"   // cmd::IsBlockingModalOpen
#include "editor/EditorTheme.h"
#include "editor/ThemeGraphite.gen.h"   // GgDeco の寸法（badBarW / warnBarDash*）だけ読む
#include "resource/ShaderDiagnostics.h"
#include "scripting/ScriptEngine.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4201 4244 4267 4996)
#include <imgui.h>
#pragma warning(pop)

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace dx12e
{
namespace
{
constexpr const char* kWindowName = "コンソール";

// 重大度の 3 区分（spdlog level → 表示区分）。0=情報(trace/debug/info) 1=警告 2=エラー(err/critical)
int SeverityOf(const LogEntry& e)
{
    if (e.level >= 4) return 2;
    if (e.level == 3) return 1;
    return 0;
}

// trace / debug（spdlog level 0,1）。接続の出入りなど調査用の細かい行。既定では一覧に出さない。
bool IsDetail(const LogEntry& e) { return e.level <= 1; }

// ASCII のみ大文字小文字を無視した部分一致（UTF-8 日本語はバイト一致）
bool ContainsCI(const std::string& hay, const char* needle)
{
    if (!needle || !*needle) return true;
    const size_t nl = std::strlen(needle);
    if (hay.size() < nl) return false;
    auto low = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; };
    for (size_t i = 0; i + nl <= hay.size(); ++i)
    {
        size_t j = 0;
        while (j < nl && low(hay[i + j]) == low(needle[j])) ++j;
        if (j == nl) return true;
    }
    return false;
}

// メッセージの1行目だけ返す（複数行は詳細ペインで見る）
const char* FirstLineEnd(const std::string& s)
{
    const size_t p = s.find('\n');
    return s.c_str() + (p == std::string::npos ? s.size() : p);
}
} // namespace

void ConsolePanel::PullNewEntries()
{
    std::vector<LogEntry> fresh;
    m_cursor = Logger::ReadBuffered(m_cursor, fresh);
    if (fresh.empty()) { m_newThisFrame = false; return; }

    m_newThisFrame = true;
    // 「エラーで前面」は 1 回の連続したエラー（バースト）につき 1 回だけ。エラーが出続けている間（最後のエラーから
    // kErrorBurstGapSec 秒以内）は前面に出し直さない。毎フレーム SetWindowFocus するとフォーカスを奪い続け、
    // Ctrl+K やツールバーのポップアップが開けなくなる（W1-A16 / R1-04）。
    const double now = ImGui::GetTime();
    for (auto& e : fresh)
    {
        if (SeverityOf(e) == 2)
        {
            if (m_focusOnError && now - m_lastErrorAt >= kErrorBurstGapSec)
                m_wantFocus = true;
            m_lastErrorAt = now;   // 連続している間は延び続ける（洪水の間ずっと 1 バーストのまま）
        }
        m_entries.push_back(std::move(e));
    }
    // ローカルも無制限には持たない（リング容量の2倍で頭を捨てる）
    if (m_entries.size() > 8000)
        m_entries.erase(m_entries.begin(), m_entries.begin() + (m_entries.size() - 8000));
    m_viewDirty = true;
}

void ConsolePanel::RebuildView()
{
    m_view.clear();
    m_viewCount.clear();
    m_cntInfo = m_cntWarn = m_cntError = m_cntDebug = 0;

    std::unordered_map<std::string, int> collapseMap;   // text → m_view 添字
    for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
    {
        const LogEntry& e = m_entries[i];
        const int sev = SeverityOf(e);
        if (IsDetail(e)) { ++m_cntDebug; if (!m_showDetail) continue; }   // trace/debug は「詳細」トグルが OFF の間は隠す（BUG-31）
        else if (sev == 0) ++m_cntInfo;
        else if (sev == 1) ++m_cntWarn;
        else ++m_cntError;

        if (sev == 0 && !m_showInfo)  continue;
        if (sev == 1 && !m_showWarn)  continue;
        if (sev == 2 && !m_showError) continue;
        if (!ContainsCI(e.text, m_filter)) continue;

        if (m_collapse)
        {
            auto it = collapseMap.find(e.text);
            if (it != collapseMap.end())
            {
                ++m_viewCount[it->second];
                m_view[it->second] = i;   // 代表は最新の発生（時刻が新しい方が有用）
                continue;
            }
            collapseMap.emplace(e.text, static_cast<int>(m_view.size()));
        }
        m_view.push_back(i);
        m_viewCount.push_back(1);
    }
    m_viewDirty = false;
}

void ConsolePanel::ClearLocal()
{
    m_entries.clear();
    m_view.clear();
    m_viewCount.clear();
    m_selectedId = 0;
    m_stickToEnd = true;    // クリア後は末尾追従に戻す
    m_prevScrollY = -1.0f;
    m_viewDirty  = true;
}

void ConsolePanel::Render(ScriptEngine* scriptEngine, bool isPlaying, EditorContext* ctx)
{
    PullNewEntries();

    // Play 開始でクリア（Unity の Clear on Play）
    if (isPlaying && !m_prevPlaying && m_clearOnPlay)
        ClearLocal();
    m_prevPlaying = isPlaying;

    // 新着エラーでタブを前面へ（Begin より前ならどこで呼んでもよい）
    // ポップアップ・モーダル・Ctrl+K パレットが開いている間は奪わない（開いた操作を壊す）。要求は捨てる。
    if (m_wantFocus)
    {
        const bool blocked = (ctx && cmd::IsBlockingModalOpen(*ctx))
            || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        if (!blocked) ImGui::SetWindowFocus(kWindowName);
        m_wantFocus = false;
    }

    if (!ImGui::Begin(kWindowName))
    {
        ImGui::End();
        return;
    }

    if (m_viewDirty) RebuildView();

    // ============ ツールバー ============
    // 狭いときは項目ごとに次の行へ折り返す（ui::SameLineWrap。どの幅でも重ならない）
    if (ui::v2::Button("クリア")) ClearLocal();
    ui::SameLineWrap(ui::CheckboxWidth("Play時クリア"));
    ui::Checkbox("Play時クリア", &m_clearOnPlay);
    ui::SameLineWrap(ui::CheckboxWidth("折りたたみ"));
    if (ui::Checkbox("折りたたみ", &m_collapse)) m_viewDirty = true;
    ui::SameLineWrap(ui::CheckboxWidth("自動スクロール"));
    ui::Checkbox("自動スクロール", &m_autoScroll);
    ui::SameLineWrap(ui::CheckboxWidth("エラーで前面"));
    ui::Checkbox("エラーで前面", &m_focusOnError);
    ui::SameLineWrap(ui::CheckboxWidth("Lua 時間"));
    ui::Checkbox("Lua 時間", &m_showLuaProfile);

    ui::SameLineWrap(ui::Px(120.0f));
    ImGui::SetNextItemWidth((std::min)(ui::Px(200.0f), (std::max)(ImGui::GetContentRegionAvail().x, ui::Px(60.0f))));
    if (ui::SearchField("##consolefilter", m_filter, sizeof(m_filter), "ログを検索"))
        m_viewDirty = true;

    // 重大度トグル（右寄せ・件数バッジ。OFF はグレーで沈める）
    {
        auto sevToggle = [&](const char* label, int count, bool* on, const ImVec4& col)
        {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%s %d", label, count > 999 ? 999 : count);
            namespace v2e = ui::v2e;
            if (v2e::On())
            {
                // A+: 件数チップ（種別の色の薄い面 + 色の文字。エラーだけ縁つき）。OFF は面なし・文字を沈める。
                namespace tk = v2e::tok;
                const bool isErr = std::strcmp(label, "エラー") == 0, isWarn = std::strcmp(label, "警告") == 0, isInfo = std::strcmp(label, "情報") == 0;
                const tk::Rgba fg = !*on ? tk::kT4 : isErr ? tk::kBadText : isWarn ? tk::kWarn : isInfo ? tk::kInfo : tk::kT2;
                const tk::Rgba bg = !*on ? tk::kS1 : isErr ? v2e::Mix(tk::kS1, 0xEC5480FF, 0.11f) : isWarn ? v2e::Mix(tk::kS1, 0xEBA765FF, 0.11f)
                                  : isInfo ? v2e::Mix(tk::kS1, 0x8FB0D6FF, 0.10f) : tk::kS3;
                ImGui::PushStyleColor(ImGuiCol_Text, v2e::v2::V4(fg));
                ImGui::PushStyleColor(ImGuiCol_Button, v2e::v2::V4(bg));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v2e::v2::V4(v2e::Mix(bg, 0xFFFFFFFF, 0.06f)));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, v2e::v2::V4(v2e::Mix(bg, 0xFFFFFFFF, 0.10f)));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, v2e::PF(4.0f));
                if (ui::v2::Button(buf)) { *on = !*on; m_viewDirty = true; }
                if (isErr && *on)
                    v2e::paint::StrokeRRect(ImGui::GetWindowDrawList(), v2e::R(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), v2e::RC(4.0f), 1.0f,
                                            v2e::paint::StrokeAlign::Inside, v2e::U(tk::kBadEdge));
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(4);
                return;
            }
            ImGui::PushStyleColor(ImGuiCol_Text, *on ? col : theme::TextFaint);
            ImGui::PushStyleColor(ImGuiCol_Button, *on ? theme::GroupBg : theme::PanelBg);
            if (ui::v2::Button(buf)) { *on = !*on; m_viewDirty = true; }
            ImGui::PopStyleColor(2);
        };
        // 右端から3個分を逆算して配置（入り切らない時は成り行きで続ける）
        // 4 個のまとまりの幅（実際のボタン幅）。今の行に入らなければ次の行の左端から、入るときは右端に寄せる。
        auto sevW = [&](const char* label, int count)
        {
            char b[64];
            std::snprintf(b, sizeof(b), "%s %d", label, count > 999 ? 999 : count);
            return ui::ButtonWidth(b);
        };
        const float groupW = sevW("詳細", m_cntDebug) + sevW("情報", m_cntInfo) + sevW("警告", m_cntWarn) + sevW("エラー", m_cntError)
                           + ImGui::GetStyle().ItemSpacing.x * 3.0f;
        ui::SameLineWrap(groupW);
        const float rightStart = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - groupW;
        if (rightStart > ImGui::GetCursorPosX())
            ImGui::SetCursorPosX(rightStart);
        sevToggle("詳細",   m_cntDebug, &m_showDetail, theme::TextDim);
        ImGui::SameLine();
        sevToggle("情報",   m_cntInfo,  &m_showInfo,  theme::TextMid);
        ImGui::SameLine();
        sevToggle("警告",   m_cntWarn,  &m_showWarn,  theme::Warn);
        ImGui::SameLine();
        sevToggle("エラー", m_cntError, &m_showError, theme::Bad);
    }

    ImGui::Separator();

    // ============ 高さ配分（リスト / 詳細ペイン / Lua入力行） ============
    const float inputH  = ImGui::GetFrameHeightWithSpacing();
    const bool  hasSel  = (m_selectedId != 0);
    const float detailH = hasSel ? ui::Px(110.0f) : 0.0f;
    const float listH   = ImGui::GetContentRegionAvail().y - detailH - inputH - ui::Px(4.0f);

    // ============ メッセージリスト（「Lua 時間」トグル ON の間は処理時間の表に差し替える。E-08）============
    if (m_showLuaProfile)
    {
        ImGui::BeginChild("##consoleluaprof", ImVec2(0, listH), ImGuiChildFlags_None);
        RenderLuaProfileTable(listH);
        ImGui::EndChild();
    }
    else
    {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::AppBg);
    ImGui::BeginChild("##consolelist", ImVec2(0, listH), ImGuiChildFlags_None);
    ui::PushMono();
    {
        const float rowH   = ImGui::GetTextLineHeight() + ui::Px(6.0f);
        ImDrawList* dl     = ImGui::GetWindowDrawList();
        const float timeW  = ImGui::CalcTextSize("00:00:00").x;
        const float badgeW = ImGui::CalcTextSize("エラー").x;

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(m_view.size()), rowH);
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                const LogEntry& e = m_entries[m_view[row]];
                const int sev = SeverityOf(e);
                const bool selected = (e.id == m_selectedId);

                ImGui::PushID(row);
                const ImVec2 rowMin = ImGui::GetCursorScreenPos();
                // 行の面: 警告/エラーは色つきの薄い面 + 左端 2px の色帯。情報はごく弱いゼブラだけ。
                {
                    const ImVec2 rowMax(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + rowH);
                    if (sev == 2)
                    {
                        dl->AddRectFilled(rowMin, rowMax, ImGui::GetColorU32(theme::WithAlpha(theme::Bad, 0.10f)));
                        // Graphite: エラーの行 = badBg＋左に bad の実線 3px（badBarW。形でも警告と区別する）。旧テーマは 2px
                        const theme::gg::GgSpec* gg = theme::CurrentSpec().gg;
                        const float barW = gg ? ui::Px(static_cast<float>(gg->deco.badBarW)) : ui::Px(2.0f);
                        dl->AddRectFilled(rowMin, ImVec2(rowMin.x + barW, rowMax.y), ImGui::GetColorU32(theme::Bad));
                    }
                    else if (sev == 1)
                    {
                        dl->AddRectFilled(rowMin, rowMax, ImGui::GetColorU32(theme::WithAlpha(theme::Warn, 0.08f)));
                        if (const theme::gg::GgSpec* gg = theme::CurrentSpec().gg)
                        {
                            // Graphite: 警告の行 = warnBg＋左に warn の破線 2px（warnBarDashLen / Gap）
                            const float dash = ui::Px(static_cast<float>(gg->deco.warnBarDashLen));
                            const float gap  = ui::Px(static_cast<float>(gg->deco.warnBarDashGap));
                            for (float y = rowMin.y; y < rowMax.y; y += dash + gap)
                                dl->AddRectFilled(ImVec2(rowMin.x, y), ImVec2(rowMin.x + theme::AccentPx(), (std::min)(y + dash, rowMax.y)),
                                                  ImGui::GetColorU32(theme::Warn));
                        }
                        else
                        {
                            dl->AddRectFilled(rowMin, ImVec2(rowMin.x + ui::Px(2.0f), rowMax.y), ImGui::GetColorU32(theme::Warn));
                        }
                    }
                    else if ((row & 1) != 0)
                    {
                        dl->AddRectFilled(rowMin, rowMax, ui::tok::U(ui::tok::K::RowZebra));
                    }
                }

                if (ImGui::Selectable("##row", selected, ImGuiSelectableFlags_None, ImVec2(0, rowH)))
                {
                    m_selectedId = selected ? 0 : e.id;   // 再クリックで閉じる
                    // ★カスタムシェーダーのエラーなら Inspector へ飛ばす。
                    //   ここで出せるのは 1 行目だけなので、全文は「そのシェーダーを
                    //   割り当てた場所」で読ませるのが一番分かりやすい。
                    if (ctx && m_selectedId != 0)
                    {
                        std::string key = shaderdiag::FindIssueKeyIn(e.text);
                        if (!key.empty()) ctx->revealShaderIssue = std::move(key);
                    }
                }

                // 行を右クリック: 全文コピー（詳細ペインを開かずに拾いたいとき用）
                if (ImGui::BeginPopupContextItem("##rowmenu"))
                {
                    if (ImGui::MenuItem("この行をコピー（全文）"))
                        ImGui::SetClipboardText(e.text.c_str());
                    ImGui::EndPopup();
                }

                // 行の中身は DrawList で重ね描き（時刻=薄 / バッジ=重大度色 / 本文）
                const float ty = rowMin.y + ui::Px(3.0f);
                float x = rowMin.x + ui::Px(6.0f);
                dl->AddText(ImVec2(x, ty),
                    ImGui::ColorConvertFloat4ToU32(theme::TextFaint), e.time.c_str());
                x += timeW + ui::Px(12.0f);

                static const char* kBadge[3] = { "情報", "警告", "エラー" };
                static const ImVec4* kBadgeCol[3] = { &theme::TextDim, &theme::Warn, &theme::Bad };
                ImVec4 badgeCol = *kBadgeCol[sev];
                if (sev == 0 && e.level <= 1) badgeCol = theme::TextFaint;   // debug/trace はさらに薄く
                dl->AddText(ImVec2(x, ty),
                    ImGui::ColorConvertFloat4ToU32(badgeCol), kBadge[sev]);
                x += badgeW + ui::Px(12.0f);

                const ImVec4 textCol = (sev == 2) ? theme::Bad
                                     : (sev == 1) ? theme::Warn
                                     : (e.level <= 1 ? theme::TextDim : theme::TextMid);
                dl->AddText(ImVec2(x, ty),
                    ImGui::ColorConvertFloat4ToU32(textCol),
                    e.text.c_str(), FirstLineEnd(e.text));

                // 折りたたみ件数バッジ（右端）
                if (m_collapse && m_viewCount[row] > 1)
                {
                    char cnt[16];
                    // Graphite は「×3」（字形で区別。旧テーマは従来の "x3"）
                    std::snprintf(cnt, sizeof(cnt), theme::CurrentSpec().gg ? "\xc3\x97%d" : "x%d", m_viewCount[row]);
                    const float cw = ImGui::CalcTextSize(cnt).x;
                    const float rx = rowMin.x + ImGui::GetContentRegionAvail().x - cw - ui::Px(10.0f);
                    dl->AddText(ImVec2(rx, ty),
                        ImGui::ColorConvertFloat4ToU32(theme::TextDim), cnt);
                }
                ImGui::PopID();
            }
        }
        clipper.End();

        // 自動スクロール（BUG-31）: 末尾に居る間だけ追従し、人が上へスクロールしたら邪魔しない。
        // 「末尾に居るか」は人がスクロールした（ホイール / ドラッグ）フレームでだけ位置から判定する。
        // 毎フレーム位置から判定すると、一度に大量に届いた直後は ScrollMax が 1 フレーム遅れるため末尾から外れたと誤判定する。
        // 最大値は 1 フレーム遅れて育つので、末尾に居る間は新着が無いフレームでも最大値へ寄せ続ける（数フレームで収束）。
        {
            // スクロールバーのドラッグ中は ActiveId が立ち、既定の IsWindowHovered は false になる。許可フラグを付ける。
            const bool userScrolled = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                (ImGui::GetIO().MouseWheel != 0.0f || ImGui::IsMouseDown(ImGuiMouseButton_Left));
            const float curY = ImGui::GetScrollY();
            const float maxY = ImGui::GetScrollMaxY();
            // 自分が前フレームに置いた位置より外から上へ動いていたら、人が読み戻している（ドラッグ / 細かいホイール / トラックパッド）。
            // 最大値が縮んだ（クリア・フィルタ）ことによる丸めは除く。
            const bool scrolledUp = m_prevScrollY >= 0.0f && curY < m_prevScrollY - 0.5f && maxY >= m_prevScrollY - 0.5f;
            if (scrolledUp)
                m_stickToEnd = false;
            else if (userScrolled && (ImGui::GetIO().MouseWheel != 0.0f || fabsf(curY - m_prevScrollY) > 0.5f))
                // 行のクリックだけ(位置もホイールも動いていない)では追従を変えない。ScrollMax が 1 フレーム遅れて伸びる分の誤判定を避ける。
                m_stickToEnd = curY >= maxY - rowH * 2.0f;
            if (m_autoScroll && m_stickToEnd && !userScrolled && !scrolledUp &&
                (m_newThisFrame || curY < maxY - 0.5f))
            {
                ImGui::SetScrollY(maxY);
                m_prevScrollY = maxY;
            }
            else
                m_prevScrollY = curY;
        }

        if (m_view.empty())
            ImGui::TextColored(theme::TextFaint,
                m_entries.empty() ? "  ログはまだありません"
                                  : "  フィルタに一致するログがありません");
    }
    ui::PopMono();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    }   // m_showLuaProfile

    // ============ 詳細ペイン（選択時のみ） ============
    if (hasSel)
    {
        const LogEntry* sel = nullptr;
        for (const auto& e : m_entries)
            if (e.id == m_selectedId) { sel = &e; break; }

        if (sel)
        {
            ImGui::BeginChild("##consoledetail", ImVec2(0, detailH), ImGuiChildFlags_Borders);
            const int sev = SeverityOf(*sel);
            static const char* kBadge[3] = { "情報", "警告", "エラー" };
            static const ImVec4* kCol[3] = { &theme::TextDim, &theme::Warn, &theme::Bad };
            ImGui::TextColored(*kCol[sev], "%s", kBadge[sev]);
            ImGui::SameLine();
            ImGui::TextColored(theme::TextFaint, "%s", sel->time.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("コピー"))
                ImGui::SetClipboardText(sel->text.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("閉じる"))
                m_selectedId = 0;
            // E-10: メッセージの中の Lua の位置（components/Door.lua:12）をクリックで外部エディタの該当行を開く
            {
                std::string locFile; int locLine = 0;
                if (scripterr::FindLocation(sel->text, locFile, locLine))
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton((locFile + ":" + std::to_string(locLine) + "##consoleLoc").c_str()))
                    {
                        const auto res = scripteditor::OpenAt(locFile, locLine, PathResolver::AssetsDir(), PathResolver::BaseDir());
                        if (!res.launched && !res.reason.empty() && ctx)
                            ctx->Notify(ui::ToastKind::Warn, res.reason, 4.0f);
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("クリックで外部エディタのこの行を開く");
                }
            }

            // 全文（読み取り専用の複数行テキスト = 部分選択コピーもできる）
            ImGui::InputTextMultiline("##detailtext",
                const_cast<char*>(sel->text.c_str()), sel->text.size() + 1,
                ImVec2(-1.0f, -1.0f), ImGuiInputTextFlags_ReadOnly);
            ImGui::EndChild();
        }
        else
        {
            m_selectedId = 0;   // クリア等で消えた
        }
    }

    // ============ Lua 即時実行行（Unreal のコンソール入力相当） ============
    {
        // 予測変換: 入力が変わったら ScriptEngine から候補を再取得(lua state の実テーブルを列挙)
        if (scriptEngine && m_lastQuery != m_luaInput)
        {
            m_lastQuery = m_luaInput;
            m_completions = (m_luaInput[0] != '\0')
                ? scriptEngine->GetCompletions(m_luaInput)
                : std::vector<std::string>{};
            if (m_completions.size() > 50) m_completions.resize(50);
            m_completionSel = 0;
        }

        // Tab=候補確定 / ↑↓=候補選択(キャプチャ無しラムダ→関数ポインタ、UserData=this)
        auto complCb = [](ImGuiInputTextCallbackData* data) -> int {
            auto* self = static_cast<ConsolePanel*>(data->UserData);
            const int n = static_cast<int>(self->m_completions.size());
            // D5-4: 履歴（↑↓）。候補が出ていないとき、または Ctrl+↑↓ のとき。差し替えた行では候補を出し直さない
            //   （出すと次の ↑ が候補選択に取られて、履歴をたどれなくなる）。
            if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && (n == 0 || ImGui::GetIO().KeyCtrl))
            {
                const std::string* line = (data->EventKey == ImGuiKey_UpArrow)
                    ? self->m_replHistory.Prev(std::string(data->Buf, static_cast<size_t>(data->BufTextLen)))
                    : self->m_replHistory.Next();
                if (line)
                {
                    data->DeleteChars(0, data->BufTextLen);
                    data->InsertChars(0, line->c_str());
                    self->m_completions.clear();
                    self->m_lastQuery = *line;
                }
                return 0;
            }
            if (n == 0) return 0;
            if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory)
            {
                if (data->EventKey == ImGuiKey_UpArrow)   self->m_completionSel = (self->m_completionSel + n - 1) % n;
                if (data->EventKey == ImGuiKey_DownArrow) self->m_completionSel = (self->m_completionSel + 1) % n;
            }
            else if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion)
            {
                // カーソル直前の識別子(partial)を選択候補で置き換える
                int end = data->CursorPos;
                int st  = end;
                while (st > 0)
                {
                    const char c = data->Buf[st - 1];
                    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') --st;
                    else break;
                }
                const std::string& pick = self->m_completions[self->m_completionSel];
                data->DeleteChars(st, end - st);
                data->InsertChars(st, pick.c_str());
            }
            return 0;
        };

        static bool s_luaInputActive = false;
        if (theme::CurrentSpec().gg)
        {
            // Graphite: 入力行の先頭の ›（フォーカス時は黄・予算 07、外は t3）。色は前フレームの入力欄の状態から決める
            ImGui::TextColored(s_luaInputActive ? theme::Accent : theme::TextDim, "\xe2\x80\xba");
        }
        else
            ImGui::TextColored(theme::TextDim, "%s", ICON_TERMINAL);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        // D5-4: 評価は Play 中も停止中も同じ Lua 環境。違いは「Play 中でないとゲームのスクリプトが走っておらず、その状態は無い」だけ。
        static const std::string kHintPlay = std::string("Lua を実行（Play 中・ゲームと同じ環境）... 例: ") + kConsoleLuaExample + "   ↑↓ 履歴";
        static const std::string kHintEdit = std::string("Lua を実行（停止中・同じ環境。ゲームのスクリプトは未実行）... 例: ") + kConsoleLuaExample + "   ↑↓ 履歴";
        const std::string& kHint = isPlaying ? kHintPlay : kHintEdit;
        const bool entered = ImGui::InputTextWithHint("##luainput",
            kHint.c_str(),
            m_luaInput, sizeof(m_luaInput),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion |
            ImGuiInputTextFlags_CallbackHistory,
            complCb, this);
        s_luaInputActive = ImGui::IsItemActive();

        // 候補ポップアップ(入力欄の上に重ねる)。Tab:確定 ↑↓:選択 クリック:挿入
        if (ImGui::IsItemActive() && !m_completions.empty() && m_luaInput[0] != '\0')
        {
            const int total = static_cast<int>(m_completions.size());
            const int shown = total < 8 ? total : 8;
            const int first = (m_completionSel >= shown) ? (m_completionSel - shown + 1) : 0;
            const float rowH = ImGui::GetTextLineHeightWithSpacing();
            const float popH = shown * rowH + rowH + ui::Px(14.0f);   // +1行はヒント表示
            const ImVec2 inputMin = ImGui::GetItemRectMin();
            ImGui::SetNextWindowPos(ImVec2(inputMin.x, inputMin.y - popH - ui::Px(4.0f)));
            ImGui::SetNextWindowSize(ImVec2(ui::Px(380.0f), popH));
            ImGui::Begin("##luacompl", nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings);
            for (int i = first; i < first + shown && i < total; ++i)
            {
                if (ImGui::Selectable(m_completions[i].c_str(), i == m_completionSel))
                {
                    // クリック挿入: 末尾の partial を候補で置き換え
                    std::string s = m_luaInput;
                    size_t st = s.size();
                    while (st > 0)
                    {
                        const char c = s[st - 1];
                        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') --st;
                        else break;
                    }
                    s = s.substr(0, st) + m_completions[i];
                    snprintf(m_luaInput, sizeof(m_luaInput), "%s", s.c_str());
                    m_lastQuery.clear();   // 候補を再計算させる
                }
            }
            ImGui::TextColored(ui::v2e::On() ? theme::TextDim : theme::TextFaint, "Tab:確定  ↑↓:選択  (%d件)", total);
            ImGui::End();
        }
        if (entered && m_luaInput[0] != '\0')
        {
            const std::string code = m_luaInput;
            m_replHistory.Push(code);
            Logger::Info("> {}", code);
            if (scriptEngine)
            {
                std::string result, err, synErr;
                // D5-4: 式だけ（1+2*3 / player.hp）も結果を出す。"return " を付けて構文が通るときだけそちらで実行し、
                //   通らなければ（文・代入・複数文）そのまま実行する。実行は 1 回だけ（失敗しても二重に走らせない）。
                const std::string asExpr = "return " + code;
                const std::string& toRun = scriptEngine->CheckLuaSyntax(asExpr, synErr) ? asExpr : code;
                if (scriptEngine->EvalLua(toRun, result, err))
                {
                    if (!result.empty()) Logger::Info("= {}", result);
                }
                else
                {
                    Logger::Error("[Lua] {}", err.empty() ? "実行に失敗しました" : err);
                }
            }
            else
            {
                Logger::Warn("Lua 実行環境が初期化されていません");
            }
            m_luaInput[0] = '\0';
            ImGui::SetKeyboardFocusHere(-1);   // 連続入力できるようフォーカス維持
        }
    }

    ImGui::End();
}

} // namespace dx12e
