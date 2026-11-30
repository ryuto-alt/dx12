#pragma once

// 削除の Undo が「削除の前の選択」を戻すための橋（W2-A3 / BUG-32）。
//
// Undo コマンドは EditorContext を知らない（UndoSystem.cpp は GPU も ImGui も無いテストにも載る）。
// そこで、選択の読み書きだけを関数ポインタで差し込む。EditorLayer が初期化で 1 度入れる。差さなければ何もしない。
//   Capture … 今の選択を guid の配列で返す（主選択が先頭。guid の無い選択は確定させる）。
//   Restore … 解決できた選択（主選択が先頭）を選択へ戻す。解決できない guid はコマンドが捨ててから呼ぶ。

#include <vector>

#include <entt/entity/fwd.hpp>

#include "core/Types.h"

namespace dx12e
{

class UndoSelectionBridge
{
public:
    using CaptureFn = void (*)(void* user, entt::registry& reg, std::vector<u64>& outPrimaryFirst);
    using RestoreFn = void (*)(void* user, const std::vector<entt::entity>& primaryFirst);

    void Install(CaptureFn capture, RestoreFn restore, void* user) { m_capture = capture; m_restore = restore; m_user = user; }
    void Uninstall(void* user) { if (m_user == user) { m_capture = nullptr; m_restore = nullptr; m_user = nullptr; } }

    std::vector<u64> Capture(entt::registry& reg) const
    {
        std::vector<u64> out;
        if (m_capture) m_capture(m_user, reg, out);
        return out;
    }
    void Restore(const std::vector<entt::entity>& primaryFirst) const
    {
        if (m_restore && !primaryFirst.empty()) m_restore(m_user, primaryFirst);
    }

private:
    CaptureFn m_capture = nullptr;
    RestoreFn m_restore = nullptr;
    void*     m_user    = nullptr;
};

inline UndoSelectionBridge& GetUndoSelectionBridge()
{
    static UndoSelectionBridge s_bridge;
    return s_bridge;
}

} // namespace dx12e
