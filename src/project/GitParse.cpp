#include "project/GitParse.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

namespace dx12e::gitparse
{

namespace
{

// 先頭から n 個の空白区切りの項目を fields へ取り、残り（パス。空白を含みうる）を rest へ返す。
// 項目が足りなければ false。
bool SplitFields(std::string_view line, size_t n, std::vector<std::string_view>& fields, std::string_view& rest)
{
    fields.clear();
    size_t pos = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const size_t sp = line.find(' ', pos);
        if (sp == std::string_view::npos) return false;
        fields.push_back(line.substr(pos, sp - pos));
        pos = sp + 1;
    }
    rest = line.substr(pos);
    return true;
}

bool IsConflictXY(char x, char y)
{
    return x == 'U' || y == 'U' || (x == 'A' && y == 'A') || (x == 'D' && y == 'D');
}

char RawToUi(char x, char y)
{
    if (x == 'R' || y == 'R') return 'R';
    char raw = (x != '.' && x != ' ') ? x : y;
    switch (raw)
    {
        case 'A': case 'C': case '?': return 'A';
        case 'D': return 'D';
        default:  return 'M';   // M / T / その他
    }
}

std::string ToLower(std::string_view s)
{
    std::string r(s);
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

bool Has(const std::string& hay, const char* needle)
{
    return hay.find(needle) != std::string::npos;
}

std::string_view TrimBoth(std::string_view s)
{
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

} // namespace

GitStatusSnapshot ParseStatusV2(std::string_view z)
{
    GitStatusSnapshot snap;

    // NUL で分ける。末尾の空要素（最後の NUL の後ろ）は捨てる。
    std::vector<std::string_view> recs;
    size_t pos = 0;
    while (pos < z.size())
    {
        size_t nul = z.find('\0', pos);
        if (nul == std::string_view::npos) { recs.push_back(z.substr(pos)); break; }
        recs.push_back(z.substr(pos, nul - pos));
        pos = nul + 1;
    }

    std::vector<std::string_view> f;
    std::string_view rest;
    for (size_t i = 0; i < recs.size(); ++i)
    {
        std::string_view r = recs[i];
        if (r.empty()) continue;

        if (r[0] == '#')
        {
            // "# branch.oid <v>" など
            auto value = [&](std::string_view key) -> std::string_view {
                return r.substr(key.size());
            };
            if (r.rfind("# branch.oid ", 0) == 0)
            {
                std::string_view v = value("# branch.oid ");
                if (v == "(initial)") { snap.branch.initial = true; snap.branch.oid.clear(); }
                else snap.branch.oid = std::string(v);
            }
            else if (r.rfind("# branch.head ", 0) == 0)
            {
                std::string_view v = value("# branch.head ");
                if (v == "(detached)") { snap.branch.detached = true; snap.branch.head.clear(); }
                else snap.branch.head = std::string(v);
            }
            else if (r.rfind("# branch.upstream ", 0) == 0)
            {
                snap.branch.upstream = std::string(value("# branch.upstream "));
                snap.branch.hasUpstream = !snap.branch.upstream.empty();
            }
            else if (r.rfind("# branch.ab ", 0) == 0)
            {
                // "+3 -1"
                std::string_view v = value("# branch.ab ");
                const size_t sp = v.find(' ');
                if (sp != std::string_view::npos && v.size() > sp + 2 && v[0] == '+' && v[sp + 1] == '-')
                {
                    try
                    {
                        snap.branch.ahead  = std::stoi(std::string(v.substr(1, sp - 1)));
                        snap.branch.behind = std::stoi(std::string(v.substr(sp + 2)));
                        snap.branch.hasAheadBehind = true;
                    }
                    catch (...) {}
                }
            }
            continue;
        }

        GitStatusEntry e;
        if (r[0] == '1' && r.size() > 1 && r[1] == ' ')
        {
            if (!SplitFields(r, 8, f, rest) || f[1].size() != 2) continue;
            e.x = f[1][0]; e.y = f[1][1];
            e.path = std::string(rest);
            e.kind = StatusKind::Ordinary;
            e.staged = (e.x != '.');
            e.uiStatus = RawToUi(e.x, e.y);
        }
        else if (r[0] == '2' && r.size() > 1 && r[1] == ' ')
        {
            if (!SplitFields(r, 9, f, rest) || f[1].size() != 2) continue;
            e.x = f[1][0]; e.y = f[1][1];
            e.path = std::string(rest);
            if (i + 1 < recs.size()) e.origPath = std::string(recs[++i]);   // 次の NUL 区切りが元のパス
            e.kind = StatusKind::Renamed;
            e.staged = (e.x != '.');
            e.uiStatus = RawToUi(e.x, e.y);
        }
        else if (r[0] == 'u' && r.size() > 1 && r[1] == ' ')
        {
            if (!SplitFields(r, 10, f, rest) || f[1].size() != 2) continue;
            e.x = f[1][0]; e.y = f[1][1];
            e.path = std::string(rest);
            e.kind = StatusKind::Unmerged;
            e.staged = false;
            e.uiStatus = 'U';
            snap.conflicts.push_back(e.path);
        }
        else if (r[0] == '?' && r.size() > 2 && r[1] == ' ')
        {
            e.x = '?'; e.y = '?';
            e.path = std::string(r.substr(2));
            e.kind = StatusKind::Untracked;
            e.staged = false;
            e.uiStatus = 'A';
        }
        else if (r[0] == '!' && r.size() > 2 && r[1] == ' ')
        {
            continue;   // 無視ファイルは一覧に出さない
        }
        else
        {
            continue;   // 知らない行は読み飛ばす
        }

        // 念のため: 通常行でも XY が競合の組み合わせなら競合として扱う（git は u 行で返すので通常は来ない）
        if (e.kind != StatusKind::Unmerged && e.kind != StatusKind::Untracked && IsConflictXY(e.x, e.y))
        {
            e.kind = StatusKind::Unmerged;
            e.uiStatus = 'U';
            e.staged = false;
            snap.conflicts.push_back(e.path);
        }
        snap.entries.push_back(std::move(e));
    }
    return snap;
}

std::string QuoteWindowsArg(std::string_view arg)
{
    if (!arg.empty() && arg.find_first_of(" \t\n\v\r\"") == std::string_view::npos)
        return std::string(arg);

    std::string out;
    out.push_back('"');
    for (auto it = arg.begin();; ++it)
    {
        size_t backslashes = 0;
        while (it != arg.end() && *it == '\\') { ++it; ++backslashes; }

        if (it == arg.end())
        {
            // 閉じ " の直前の \ は 2 倍にする
            out.append(backslashes * 2, '\\');
            break;
        }
        if (*it == '"')
        {
            // " の直前の \ は 2 倍にして、" 自体を \" にする
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
        }
        else
        {
            out.append(backslashes, '\\');
            out.push_back(*it);
        }
    }
    out.push_back('"');
    return out;
}

std::string BuildCommandLine(std::string_view exe, const std::vector<std::string>& args)
{
    std::string cmd = QuoteWindowsArg(exe);
    for (const std::string& a : args)
    {
        cmd.push_back(' ');
        cmd += QuoteWindowsArg(a);
    }
    return cmd;
}

PushErrorKind ClassifyPushError(std::string_view output)
{
    if (TrimBoth(output).empty()) return PushErrorKind::None;
    const std::string s = ToLower(output);

    if (Has(s, "gh001") || Has(s, "large files detected") || Has(s, "file size limit")
        || Has(s, "exceeds github's file size"))
        return PushErrorKind::LargeFile;

    if (Has(s, "non-fast-forward") || Has(s, "fetch first") || Has(s, "updates were rejected because")
        || Has(s, "tip of your current branch is behind"))
        return PushErrorKind::NonFastForward;

    if (Has(s, "has no upstream branch") || Has(s, "no upstream configured")
        || Has(s, "no configured push destination"))
        return PushErrorKind::NoUpstream;

    if (Has(s, "authentication failed") || Has(s, "could not read username") || Has(s, "could not read password")
        || Has(s, "permission denied") || Has(s, "invalid username or password")
        || Has(s, "returned error: 403") || Has(s, "returned error: 401")
        || Has(s, "support for password authentication was removed")
        || Has(s, "terminal prompts disabled") || Has(s, "repository not found")
        || Has(s, "write access to repository not granted"))
        return PushErrorKind::Auth;

    if (Has(s, "could not resolve host") || Has(s, "failed to connect") || Has(s, "connection timed out")
        || Has(s, "connection refused") || Has(s, "connection reset") || Has(s, "network is unreachable")
        || Has(s, "operation timed out") || Has(s, "the remote end hung up unexpectedly")
        || Has(s, "early eof") || Has(s, "rpc failed"))
        return PushErrorKind::Network;

    if (Has(s, "error:") || Has(s, "fatal:") || Has(s, "rejected") || Has(s, "failed"))
        return PushErrorKind::Other;
    return PushErrorKind::None;
}

std::string MergeGitattributes(std::string_view existing, const std::vector<std::string>& wantedLines)
{
    // 既存の行を、前後の空白と \r を無視した形で集める
    std::set<std::string, std::less<>> have;
    {
        size_t pos = 0;
        while (pos <= existing.size())
        {
            size_t nl = existing.find('\n', pos);
            std::string_view line = existing.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
            std::string_view t = TrimBoth(line);
            if (!t.empty()) have.insert(std::string(t));
            if (nl == std::string_view::npos) break;
            pos = nl + 1;
        }
    }

    std::vector<std::string> add;
    for (const std::string& w : wantedLines)
    {
        std::string_view t = TrimBoth(w);
        if (t.empty()) continue;
        if (have.find(t) != have.end()) continue;
        have.insert(std::string(t));
        add.emplace_back(t);
    }
    if (add.empty()) return std::string(existing);

    const char* eol = (existing.find("\r\n") != std::string_view::npos) ? "\r\n" : "\n";
    std::string out(existing);
    if (!out.empty() && out.back() != '\n') out += eol;
    for (const std::string& a : add) { out += a; out += eol; }
    return out;
}

const std::vector<std::string>& DefaultLfsPatterns()
{
    static const std::vector<std::string> kPatterns = {
        "*.png", "*.jpg", "*.jpeg", "*.tga", "*.dds", "*.ktx2", "*.hdr", "*.exr", "*.psd",
        "*.wav", "*.ogg", "*.mp3", "*.flac",
        "*.glb", "*.fbx", "*.blend", "*.bin",
        "*.hf", "*.smsh", "*.splat", "*.unopak", "*.pak",
        "*.mp4", "*.ttf", "*.otf",
    };
    return kPatterns;
}

bool IsSafeLfsPattern(std::string_view p)
{
    if (p.empty() || p.size() > 260 || p.front() == '#' || p.front() == '!') return false;
    for (const char c : p)
        if (static_cast<unsigned char>(c) <= 0x20 || c == 0x7f || c == '"') return false;
    return true;
}

std::string LfsAttributeLine(std::string_view pattern)
{
    for (const char c : pattern)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return std::string();   // 1 行に収まらない物は書かない
    return std::string(pattern) + " filter=lfs diff=lfs merge=lfs -text";
}

std::vector<std::string> ParseLfsPatterns(std::string_view gitattributes)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= gitattributes.size())
    {
        size_t nl = gitattributes.find('\n', pos);
        std::string_view line = TrimBoth(gitattributes.substr(
            pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        if (!line.empty() && line[0] != '#')
        {
            // 空白（またはタブ）で区切る。最初がパターン、残りが属性。
            std::vector<std::string> tok;
            size_t p = 0;
            if (line[0] == '"')
            {
                // 空白を含むパターンは C 形式の "..." で書かれる。閉じる " までを 1 つ目として読む（\\ と \" を戻す）
                std::string pat;
                size_t q = 1;
                bool closed = false;
                for (; q < line.size(); ++q)
                {
                    if (line[q] == '\\' && q + 1 < line.size()) { pat += line[++q]; continue; }
                    if (line[q] == '"') { closed = true; ++q; break; }
                    pat += line[q];
                }
                if (closed) { tok.push_back(std::move(pat)); p = q; }
            }
            while (p < line.size())
            {
                while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
                size_t q = p;
                while (q < line.size() && line[q] != ' ' && line[q] != '\t') ++q;
                if (q > p) tok.emplace_back(line.substr(p, q - p));
                p = q;
            }
            if (tok.size() >= 2)
            {
                bool lfs = false;
                for (size_t i = 1; i < tok.size(); ++i)
                    if (tok[i] == "filter=lfs") { lfs = true; break; }
                if (lfs)
                {
                    std::string pat(tok[0]);
                    if (std::find(out.begin(), out.end(), pat) == out.end()) out.push_back(std::move(pat));
                }
            }
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return out;
}

std::vector<std::string> ParseCheckAttrLfsPaths(std::string_view z)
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
    std::vector<std::string> out;
    for (size_t i = 0; i + 2 < tok.size(); i += 3)
    {
        if (tok[i + 1] == "filter" && tok[i + 2] == "lfs") out.emplace_back(tok[i]);
    }
    return out;
}

std::string EscapeGitattributesPattern(std::string_view literalPath)
{
    std::string out;
    out.reserve(literalPath.size() + 4);
    for (size_t i = 0; i < literalPath.size(); ++i)
    {
        const char c = literalPath[i];
        // 先頭の # は注釈、! は否定になるので打ち消す
        if (i == 0 && (c == '#' || c == '!')) out += '\\';
        if (c == '*' || c == '?' || c == '[' || c == '\\') out += '\\';
        out += c;
    }
    bool quote = false;
    for (char c : out) if (c == ' ' || c == '\t' || c == '"') { quote = true; break; }
    if (!quote) return out;
    std::string q = "\"";
    for (char c : out)
    {
        if (c == '\\' || c == '"') q += '\\';
        q += c;
    }
    q += '"';
    return q;
}

bool IsTextLikePath(std::string_view path)
{
    const size_t slash = path.find_last_of("/\\");
    const std::string_view file = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    if (dot == std::string_view::npos || dot + 1 >= file.size()) return false;
    const std::string ext = ToLower(file.substr(dot + 1));
    static const char* kText[] = {
        "json", "prefab", "lua", "dxmat", "dxseq", "md", "txt", "xml", "yaml", "yml", "toml", "ini", "cfg",
        "hlsl", "hlsli", "glsl", "h", "hpp", "c", "cpp", "cs", "py", "js", "ts", "csv", "tsv", "obj", "gltf",
        "mtl", "uianim", "spranim", "animfsm", "terrainlayers", "html", "css",
    };
    for (const char* e : kText)
        if (ext == e) return true;
    return false;
}

std::string LfsPatternForFile(std::string_view relPath)
{
    const size_t slash = relPath.find_last_of("/\\");
    const std::string_view file = slash == std::string_view::npos ? relPath : relPath.substr(slash + 1);
    const size_t dot = file.find_last_of('.');
    const bool noExt = dot == std::string_view::npos || dot + 1 >= file.size();
    if (noExt || IsTextLikePath(relPath))
    {
        std::string p(relPath);
        for (char& c : p) if (c == '\\') c = '/';
        return EscapeGitattributesPattern("/" + p);
    }
    // 先頭の * はワイルドカードとして残し、拡張子の部分だけエスケープする（空白を含むときは全体を引用符で囲む）
    const std::string ext = EscapeGitattributesPattern(std::string(file.substr(dot)));
    if (!ext.empty() && ext.front() == '"') return "\"*" + ext.substr(1);
    return "*" + ext;
}

std::vector<GitBranchRef> ParseBranchRefs(std::string_view out)
{
    static const std::string_view kHeads = "refs/heads/";
    static const std::string_view kOrigin = "refs/remotes/origin/";
    std::vector<GitBranchRef> refs;
    size_t pos = 0;
    while (pos <= out.size())
    {
        const size_t nl = out.find('\n', pos);
        std::string_view line = TrimBoth(out.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos));
        pos = nl == std::string_view::npos ? out.size() + 1 : nl + 1;
        if (line.empty()) continue;
        bool local = false;
        std::string_view name;
        if (line.substr(0, kHeads.size()) == kHeads) { local = true; name = line.substr(kHeads.size()); }
        else if (line.substr(0, kOrigin.size()) == kOrigin) name = line.substr(kOrigin.size());
        else continue;
        if (name.empty() || (!local && name == "HEAD")) continue;
        auto it = std::find_if(refs.begin(), refs.end(), [&](const GitBranchRef& r) { return r.name == name; });
        if (it == refs.end()) { refs.push_back({ std::string(name), false, false }); it = refs.end() - 1; }
        (local ? it->local : it->remote) = true;
    }
    return refs;
}

std::string MergeRefFor(const std::vector<GitBranchRef>& refs, std::string_view name)
{
    for (const GitBranchRef& r : refs)
        if (r.name == name)
            return (!r.local && r.remote) ? "origin/" + r.name : r.name;
    return std::string(name);
}

std::vector<std::string> SplitSearchPath(std::string_view list)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= list.size())
    {
        const size_t semi = list.find(';', pos);
        std::string_view e = TrimBoth(list.substr(pos, semi == std::string_view::npos ? std::string_view::npos : semi - pos));
        pos = semi == std::string_view::npos ? list.size() + 1 : semi + 1;
        if (e.size() >= 2 && e.front() == '"' && e.back() == '"') e = e.substr(1, e.size() - 2);
        if (e.empty() || e == "." || e == ".\\" || e == "./") continue;
        // 絶対パスだけ（"C:\..." または "\\server\..."）。ドライブ無しの相対・"\foo"（現在のドライブ）は捨てる
        const bool drive = e.size() >= 3 && std::isalpha(static_cast<unsigned char>(e[0])) && e[1] == ':' && (e[2] == '\\' || e[2] == '/');
        const bool unc   = e.size() >= 3 && e[0] == '\\' && e[1] == '\\';
        if (!drive && !unc) continue;
        out.emplace_back(e);
    }
    return out;
}

bool ConfigValueIsSet(std::string_view output)
{
    return output.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

std::string RepoNameFromUrl(const std::string& url)
{
    std::string u = url;
    while (!u.empty() && (u.back() == '\n' || u.back() == '\r' || u.back() == ' ' || u.back() == '/' || u.back() == '\\'))
        u.pop_back();
    if (u.size() > 4 && u.compare(u.size() - 4, 4, ".git") == 0)
        u.erase(u.size() - 4);
    size_t slash = u.find_last_of("/\\:");   // '\' はローカルパス（C:\repos\proj.git）のため
    return (slash == std::string::npos) ? u : u.substr(slash + 1);
}

std::string ToWebUrl(const std::string& remoteUrl)
{
    std::string u = remoteUrl;
    size_t b = u.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = u.find_last_not_of(" \t\r\n");
    u = u.substr(b, e - b + 1);

    static const std::string kPrefixes[] = {
        "git@github.com:", "https://github.com/", "http://github.com/", "ssh://git@github.com/"
    };
    std::string path;
    for (const auto& prefix : kPrefixes)
    {
        if (u.compare(0, prefix.size(), prefix) == 0)
        {
            path = u.substr(prefix.size());
            break;
        }
    }
    if (path.empty()) return "";

    while (!path.empty() && path.back() == '/')
        path.pop_back();
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".git") == 0)
        path.erase(path.size() - 4);
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    if (path.empty()) return "";
    return "https://github.com/" + path;
}

bool IsValidBranchName(const std::string& name)
{
    if (name.empty()) return false;
    if (name.front() == '-' || name.front() == '.' || name.front() == '/') return false;
    if (name.back()  == '.' || name.back()  == '/') return false;
    if (name.size() >= 5 && name.compare(name.size() - 5, 5, ".lock") == 0) return false;
    if (name.find("..") != std::string::npos) return false;
    if (name.find("@{") != std::string::npos) return false;
    for (unsigned char c : name)
    {
        if (c <= 0x20 || c == 0x7F) return false;
        if (std::strchr("~^:?*[\\\"", static_cast<char>(c)) != nullptr) return false;
    }
    return true;
}

bool IsSafeGitArgument(std::string_view value)
{
    if (value.empty() || value.front() == '-') return false;
    for (unsigned char c : value)
        if (c < 0x20 || c == 0x7F) return false;
    return true;
}

SizeVerdict ClassifyFileSize(std::uint64_t bytes)
{
    if (bytes >= kLargeFileBlockBytes) return SizeVerdict::Block;
    if (bytes >= kLargeFileWarnBytes)  return SizeVerdict::Warn;
    return SizeVerdict::Ok;
}

} // namespace dx12e::gitparse
