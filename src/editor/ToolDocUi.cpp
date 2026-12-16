#include "editor/ToolDocUi.h"

#include "core/Logger.h"
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/RecycleBin.h"
#include "editor/ToolDocLogic.h"
#include "editor/UiTokens.h"
#include "editor/UiWidgets.h"
#include "editor/UiWidgetsGg.h"

#include <imgui.h>

#include <filesystem>

namespace dx12e
{

bool ToolDocSession::DirtyThisFrame(const std::function<std::string()>& snapshot)
{
    return m_dirtyCache.Get(ImGui::GetFrameCount(), [&] { return tooldoc::IsDirty(m_baseline, snapshot()); });
}

bool ToolDocSession::DirtyNow(const std::function<std::string()>& snapshot) const
{
    if (!m_init) return false;
    return tooldoc::IsDirty(m_baseline, snapshot());
}

std::string ToolDocSession::FileLabel() const
{
    return m_path.empty() ? std::string("未保存の新規") : std::filesystem::path(m_path).filename().string();
}

void ToolDocSession::SaveNow(EditorContext& ctx, const std::string& fullPath)
{
    const std::string fileName = std::filesystem::path(fullPath).filename().string();
    if (m_doSave && m_doSave(fullPath))
    {
        if (m_onSaved) m_onSaved(fullPath);
        ctx.Notify(ui::ToastKind::Success, "保存しました: " + fileName);
    }
    else
    {
        Logger::Error("{}を保存できませんでした: {}", m_label, fullPath);
        ctx.Notify(ui::ToastKind::Error, "保存に失敗しました: " + fileName + "（詳細は dx12_engine.log）");
    }
}

void ToolDocSession::RequestSave(EditorContext& ctx, const std::string& dir, const std::string& name, bool saveAs,
                                 std::function<bool(const std::string&)> doSave,
                                 std::function<void(const std::string&)> onSaved)
{
    m_doSave  = std::move(doSave);
    m_onSaved = std::move(onSaved);

    // 開いているファイルへの上書き保存。名前欄は表示用なので検証しない（ファイル名は変わらない）。
    if (!saveAs && !m_path.empty())
    {
        SaveNow(ctx, m_path);
        return;
    }

    const tooldoc::NameResult nr = tooldoc::StemFromInput(name, m_ext);
    if (!nr.Ok())
    {
        ctx.Notify(ui::ToastKind::Warn, std::string("保存できません: ") + tooldoc::NameErrorMessage(nr.error));
        return;
    }
    const std::string target = dir + nr.stem + m_ext;
    std::error_code ec;
    if (tooldoc::NeedsOverwriteConfirm(std::filesystem::exists(std::filesystem::path(target), ec), target, m_path))
    {
        m_kind = Kind::Overwrite;
        m_pendingPath = target;
        m_openRequested = true;
        return;
    }
    SaveNow(ctx, target);
}

void ToolDocSession::RequestDiscardThen(bool dirty, std::function<void()> proceed)
{
    if (!dirty)
    {
        if (proceed) proceed();
        return;
    }
    m_kind = Kind::Discard;
    m_proceed = std::move(proceed);
    m_openRequested = true;
}

void ToolDocSession::RequestDelete(const std::string& path, std::function<void()> onDeleted)
{
    m_kind = Kind::Delete;
    m_pendingPath = path;
    m_proceed = std::move(onDeleted);
    m_error.clear();
    m_openRequested = true;
}

void ToolDocSession::RenderModals(EditorContext& ctx)
{
    const std::string popId = "###ToolDocModal" + m_id;
    const char* const kTitles[] = { "", "上書きの確認", "未保存の変更", "削除の確認" };
    const std::string title = std::string(kTitles[static_cast<int>(m_kind)]) + popId;

    if (m_openRequested)
    {
        ImGui::OpenPopup(title.c_str());
        m_openRequested = false;
    }
    if (m_kind == Kind::None) return;

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ui::Px(400.0f, 0.0f), ImGuiCond_Appearing);
    if (!ui::BeginModal(title.c_str(), ImGuiWindowFlags_AlwaysAutoResize))
    {
        // ポップアップが閉じられた（Esc 以外の経路）。状態を畳む。
        if (!ImGui::IsPopupOpen(title.c_str())) { m_kind = Kind::None; m_proceed = nullptr; }
        return;
    }

    auto close = [&] { m_kind = Kind::None; m_pendingPath.clear(); m_proceed = nullptr; m_error.clear(); ImGui::CloseCurrentPopup(); };
    const std::string fileName = std::filesystem::path(m_pendingPath).filename().string();

    switch (m_kind)
    {
    case Kind::Overwrite:
    {
        ui::ConfirmHeader("上書きの確認", true);
        ImGui::Text("%s は既にあります。上書きしますか？", fileName.c_str());
        ImGui::Separator();
        ui::ConfirmFooterHint();
        if (ui::v2::Button("上書き", ui::Px(120.0f, 0.0f)))
        {
            const std::string target = m_pendingPath;
            close();
            SaveNow(ctx, target);
            break;
        }
        ImGui::SameLine();
        const bool cancel = ui::v2::Button("キャンセル", ui::Px(120.0f, 0.0f));
        ui::ConfirmSafeFocus();
        if (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close();   // ファイルには触れない
        break;
    }
    case Kind::Discard:
    {
        ui::ConfirmHeader("未保存の変更", true);
        ImGui::Text("保存していない変更があります。破棄して続けますか？");
        ImGui::Separator();
        ui::ConfirmFooterHint();
        if (ui::v2::Button("破棄して続ける", ui::Px(140.0f, 0.0f)))
        {
            auto next = std::move(m_proceed);
            close();
            if (next) next();
            break;
        }
        ImGui::SameLine();
        const bool cancel = ui::v2::Button("キャンセル", ui::Px(120.0f, 0.0f));
        ui::ConfirmSafeFocus();
        if (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close();
        break;
    }
    case Kind::Delete:
    {
        ui::ConfirmHeader("削除の確認", true);
        ImGui::Text("「%s」を削除しますか？", fileName.c_str());
        ImGui::TextDisabled("ごみ箱へ移動します（エディタの Undo では戻りません）");
        if (!m_error.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, theme::Bad);
            ImGui::TextWrapped("%s", m_error.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Separator();
        ui::ConfirmFooterHint();
        if (ui::DangerButton("削除", ui::Px(120.0f, 0.0f)))
        {
            std::string why;
            if (MoveToRecycleBin(std::filesystem::path(m_pendingPath), &why))
            {
                auto next = std::move(m_proceed);
                close();
                ctx.Notify(ui::ToastKind::Success, "ごみ箱へ移動しました: " + fileName);
                if (next) next();
                break;
            }
            // 失敗したら窓は閉じず、理由を出す（消えていないのに「削除しました」と言わない）
            Logger::Warn("{}をごみ箱へ移動できませんでした: {}（{}）", m_label, m_pendingPath, why);
            m_error = why.empty() ? "ごみ箱へ移動できませんでした。削除していません。" : why + "。削除していません。";
            ctx.Notify(ui::ToastKind::Error, "削除できませんでした: " + fileName);
        }
        ImGui::SameLine();
        const bool cancel = ui::v2::Button("キャンセル", ui::Px(120.0f, 0.0f));
        ui::ConfirmSafeFocus();
        if (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close();
        break;
    }
    case Kind::None:
        break;
    }
    ImGui::EndPopup();
}

} // namespace dx12e
