// gh（GitHub CLI）の --json の解析と、画面の外の純ロジック（project/GhParse.{h,cpp}）の単体テスト。
//
// ・PR / Issue / Run / Release / auth status / repo view の解析（実機の出力を縮めた固定の JSON・日本語・壊れた JSON・空）
// ・チェックの分類と集約、失敗の分類、時刻・所要時間、ログの末尾
// ・PR の下書き、不具合の報告の本文と URL、リリースの zip 対象・タグの検証・提案・zip 名
// 外部テストフレームワークに依存しない（ctest が終了コードで合否を判定する）。gh は起動しない（ネットワークも使わない）。

#include "project/GhParse.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e::ghparse;

namespace
{
int g_failures = 0;
int g_checks   = 0;

void Fail(const char* file, int line, const std::string& msg)
{
    std::printf("FAIL %s:%d: %s\n", file, line, msg.c_str());
    ++g_failures;
}
} // namespace

#define CHECK(cond) do { ++g_checks; if (!(cond)) Fail(__FILE__, __LINE__, #cond); } while (0)
#define CHECK_EQ(a, b) do { ++g_checks; const auto _a = (a); const auto _b = (b); \
    if (!(_a == _b)) Fail(__FILE__, __LINE__, std::string(#a " == " #b)); } while (0)

// 日本語は UTF-8 のバイト列で書く（ソースの文字コードに依らない）
#define U8(s) u8##s

static std::string S(const char8_t* p) { return std::string(reinterpret_cast<const char*>(p)); }

// ------------------------------------------------------------------ PR
static void TestPrList()
{
    const std::string json = S(u8R"([
{"author":{"id":"U_1","is_bot":false,"login":"ryuto-alt","name":""},"baseRefName":"master","headRefName":"arduino-test","isDraft":false,"number":8,"reviewDecision":"","state":"MERGED",
 "statusCheckRollup":[
  {"__typename":"CheckRun","completedAt":"2026-10-15T23:33:51Z","conclusion":"SUCCESS","detailsUrl":"https://github.com/o/r/actions/runs/1/job/2","name":"Unit tests","startedAt":"2026-10-15T23:30:16Z","status":"COMPLETED","workflowName":"CI"},
  {"__typename":"CheckRun","conclusion":"","detailsUrl":"https://github.com/o/r/actions/runs/1/job/3","name":"Engine build","status":"IN_PROGRESS","workflowName":"CI"}],
 "title":"arduino-test を master へ取り込む（22 コミット）","updatedAt":"2026-10-16T00:00:16Z","url":"https://github.com/o/r/pull/8"},
{"author":{"login":"alice"},"baseRefName":"master","headRefName":"fix/x","isDraft":true,"number":9,"reviewDecision":"CHANGES_REQUESTED","state":"OPEN",
 "statusCheckRollup":[{"__typename":"StatusContext","context":"ci/legacy","state":"FAILURE","targetUrl":"https://example.com/b/1"}],
 "title":"draft","updatedAt":"2026-10-17T00:00:00Z","url":"https://github.com/o/r/pull/9"}
])");
    std::vector<GhPr> v;
    std::string err;
    CHECK(ParsePrList(json, v, &err));
    CHECK_EQ(v.size(), size_t(2));
    CHECK_EQ(v[0].number, 8);
    CHECK_EQ(v[0].author, std::string("ryuto-alt"));
    CHECK_EQ(v[0].title, S(u8"arduino-test を master へ取り込む（22 コミット）"));
    CHECK_EQ(v[0].state, std::string("MERGED"));
    CHECK_EQ(v[0].checks.size(), size_t(2));
    CHECK(v[0].checks[0].state == CheckState::Success);
    CHECK(v[0].checks[1].state == CheckState::Pending);
    CHECK(v[0].ci.overall == CheckState::Pending);
    CHECK_EQ(v[0].ci.success, 1);
    CHECK_EQ(v[0].ci.pending, 1);
    CHECK_EQ(std::string(PrStateLabel(v[0])), S(u8"マージ済み"));
    CHECK(v[1].isDraft);
    CHECK_EQ(std::string(PrStateLabel(v[1])), S(u8"下書き"));
    CHECK(v[1].ci.overall == CheckState::Failure);
    CHECK_EQ(v[1].checks[0].name, std::string("ci/legacy"));
    CHECK_EQ(std::string(ReviewDecisionLabel(v[1].reviewDecision)), S(u8"変更を依頼"));
    CHECK_EQ(std::string(ReviewDecisionLabel("")), std::string(""));
}

static void TestPrView()
{
    const std::string json = S(u8R"({"number":12,"title":"機能を足す","body":"## 概要\n本文","author":{"login":"bob"},"state":"OPEN","isDraft":false,
"headRefName":"feat","baseRefName":"main","additions":10,"deletions":2,"mergeable":"MERGEABLE","mergeStateStatus":"CLEAN",
"reviews":[{"author":{"login":"carol"},"state":"APPROVED","body":"いいね","submittedAt":"2026-12-01T00:00:00Z"}],
"comments":[{"author":{"login":"dave"},"body":"確認しました","createdAt":"2026-12-02T00:00:00Z"}],
"files":[{"path":"src/a.cpp","additions":8,"deletions":1},{"path":"シーン/日本語.json","additions":2,"deletions":1}],
"reviewRequests":[{"login":"erin"}],"statusCheckRollup":[],"url":"https://github.com/o/r/pull/12","updatedAt":"2026-12-02T00:00:00Z"})");
    GhPr p;
    CHECK(ParsePrView(json, p));
    CHECK_EQ(p.number, 12);
    CHECK_EQ(p.body, S(u8"## 概要\n本文"));
    CHECK_EQ(p.reviews.size(), size_t(1));
    CHECK_EQ(p.reviews[0].author, std::string("carol"));
    CHECK_EQ(p.comments[0].body, S(u8"確認しました"));
    CHECK_EQ(p.files.size(), size_t(2));
    CHECK_EQ(p.files[1].path, S(u8"シーン/日本語.json"));
    CHECK_EQ(p.additions, 10);
    CHECK_EQ(p.mergeable, std::string("MERGEABLE"));
    CHECK_EQ(p.reviewRequests.size(), size_t(1));
    CHECK(p.ci.overall == CheckState::None);
}

static void TestBroken()
{
    std::vector<GhPr> v;
    std::string err;
    CHECK(!ParsePrList("", v, &err));            CHECK(!err.empty());
    CHECK(!ParsePrList("   \n", v, &err));
    CHECK(!ParsePrList("{not json", v, &err));
    CHECK(!ParsePrList("{\"a\":1}", v, &err));   // 配列ではない
    CHECK(ParsePrList("[]", v, &err));           CHECK(v.empty());
    CHECK(ParsePrList("[null, 3, {\"number\":0}, {\"number\":5,\"title\":7,\"author\":null,\"statusCheckRollup\":\"x\"}]", v, &err));
    CHECK_EQ(v.size(), size_t(1));               // 壊れた要素は捨て、型違いの項目は空として読む
    CHECK_EQ(v[0].number, 5);
    CHECK(v[0].title.empty());
    CHECK(v[0].author.empty());
    CHECK(v[0].checks.empty());
    GhPr p;
    CHECK(!ParsePrView("[]", p));
    CHECK(!ParsePrView("{}", p));                // 番号が無い
    std::vector<GhIssue> is; std::vector<GhRun> rs; std::vector<GhRelease> rl; std::vector<GhAccount> ac; std::vector<GhJob> jb;
    GhRepo rp; GhIssue i1;
    CHECK(!ParseIssueList("", is));   CHECK(!ParseIssueList("[", is));
    CHECK(!ParseRunList("", rs));     CHECK(!ParseRunList("{}", rs));
    CHECK(!ParseReleaseList("", rl)); CHECK(!ParseReleaseList("oops", rl));
    CHECK(!ParseAuthStatus("", ac));  CHECK(!ParseAuthStatus("[]", ac));  CHECK(!ParseAuthStatus("{}", ac));
    CHECK(!ParseRunJobs("", jb));     CHECK(!ParseRunJobs("{\"x\":1}", jb));
    CHECK(!ParseRepoView("", rp));    CHECK(!ParseRepoView("{}", rp));
    CHECK(!ParseIssueView("{}", i1));
    // 前後の空白・BOM なしの改行は許す
    CHECK(ParseReleaseList("\n  [] \r\n", rl));
}

// ------------------------------------------------------------------ Issue
static void TestIssue()
{
    const std::string json = S(u8R"([
{"number":3,"title":"描画が崩れる","author":{"login":"x"},"state":"OPEN","labels":[{"name":"bug","color":"d73a4a"},{"name":"描画"}],
 "assignees":[{"login":"ryuto-alt"}],"comments":[{"author":{"login":"y"},"body":"b","createdAt":"2026-12-01T00:00:00Z"}],"updatedAt":"2026-12-01T00:00:00Z","url":"https://github.com/o/r/issues/3"},
{"number":4,"title":"t","state":"CLOSED","labels":[],"assignees":[],"comments":5,"url":"u"},
{"number":6,"title":"t2","state":"open","comments":{"totalCount":7}}
])");
    std::vector<GhIssue> v;
    CHECK(ParseIssueList(json, v));
    CHECK_EQ(v.size(), size_t(3));
    CHECK_EQ(v[0].labels.size(), size_t(2));
    CHECK_EQ(v[0].labels[1], S(u8"描画"));
    CHECK_EQ(v[0].assignees[0], std::string("ryuto-alt"));
    CHECK_EQ(v[0].commentCount, 1);
    CHECK_EQ(v[1].state, std::string("CLOSED"));
    CHECK_EQ(v[1].commentCount, 5);
    CHECK_EQ(v[2].state, std::string("OPEN"));
    CHECK_EQ(v[2].commentCount, 7);

    GhIssue one;
    CHECK(ParseIssueView(S(u8R"({"number":3,"title":"t","body":"再現手順\n1. 起動","state":"OPEN","comments":[{"author":{"login":"a"},"body":"了解","createdAt":"x"}]})"), one));
    CHECK_EQ(one.body, S(u8"再現手順\n1. 起動"));
    CHECK_EQ(one.comments.size(), size_t(1));
    CHECK_EQ(one.comments[0].body, S(u8"了解"));
}

// ------------------------------------------------------------------ Actions
static void TestRuns()
{
    const std::string json = S(u8R"([
{"attempt":1,"conclusion":"failure","createdAt":"2026-11-29T21:02:51Z","databaseId":46309897175,"displayTitle":"v3.0.1: ゴールデンを撮り直す","event":"push","headBranch":"master","headSha":"1a3e","startedAt":"2026-11-29T21:02:51Z","status":"completed","updatedAt":"2026-11-29T21:38:32Z","url":"https://github.com/o/r/actions/runs/46309897175","workflowName":"CI"},
{"attempt":2,"conclusion":"","createdAt":"2026-11-29T22:00:00Z","databaseId":7,"displayTitle":"run","event":"pull_request","headBranch":"x","startedAt":"2026-11-29T22:00:00Z","status":"in_progress","updatedAt":"2026-11-29T22:00:10Z","url":"u","workflowName":"CI"},
{"databaseId":0,"displayTitle":"捨てる"}
])");
    std::vector<GhRun> v;
    CHECK(ParseRunList(json, v));
    CHECK_EQ(v.size(), size_t(2));
    CHECK_EQ(v[0].databaseId, std::int64_t(46309897175));
    CHECK(v[0].state == CheckState::Failure);
    CHECK_EQ(v[0].title, S(u8"v3.0.1: ゴールデンを撮り直す"));
    CHECK_EQ(RunDurationSec(v[0], 0), std::int64_t(35 * 60 + 41));
    CHECK_EQ(FormatDuration(RunDurationSec(v[0], 0)), S(u8"35分41秒"));
    CHECK(v[1].state == CheckState::Pending);
    CHECK_EQ(v[1].attempt, 2);
    // 実行中は now まで
    const std::int64_t st = ParseIso8601Utc("2026-11-29T22:00:00Z");
    CHECK_EQ(RunDurationSec(v[1], st + 95), std::int64_t(95));

    std::vector<GhJob> jobs;
    CHECK(ParseRunJobs(R"({"jobs":[{"databaseId":1,"name":"Unit tests","status":"completed","conclusion":"success","url":"u1"},
{"databaseId":2,"name":"Build","status":"completed","conclusion":"failure","url":"u2"},{"databaseId":3,"name":"Wait","status":"queued","conclusion":""}]})", jobs));
    CHECK_EQ(jobs.size(), size_t(3));
    CHECK(jobs[0].state == CheckState::Success);
    CHECK(jobs[1].state == CheckState::Failure);
    CHECK(jobs[2].state == CheckState::Pending);
}

// ------------------------------------------------------------------ リリース / アカウント / リポジトリ
static void TestReleaseAuthRepo()
{
    std::vector<GhRelease> rl;
    CHECK(ParseReleaseList(S(u8R"([{"createdAt":"2026-11-29T14:10:09Z","isDraft":false,"isLatest":true,"isPrerelease":false,"name":"v3.0.1 — 不具合修正","publishedAt":"2026-11-29T21:02:59Z","tagName":"v3.0.1"},
{"isDraft":true,"isPrerelease":true,"name":"","tagName":"v4-rc"},{"name":"no tag"}])"), rl));
    CHECK_EQ(rl.size(), size_t(2));
    CHECK(rl[0].isLatest);
    CHECK_EQ(rl[0].name, S(u8"v3.0.1 — 不具合修正"));
    CHECK(rl[1].isDraft && rl[1].isPrerelease);

    std::vector<GhAccount> ac;
    CHECK(ParseAuthStatus(R"({"hosts":{"github.com":[{"state":"success","active":true,"host":"github.com","login":"ryuto-alt","tokenSource":"C:\\x","scopes":"gist, read:org, repo","gitProtocol":"https"},
{"state":"success","active":false,"login":"second","scopes":"repo"}]}})", ac));
    CHECK_EQ(ac.size(), size_t(2));
    CHECK(ac[0].active);
    CHECK_EQ(ac[0].login, std::string("ryuto-alt"));
    CHECK_EQ(ac[0].scopes, std::string("gist, read:org, repo"));
    CHECK(!ac[1].active);
    CHECK_EQ(ac[1].host, std::string("github.com"));     // host が無ければキーから
    // ログインしていない（hosts が空）
    CHECK(ParseAuthStatus(R"({"hosts":{}})", ac));
    CHECK(ac.empty());

    GhRepo rp;
    CHECK(ParseRepoView(S(u8R"({"defaultBranchRef":{"name":"master"},"description":"DirectX 12 のエンジン","homepageUrl":"https://x","isPrivate":false,"nameWithOwner":"o/r","url":"https://github.com/o/r","visibility":"PUBLIC"})"), rp));
    CHECK_EQ(rp.nameWithOwner, std::string("o/r"));
    CHECK_EQ(rp.defaultBranch, std::string("master"));
    CHECK(!rp.isPrivate);
    CHECK_EQ(rp.description, S(u8"DirectX 12 のエンジン"));
    CHECK(ParseRepoView(R"({"nameWithOwner":"o/p","visibility":"private","defaultBranchRef":null})", rp));
    CHECK(rp.isPrivate);
    CHECK(rp.defaultBranch.empty());
}

// ------------------------------------------------------------------ チェック・失敗の分類
static void TestChecksAndErrors()
{
    CHECK(ClassifyCheck("COMPLETED", "SUCCESS") == CheckState::Success);
    CHECK(ClassifyCheck("COMPLETED", "success") == CheckState::Success);
    CHECK(ClassifyCheck("COMPLETED", "SKIPPED") == CheckState::Neutral);
    CHECK(ClassifyCheck("COMPLETED", "CANCELLED") == CheckState::Failure);
    CHECK(ClassifyCheck("COMPLETED", "TIMED_OUT") == CheckState::Failure);
    CHECK(ClassifyCheck("IN_PROGRESS", "") == CheckState::Pending);
    CHECK(ClassifyCheck("QUEUED", "") == CheckState::Pending);
    CHECK(ClassifyCheck("", "") == CheckState::None);
    CHECK(SummarizeChecks({}).overall == CheckState::None);

    CHECK(ClassifyGhError(0, "") == GhErrorKind::None);
    CHECK(ClassifyGhError(-1, S(u8"gh が見つかりません（PATH を確認してください）")) == GhErrorKind::NotInstalled);
    CHECK(ClassifyGhError(4, "To get started with GitHub CLI, please run:  gh auth login") == GhErrorKind::NotLoggedIn);
    CHECK(ClassifyGhError(1, "HTTP 401: Bad credentials (https://api.github.com/graphql)") == GhErrorKind::NotLoggedIn);
    CHECK(ClassifyGhError(1, "none of the git remotes configured for this repository point to a known GitHub host.") == GhErrorKind::NotGitHubRepo);
    // 実機: remote が GitHub でないとき gh は「… To tell gh about a new GitHub host, please use `gh auth login`」まで続けて出す（ログインの問題ではない）
    CHECK(ClassifyGhError(1, "none of the git remotes configured for this repository point to a known GitHub host. To tell gh about a new GitHub host, please use `gh auth login`") == GhErrorKind::NotGitHubRepo);
    CHECK(ClassifyGhError(1, "error connecting to api.github.com") == GhErrorKind::Network);
    CHECK(ClassifyGhError(1, "release not found") == GhErrorKind::NotFound);
    CHECK(ClassifyGhError(1, "HTTP 404: Not Found") == GhErrorKind::NotFound);
    CHECK(ClassifyGhError(1, "something odd") == GhErrorKind::Other);
    CHECK(std::string(GhErrorHint(GhErrorKind::NotLoggedIn)).size() > 0);
}

// ------------------------------------------------------------------ 時刻・表示
static void TestTimeAndText()
{
    CHECK_EQ(ParseIso8601Utc("1970-01-01T00:00:00Z"), std::int64_t(0));
    CHECK_EQ(ParseIso8601Utc("2000-03-01T00:00:00Z"), std::int64_t(951868800));
    CHECK_EQ(ParseIso8601Utc("2026-11-29T21:02:51Z") - ParseIso8601Utc("2026-11-29T21:02:50Z"), std::int64_t(1));
    CHECK_EQ(ParseIso8601Utc(""), std::int64_t(-1));
    CHECK_EQ(ParseIso8601Utc("garbage-time-string"), std::int64_t(-1));
    CHECK_EQ(ParseIso8601Utc("2026-13-01T00:00:00Z"), std::int64_t(-1));

    CHECK_EQ(FormatDuration(45), S(u8"45秒"));
    CHECK_EQ(FormatDuration(192), S(u8"3分12秒"));
    CHECK_EQ(FormatDuration(3900), S(u8"1時間5分"));
    CHECK_EQ(FormatDuration(-5), std::string("-"));
    CHECK_EQ(FormatAgo(1000, 990), S(u8"たった今"));
    CHECK_EQ(FormatAgo(10000, 10000 - 300), S(u8"5分前"));
    CHECK_EQ(FormatAgo(100000, 100000 - 7200), S(u8"2時間前"));
    CHECK_EQ(FormatAgo(1000000, 1000000 - 86400 * 3), S(u8"3日前"));

    // ログの末尾
    CHECK_EQ(TailLog("a\nb\nc\nd\n", 2), std::string("c\nd"));
    CHECK_EQ(TailLog("a\nb", 5), std::string("a\nb"));
    CHECK_EQ(TailLog("\x1b[31mred\x1b[0m\r\nok\r\n", 2), std::string("red\nok"));
    CHECK_EQ(TailLog(S(u8"一行目\n二行目\n三行目"), 1), S(u8"三行目"));
    CHECK_EQ(TailLog("", 3), std::string(""));
    CHECK_EQ(TailLog("x", 0), std::string(""));
}

// ------------------------------------------------------------------ 下書き・不具合の報告
static void TestDraftsAndBugReport()
{
    PrDraft d = BuildPrDraft("feature/git-powerup-gh", { S(u8"Git: 差分窓を足す") });
    CHECK_EQ(d.title, S(u8"Git: 差分窓を足す"));              // 1 コミットならその題
    CHECK(d.body.find(S(u8"- Git: 差分窓を足す")) != std::string::npos);
    d = BuildPrDraft("feature/git-powerup-gh", { "a", "b", "c" });
    CHECK_EQ(d.title, std::string("git powerup gh"));          // 複数ならブランチ名から
    CHECK(d.body.find("- a\n- b\n- c\n") != std::string::npos);
    d = BuildPrDraft("x", { "1", "2", "3", "4", "5" }, 3);
    CHECK(d.body.find(S(u8"ほか 2 件")) != std::string::npos);
    d = BuildPrDraft("topic", {});
    CHECK_EQ(d.title, std::string("topic"));
    CHECK(d.body.empty());

    BugReportEnv env; env.engineVersion = "3.0.1"; env.gpu = "NVIDIA GeForce RTX 5060"; env.os = "Windows 11"; env.sceneName = S(u8"メイン.json");
    const std::string body = BuildBugReportBody(env);
    CHECK(body.find("3.0.1") != std::string::npos);
    CHECK(body.find("RTX 5060") != std::string::npos);
    CHECK(body.find("Windows 11") != std::string::npos);
    CHECK(body.find(S(u8"メイン.json")) != std::string::npos);
    CHECK(BuildBugReportBody({}).find(S(u8"不明")) != std::string::npos);

    CHECK_EQ(PercentEncode("a b&c=d"), std::string("a%20b%26c%3Dd"));
    CHECK_EQ(PercentEncode(S(u8"日")), std::string("%E6%97%A5"));
    CHECK_EQ(PercentEncode("A-z_0.9~"), std::string("A-z_0.9~"));
    const std::string url = BuildNewIssueUrl("https://github.com/o/r/", "T 1", "b\nx", "bug");
    CHECK_EQ(url, std::string("https://github.com/o/r/issues/new?title=T%201&labels=bug&body=b%0Ax"));
    // 長い本文は縮める（UTF-8 の途中で切らない）
    std::string longBody;
    for (int i = 0; i < 3000; ++i) longBody += S(u8"あ");
    const std::string url2 = BuildNewIssueUrl("https://github.com/o/r", "t", longBody, {}, 1000);
    CHECK(url2.size() <= 1000);
    CHECK(url2.find("%E3%81%82") != std::string::npos);
    CHECK(url2.find("%E3%81%82%E3%81") == std::string::npos || url2.find("%E3%81%82%E3%81%82") != std::string::npos);   // 3 バイトの塊が欠けない
    // %XX の列が 3 の倍数の塊で終わる（途中で切れていない）ことの粗い確認: 注記の後ろで終わる
    CHECK(url2.size() > 300);

    CHECK(IsSafeWebUrl("https://github.com/o/r"));
    CHECK(!IsSafeWebUrl("http://github.com/o/r"));
    CHECK(!IsSafeWebUrl("file:///c:/x"));
    CHECK(!IsSafeWebUrl("https://x.com/a b"));
    CHECK(!IsSafeWebUrl("https://x.com/\"&calc"));
    CHECK(!IsSafeWebUrl(""));
}

// ------------------------------------------------------------------ リリース
static void TestRelease()
{
    std::vector<ReleaseFileEntry> files = {
        { "Game.exe", 5000000 }, { "game.unopak", 900000000 }, { "Game.pdb", 80000000 }, { "assets/a.png", 100 },
        { "assets\\sub\\b.WAV", 200 }, { "D3D12/D3D12Core.dll", 3000 }, { "logs/run.log", 10 }, { ".git/config", 5 },
        { "Thumbs.db", 1 }, { "nested/.dx12/x.json", 3 }, { S(u8"データ/日本語.dat"), 77 }, { "huge.bin", kGhAssetLimitBytes },
        { "old.zip", 10 }, { "CMakeFiles/x", 1 }, { "obj/model.obj", 4 },
    };
    const ReleasePlan p = SelectReleaseFiles(files);
    auto has = [](const std::vector<std::string>& v, const std::string& s) { for (const auto& x : v) if (x == s) return true; return false; };
    CHECK(has(p.included, "Game.exe"));
    CHECK(has(p.included, "game.unopak"));
    CHECK(has(p.included, "assets/a.png"));
    CHECK(has(p.included, "assets\\sub\\b.WAV"));
    CHECK(has(p.included, S(u8"データ/日本語.dat")));
    CHECK(has(p.included, "D3D12/D3D12Core.dll"));
    CHECK(has(p.excluded, "Game.pdb"));
    CHECK(has(p.excluded, "logs/run.log"));
    CHECK(has(p.excluded, ".git/config"));
    CHECK(has(p.excluded, "Thumbs.db"));
    CHECK(has(p.excluded, "nested/.dx12/x.json"));
    CHECK(has(p.excluded, "old.zip"));
    CHECK(has(p.excluded, "CMakeFiles/x"));
    CHECK(has(p.excluded, "obj/model.obj"));          // .obj は中間物として除く（フォルダ名の obj は除かない）
    CHECK(has(p.tooLarge, "huge.bin"));
    CHECK(has(p.included, "huge.bin"));               // 一覧には残し、上限超えとして別に報告する
    CHECK_EQ(p.tooLarge.size(), size_t(1));
    CHECK_EQ(p.totalBytes, std::uint64_t(5000000 + 900000000 + 100 + 200 + 3000 + 77) + kGhAssetLimitBytes);
    // 追加の除外拡張子
    const ReleasePlan p2 = SelectReleaseFiles({ { "a.dat", 1 }, { "b.keep", 1 } }, { ".dat" });
    CHECK_EQ(p2.included.size(), size_t(1));
    CHECK_EQ(p2.excluded.size(), size_t(1));
    // 空
    const ReleasePlan p3 = SelectReleaseFiles({});
    CHECK(p3.included.empty());
    CHECK_EQ(p3.totalBytes, std::uint64_t(0));
    // 1 ファイルの上限の境界
    const ReleasePlan p4 = SelectReleaseFiles({ { "x", kGhAssetLimitBytes - 1 } });
    CHECK(p4.tooLarge.empty());
    // tar の除外パターンは同じ表から作られる
    const std::vector<std::string> pats = ReleaseExcludePatterns({ ".dat" });
    CHECK(has(pats, "*.[pP][dD][bB]"));              // 大文字小文字を区別しない形（bsdtar は区別するため）
    CHECK(has(pats, "*.[dD][aA][tT]"));
    CHECK(has(pats, ".[gG][iI][tT]"));
    CHECK(has(pats, "[tT][hH][uU][mM][bB][sS].[dD][bB]"));

    // タグ
    CHECK(ValidateTag("v1.2.3") == TagCheck::Ok);
    CHECK(ValidateTag(S(u8"v1.0-日本語")) == TagCheck::Ok);
    CHECK(ValidateTag("") == TagCheck::Empty);
    CHECK(ValidateTag("v 1") == TagCheck::BadChars);
    CHECK(ValidateTag("v1:2") == TagCheck::BadChars);
    CHECK(ValidateTag("-v1") == TagCheck::BadForm);
    CHECK(ValidateTag("v1..2") == TagCheck::BadForm);
    CHECK(ValidateTag("v1.") == TagCheck::BadForm);
    CHECK(ValidateTag("v1.lock") == TagCheck::BadForm);
    CHECK(ValidateTag("a\"b") == TagCheck::BadChars);

    // 提案
    CHECK_EQ(SuggestTag("1.2.3", {}), std::string("v1.2.3"));
    CHECK_EQ(SuggestTag("v1.2.3", {}), std::string("v1.2.3"));
    CHECK_EQ(SuggestTag("  2.0 ", {}), std::string("v2.0"));
    CHECK_EQ(SuggestTag("", {}), std::string("v0.1.0"));
    CHECK_EQ(SuggestTag("1.2.3", { "v1.2.3" }), std::string("v1.2.4"));
    CHECK_EQ(SuggestTag("1.2.3", { "v1.2.3", "v1.2.4", "v1.2.5" }), std::string("v1.2.6"));
    CHECK_EQ(SuggestTag("beta", { "vbeta" }), std::string("vbeta-2"));
    CHECK_EQ(SuggestTag("V3", { "v3" }), std::string("v4"));

    // zip 名
    CHECK_EQ(ReleaseZipName("My Game", "v1.0"), std::string("My_Game-v1.0-win64.zip"));
    CHECK_EQ(ReleaseZipName("", "v1"), std::string("game-v1-win64.zip"));
    CHECK_EQ(ReleaseZipName("a/b:c", "v#1"), std::string("a_b_c-v_1-win64.zip"));
    CHECK_EQ(ReleaseZipName(S(u8"ゲーム"), "v1"), S(u8"ゲーム-v1-win64.zip"));
}

// ------------------------------------------------------------------ レビュー指摘の純ロジック
static void TestReviewFixes()
{
    // 秘密情報らしいファイル
    for (const char* p : { ".env", ".env.local", "config/.ENV.production", "keys/server.pem", "a/b/Cert.PFX", "x.p12", "id_rsa", "id_rsa.pub",
                           "id_ed25519", "id_ed25519.pub", "api_token.txt", "MySecret.json", "credentials.json", ".npmrc", ".netrc",
                           "secrets/readme.txt", "private.key" })
        CHECK(!SecretReason(p).empty());
    for (const char* p : { "Game.exe", "assets/a.png", "environment.dll", "monkey.txt", "keyboard.png", "readme.md", "a/b.json" })
        CHECK(SecretReason(p).empty());
    CHECK(SecretReason(".env").find(".env*") != std::string::npos);   // 理由にパターンが入る

    // 選別: 秘密情報は理由つきで除外、リンクも除外。プレビューと tar のパターンが同じ表
    std::vector<ReleaseFileEntry> files = { { "Game.exe", 10 }, { ".env", 5 }, { "cfg/server.PEM", 6 }, { "link", 0, true }, { "Game.pdb", 7 }, { "ok.txt", 3 } };
    const ReleasePlan p = SelectReleaseFiles(files);
    CHECK_EQ(p.included.size(), size_t(2));
    CHECK_EQ(p.includedSizes.size(), size_t(2));
    CHECK_EQ(p.totalBytes, std::uint64_t(13));
    CHECK_EQ(p.excluded.size(), size_t(4));
    CHECK_EQ(p.excludedDetail.size(), size_t(4));
    int secretN = 0;
    for (const ReleaseExcluded& e : p.excludedDetail) { if (e.secret) ++secretN; CHECK(!e.reason.empty()); }
    CHECK_EQ(secretN, 2);
    const std::vector<std::string> pats = ReleaseExcludePatterns();
    auto has = [](const std::vector<std::string>& v, const std::string& s) { for (const auto& x : v) if (x == s) return true; return false; };
    CHECK(has(pats, ".[eE][nN][vV]*"));
    CHECK(has(pats, "*.[pP][eE][mM]"));
    CHECK(has(pats, "*[tT][oO][kK][eE][nN]*"));
    CHECK(has(pats, "[iI][dD]_[rR][sS][aA]*"));

    // 出力フォルダがプロジェクトのルート / 親か
    CHECK(IsRootOrAncestor("C:/proj", "c:\\Proj\\"));
    CHECK(IsRootOrAncestor("C:\\", "C:/proj"));
    CHECK(IsRootOrAncestor("C:/Users", "C:/Users/me/proj"));
    CHECK(!IsRootOrAncestor("C:/proj/build", "C:/proj"));
    CHECK(!IsRootOrAncestor("C:/proj2", "C:/proj"));
    CHECK(!IsRootOrAncestor("", "C:/proj"));

    // zip の一覧との突き合わせ
    const std::string tv =
        "-rw-rw-rw-  0 0      0          10 Dec 13 12:00 Game.exe\r\n"
        "drwxrwxrwx  0 0      0           0 Dec 13 12:00 assets/\r\n"
        "-rw-rw-rw-  0 0      0           3 Dec 13 12:00 ok.txt\r\n";
    const std::vector<TarEntry> te = ParseTarVerbose(tv);
    CHECK_EQ(te.size(), size_t(3));
    CHECK(te[1].isDir);
    CHECK_EQ(te[0].size, std::uint64_t(10));
    CHECK_EQ(te[2].name, std::string("ok.txt"));
    CHECK(CompareZipWithPlan(te, p).empty());
    std::vector<TarEntry> bad = te;
    bad.push_back({ ".env", 5, false });
    CHECK(!CompareZipWithPlan(bad, p).empty());
    std::vector<TarEntry> bad2 = te;
    bad2.push_back({ "extra.bin", 1, false });
    CHECK(!CompareZipWithPlan(bad2, p).empty());
    std::vector<TarEntry> fewer = { te[0] };
    CHECK(!CompareZipWithPlan(fewer, p).empty());
    CHECK(ParseTarVerbose("").empty());
    CHECK(ParseTarVerbose("garbage\n").empty());

    // エラーの分類
    CHECK(ClassifyGhError(1, "unknown flag: --json") == GhErrorKind::OldGh);
    CHECK(ClassifyGhError(1, "Unknown JSON field: \"isCrossRepository\"") == GhErrorKind::OldGh);
    CHECK(ClassifyGhError(1, "X No default remote repository has been set for this directory.") == GhErrorKind::NoDefaultRepo);
    CHECK(ClassifyGhError(1, "please run: gh repo set-default") == GhErrorKind::NoDefaultRepo);
    CHECK(std::string(GhErrorHint(GhErrorKind::NoDefaultRepo)).find("gh repo set-default") != std::string::npos);
    CHECK(!std::string(GhErrorHint(GhErrorKind::OldGh)).empty());

    // -R の組み立て
    const std::vector<std::string> base = { "pr", "merge", "5", "--squash" };
    const std::vector<std::string> withR = WithRepoArg(base, "owner/repo");
    CHECK_EQ(withR.size(), size_t(6));
    CHECK_EQ(withR[4], std::string("-R"));
    CHECK_EQ(withR[5], std::string("owner/repo"));
    CHECK(WithRepoArg(base, "") == base);

    // remote と head の書式
    const std::vector<GitRemote> rs = ParseRemoteV(
        "origin\thttps://github.com/me/game.git (fetch)\r\norigin\thttps://github.com/me/game.git (push)\r\n"
        "upstream\tgit@github.com:Org/Game.git (fetch)\r\nupstream\tgit@github.com:Org/Game.git (push)\r\nlab\thttps://gitlab.com/x/y.git (push)\r\n");
    CHECK_EQ(rs.size(), size_t(3));
    CHECK_EQ(RepoFromRemoteUrl(rs[0].url), std::string("me/game"));
    CHECK_EQ(RepoFromRemoteUrl(rs[1].url), std::string("Org/Game"));
    CHECK_EQ(RepoFromRemoteUrl(rs[2].url), std::string());
    CHECK_EQ(FindRemoteForRepo(rs, "org/game"), std::string("upstream"));
    CHECK_EQ(FindRemoteForRepo(rs, "me/game"), std::string("origin"));
    CHECK_EQ(FindRemoteForRepo(rs, "no/where"), std::string());
    CHECK_EQ(BuildHeadArg("me/game", "me/game", "feature/x"), std::string("feature/x"));
    CHECK_EQ(BuildHeadArg("Org/Game", "me/game", "feature/x"), std::string("me:feature/x"));
    CHECK_EQ(BuildHeadArg("org/game", "ORG/GAME", "b"), std::string("b"));
    CHECK_EQ(BuildHeadArg("org/game", "", "b"), std::string("b"));
    CHECK(IsCommitOnRemote("  origin/main\n"));
    CHECK(!IsCommitOnRemote("\n  \n"));

    // レビュー状態の日本語
    CHECK_EQ(std::string(ReviewStateLabel("DISMISSED")), S(u8"取り下げ済み"));
    CHECK_EQ(std::string(ReviewStateLabel("PENDING")), S(u8"未送信"));
    CHECK_EQ(std::string(ReviewStateLabel("approved")), S(u8"承認"));
    CHECK_EQ(std::string(ReviewStateLabel("???")), std::string());

    GhRelease rel;
    CHECK(ParseReleaseView("{\"tagName\":\"v1\",\"isDraft\":true,\"url\":\"https://x\"}", rel));
    CHECK(rel.isDraft);
    CHECK(!ParseReleaseView("{}", rel));
}

int main()
{
    TestReviewFixes();
    TestPrList();
    TestPrView();
    TestBroken();
    TestIssue();
    TestRuns();
    TestReleaseAuthRepo();
    TestChecksAndErrors();
    TestTimeAndText();
    TestDraftsAndBugReport();
    TestRelease();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
