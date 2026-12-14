#pragma once
// ===========================================================================
// D5-4: コンソールの Lua 実行欄の履歴（↑ で前の入力、↓ で次。書きかけの行は ↓ で戻れる）。純ロジック。
// ===========================================================================
#include <string>
#include <vector>

namespace dx12e::repl
{

class History
{
public:
    static constexpr std::size_t kMax = 100;

    // 実行した行を積む（空・直前と同じ行は積まない）。位置は「履歴の外（最新の先）」へ戻る。
    void Push(const std::string& line)
    {
        m_pos = -1;
        if (line.empty()) return;
        if (!m_h.empty() && m_h.back() == line) return;
        m_h.push_back(line);
        if (m_h.size() > kMax) m_h.erase(m_h.begin());
    }

    // ↑。draft は「いま入力欄にある書きかけ」（最初の ↑ のときだけ覚える）。履歴が無ければ nullptr。
    const std::string* Prev(const std::string& draft)
    {
        if (m_h.empty()) return nullptr;
        if (m_pos < 0) { m_draft = draft; m_pos = static_cast<int>(m_h.size()); }
        if (m_pos > 0) --m_pos;
        return &m_h[static_cast<std::size_t>(m_pos)];
    }

    // ↓。一番新しい先へ出たら書きかけを返す。履歴をたどっていなければ nullptr。
    const std::string* Next()
    {
        if (m_pos < 0) return nullptr;
        ++m_pos;
        if (m_pos >= static_cast<int>(m_h.size())) { m_pos = -1; return &m_draft; }
        return &m_h[static_cast<std::size_t>(m_pos)];
    }

    void ResetPosition() { m_pos = -1; }
    std::size_t Size() const { return m_h.size(); }

private:
    std::vector<std::string> m_h;
    int m_pos = -1;          // -1 = たどっていない
    std::string m_draft;
};

} // namespace dx12e::repl
