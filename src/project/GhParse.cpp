#include "project/GhParse.h"
#include "project/GitParse.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dx12e::ghparse
{
namespace
{
using json = nlohmann::json;

std::string Str(const json& j, const char* key)
{
    if (!j.is_object()) return {};
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return {};
    return it->get<std::string>();
}
int Int(const json& j, const char* key, int def = 0)
{
    if (!j.is_object()) return def;
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return def;
    return static_cast<int>(it->get<double>());
}
std::int64_t Int64(const json& j, const char* key)
{
    if (!j.is_object()) return 0;
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return 0;
    return it->get<std::int64_t>();
}
bool Bool(const json& j, const char* key)
{
    if (!j.is_object()) return false;
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}
// {"author":{"login":"x"}} から login を取る
std::string Login(const json& j, const char* key = "author")
{
    if (!j.is_object()) return {};
    auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    return Str(*it, "login");
}

bool ParseRoot(std::string_view text, json& out, std::string* err)
{
    // 前後の空白を許す。空は「解析できない」
    size_t b = 0, e = text.size();
    while (b < e && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
    if (b == e) { if (err) *err = "出力が空です"; return false; }
    out = json::parse(text.begin() + static_cast<std::ptrdiff_t>(b), text.begin() + static_cast<std::ptrdiff_t>(e), nullptr, false);
    if (out.is_discarded()) { if (err) *err = "JSON を解析できません"; return false; }
    return true;
}

bool ParseArray(std::string_view text, json& out, std::string* err)
{
    if (!ParseRoot(text, out, err)) return false;
    if (!out.is_array()) { if (err) *err = "配列ではありません"; return false; }
    return true;
}
bool ParseObject(std::string_view text, json& out, std::string* err)
{
    if (!ParseRoot(text, out, err)) return false;
    if (!out.is_object()) { if (err) *err = "オブジェクトではありません"; return false; }
    return true;
}

std::string Upper(std::string_view s)
{
    std::string r(s);
    for (char& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return r;
}
std::string Lower(std::string_view s)
{
    std::string r(s);
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

void ParseChecks(const json& j, std::vector<GhCheck>& out)
{
    out.clear();
    auto it = j.find("statusCheckRollup");
    if (it == j.end() || !it->is_array()) return;
    for (const json& c : *it)
    {
        if (!c.is_object()) continue;
        GhCheck ck;
        if (Str(c, "__typename") == "StatusContext")
        {
            ck.name       = Str(c, "context");
            ck.url        = Str(c, "targetUrl");
            const std::string st = Upper(Str(c, "state"));   // SUCCESS / PENDING / FAILURE / ERROR / EXPECTED
            ck.status     = st;
            if (st == "PENDING" || st == "EXPECTED") ck.conclusion.clear(); else ck.conclusion = st;
            if (st == "PENDING" || st == "EXPECTED") ck.status = "IN_PROGRESS"; else ck.status = "COMPLETED";
        }
        else
        {
            ck.name       = Str(c, "name");
            ck.workflow   = Str(c, "workflowName");
            ck.url        = Str(c, "detailsUrl");
            ck.status     = Upper(Str(c, "status"));
            ck.conclusion = Upper(Str(c, "conclusion"));
        }
        ck.state = ClassifyCheck(ck.status, ck.conclusion);
        out.push_back(std::move(ck));
    }
}

void ParseComments(const json& j, const char* key, std::vector<GhComment>& out)
{
    out.clear();
    auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return;
    for (const json& c : *it)
    {
        if (!c.is_object()) continue;
        GhComment cm;
        cm.author    = Login(c);
        cm.body      = Str(c, "body");
        cm.createdAt = Str(c, "createdAt");
        out.push_back(std::move(cm));
    }
}

void ParsePrCommon(const json& p, GhPr& pr)
{
    pr.number         = Int(p, "number");
    pr.title          = Str(p, "title");
    pr.body           = Str(p, "body");
    pr.author         = Login(p);
    pr.headRef        = Str(p, "headRefName");
    pr.baseRef        = Str(p, "baseRefName");
    pr.state          = Upper(Str(p, "state"));
    pr.reviewDecision = Upper(Str(p, "reviewDecision"));
    pr.updatedAt      = Str(p, "updatedAt");
    pr.url            = Str(p, "url");
    pr.mergeable      = Upper(Str(p, "mergeable"));
    pr.mergeStateStatus = Upper(Str(p, "mergeStateStatus"));
    pr.isDraft        = Bool(p, "isDraft");
    pr.isCrossRepository = Bool(p, "isCrossRepository");
    pr.additions     = Int(p, "additions");
    pr.deletions      = Int(p, "deletions");
    ParseChecks(p, pr.checks);
    pr.ci = SummarizeChecks(pr.checks);
}

} // namespace

// ---------------------------------------------------------------- チェック
CheckState ClassifyCheck(std::string_view status, std::string_view conclusion)
{
    const std::string st = Upper(status), cc = Upper(conclusion);
    if (!cc.empty())
    {
        if (cc == "SUCCESS") return CheckState::Success;
        if (cc == "NEUTRAL" || cc == "SKIPPED") return CheckState::Neutral;
        if (cc == "FAILURE" || cc == "ERROR" || cc == "CANCELLED" || cc == "TIMED_OUT" || cc == "ACTION_REQUIRED"
            || cc == "STARTUP_FAILURE" || cc == "STALE")
            return CheckState::Failure;
        return CheckState::Neutral;
    }
    if (st.empty()) return CheckState::None;
    if (st == "COMPLETED") return CheckState::Neutral;   // 完了なのに結論が無い
    return CheckState::Pending;                          // QUEUED / IN_PROGRESS / WAITING / PENDING / REQUESTED
}

GhChecksSummary SummarizeChecks(const std::vector<GhCheck>& checks)
{
    GhChecksSummary s;
    for (const GhCheck& c : checks)
    {
        switch (c.state)
        {
        case CheckState::Success: ++s.success; break;
        case CheckState::Failure: ++s.failure; break;
        case CheckState::Pending: ++s.pending; break;
        case CheckState::Neutral: ++s.neutral; break;
        case CheckState::None:    break;
        }
    }
    if (s.failure > 0)      s.overall = CheckState::Failure;
    else if (s.pending > 0) s.overall = CheckState::Pending;
    else if (s.success > 0) s.overall = CheckState::Success;
    else if (s.neutral > 0) s.overall = CheckState::Neutral;
    else                    s.overall = CheckState::None;
    return s;
}

// ---------------------------------------------------------------- PR
bool ParsePrList(std::string_view text, std::vector<GhPr>& out, std::string* err)
{
    out.clear();
    json root;
    if (!ParseArray(text, root, err)) return false;
    for (const json& p : root)
    {
        if (!p.is_object()) continue;
        GhPr pr;
        ParsePrCommon(p, pr);
        if (pr.number <= 0) continue;
        out.push_back(std::move(pr));
    }
    return true;
}

bool ParsePrView(std::string_view text, GhPr& out, std::string* err)
{
    out = GhPr{};
    json p;
    if (!ParseObject(text, p, err)) return false;
    ParsePrCommon(p, out);
    if (out.number <= 0) { if (err) *err = "番号がありません"; return false; }
    if (auto it = p.find("reviews"); it != p.end() && it->is_array())
        for (const json& r : *it)
        {
            if (!r.is_object()) continue;
            GhReview rv;
            rv.author = Login(r); rv.state = Upper(Str(r, "state")); rv.body = Str(r, "body"); rv.submittedAt = Str(r, "submittedAt");
            out.reviews.push_back(std::move(rv));
        }
    ParseComments(p, "comments", out.comments);
    if (auto it = p.find("files"); it != p.end() && it->is_array())
        for (const json& f : *it)
        {
            if (!f.is_object()) continue;
            GhPrFile pf;
            pf.path = Str(f, "path"); pf.additions = Int(f, "additions"); pf.deletions = Int(f, "deletions");
            out.files.push_back(std::move(pf));
        }
    if (auto it = p.find("reviewRequests"); it != p.end() && it->is_array())
        for (const json& r : *it)
        {
            std::string n = Str(r, "login");
            if (n.empty()) n = Str(r, "name");
            if (!n.empty()) out.reviewRequests.push_back(std::move(n));
        }
    return true;
}

// ---------------------------------------------------------------- Issue
static void ParseIssueCommon(const json& p, GhIssue& is)
{
    is.number    = Int(p, "number");
    is.title     = Str(p, "title");
    is.body      = Str(p, "body");
    is.author    = Login(p);
    is.state     = Upper(Str(p, "state"));
    is.updatedAt = Str(p, "updatedAt");
    is.url       = Str(p, "url");
    if (auto it = p.find("labels"); it != p.end() && it->is_array())
        for (const json& l : *it) { std::string n = Str(l, "name"); if (!n.empty()) is.labels.push_back(std::move(n)); }
    if (auto it = p.find("assignees"); it != p.end() && it->is_array())
        for (const json& a : *it) { std::string n = Str(a, "login"); if (!n.empty()) is.assignees.push_back(std::move(n)); }
    if (auto it = p.find("comments"); it != p.end())
    {
        if (it->is_array()) is.commentCount = static_cast<int>(it->size());
        else if (it->is_number()) is.commentCount = static_cast<int>(it->get<double>());
        else if (it->is_object()) is.commentCount = Int(*it, "totalCount");
    }
}

bool ParseIssueList(std::string_view text, std::vector<GhIssue>& out, std::string* err)
{
    out.clear();
    json root;
    if (!ParseArray(text, root, err)) return false;
    for (const json& p : root)
    {
        if (!p.is_object()) continue;
        GhIssue is;
        ParseIssueCommon(p, is);
        if (is.number <= 0) continue;
        out.push_back(std::move(is));
    }
    return true;
}

bool ParseIssueView(std::string_view text, GhIssue& out, std::string* err)
{
    out = GhIssue{};
    json p;
    if (!ParseObject(text, p, err)) return false;
    ParseIssueCommon(p, out);
    if (out.number <= 0) { if (err) *err = "番号がありません"; return false; }
    ParseComments(p, "comments", out.comments);
    return true;
}

// ---------------------------------------------------------------- Actions
bool ParseRunList(std::string_view text, std::vector<GhRun>& out, std::string* err)
{
    out.clear();
    json root;
    if (!ParseArray(text, root, err)) return false;
    for (const json& p : root)
    {
        if (!p.is_object()) continue;
        GhRun r;
        r.databaseId = Int64(p, "databaseId");
        if (r.databaseId == 0) continue;
        r.title      = Str(p, "displayTitle");
        r.workflow   = Str(p, "workflowName");
        r.status     = Lower(Str(p, "status"));
        r.conclusion = Lower(Str(p, "conclusion"));
        r.branch     = Str(p, "headBranch");
        r.sha        = Str(p, "headSha");
        r.event      = Str(p, "event");
        r.createdAt  = Str(p, "createdAt");
        r.startedAt  = Str(p, "startedAt");
        r.updatedAt  = Str(p, "updatedAt");
        r.url        = Str(p, "url");
        r.attempt    = Int(p, "attempt", 1);
        r.state      = ClassifyCheck(r.status, r.conclusion);
        out.push_back(std::move(r));
    }
    return true;
}

bool ParseRunJobs(std::string_view text, std::vector<GhJob>& out, std::string* err)
{
    out.clear();
    json root;
    if (!ParseObject(text, root, err)) return false;
    auto it = root.find("jobs");
    if (it == root.end() || !it->is_array()) { if (err) *err = "jobs がありません"; return false; }
    for (const json& p : *it)
    {
        if (!p.is_object()) continue;
        GhJob jb;
        jb.databaseId = Int64(p, "databaseId");
        jb.name       = Str(p, "name");
        jb.status     = Lower(Str(p, "status"));
        jb.conclusion = Lower(Str(p, "conclusion"));
        jb.url        = Str(p, "url");
        jb.state      = ClassifyCheck(jb.status, jb.conclusion);
        out.push_back(std::move(jb));
    }
    return true;
}

// ---------------------------------------------------------------- リリース
bool ParseReleaseList(std::string_view text, std::vector<GhRelease>& out, std::string* err)
{
    out.clear();
    json root;
    if (!ParseArray(text, root, err)) return false;
    for (const json& p : root)
    {
        if (!p.is_object()) continue;
        GhRelease r;
        r.tagName      = Str(p, "tagName");
        if (r.tagName.empty()) continue;
        r.name         = Str(p, "name");
        r.publishedAt  = Str(p, "publishedAt");
        r.createdAt    = Str(p, "createdAt");
        r.url          = Str(p, "url");
        r.isDraft      = Bool(p, "isDraft");
        r.isPrerelease = Bool(p, "isPrerelease");
        r.isLatest     = Bool(p, "isLatest");
        out.push_back(std::move(r));
    }
    return true;
}

bool ParseReleaseView(std::string_view text, GhRelease& out, std::string* err)
{
    out = GhRelease{};
    json p;
    if (!ParseObject(text, p, err)) return false;
    out.tagName      = Str(p, "tagName");
    if (out.tagName.empty()) { if (err) *err = "tagName がありません"; return false; }
    out.name         = Str(p, "name");
    out.publishedAt  = Str(p, "publishedAt");
    out.createdAt    = Str(p, "createdAt");
    out.url          = Str(p, "url");
    out.isDraft      = Bool(p, "isDraft");
    out.isPrerelease = Bool(p, "isPrerelease");
    return true;
}

// ---------------------------------------------------------------- アカウント
bool ParseAuthStatus(std::string_view text, std::vector<GhAccount>& out, std::string* err)
{
    out.clear();
    json root;
    if (!ParseObject(text, root, err)) return false;
    auto it = root.find("hosts");
    if (it == root.end() || !it->is_object()) { if (err) *err = "hosts がありません"; return false; }
    for (auto h = it->begin(); h != it->end(); ++h)
    {
        if (!h.value().is_array()) continue;
        for (const json& a : h.value())
        {
            if (!a.is_object()) continue;
            GhAccount ac;
            ac.host        = Str(a, "host");
            if (ac.host.empty()) ac.host = h.key();
            ac.login       = Str(a, "login");
            ac.scopes      = Str(a, "scopes");
            ac.gitProtocol = Str(a, "gitProtocol");
            ac.state       = Str(a, "state");
            ac.active      = Bool(a, "active");
            out.push_back(std::move(ac));
        }
    }
    return true;
}

bool ParseRepoView(std::string_view text, GhRepo& out, std::string* err)
{
    out = GhRepo{};
    json p;
    if (!ParseObject(text, p, err)) return false;
    out.nameWithOwner = Str(p, "nameWithOwner");
    if (out.nameWithOwner.empty()) { if (err) *err = "nameWithOwner がありません"; return false; }
    out.description   = Str(p, "description");
    out.url           = Str(p, "url");
    out.homepageUrl   = Str(p, "homepageUrl");
    out.visibility    = Upper(Str(p, "visibility"));
    out.isPrivate     = Bool(p, "isPrivate") || out.visibility == "PRIVATE";
    if (auto it = p.find("defaultBranchRef"); it != p.end()) out.defaultBranch = Str(*it, "name");
    return true;
}

// ---------------------------------------------------------------- 失敗の分類
static bool ContainsI(std::string_view hay, const char* needle)
{
    const std::string h = Lower(hay), n = Lower(needle);
    return h.find(n) != std::string::npos;
}

GhErrorKind ClassifyGhError(int exitCode, std::string_view text)
{
    if (exitCode == 0) return GhErrorKind::None;
    if (exitCode == -1 && (ContainsI(text, "見つかりません") || ContainsI(text, "not found") || text.empty()))
        return GhErrorKind::NotInstalled;
    if (ContainsI(text, "unknown flag") || ContainsI(text, "unknown json field") || ContainsI(text, "unknown field")
        || ContainsI(text, "unknown shorthand flag"))
        return GhErrorKind::OldGh;
    if (ContainsI(text, "no default remote repository") || ContainsI(text, "gh repo set-default"))
        return GhErrorKind::NoDefaultRepo;
    // 「…known GitHub host. To tell gh about a new GitHub host, please use `gh auth login`」はログインの問題ではない（remote が GitHub でない）。
    // 下の NotLoggedIn（"gh auth login" を含む文言）より先に見る
    if (ContainsI(text, "none of the git remotes") || ContainsI(text, "known github host"))
        return GhErrorKind::NotGitHubRepo;
    if (ContainsI(text, "gh auth login") || ContainsI(text, "not logged in") || ContainsI(text, "authentication required")
        || ContainsI(text, "bad credentials") || ContainsI(text, "http 401") || ContainsI(text, "GH_TOKEN"))
        return GhErrorKind::NotLoggedIn;
    if (ContainsI(text, "none of the git remotes") || ContainsI(text, "no git remotes") || ContainsI(text, "not a git repository")
        || ContainsI(text, "unable to determine base repo") || ContainsI(text, "could not determine base repo")
        || ContainsI(text, "no default remote"))
        return GhErrorKind::NotGitHubRepo;
    if (ContainsI(text, "error connecting") || ContainsI(text, "could not resolve host") || ContainsI(text, "timeout")
        || ContainsI(text, "timed out") || ContainsI(text, "network is unreachable") || ContainsI(text, "tls handshake"))
        return GhErrorKind::Network;
    if (ContainsI(text, "http 404") || ContainsI(text, "could not resolve to") || ContainsI(text, "release not found")
        || ContainsI(text, "no pull requests found") || ContainsI(text, "not found"))
        return GhErrorKind::NotFound;
    return GhErrorKind::Other;
}

const char* GhErrorHint(GhErrorKind kind)
{
    switch (kind)
    {
    case GhErrorKind::NotInstalled:  return "GitHub CLI（gh）が見つかりません";
    case GhErrorKind::NotLoggedIn:   return "GitHub にログインしていません";
    case GhErrorKind::NotGitHubRepo: return "このプロジェクトのリモートは GitHub ではありません";
    case GhErrorKind::Network:       return "GitHub に接続できません";
    case GhErrorKind::NotFound:      return "対象が見つかりません";
    case GhErrorKind::OldGh:         return "GitHub CLI が古い可能性があります（同梱版を使うか、更新してください）";
    case GhErrorKind::NoDefaultRepo: return "gh repo set-default で対象のリポジトリを選んでください";
    case GhErrorKind::Other:        return "GitHub の操作に失敗しました";
    case GhErrorKind::None:          break;
    }
    return "";
}

// ---------------------------------------------------------------- 表示
std::int64_t ParseIso8601Utc(std::string_view s)
{
    int Y, M, D, h, m, sec;
    // "YYYY-MM-DDTHH:MM:SS" に続く "Z" または小数・オフセット（UTC として扱う）
    if (s.size() < 19) return -1;
    const std::string t(s.substr(0, 19));
    if (sscanf_s(t.c_str(),"%4d-%2d-%2dT%2d:%2d:%2d", &Y, &M, &D, &h, &m, &sec) != 6) return -1;
    if (M < 1 || M > 12 || D < 1 || D > 31 || h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 60) return -1;
    // days_from_civil（Howard Hinnant）
    const int y = Y - (M <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = static_cast<unsigned>((153 * (M + (M > 2 ? -3 : 9)) + 2) / 5 + D - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
    return days * 86400 + h * 3600 + m * 60 + sec;
}

std::string FormatDuration(std::int64_t sec)
{
    if (sec < 0) return "-";
    char buf[64];
    if (sec < 60)        std::snprintf(buf, sizeof(buf), "%d秒", static_cast<int>(sec));
    else if (sec < 3600) std::snprintf(buf, sizeof(buf), "%d分%d秒", static_cast<int>(sec / 60), static_cast<int>(sec % 60));
    else                 std::snprintf(buf, sizeof(buf), "%d時間%d分", static_cast<int>(sec / 3600), static_cast<int>((sec % 3600) / 60));
    return buf;
}

std::string FormatAgo(std::int64_t now, std::int64_t then)
{
    if (then < 0) return "-";
    const std::int64_t d = now - then;
    char buf[64];
    if (d < 60)              return "たった今";
    if (d < 3600)            std::snprintf(buf, sizeof(buf), "%d分前", static_cast<int>(d / 60));
    else if (d < 86400)      std::snprintf(buf, sizeof(buf), "%d時間前", static_cast<int>(d / 3600));
    else if (d < 86400 * 60) std::snprintf(buf, sizeof(buf), "%d日前", static_cast<int>(d / 86400));
    else                     std::snprintf(buf, sizeof(buf), "%dか月前", static_cast<int>(d / (86400 * 30)));
    return buf;
}

std::int64_t RunDurationSec(const GhRun& r, std::int64_t nowSec)
{
    const std::int64_t st = ParseIso8601Utc(r.startedAt.empty() ? r.createdAt : r.startedAt);
    if (st < 0) return -1;
    const bool done = r.status == "completed";
    std::int64_t en = done ? ParseIso8601Utc(r.updatedAt) : nowSec;
    if (en < 0) en = nowSec;
    return en >= st ? en - st : -1;
}

const char* ReviewDecisionLabel(std::string_view d)
{
    if (d == "APPROVED") return "承認済み";
    if (d == "CHANGES_REQUESTED") return "変更を依頼";
    if (d == "REVIEW_REQUIRED") return "レビュー待ち";
    return "";
}

const char* ReviewStateLabel(std::string_view s)
{
    const std::string u = Upper(s);
    if (u == "APPROVED") return "承認";
    if (u == "CHANGES_REQUESTED") return "変更を依頼";
    if (u == "COMMENTED") return "コメント";
    if (u == "DISMISSED") return "取り下げ済み";
    if (u == "PENDING") return "未送信";
    return "";
}

std::vector<std::string> WithRepoArg(std::vector<std::string> args, std::string_view repo)
{
    if (!repo.empty()) { args.push_back("-R"); args.push_back(std::string(repo)); }
    return args;
}

std::vector<GitRemote> ParseRemoteV(std::string_view text)
{
    std::vector<GitRemote> out;
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        std::string line(text.substr(pos, e - pos));
        pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty()) continue;
        const size_t tab = line.find_first_of("\t ");
        if (tab == std::string::npos) continue;
        GitRemote r;
        r.name = line.substr(0, tab);
        std::string rest = line.substr(tab + 1);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.erase(rest.begin());
        bool isPush = false;
        const size_t sp = rest.rfind(' ');
        if (sp != std::string::npos && rest[sp + 1] == '(')
        {
            isPush = rest.compare(sp, std::string::npos, " (push)") == 0;
            rest.resize(sp);
        }
        r.url = rest;
        auto it = std::find_if(out.begin(), out.end(), [&](const GitRemote& x) { return x.name == r.name; });
        if (it == out.end()) out.push_back(std::move(r));
        else if (isPush) it->url = r.url;
    }
    return out;
}

std::string RepoFromRemoteUrl(std::string_view url)
{
    const std::string web = gitparse::ToWebUrl(std::string(url));
    static const char kPrefix[] = "https://github.com/";
    if (web.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0) return {};
    std::string r = web.substr(sizeof(kPrefix) - 1);
    while (!r.empty() && r.back() == '/') r.pop_back();
    if (r.find('/') == std::string::npos || r.find('/') == 0) return {};
    return r;
}

static bool EqualsI(std::string_view a, std::string_view b) { return Lower(a) == Lower(b); }

std::string FindRemoteForRepo(const std::vector<GitRemote>& remotes, std::string_view nameWithOwner)
{
    std::string found;
    for (const GitRemote& r : remotes)
    {
        if (!EqualsI(RepoFromRemoteUrl(r.url), nameWithOwner)) continue;
        if (r.name == "origin") return r.name;
        if (found.empty()) found = r.name;
    }
    return found;
}

std::string BuildHeadArg(std::string_view baseRepo, std::string_view headRepo, std::string_view branch)
{
    if (headRepo.empty() || EqualsI(baseRepo, headRepo)) return std::string(branch);
    const size_t slash = headRepo.find('/');
    const std::string owner(headRepo.substr(0, slash));
    return owner + ":" + std::string(branch);
}

bool IsCommitOnRemote(std::string_view out)
{
    for (char c : out) if (!std::isspace(static_cast<unsigned char>(c))) return true;
    return false;
}

const char* PrStateLabel(const GhPr& pr)
{
    if (pr.state == "MERGED") return "マージ済み";
    if (pr.state == "CLOSED") return "クローズ";
    if (pr.isDraft) return "下書き";
    return "オープン";
}

std::string TailLog(std::string_view log, int maxLines)
{
    // ANSI エスケープ（ESC [ ... 英字）を除き、\r\n を \n にする
    std::string clean;
    clean.reserve(log.size());
    for (size_t i = 0; i < log.size(); ++i)
    {
        const char c = log[i];
        if (c == '\x1b' && i + 1 < log.size() && log[i + 1] == '[')
        {
            i += 2;
            while (i < log.size() && !std::isalpha(static_cast<unsigned char>(log[i]))) ++i;
            continue;
        }
        if (c == '\r') continue;
        clean.push_back(c);
    }
    if (maxLines <= 0) return {};
    while (!clean.empty() && clean.back() == '\n') clean.pop_back();
    int lines = 0;
    size_t pos = clean.size();
    while (pos > 0)
    {
        if (clean[pos - 1] == '\n') { if (++lines >= maxLines) break; }
        --pos;
    }
    return clean.substr(pos);
}

// ---------------------------------------------------------------- 下書き
PrDraft BuildPrDraft(std::string_view branch, const std::vector<std::string>& subjects, int maxItems)
{
    PrDraft d;
    if (subjects.size() == 1) d.title = subjects[0];
    else
    {
        // ブランチ名を読みやすく（feature/foo-bar → foo bar）
        std::string b(branch);
        const size_t slash = b.rfind('/');
        if (slash != std::string::npos) b = b.substr(slash + 1);
        for (char& c : b) if (c == '-' || c == '_') c = ' ';
        d.title = b;
    }
    if (subjects.empty()) return d;
    d.body = "## 変更内容\n\n";
    const int n = static_cast<int>(subjects.size());
    const int shown = (std::min)(n, (std::max)(1, maxItems));
    for (int i = 0; i < shown; ++i) { d.body += "- "; d.body += subjects[static_cast<size_t>(i)]; d.body += "\n"; }
    if (n > shown) d.body += "- ほか " + std::to_string(n - shown) + " 件\n";
    return d;
}

std::string BuildBugReportBody(const BugReportEnv& env)
{
    std::string b;
    b += "## 起きたこと\n\n（ここに書いてください）\n\n";
    b += "## 再現手順\n\n1. \n2. \n3. \n\n";
    b += "## 期待する動作\n\n\n";
    b += "## スクリーンショット\n\n（コピーした画像をここに貼り付けてください）\n\n";
    b += "## 環境\n\n";
    b += "- エンジンの版: " + (env.engineVersion.empty() ? std::string("不明") : env.engineVersion) + "\n";
    b += "- GPU: " + (env.gpu.empty() ? std::string("不明") : env.gpu) + "\n";
    b += "- OS: " + (env.os.empty() ? std::string("不明") : env.os) + "\n";
    if (!env.sceneName.empty()) b += "- シーン: " + env.sceneName + "\n";
    return b;
}

std::string PercentEncode(std::string_view s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string r;
    r.reserve(s.size() * 3);
    for (unsigned char c : s)
    {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') r.push_back(static_cast<char>(c));
        else { r.push_back('%'); r.push_back(hex[c >> 4]); r.push_back(hex[c & 15]); }
    }
    return r;
}

std::string BuildNewIssueUrl(std::string_view repoWebUrl, std::string_view title, std::string_view body,
                             std::string_view labels, size_t maxLen)
{
    std::string base(repoWebUrl);
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string url = base + "/issues/new?title=" + PercentEncode(title);
    if (!labels.empty()) url += "&labels=" + PercentEncode(labels);
    const std::string head = url + "&body=";
    std::string b(body);
    std::string enc = PercentEncode(b);
    if (head.size() + enc.size() > maxLen)
    {
        // UTF-8 の境界で本文を縮める（注記を付ける）
        const std::string note = "\n\n（本文が長いため途中までです）";
        size_t keep = b.size();
        while (keep > 0)
        {
            keep = keep > 200 ? keep - 200 : 0;
            while (keep > 0 && (static_cast<unsigned char>(b[keep]) & 0xC0) == 0x80) --keep;   // 継続バイトの途中で切らない
            enc = PercentEncode(b.substr(0, keep) + note);
            if (head.size() + enc.size() <= maxLen) break;
        }
    }
    return head + enc;
}

bool IsSafeWebUrl(std::string_view url)
{
    if (url.size() < 9 || url.compare(0, 8, "https://") != 0) return false;
    for (unsigned char c : url) if (c <= 0x20 || c == 0x7F || c == '"' || c == '<' || c == '>' || c == '^' || c == '`') return false;
    return true;
}

// ---------------------------------------------------------------- リリース
namespace
{
const char* const kExt[]   = { ".pdb", ".ilk", ".exp", ".obj", ".log", ".tmp", ".bak", ".zip", ".lastbuildstate", ".idb" };
const char* const kNames[] = { "thumbs.db", "desktop.ini", ".ds_store", ".gitignore", ".gitattributes" };
const char* const kDirs[]  = { ".git", ".dx12", ".vs", "cmakefiles", "__macosx" };
// 秘密情報らしい名前（* だけを使うグロブ・小文字）。フォルダ名を含むどの要素でも判定する
const char* const kSecret[] = { ".env*", "*.pem", "*.key", "*.pfx", "*.p12", "id_rsa*", "id_ed25519*",
                                "*token*", "*secret*", "*credential*", ".npmrc", ".netrc" };

bool GlobMatchLower(const char* pat, const char* s)
{
    const char* star = nullptr; const char* ss = s;
    while (*s)
    {
        if (*pat == '*') { star = pat++; ss = s; }
        else if (*pat == *s) { ++pat; ++s; }
        else if (star) { pat = star + 1; s = ++ss; }
        else return false;
    }
    while (*pat == '*') ++pat;
    return *pat == 0;
}

std::vector<std::string> SplitPath(std::string_view path)
{
    std::vector<std::string> parts;
    std::string cur;
    for (char c : path)
    {
        if (c == '/' || c == '\\') { if (!cur.empty()) parts.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}
} // namespace

std::string SecretReason(std::string_view relPath)
{
    for (const std::string& part : SplitPath(relPath))
    {
        const std::string low = Lower(part);
        for (const char* pat : kSecret)
            if (GlobMatchLower(pat, low.c_str())) return std::string("秘密情報らしい（") + pat + "）";
    }
    return {};
}

bool IsRootOrAncestor(std::string_view folder, std::string_view projectRoot)
{
    auto norm = [](std::string_view s) {
        std::string r = Lower(s);
        for (char& c : r) if (c == '\\') c = '/';
        while (!r.empty() && r.back() == '/') r.pop_back();
        return r;
    };
    const std::string f = norm(folder), r = norm(projectRoot);
    if (f.empty() || r.empty()) return false;
    return r == f || (r.size() > f.size() && r.compare(0, f.size(), f) == 0 && r[f.size()] == '/');
}

std::vector<TarEntry> ParseTarVerbose(std::string_view text)
{
    std::vector<TarEntry> out;
    size_t pos = 0;
    while (pos <= text.size())
    {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        std::string line(text.substr(pos, e - pos));
        pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.size() < 10 || (line[0] != '-' && line[0] != 'd' && line[0] != 'l')) continue;
        // perms links uid gid size month day time/year name...
        size_t i = 0;
        std::string tok[8];
        bool ok = true;
        for (int t = 0; t < 8; ++t)
        {
            while (i < line.size() && line[i] == ' ') ++i;
            const size_t b = i;
            while (i < line.size() && line[i] != ' ') ++i;
            if (i == b) { ok = false; break; }
            tok[t] = line.substr(b, i - b);
        }
        if (!ok) continue;
        while (i < line.size() && line[i] == ' ') ++i;
        TarEntry en;
        en.name = line.substr(i);
        if (en.name.empty()) continue;
        en.isDir = line[0] == 'd' || en.name.back() == '/';
        en.size = std::strtoull(tok[4].c_str(), nullptr, 10);
        out.push_back(std::move(en));
    }
    return out;
}

std::string CompareZipWithPlan(const std::vector<TarEntry>& entries, const ReleasePlan& plan)
{
    auto normName = [](std::string n) {
        for (char& c : n) if (c == '\\') c = '/';
        while (n.compare(0, 2, "./") == 0) n.erase(0, 2);
        return Lower(n);
    };
    std::vector<std::string> expected;
    for (const std::string& p : plan.included) expected.push_back(normName(p));
    std::sort(expected.begin(), expected.end());
    size_t count = 0;
    std::uint64_t total = 0;
    for (const TarEntry& en : entries)
    {
        if (en.isDir) continue;
        ++count;
        total += en.size;
        const std::string reason = SecretReason(en.name);
        if (!reason.empty()) return "zip に秘密情報らしいファイルが入っています: " + en.name;
        bool ascii = true;
        for (unsigned char c : en.name) if (c >= 0x80) { ascii = false; break; }
        if (ascii && !std::binary_search(expected.begin(), expected.end(), normName(en.name)))
            return "zip に予定外のファイルが入っています: " + en.name;
    }
    if (count != plan.included.size())
        return "zip のファイル数（" + std::to_string(count) + "）が予定（" + std::to_string(plan.included.size()) + "）と違います";
    if (total != plan.totalBytes)
        return "zip の合計サイズが予定と違います";
    return {};
}

// bsdtar の --exclude は大文字小文字を区別するので、英字を [xX] の組にして区別しないパターンにする（実機で確認済み）
static std::string CaseInsensitiveGlob(const std::string& s)
{
    std::string r;
    for (char c : s)
    {
        if (std::isalpha(static_cast<unsigned char>(c)))
        {
            r.push_back('['); r.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            r.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c)))); r.push_back(']');
        }
        else r.push_back(c);
    }
    return r;
}

std::vector<std::string> ReleaseExcludePatterns(const std::vector<std::string>& extraExcludeExt)
{
    std::vector<std::string> r;
    for (const char* e : kExt) r.push_back("*" + CaseInsensitiveGlob(e));
    for (const std::string& e : extraExcludeExt) r.push_back("*" + CaseInsensitiveGlob(Lower(e)));
    for (const char* n : kNames) r.push_back(CaseInsensitiveGlob(n));
    for (const char* d : kDirs) r.push_back(CaseInsensitiveGlob(d));
    for (const char* s : kSecret) r.push_back(CaseInsensitiveGlob(s));
    return r;
}

ReleasePlan SelectReleaseFiles(const std::vector<ReleaseFileEntry>& files, const std::vector<std::string>& extraExcludeExt)
{
    ReleasePlan plan;
    for (const ReleaseFileEntry& f : files)
    {
        std::string p = Lower(f.relPath);
        for (char& c : p) if (c == '\\') c = '/';
        bool skip = false;

        // フォルダ名（途中のどれか）
        size_t pos = 0;
        std::vector<std::string> parts;
        while (pos <= p.size())
        {
            size_t e = p.find('/', pos);
            if (e == std::string::npos) e = p.size();
            if (e > pos) parts.push_back(p.substr(pos, e - pos));
            pos = e + 1;
        }
        for (size_t i = 0; i + 1 < parts.size() && !skip; ++i)
            for (const char* d : kDirs) if (parts[i] == d) skip = true;
        const std::string name = parts.empty() ? p : parts.back();
        for (const char* n : kNames) if (name == n) skip = true;
        const size_t dot = name.rfind('.');
        if (dot != std::string::npos)
        {
            const std::string ext = name.substr(dot);
            for (const char* e : kExt) if (ext == e) skip = true;
            for (const std::string& e : extraExcludeExt) if (ext == e) skip = true;
        }
        std::string reason;
        bool secret = false;
        if (f.symlink) { skip = true; reason = "リンク（シンボリックリンク / ジャンクション）のため入れない"; }
        else
        {
            const std::string sr = SecretReason(f.relPath);
            if (!sr.empty()) { skip = true; secret = true; reason = sr; }
        }
        if (skip)
        {
            if (reason.empty()) reason = "ビルドの中間ファイルなど不要なもの";
            plan.excluded.push_back(f.relPath);
            plan.excludedDetail.push_back({ f.relPath, reason, secret });
            continue;
        }
        if (f.size >= kGhAssetLimitBytes) plan.tooLarge.push_back(f.relPath);
        plan.included.push_back(f.relPath);
        plan.includedSizes.push_back(f.size);
        plan.totalBytes += f.size;
    }
    return plan;
}

TagCheck ValidateTag(std::string_view tag)
{
    if (tag.empty()) return TagCheck::Empty;
    for (unsigned char c : tag)
        if (c <= 0x20 || c == 0x7F || std::strchr("~^:?*[\\\"<>|", static_cast<char>(c)) != nullptr) return TagCheck::BadChars;
    if (!gitparse::IsValidBranchName(std::string(tag))) return TagCheck::BadForm;
    return TagCheck::Ok;
}

std::string SuggestTag(std::string_view projectVersion, const std::vector<std::string>& existing)
{
    std::string v(projectVersion);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
    size_t b = 0;
    while (b < v.size() && std::isspace(static_cast<unsigned char>(v[b]))) ++b;
    v = v.substr(b);
    if (v.empty()) v = "0.1.0";
    if (v[0] != 'v' && v[0] != 'V') v = "v" + v;
    else v[0] = 'v';
    auto exists = [&](const std::string& t) { return std::find(existing.begin(), existing.end(), t) != existing.end(); };
    if (!exists(v)) return v;
    // 末尾の数字を上げる（v1.2.3 → v1.2.4）。数字が無ければ -2, -3 ...
    size_t e = v.size(), s = e;
    while (s > 0 && std::isdigit(static_cast<unsigned char>(v[s - 1]))) --s;
    if (s < e && e - s <= 9)
    {
        const std::string pre = v.substr(0, s);
        long n = std::stol(v.substr(s));
        for (int i = 0; i < 1000; ++i) { std::string t = pre + std::to_string(++n); if (!exists(t)) return t; }
    }
    for (int i = 2; i < 1000; ++i) { std::string t = v + "-" + std::to_string(i); if (!exists(t)) return t; }
    return v;
}

std::string ReleaseZipName(std::string_view projectName, std::string_view tag)
{
    auto clean = [](std::string_view s)
    {
        std::string r;
        for (unsigned char c : s)
        {
            if (c < 0x20 || std::strchr("\\/:*?\"<>| #", static_cast<char>(c)) != nullptr) r.push_back('_');
            else r.push_back(static_cast<char>(c));
        }
        return r;
    };
    std::string name = clean(projectName);
    if (name.empty()) name = "game";
    return name + "-" + clean(tag) + "-win64.zip";
}

} // namespace dx12e::ghparse
