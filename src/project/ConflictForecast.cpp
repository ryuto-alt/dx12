#include "project/ConflictForecast.h"
#include "project/GitIntegration.h"
#include "core/SafeRemove.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace dx12e::conflictforecast
{

namespace
{
std::string Lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string Norm(std::string s)
{
    std::replace(s.begin(), s.end(), '\\', '/');
    return Lower(std::move(s));
}
std::string Trim(const std::string& s)
{
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}
fs::path PathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

constexpr std::uint64_t kLimitBytes = 32ull * 1024 * 1024;

struct Side
{
    bool        present = false;
    bool        tooLarge = false;   // 大きすぎて読んでいない（text は空）
    std::string text;
};

GitRunOptions Opts(const std::atomic<bool>* cancel)
{
    GitRunOptions o;
    o.timeoutMs = 120000;
    o.cancel = cancel;
    o.optionalLocks = false;
    return o;
}

std::vector<std::string> SplitNul(const std::string& z)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < z.size())
    {
        size_t e = z.find('\0', pos);
        if (e == std::string::npos) e = z.size();
        if (e > pos) out.push_back(z.substr(pos, e - pos));
        pos = e + 1;
    }
    return out;
}

Side ShowSide(const std::string& root, const std::string& rev, const std::string& path, const std::atomic<bool>* cancel)
{
    Side s;
    // 先に大きさだけ見る（巨大なファイルを読み込まずに判断する）
    GitResult sz = GitIntegration::RunGitArgs(root, { "cat-file", "-s", rev + ":" + path }, Opts(cancel));
    if (!sz.ok()) return s;   // 無い
    s.present = true;
    if (std::strtoull(Trim(sz.out).c_str(), nullptr, 10) > kLimitBytes) { s.tooLarge = true; return s; }
    GitResult r = GitIntegration::RunGitArgs(root, { "show", rev + ":" + path }, Opts(cancel));
    if (r.ok()) s.text = std::move(r.out); else s.present = false;
    return s;
}

Side DiskSide(const std::string& root, const std::string& path)
{
    Side s;
    std::error_code ec;
    const fs::path p = PathOf(root) / PathOf(path);
    if (!fs::is_regular_file(p, ec)) return s;
    s.present = true;
    const std::uint64_t size = fs::file_size(p, ec);
    if (!ec && size > kLimitBytes) { s.tooLarge = true; return s; }
    // 手元の版は、作業ツリーの生のバイトではなく「git が保存する形」（改行の変換・LFS のポインタ化を通した後）で比べる。
    // 生のバイトだと、CRLF のチェックアウトや LFS のファイルが相手の版と必ず違って見えて、偽の競合になる。
    if (!NormalizedWorkTreeText(root, path, s.text, nullptr))
    {
        std::ifstream f(p, std::ios::binary);
        if (!f) { s.present = false; return s; }
        std::ostringstream ss;
        ss << f.rdbuf();
        s.text = ss.str();
    }
    return s;
}

bool IsJsonPath(const std::string& path)
{
    const std::string l = Lower(path);
    return l.size() > 5 && (l.compare(l.size() - 5, 5, ".json") == 0 || (l.size() > 7 && l.compare(l.size() - 7, 7, ".prefab") == 0));
}

bool IsBinary(const std::string& t) { return t.find('\0') != std::string::npos; }

FileForecast JudgeFile(const std::string& root, const std::string& path, const Side& base, const Side& ours,
                       const Side& theirs, const std::atomic<bool>* cancel)
{
    FileForecast f;
    f.path = path;
    f.level = Level::SameFile;
    f.detail = "自動で合わせられそうです";
    if (!ours.present && !theirs.present) { f.detail = "両方で削除"; return f; }
    if (!ours.present || !theirs.present)
    {
        const Side& other = ours.present ? ours : theirs;
        if (!base.present || other.tooLarge || base.tooLarge || other.text != base.text)
        {
            f.level = Level::Conflict;
            f.detail = "片方で削除、もう片方で変更";
        }
        return f;
    }
    if (ours.tooLarge || theirs.tooLarge || base.tooLarge)
    { f.detail = "大きいファイルのため中身は見ていません"; return f; }
    if (ours.text == theirs.text) { f.detail = "同じ内容"; return f; }

    if (IsJsonPath(path))
    {
        scenemerge::json jo = scenemerge::json::parse(ours.text, nullptr, false);
        scenemerge::json jt = scenemerge::json::parse(theirs.text, nullptr, false);
        scenemerge::json jb = base.present ? scenemerge::json::parse(base.text, nullptr, false) : scenemerge::json::object();
        if (!jo.is_discarded() && !jt.is_discarded() && !jb.is_discarded()
            && jo.is_object() && jt.is_object() && jb.is_object() && jo.contains("entities") && jt.contains("entities"))
        {
            if (!base.present) { jb = scenemerge::json::object(); jb["entities"] = scenemerge::json::array(); }
            const SceneVerdict v = JudgeScene(jb, jo, jt);
            if (v.conflict)
            {
                f.level = Level::Conflict;
                f.detail = "同じ項目が両方で違う値: ";
                for (size_t i = 0; i < v.details.size(); ++i) { if (i) f.detail += "、"; f.detail += v.details[i]; }
                if (v.conflictCount > int(v.details.size())) f.detail += " ほか " + std::to_string(v.conflictCount - int(v.details.size())) + " 件";
            }
            else f.detail = "別々の項目の変更なので自動で合わせられます";
            return f;
        }
    }
    if (IsBinary(ours.text) || IsBinary(theirs.text))
    {
        f.level = Level::Conflict;
        f.detail = "マージできない形式のファイル";
        return f;
    }

    // 文字のファイル: git merge-file で 3-way を試す
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    static std::atomic<int> s_seq{0};
    const fs::path tempBase = fs::path(tmp);
    const fs::path dir = tempBase / (L"uno-forecast-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++s_seq));
    std::error_code ec;
    fs::create_directories(dir, ec);
    auto write = [&](const char* name, const std::string& t) {
        std::ofstream o(dir / name, std::ios::binary);
        o.write(t.data(), std::streamsize(t.size()));
    };
    write("ours", ours.text); write("base", base.present ? base.text : std::string()); write("theirs", theirs.text);
    auto u8 = [](const fs::path& p) { const std::u8string s = p.u8string(); return std::string(s.begin(), s.end()); };
    GitResult r = GitIntegration::RunGitArgs(root, { "merge-file", "-p", u8(dir / "ours"), u8(dir / "base"), u8(dir / "theirs") }, Opts(cancel));
    saferm::RemoveAll(dir, ec, tempBase);
    if (r.exitCode > 0 && r.exitCode < 128) { f.level = Level::Conflict; f.detail = "同じ行の近くを両方で変更"; }
    else if (r.exitCode != 0) f.detail = "判定できませんでした";
    return f;
}

std::string DetectRemoteRef(const std::string& root, const std::atomic<bool>* cancel)
{
    GitResult r = GitIntegration::RunGitArgs(root, { "symbolic-ref", "--quiet", "--short", "refs/remotes/origin/HEAD" }, Opts(cancel));
    std::vector<std::string> cand;
    if (r.ok() && !Trim(r.out).empty()) cand.push_back(Trim(r.out));
    cand.push_back("origin/main");
    cand.push_back("origin/master");
    for (const std::string& c : cand)
    {
        GitResult v = GitIntegration::RunGitArgs(root, { "rev-parse", "--verify", "--quiet", c + "^{commit}" }, Opts(cancel));
        if (v.ok()) return c;
    }
    return {};
}
} // namespace

int Forecast::ConflictCount() const
{
    return int(std::count_if(files.begin(), files.end(), [](const FileForecast& f) { return f.level == Level::Conflict; }));
}
int Forecast::SameFileCount() const
{
    return int(std::count_if(files.begin(), files.end(), [](const FileForecast& f) { return f.level == Level::SameFile; }));
}

std::vector<std::string> OverlapFiles(const std::vector<std::string>& local, const std::vector<std::string>& remote)
{
    std::set<std::string> r;
    for (const std::string& s : remote) r.insert(Norm(s));
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const std::string& s : local)
    {
        const std::string n = Norm(s);
        if (r.count(n) && seen.insert(n).second) out.push_back(s);
    }
    return out;
}

SceneVerdict JudgeScene(const scenemerge::json& base, const scenemerge::json& ours, const scenemerge::json& theirs)
{
    SceneVerdict v;
    const scenemerge::MergeResult m = scenemerge::Merge(base, ours, theirs);
    v.conflictCount = int(m.conflicts.size());
    v.conflict = !m.conflicts.empty();
    for (const scenemerge::SceneConflict& c : m.conflicts)
    {
        if (v.details.size() >= 5) break;
        std::string what = c.component;
        if (!c.field.empty()) what += (what.empty() ? "" : ".") + c.field;
        std::string d;
        if (c.type == "setting") d = "シーン設定 " + what;
        else
        {
            d = c.entityName.empty() ? c.key : c.entityName;
            if (!what.empty()) d += " の " + what;
        }
        v.details.push_back(d);
    }
    return v;
}

std::vector<std::string> ParseMergeTreeConflicts(const std::string& output)
{
    std::vector<std::string> out;
    size_t pos = 0;
    bool first = true;
    while (pos <= output.size())
    {
        size_t e = output.find('\n', pos);
        if (e == std::string::npos) e = output.size();
        std::string line = output.substr(pos, e - pos);
        pos = e + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) { first = false; continue; }   // tree の ID
        if (line.empty()) break;
        if (std::find(out.begin(), out.end(), line) == out.end()) out.push_back(line);
        if (e >= output.size()) break;
    }
    return out;
}

bool NormalizedWorkTreeText(const std::string& workDir, const std::string& path, std::string& out, const std::atomic<bool>* cancel)
{
    std::error_code ec;
    const fs::path p = PathOf(workDir) / PathOf(path);
    if (!fs::is_regular_file(p, ec)) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    // `hash-object -w --path=<p> --stdin`: .gitattributes の改行変換・clean フィルタ（LFS）を通した結果を blob にして、その中身を読む
    GitRunOptions o = Opts(cancel);
    o.stdinData = ss.str();
    if (o.stdinData.empty()) { out.clear(); return true; }
    GitResult h = GitIntegration::RunGitArgs(workDir, { "hash-object", "-w", "--path=" + path, "--stdin" }, o);
    if (!h.ok()) return false;
    const std::string oid = Trim(h.out);
    if (oid.empty()) return false;
    GitResult b = GitIntegration::RunGitArgs(workDir, { "cat-file", "blob", oid }, Opts(cancel));
    if (!b.ok()) return false;
    out = std::move(b.out);
    return true;
}

std::int64_t FetchedAt(const std::string& workDir, const std::string& remoteRef)
{
    auto toSec = [](const fs::path& p) -> std::int64_t
    {
        std::error_code ec;
        const auto t = fs::last_write_time(p, ec);
        if (ec) return 0;
        return std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::clock_cast<std::chrono::system_clock>(t).time_since_epoch()).count();
    };
    const std::string common = GitIntegration::GitCommonDir(workDir);
    if (common.empty()) return 0;
    std::int64_t t = toSec(PathOf(common) / "FETCH_HEAD");
    if (t == 0 && !remoteRef.empty()) t = toSec(PathOf(common) / "refs" / "remotes" / PathOf(remoteRef));
    return t;
}

std::string SummaryText(const Forecast& f)
{
    if (!f.available) return f.reason.empty() ? std::string("競合の予報を出せません") : f.reason;
    const int c = f.ConflictCount();
    const int s = f.SameFileCount();
    if (c == 0 && s == 0) return "競合しそうなファイルはありません（" + f.remoteRef + " と比較）";
    if (c > 0)
    {
        std::string t = "競合しそうなファイルが " + std::to_string(c) + " 件あります（" + f.remoteRef + "）";
        if (s > 0) t += "／自動で合わせられそう: " + std::to_string(s) + " 件";
        return t;
    }
    return "同じファイルを相手も変更中ですが、自動で合わせられそうです: " + std::to_string(s) + " 件";
}

Forecast Run(const std::string& workDir, const std::atomic<bool>* cancel)
{
    Forecast f;
    if (!GitIntegration::IsGitAvailable()) { f.reason = "git が見つかりません"; return f; }
    if (!GitIntegration::IsRepo(workDir)) { f.reason = "Git のリポジトリではありません"; return f; }
    f.remoteRef = DetectRemoteRef(workDir, cancel);
    if (f.remoteRef.empty()) { f.reason = "比べる相手（origin の既定ブランチ）がありません。フェッチしてください"; return f; }
    GitResult mb = GitIntegration::RunGitArgs(workDir, { "merge-base", "HEAD", f.remoteRef }, Opts(cancel));
    if (!mb.ok() || Trim(mb.out).empty()) { f.reason = "共通の祖先が見つかりません（まだコミットが無い、または履歴が別です）"; return f; }
    f.baseCommit = Trim(mb.out);
    f.fetchedAt = FetchedAt(workDir, f.remoteRef);

    GitStatusResult st = GitIntegration::QueryStatus(workDir, false, cancel);
    if (!st.ok) { f.reason = "状態を取得できませんでした"; return f; }

    std::vector<std::string> local;
    GitResult dl = GitIntegration::RunGitArgs(workDir, { "diff", "--name-only", "--no-renames", "-z", f.baseCommit, "--" }, Opts(cancel));
    if (dl.ok()) local = SplitNul(dl.out);
    for (const auto& e : st.snap.entries)
        if (e.kind == gitparse::StatusKind::Untracked) local.push_back(e.path);
    GitResult dr = GitIntegration::RunGitArgs(workDir, { "diff", "--name-only", "--no-renames", "-z", f.baseCommit, f.remoteRef, "--" }, Opts(cancel));
    if (!dr.ok()) { f.reason = "相手の変更を取得できませんでした"; return f; }
    const std::vector<std::string> remote = SplitNul(dr.out);

    f.available = true;
    const std::vector<std::string> overlap = OverlapFiles(local, remote);
    if (overlap.empty()) return f;

    // 未コミットの変更が無く、git が対応していれば merge-tree の結果を使う
    std::set<std::string> treeConflicts;
    if (st.snap.entries.empty())
    {
        GitResult mt = GitIntegration::RunGitArgs(workDir,
            { "merge-tree", "--write-tree", "--name-only", "--no-messages", "HEAD", f.remoteRef }, Opts(cancel));
        if (mt.exitCode == 0 || mt.exitCode == 1)
        {
            f.usedMergeTree = true;
            for (const std::string& p : ParseMergeTreeConflicts(mt.out)) treeConflicts.insert(Norm(p));
        }
    }

    for (const std::string& path : overlap)
    {
        if (cancel && cancel->load()) break;
        if (f.usedMergeTree && !treeConflicts.count(Norm(path)))
        {
            FileForecast ff;
            ff.path = path;
            ff.level = Level::SameFile;
            ff.detail = "自動で合わせられそうです";
            f.files.push_back(std::move(ff));
            continue;
        }
        const Side base = ShowSide(workDir, f.baseCommit, path, cancel);
        const Side theirs = ShowSide(workDir, f.remoteRef, path, cancel);
        // 手元の版: 未コミットの変更があれば作業ツリー、無ければ HEAD（merge-tree の対象と同じ）
        const Side ours = st.snap.entries.empty() ? ShowSide(workDir, "HEAD", path, cancel) : DiskSide(workDir, path);
        f.files.push_back(JudgeFile(workDir, path, base, ours, theirs, cancel));
    }
    return f;
}

} // namespace dx12e::conflictforecast
