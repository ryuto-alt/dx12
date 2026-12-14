#include "core/loading/SceneLoadPipeline.h"

#include <algorithm>

namespace dx12e::loading
{

bool SceneLoadPipeline::Request(const LoadRequest& req)
{
    if (IsLoading())
    {
        // §4.7: 読み込み中に来た要求は最後の 1 件だけ残す
        if (m_pending.has_value()) ++m_coalesced;
        m_pending = req;
        return false;
    }
    m_current = req;
    m_pending.reset();
    m_progress.Reset();
    m_firstFrameNotified = false;
    ++m_generation;
    m_t0 = Clock::now();
    for (double& d : m_enterMs) d = -1.0;
    m_state = LoadState::S0_Accept;
    m_enterMs[0] = 0.0;
    m_progress.OnStageBegin(LoadStage::S0_Accept, "");
    for (ILoadListener* l : std::vector<ILoadListener*>(m_listeners))   // 通知中の登録・解除に強いようコピーを回す
        l->OnBeginLoading(m_current);
    return true;
}

bool SceneLoadPipeline::AdvanceTo(LoadState next)
{
    if (!IsLoading() || next == LoadState::Idle) return false;
    if (static_cast<uint8_t>(next) <= static_cast<uint8_t>(m_state)) return false;   // 前へだけ

    const LoadState from = m_state;
    // 飛ばした段は終わった扱い（進捗の重みが取りこぼされないように）
    for (uint8_t s = static_cast<uint8_t>(from); s < static_cast<uint8_t>(next); ++s)
        m_progress.OnStageEnd(static_cast<LoadStage>(s));
    m_state = next;
    m_enterMs[static_cast<size_t>(next)] =
        std::chrono::duration<double, std::milli>(Clock::now() - m_t0).count();
    m_progress.OnStageBegin(ToStage(next), "");
    for (ILoadListener* l : std::vector<ILoadListener*>(m_listeners))
        l->OnStageChanged(from, next);
    return true;
}

void SceneLoadPipeline::End(bool ok)
{
    if (!IsLoading()) return;
    if (ok)
        for (uint8_t s = static_cast<uint8_t>(m_state); s <= static_cast<uint8_t>(LoadState::S6_Reveal); ++s)
            m_progress.OnStageEnd(static_cast<LoadStage>(s));
    const LoadRequest done = m_current;
    m_state = LoadState::Idle;
    for (ILoadListener* l : std::vector<ILoadListener*>(m_listeners))
        l->OnEndLoading(done, ok);
}

bool SceneLoadPipeline::NotifyFirstFramePresented()
{
    if (m_state != LoadState::S6_Reveal || m_firstFrameNotified) return false;
    m_firstFrameNotified = true;
    const LoadRequest cur = m_current;
    for (ILoadListener* l : std::vector<ILoadListener*>(m_listeners))
        l->OnFirstFramePresented(cur);
    return true;
}

bool SceneLoadPipeline::Cancel()
{
    m_pending.reset();
    if (!IsLoading()) return false;
    End(false);
    return true;
}

std::optional<LoadRequest> SceneLoadPipeline::TakePending()
{
    std::optional<LoadRequest> p = std::move(m_pending);
    m_pending.reset();
    return p;
}

void SceneLoadPipeline::AddListener(ILoadListener* l)
{
    if (l && std::find(m_listeners.begin(), m_listeners.end(), l) == m_listeners.end()) m_listeners.push_back(l);
}

void SceneLoadPipeline::RemoveListener(ILoadListener* l)
{
    m_listeners.erase(std::remove(m_listeners.begin(), m_listeners.end(), l), m_listeners.end());
}

double SceneLoadPipeline::StageEnterMs(LoadState s) const
{
    if (s == LoadState::Idle) return -1.0;
    return m_enterMs[static_cast<size_t>(s)];
}

} // namespace dx12e::loading
