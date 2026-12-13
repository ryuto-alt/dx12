#include "project/GitOpsLogic.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace dx12e::gitops
{

namespace
{

std::string Lower(std::string_view s)
{
    std::string r(s);
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

std::string_view Trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }

std::string Ext(std::string_view path)
{
    const size_t slash = path.find_last_of("/\\");
    const std::string_view file = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    if (dot == std::string_view::npos) return {};
    return Lower(file.substr(dot + 1));
}

// 行ごとに分ける（改行コードは含めない）。戻り値の eol は元の改行（無ければ "\n"）。末尾が改行で終わっていたかも返す。
struct Lines
{
    std::vector<std::string> v;
    std::vector<std::string> eols;   // 行ごとの改行（"\n" / "\r\n" / 最終行に改行が無ければ ""）。混在していても行ごとに保つ
    std::string eol = "\n";          // 行を足すときに使う改行（最後に改行のある行のもの。無ければ最初に見つけたもの）

    void Add(const std::string& line)
    {
        if (!v.empty() && eols.back().empty()) eols.back() = eol;   // 最終行に改行を補ってから足す
        v.push_back(line);
        eols.push_back(eol);
    }
};

Lines SplitKeepEol(std::string_view text)
{
    Lines r;
    size_t pos = 0;
    bool eolSet = false;
    while (pos < text.size())
    {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            r.v.emplace_back(text.substr(pos));
            r.eols.emplace_back();
            break;
        }
        std::string_view line = text.substr(pos, nl - pos);
        std::string eol = "\n";
        if (!line.empty() && line.back() == '\r') { line.remove_suffix(1); eol = "\r\n"; }
        r.v.emplace_back(line);
        r.eols.push_back(eol);
        r.eol = eol;   // 最後に改行のあった行の改行を踏襲する
        eolSet = true;
        pos = nl + 1;
    }
    (void)eolSet;
    return r;
}

std::string Join(const Lines& l)
{
    std::string out;
    for (size_t i = 0; i < l.v.size(); ++i)
    {
        out += l.v[i];
        out += l.eols[i];
    }
    return out;
}

// 空白区切りのトークンに分ける（.gitattributes の行。引用符つきパターンは先頭トークンとして扱わない簡易版）
std::vector<std::string> Tokens(std::string_view line)
{
    std::vector<std::string> t;
    size_t i = 0;
    while (i < line.size())
    {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i >= line.size()) break;
        size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t') ++j;
        t.emplace_back(line.substr(i, j - i));
        i = j;
    }
    return t;
}

std::string JoinTokens(const std::vector<std::string>& t)
{
    std::string s;
    for (size_t i = 0; i < t.size(); ++i) { if (i) s += ' '; s += t[i]; }
    return s;
}

const std::string kWantedMerge = std::string("merge=") + kSceneMergeDriverName;

} // namespace

// ---------------------------------------------------------------- 破棄の退避

std::string DiscardStamp(int year, int month, int day, int hour, int minute, int second)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d", year, month, day, hour, minute, second);
    return buf;
}

bool IsSafeRelPath(std::string_view p)
{
    if (p.empty()) return false;
    if (p.front() == '/' || p.front() == '\\') return false;
    if (p.size() >= 2 && p[1] == ':') return false;
    size_t i = 0;
    while (i <= p.size())
    {
        size_t j = p.find_first_of("/\\", i);
        if (j == std::string_view::npos) j = p.size();
        const std::string_view seg = p.substr(i, j - i);
        if (seg == "..") return false;
        if (seg.find('\0') != std::string_view::npos) return false;
        i = j + 1;
    }
    return true;
}

bool IsSafeFilePath(std::string_view p)
{
    if (!IsSafeRelPath(p)) return false;
    if (p.back() == '/' || p.back() == '\\') return false;
    for (const char c : p)
        if (c == '*' || c == '?' || c == '[' || static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return false;
    size_t i = 0;
    while (i <= p.size())
    {
        size_t j = p.find_first_of("/\\", i);
        if (j == std::string_view::npos) j = p.size();
        const std::string_view seg = p.substr(i, j - i);
        if (seg == "." || seg.empty()) return false;   // "." / "./" / "a//b"
        i = j + 1;
    }
    return true;
}

std::string DiscardBackupRel(const std::string& stamp, const std::string& relPath)
{
    if (stamp.empty() || !IsSafeRelPath(relPath)) return {};
    std::string rel = relPath;
    for (char& c : rel) if (c == '\\') c = '/';
    return ".dx12/discarded/" + stamp + "/" + rel;
}

bool IsDiscardStampName(std::string_view n)
{
    // YYYYMMDD_HHMMSS または YYYYMMDD_HHMMSS_N
    if (n.size() < 15) return false;
    for (size_t i = 0; i < 15; ++i)
    {
        if (i == 8) { if (n[i] != '_') return false; }
        else if (!std::isdigit(static_cast<unsigned char>(n[i]))) return false;
    }
    if (n.size() == 15) return true;
    if (n[15] != '_' || n.size() < 17) return false;
    for (size_t i = 16; i < n.size(); ++i) if (!std::isdigit(static_cast<unsigned char>(n[i]))) return false;
    return true;
}

std::vector<std::string> DiscardSetsToPrune(std::vector<std::string> names, size_t keep)
{
    names.erase(std::remove_if(names.begin(), names.end(), [](const std::string& s) { return !IsDiscardStampName(s); }), names.end());
    std::sort(names.begin(), names.end());   // 日時の文字列順 = 古い順
    std::vector<std::string> out;
    if (names.size() > keep) out.assign(names.begin(), names.end() - static_cast<std::ptrdiff_t>(keep));
    return out;
}

// ---------------------------------------------------------------- スタッシュ

std::string StashMessage(const std::string& branch, const std::string& stamp, const std::string& worktree)
{
    std::string m = "uno: " + (branch.empty() ? std::string("(detached)") : branch) + " " + stamp;
    if (!worktree.empty()) m += " [wt:" + worktree + "]";
    return m;
}

std::string StashUserMessage(std::string_view gs)
{
    std::string_view s = Trim(gs);
    if (StartsWith(s, "On ") || StartsWith(s, "WIP on "))
    {
        const size_t c = s.find(": ");
        if (c != std::string_view::npos) return std::string(Trim(s.substr(c + 2)));
    }
    return std::string(s);
}

std::vector<StashEntry> ParseStashList(std::string_view z)
{
    std::vector<std::string_view> tok;
    size_t pos = 0;
    while (pos <= z.size())
    {
        size_t nul = z.find('\0', pos);
        if (nul == std::string_view::npos)
        {
            if (pos < z.size()) tok.push_back(z.substr(pos));
            break;
        }
        tok.push_back(z.substr(pos, nul - pos));
        pos = nul + 1;
    }
    std::vector<StashEntry> out;
    for (size_t i = 0; i + 4 <= tok.size(); i += 4)
    {
        StashEntry e;
        e.sha = std::string(Trim(tok[i]));
        e.ref = std::string(Trim(tok[i + 1]));
        e.message = std::string(tok[i + 2]);
        e.userMessage = StashUserMessage(e.message);
        e.time = std::atoll(std::string(Trim(tok[i + 3])).c_str());
        e.uno = StartsWith(e.userMessage, "uno: ");
        if (!e.sha.empty()) out.push_back(std::move(e));
    }
    return out;
}

int FindStashIndex(const std::vector<StashEntry>& list, std::string_view sha)
{
    if (sha.size() < 7) return -1;
    for (size_t i = 0; i < list.size(); ++i)
        if (StartsWith(list[i].sha, sha)) return static_cast<int>(i);
    return -1;
}

int FindStashByMessage(const std::vector<StashEntry>& list, std::string_view userMessage)
{
    for (size_t i = 0; i < list.size(); ++i)
        if (list[i].userMessage == userMessage) return static_cast<int>(i);
    return -1;
}

// ---------------------------------------------------------------- マージドライバ

std::string BuildMergeDriverCommand(const std::string& exePath)
{
    if (exePath.empty()) return {};
    std::string p = exePath;
    for (char& c : p) if (c == '\\') c = '/';
    for (char c : p)
        if (c == '"' || c == '$' || c == '`' || c == '\n' || c == '\r' || c == '%') return {};
    return "\"" + p + "\" --git-merge-scene %O %A %B %P";
}

bool MergeDriverNeedsUpdate(std::string_view current, std::string_view wanted)
{
    return Trim(current) != Trim(wanted);
}

std::vector<std::string> SceneMergeAttributeLines(const std::string& prefix)
{
    if (prefix.empty())
        return { "assets/scenes/**/*.json " + kWantedMerge, "*.prefab " + kWantedMerge };
    return { prefix + "assets/scenes/**/*.json " + kWantedMerge, prefix + "**/*.prefab " + kWantedMerge };
}

std::string ApplySceneMergeAttributes(std::string_view existing, const std::string& prefix, std::vector<std::string>* foreign, unsigned skipMask)
{
    Lines l = SplitKeepEol(existing);
    unsigned lineNo = 0;
    for (const std::string& want : SceneMergeAttributeLines(prefix))
    {
        if (skipMask & (1u << lineNo++)) continue;
        const std::vector<std::string> wt = Tokens(want);
        bool found = false;
        // 同じパターンの行が複数あるときは最後の行が効く（git は後の行が勝つ）ので、最後の行を見る
        for (size_t k = l.v.size(); k-- > 0;)
        {
            std::vector<std::string> t = Tokens(l.v[k]);
            if (t.empty() || t[0][0] == '#' || t[0] != wt[0]) continue;
            found = true;
            bool hasMerge = false;
            bool alien = false;
            for (size_t i = 1; i < t.size(); ++i)
            {
                if (t[i] == kWantedMerge) { hasMerge = true; continue; }
                if (StartsWith(t[i], "merge=") || t[i] == "merge" || t[i] == "-merge" || t[i] == "!merge")
                {
                    hasMerge = true;
                    alien = true;
                    if (foreign) foreign->push_back(wt[0] + " " + t[i]);
                }
            }
            if (!hasMerge)
            {
                t.push_back(kWantedMerge);
                l.v[k] = JoinTokens(t);   // 行の改行（eols[k]）はそのまま
            }
            (void)alien;   // 別の設定が付いている行は触らない（merge=lfs など）
            break;
        }
        if (!found) l.Add(want);
    }
    return Join(l);
}

std::string RemoveSceneMergeAttributes(std::string_view existing)
{
    const Lines l = SplitKeepEol(existing);
    Lines out;
    out.eol = l.eol;
    for (size_t k = 0; k < l.v.size(); ++k)
    {
        std::vector<std::string> t = Tokens(l.v[k]);
        if (t.empty() || t[0][0] == '#') { out.v.push_back(l.v[k]); out.eols.push_back(l.eols[k]); continue; }
        bool had = false;
        std::vector<std::string> keep;
        keep.push_back(t[0]);
        for (size_t i = 1; i < t.size(); ++i)
        {
            if (t[i] == kWantedMerge) { had = true; continue; }
            keep.push_back(t[i]);
        }
        if (!had) { out.v.push_back(l.v[k]); out.eols.push_back(l.eols[k]); continue; }
        if (keep.size() > 1) { out.v.push_back(JoinTokens(keep)); out.eols.push_back(l.eols[k]); }   // ほかの属性が残るなら行は残す
    }
    return Join(out);
}

bool HasSceneMergeAttributes(std::string_view existing, const std::string& prefix)
{
    const Lines l = SplitKeepEol(existing);
    for (const std::string& want : SceneMergeAttributeLines(prefix))
    {
        const std::vector<std::string> wt = Tokens(want);
        bool ok = false;
        // 後の行が前の行を上書きするので、同じパターンの最後の行だけを見る
        for (size_t k = l.v.size(); k-- > 0;)
        {
            const std::vector<std::string> t = Tokens(l.v[k]);
            if (t.empty() || t[0] != wt[0]) continue;
            for (size_t i = 1; i < t.size(); ++i) if (t[i] == kWantedMerge) ok = true;
            break;
        }
        if (!ok) return false;
    }
    return true;
}

std::string MergeDriverExePath(std::string_view command)
{
    std::string_view s = Trim(command);
    if (s.empty() || s.front() != '"') return {};
    const size_t e = s.find('"', 1);
    if (e == std::string_view::npos) return {};
    return std::string(s.substr(1, e - 1));
}

std::string RepoRelToProjectRel(const std::string& prefix, const std::string& repoRel)
{
    if (prefix.empty()) return repoRel;
    if (repoRel.size() > prefix.size() && repoRel.compare(0, prefix.size(), prefix) == 0) return repoRel.substr(prefix.size());
    return {};
}

std::string ProjectRelToRepoRel(const std::string& prefix, const std::string& projectRel) { return prefix + projectRel; }

DiscardSizeVerdict JudgeDiscardSize(std::uint64_t bytes)
{
    return bytes > kDiscardConfirmBytes ? DiscardSizeVerdict::NeedConfirm : DiscardSizeVerdict::Ok;
}

bool HasFreeSpaceFor(std::uint64_t needBytes, std::uint64_t freeBytes)
{
    return freeBytes >= needBytes && freeBytes - needBytes >= kDiscardFreeMarginBytes;
}

std::vector<std::string> DiscardSetsToPruneBySize(std::vector<DiscardSetSize> sets, std::uint64_t capBytes)
{
    sets.erase(std::remove_if(sets.begin(), sets.end(), [](const DiscardSetSize& s) { return !IsDiscardStampName(s.name); }), sets.end());
    std::sort(sets.begin(), sets.end(), [](const DiscardSetSize& a, const DiscardSetSize& b) { return a.name < b.name; });
    std::uint64_t total = 0;
    for (const auto& s : sets) total += s.bytes;
    std::vector<std::string> out;
    // 古い順に消す。いちばん新しい回（今作った退避）は消さない
    for (size_t i = 0; i + 1 < sets.size() && total > capBytes; ++i)
    {
        out.push_back(sets[i].name);
        total -= sets[i].bytes;
    }
    return out;
}

std::string StashBranchOf(std::string_view userMessage)
{
    if (!StartsWith(userMessage, "uno: ")) return {};
    std::string_view rest = userMessage.substr(5);
    const size_t sp = rest.find(' ');
    const std::string b(sp == std::string_view::npos ? rest : rest.substr(0, sp));
    return b == "(detached)" ? std::string() : b;
}

std::string StashWorktreeOf(std::string_view userMessage)
{
    const size_t p = userMessage.rfind(" [wt:");
    if (p == std::string_view::npos || userMessage.empty() || userMessage.back() != ']') return {};
    return std::string(userMessage.substr(p + 5, userMessage.size() - p - 6));
}

// ---------------------------------------------------------------- name-status

std::vector<NameStatus> ParseNameStatusZ(std::string_view z)
{
    std::vector<std::string_view> tok;
    size_t pos = 0;
    while (pos < z.size())
    {
        size_t nul = z.find('\0', pos);
        if (nul == std::string_view::npos) { tok.push_back(z.substr(pos)); break; }
        tok.push_back(z.substr(pos, nul - pos));
        pos = nul + 1;
    }
    std::vector<NameStatus> out;
    for (size_t i = 0; i < tok.size();)
    {
        std::string_view st = tok[i];
        if (st.empty()) { ++i; continue; }
        NameStatus ns;
        ns.status = st[0];
        if (st.size() > 1) ns.score = std::atoi(std::string(st.substr(1)).c_str());
        if (ns.status == 'R' || ns.status == 'C')
        {
            if (i + 2 >= tok.size()) break;
            ns.oldPath = std::string(tok[i + 1]);
            ns.path = std::string(tok[i + 2]);
            i += 3;
        }
        else
        {
            if (i + 1 >= tok.size()) break;
            ns.path = std::string(tok[i + 1]);
            i += 2;
        }
        out.push_back(std::move(ns));
    }
    return out;
}

// ---------------------------------------------------------------- 種別

bool IsImagePath(std::string_view relPath)
{
    const std::string e = Ext(relPath);
    static const char* kImg[] = {"png", "jpg", "jpeg", "tga", "dds", "bmp", "hdr", "gif"};
    for (const char* x : kImg) if (e == x) return true;
    return false;
}

DiffKind ClassifyDiffPath(std::string_view relPath)
{
    std::string p(relPath);
    for (char& c : p) if (c == '\\') c = '/';
    const std::string e = Ext(p);
    if (e == "prefab") return DiffKind::Scene;
    if (e == "json" && (StartsWith(p, "assets/scenes/") || p.find("/assets/scenes/") != std::string::npos)) return DiffKind::Scene;
    if (IsImagePath(p)) return DiffKind::Image;
    if (gitparse::IsTextLikePath(p)) return DiffKind::Text;
    return DiffKind::Other;
}

// ---------------------------------------------------------------- 印

char MarkFor(const gitparse::GitStatusEntry& e)
{
    if (e.kind == gitparse::StatusKind::Untracked) return '?';
    if (e.kind == gitparse::StatusKind::Unmerged) return 'U';
    if (e.x == 'D' || e.y == 'D') return 'D';
    if (e.x == 'R' || e.y == 'R' || e.kind == gitparse::StatusKind::Renamed) return 'R';
    if (e.x == 'A') return 'A';
    return 'M';
}

int MarkRank(char m)
{
    switch (m)
    {
    case 'U': return 6;
    case 'D': return 5;
    case 'M': return 4;
    case 'R': return 3;
    case 'A': return 2;
    case '?': return 1;
    default:  return 0;
    }
}

MarkMap BuildMarks(const std::vector<gitparse::GitStatusEntry>& entries)
{
    MarkMap m;
    for (const auto& e : entries)
    {
        if (e.kind == gitparse::StatusKind::Ignored) continue;
        const char mk = MarkFor(e);
        m.files[e.path] = mk;
        size_t slash = e.path.find('/');
        while (slash != std::string::npos)
        {
            const std::string dir = e.path.substr(0, slash);
            auto it = m.dirs.find(dir);
            if (it == m.dirs.end()) m.dirs.emplace(dir, mk);
            else if (MarkRank(mk) > MarkRank(it->second)) it->second = mk;
            slash = e.path.find('/', slash + 1);
        }
    }
    return m;
}

// ---------------------------------------------------------------- ステータスバー

BranchBadge MakeBranchBadge(const gitparse::GitStatusSnapshot& s)
{
    BranchBadge b;
    if (s.branch.detached)
        b.name = "(HEAD " + s.branch.oid.substr(0, 7) + ")";
    else if (!s.branch.head.empty())
        b.name = s.branch.head;
    else
        b.name = "(未コミット)";
    b.changes = static_cast<int>(s.entries.size());
    if (s.branch.hasAheadBehind)
    {
        b.ahead = s.branch.ahead;
        b.behind = s.branch.behind;
    }
    return b;
}

std::string BadgeText(const BranchBadge& b)
{
    std::string t = b.name;
    if (b.changes > 0) t += "  ●" + std::to_string(b.changes);
    if (b.ahead > 0 || b.behind > 0)
    {
        t += " ";
        if (b.ahead > 0) t += " ↑" + std::to_string(b.ahead);
        if (b.behind > 0) t += " ↓" + std::to_string(b.behind);
    }
    return t;
}

} // namespace dx12e::gitops
