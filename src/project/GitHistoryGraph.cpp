#include "project/GitHistoryGraph.h"

#include <algorithm>

namespace dx12e::githistory
{

namespace
{

std::string Trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\n' || s[b] == '\r' || s[b] == '\t')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\n' || s[e - 1] == '\r' || s[e - 1] == '\t')) --e;
    return s.substr(b, e - b);
}

bool StartsWith(const std::string& s, const char* p)
{
    return s.rfind(p, 0) == 0;
}

bool IsRemoteName(const std::string& name, const ParseOptions& opt)
{
    const size_t slash = name.find('/');
    if (slash == std::string::npos) return false;
    const std::string head = name.substr(0, slash);
    return std::find(opt.remoteNames.begin(), opt.remoteNames.end(), head) != opt.remoteNames.end();
}

long long ParseInt(const std::string& s)
{
    long long v = 0;
    bool neg = false;
    size_t i = 0;
    if (i < s.size() && s[i] == '-') { neg = true; ++i; }
    for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i) v = v * 10 + (s[i] - '0');
    return neg ? -v : v;
}

} // namespace

std::vector<GitRef> ParseRefNames(const std::string& decorations, const ParseOptions& opt)
{
    std::vector<GitRef> out;
    size_t pos = 0;
    while (pos <= decorations.size())
    {
        size_t comma = decorations.find(',', pos);
        if (comma == std::string::npos) comma = decorations.size();
        std::string item = Trim(decorations.substr(pos, comma - pos));
        pos = comma + 1;
        if (item.empty()) { if (comma >= decorations.size()) break; continue; }

        GitRef ref;
        if (StartsWith(item, "HEAD -> "))
        {
            ref.name = Trim(item.substr(8));
            ref.kind = RefKind::Branch;
            ref.isHead = true;
        }
        else if (item == "HEAD")
        {
            ref.name = "HEAD";
            ref.kind = RefKind::Head;
            ref.isHead = true;
        }
        else if (StartsWith(item, "tag: "))
        {
            ref.name = Trim(item.substr(5));
            ref.kind = RefKind::Tag;
        }
        else
        {
            ref.name = item;
            ref.kind = IsRemoteName(item, opt) ? RefKind::RemoteBranch : RefKind::Branch;
        }
        out.push_back(std::move(ref));
        if (comma >= decorations.size()) break;
    }
    return out;
}

ParseResult ParseGitLogEx(const std::string& output, const ParseOptions& opt)
{
    ParseResult res;
    // NUL で区切ったトークン列にする（最後の NUL の後ろは空のトークンになるので捨てる）
    std::vector<std::string> tok;
    size_t pos = 0;
    while (pos < output.size())
    {
        size_t nul = output.find('\0', pos);
        if (nul == std::string::npos)
        {
            tok.push_back(output.substr(pos));   // NUL で終わっていない端数
            res.incomplete = true;
            break;
        }
        tok.push_back(output.substr(pos, nul - pos));
        pos = nul + 1;
    }
    const size_t n = tok.size() / 7;
    if (tok.size() % 7 != 0) res.incomplete = true;
    res.commits.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        const size_t b = i * 7;
        GitCommit c;
        c.hash = Trim(tok[b]);
        if (c.hash.empty()) continue;
        c.shortHash = c.hash.substr(0, 7);
        // 親は空白区切り
        const std::string& ps = tok[b + 1];
        size_t p = 0;
        while (p < ps.size())
        {
            while (p < ps.size() && ps[p] == ' ') ++p;
            size_t q = p;
            while (q < ps.size() && ps[q] != ' ') ++q;
            if (q > p) c.parents.push_back(ps.substr(p, q - p));
            p = q;
        }
        c.authorName = tok[b + 2];
        c.authorEmail = tok[b + 3];
        c.time = ParseInt(Trim(tok[b + 4]));
        c.refs = ParseRefNames(tok[b + 5], opt);
        c.subject = tok[b + 6];
        res.commits.push_back(std::move(c));
    }
    return res;
}

std::vector<GitCommit> ParseGitLog(const std::string& output, const ParseOptions& opt)
{
    return ParseGitLogEx(output, opt).commits;
}

void GraphBuilder::Reset()
{
    m_lane.clear();
    m_color.clear();
    m_nextColor = 0;
}

int GraphBuilder::ActiveLanes() const
{
    int n = 0;
    for (const auto& l : m_lane) if (!l.empty()) ++n;
    return n;
}

void GraphBuilder::Append(const std::vector<GitCommit>& commits, std::vector<GraphRow>& out)
{
    auto allocLane = [&]() -> int {
        for (size_t i = 0; i < m_lane.size(); ++i)
            if (m_lane[i].empty()) return static_cast<int>(i);
        m_lane.emplace_back();
        m_color.push_back(0);
        return static_cast<int>(m_lane.size() - 1);
    };
    auto findLane = [&](const std::string& h) -> int {
        for (size_t i = 0; i < m_lane.size(); ++i)
            if (m_lane[i] == h) return static_cast<int>(i);
        return -1;
    };

    for (const GitCommit& c : commits)
    {
        GraphRow row;
        row.isMerge = c.parents.size() > 1;

        // このコミットを待っているレーン
        std::vector<int> waiting;
        for (size_t i = 0; i < m_lane.size(); ++i)
            if (m_lane[i] == c.hash) waiting.push_back(static_cast<int>(i));

        int column;
        int color;
        if (waiting.empty())
        {
            column = allocLane();
            color = m_nextColor++;
            m_color[static_cast<size_t>(column)] = color;
        }
        else
        {
            column = waiting.front();
            color = m_color[static_cast<size_t>(column)];
        }
        row.column = column;
        row.color = color;
        int maxCol = column;

        // 上半分: 待っていたレーン → ノード。それ以外の使用中レーンは素通し。
        for (int w : waiting)
        {
            row.up.push_back({w, column, m_color[static_cast<size_t>(w)]});
            maxCol = (std::max)(maxCol, w);
        }
        for (size_t i = 0; i < m_lane.size(); ++i)
        {
            if (m_lane[i].empty()) continue;
            if (std::find(waiting.begin(), waiting.end(), static_cast<int>(i)) != waiting.end()) continue;
            row.through.push_back({static_cast<int>(i), m_color[i]});
            maxCol = (std::max)(maxCol, static_cast<int>(i));
        }

        // このコミットで終わるレーンを空ける
        for (int w : waiting) m_lane[static_cast<size_t>(w)].clear();

        // 下半分: 親へ
        for (size_t pi = 0; pi < c.parents.size(); ++pi)
        {
            const std::string& ph = c.parents[pi];
            const int existing = findLane(ph);
            if (existing >= 0)
            {
                // すでに別のレーンが待っている親 → そこへ合流
                row.down.push_back({column, existing, m_color[static_cast<size_t>(existing)]});
                maxCol = (std::max)(maxCol, existing);
            }
            else if (pi == 0)
            {
                // 最初の親は自分のレーンを引き継ぐ（色も同じ）
                m_lane[static_cast<size_t>(column)] = ph;
                m_color[static_cast<size_t>(column)] = color;
                row.down.push_back({column, column, color});
            }
            else
            {
                const int lane = allocLane();
                m_lane[static_cast<size_t>(lane)] = ph;
                m_color[static_cast<size_t>(lane)] = m_nextColor++;
                row.down.push_back({column, lane, m_color[static_cast<size_t>(lane)]});
                maxCol = (std::max)(maxCol, lane);
            }
        }
        // 最初の親が既存レーンへ合流した場合、自分のレーンは空いたままになる（上で clear 済み）。
        // 先頭が空きのレーンに親を置けなかったとき（pi==0 が existing）でも、2 番目以降は allocLane が空きを使う。

        // 末尾の空きレーンを詰める
        while (!m_lane.empty() && m_lane.back().empty())
        {
            m_lane.pop_back();
            m_color.pop_back();
        }
        row.columnCount = maxCol + 1;
        out.push_back(std::move(row));
    }
}

std::vector<GraphRow> LayoutGraph(const std::vector<GitCommit>& commits)
{
    GraphBuilder gb;
    std::vector<GraphRow> rows;
    rows.reserve(commits.size());
    gb.Append(commits, rows);
    return rows;
}

} // namespace dx12e::githistory
