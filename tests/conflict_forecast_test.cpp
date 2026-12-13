// ConflictForecast（競合の予報）のテスト。
//  ・純ロジック: ファイルの重なり / シーンのフィールド単位の判定 / merge-tree 出力の解析 / 要約文
//  ・結合: 本物の git で origin（bare）と 2 つの作業コピーを作り、競合しそう / 自動で合わせられそう / 重ならない を確かめる。
// git が無ければ結合部分はスキップ。一時フォルダは saferm で消す。

#include "project/ConflictForecast.h"
#include "project/GitIntegration.h"
#include "core/SafeRemove.h"

#include <Windows.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;
using namespace dx12e::conflictforecast;
using scenemerge::json;

static int g_failures = 0;
static int g_checks   = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

static json Ent(const std::string& guid, const std::string& name, json extra = json::object())
{
    json e = extra;
    e["guid"] = guid;
    e["name"] = name;
    return e;
}
static json Scene(json entities)
{
    json s = json::object();
    s["version"] = 2;
    s["entities"] = std::move(entities);
    return s;
}

static void Test_Overlap()
{
    const auto o = OverlapFiles({ "A/x.txt", "b.lua", "c.png", "A/x.txt" }, { "a\\X.txt", "c.png", "d" });
    CHECK(o.size() == 2 && o[0] == "A/x.txt" && o[1] == "c.png");
    CHECK(OverlapFiles({}, { "a" }).empty());
    CHECK(OverlapFiles({ "a" }, {}).empty());
}

static void Test_JudgeScene()
{
    const json base = Scene(json::array({
        Ent("a", "Player", json{{"transform", {{"position", {0, 0, 0}}}}, {"light", {{"intensity", 1.0}}}}),
        Ent("b", "Rock",   json{{"transform", {{"position", {5, 0, 0}}}}}),
    }));
    // 同じエンティティの別フィールド → 競合しない
    json ours = base, theirs = base;
    ours["entities"][0]["transform"]["position"] = json::array({1, 0, 0});
    theirs["entities"][0]["light"]["intensity"] = 2.0;
    CHECK(!JudgeScene(base, ours, theirs).conflict);

    // 別のエンティティ → 競合しない
    json ours2 = base, theirs2 = base;
    ours2["entities"][0]["transform"]["position"] = json::array({1, 0, 0});
    theirs2["entities"][1]["transform"]["position"] = json::array({9, 0, 0});
    CHECK(!JudgeScene(base, ours2, theirs2).conflict);

    // 同じエンティティの同じフィールドを別の値に → 競合
    json ours3 = base, theirs3 = base;
    ours3["entities"][0]["transform"]["position"] = json::array({1, 0, 0});
    theirs3["entities"][0]["transform"]["position"] = json::array({2, 0, 0});
    SceneVerdict v = JudgeScene(base, ours3, theirs3);
    CHECK(v.conflict && v.conflictCount == 1 && v.details.size() == 1);
    CHECK(v.details[0] == "Player の transform.position");

    // 同じ値にそろえた → 競合しない
    json ours4 = base, theirs4 = base;
    ours4["entities"][0]["transform"]["position"] = json::array({3, 0, 0});
    theirs4["entities"][0]["transform"]["position"] = json::array({3, 0, 0});
    CHECK(!JudgeScene(base, ours4, theirs4).conflict);

    // 片方で削除・もう片方で変更 → 競合
    json ours5 = base, theirs5 = base;
    ours5["entities"].erase(ours5["entities"].begin() + 1);
    theirs5["entities"][1]["transform"]["position"] = json::array({7, 0, 0});
    CHECK(JudgeScene(base, ours5, theirs5).conflict);
}

static void Test_ParseMergeTree()
{
    const std::string out = "0123456789abcdef0123456789abcdef01234567\nassets/a.txt\nassets/b.json\n\nAUTO-MERGING a\nCONFLICT (content): ...\n";
    const auto c = ParseMergeTreeConflicts(out);
    CHECK(c.size() == 2 && c[0] == "assets/a.txt" && c[1] == "assets/b.json");
    CHECK(ParseMergeTreeConflicts("0123abcd\n").empty());
    CHECK(ParseMergeTreeConflicts("").empty());
    CHECK(ParseMergeTreeConflicts("0123abcd\r\nx.txt\r\n").size() == 1);
}

static void Test_Summary()
{
    Forecast f;
    CHECK(SummaryText(f) == "競合の予報を出せません");
    f.reason = "origin がありません";
    CHECK(SummaryText(f) == "origin がありません");
    f.available = true;
    f.remoteRef = "origin/main";
    CHECK(SummaryText(f).find("ありません") != std::string::npos);
    f.files.push_back({ "a", Level::SameFile, "" });
    CHECK(SummaryText(f).find("自動で合わせられそう") != std::string::npos && SummaryText(f).find("競合しそう") == std::string::npos);
    f.files.push_back({ "b", Level::Conflict, "" });
    CHECK(SummaryText(f).find("競合しそうなファイルが 1 件") != std::string::npos);
    CHECK(f.ConflictCount() == 1 && f.SameFileCount() == 1);
}

// ---- 結合 ----

static std::string U(const fs::path& p) { const std::u8string s = p.u8string(); return std::string(s.begin(), s.end()); }
static void WriteText(const fs::path& p, const std::string& t)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary);
    o << t;
}
static GitResult G(const fs::path& dir, const std::vector<std::string>& args) { return GitIntegration::RunGitArgs(U(dir), args); }
static void Init(const fs::path& dir)
{
    G(dir, { "config", "user.name", "t" });
    G(dir, { "config", "user.email", "t@example.com" });
    G(dir, { "config", "core.autocrlf", "false" });
    G(dir, { "config", "commit.gpgsign", "false" });
}
static void CommitAll(const fs::path& dir, const std::string& msg)
{
    G(dir, { "add", "-A" });
    G(dir, { "commit", "-q", "-m", msg });
}

static void Test_Integration(const fs::path& root)
{
    const fs::path bare = root / "origin.git";
    const fs::path a = root / "a";
    const fs::path b = root / "b";
    fs::create_directories(bare);
    fs::create_directories(a);
    G(bare, { "init", "-q", "--bare", "-b", "main" });
    G(a, { "init", "-q", "-b", "main" });
    Init(a);
    G(a, { "remote", "add", "origin", U(bare) });

    const json base = Scene(json::array({
        Ent("p", "Player", json{{"transform", {{"position", {0, 0, 0}}}}, {"light", {{"intensity", 1.0}}}}),
    }));
    WriteText(a / "assets" / "scenes" / "main.json", base.dump(2) + "\n");
    WriteText(a / "readme.txt", "line1\nline2\nline3\nline4\nline5\n");
    WriteText(a / "script.lua", "print('a')\n");
    WriteText(a / "tex.bin", std::string("\0\1\2\3", 4));
    CommitAll(a, "base");
    G(a, { "push", "-q", "-u", "origin", "main" });

    G(root, { "clone", "-q", U(bare), U(b) });
    Init(b);

    // b（相手）: シーンの Player の位置を変更、readme の 1 行目を変更、script.lua を変更、tex.bin を変更
    json theirs = base;
    theirs["entities"][0]["transform"]["position"] = json::array({5, 0, 0});
    WriteText(b / "assets" / "scenes" / "main.json", theirs.dump(2) + "\n");
    WriteText(b / "readme.txt", "THEIRS\nline2\nline3\nline4\nline5\n");
    WriteText(b / "script.lua", "print('theirs')\n");
    WriteText(b / "tex.bin", std::string("\0\7\7\7", 4));
    CommitAll(b, "theirs");
    G(b, { "push", "-q", "origin", "main" });

    // 何も変えていない a: 予報は「重ならない」
    G(a, { "fetch", "-q", "origin" });
    Forecast f0 = Run(U(a));
    CHECK(f0.available);
    CHECK(f0.remoteRef == "origin/main");
    CHECK(f0.files.empty());
    CHECK(f0.fetchedAt > 1'600'000'000);   // 最後のフェッチの時刻が出る
    CHECK(FetchedAt(U(a), "origin/main") > 0);

    // a（手元）: 未コミットで変更する。
    //   シーン: Player の light を変更（別フィールド → 自動で合わせられる）
    //   readme: 末尾の行を変更（離れた行 → 自動で合わせられる）
    //   script.lua: 同じ行を変更（競合）
    //   tex.bin: バイナリを変更（競合）
    json ours = base;
    ours["entities"][0]["light"]["intensity"] = 4.0;
    WriteText(a / "assets" / "scenes" / "main.json", ours.dump(2) + "\n");
    WriteText(a / "readme.txt", "line1\nline2\nline3\nline4\nOURS\n");
    WriteText(a / "script.lua", "print('ours')\n");
    WriteText(a / "tex.bin", std::string("\0\x09\x09\x09", 4));
    WriteText(a / "only_mine.txt", "x");

    Forecast f1 = Run(U(a));
    CHECK(f1.available);
    CHECK(!f1.usedMergeTree);   // 未コミットの変更があるので重なりで判定する
    auto find = [&](const Forecast& f, const std::string& p) -> const FileForecast* {
        for (const auto& x : f.files) if (x.path == p) return &x;
        return nullptr;
    };
    CHECK(f1.files.size() == 4);
    CHECK(find(f1, "assets/scenes/main.json") && find(f1, "assets/scenes/main.json")->level == Level::SameFile);
    CHECK(find(f1, "readme.txt") && find(f1, "readme.txt")->level == Level::SameFile);
    CHECK(find(f1, "script.lua") && find(f1, "script.lua")->level == Level::Conflict);
    CHECK(find(f1, "tex.bin") && find(f1, "tex.bin")->level == Level::Conflict);
    CHECK(!find(f1, "only_mine.txt"));
    CHECK(f1.ConflictCount() == 2);

    // シーンの同じフィールドを両方で変更 → 競合
    json ours2 = base;
    ours2["entities"][0]["transform"]["position"] = json::array({1, 1, 1});
    WriteText(a / "assets" / "scenes" / "main.json", ours2.dump(2) + "\n");
    Forecast f2 = Run(U(a));
    CHECK(find(f2, "assets/scenes/main.json") && find(f2, "assets/scenes/main.json")->level == Level::Conflict);
    CHECK(find(f2, "assets/scenes/main.json")->detail.find("Player の transform.position") != std::string::npos);

    // コミットして未コミットの変更が無くなれば merge-tree（使える git なら）で判定する
    CommitAll(a, "ours");
    Forecast f3 = Run(U(a));
    CHECK(f3.available);
    CHECK(f3.ConflictCount() >= 2);   // script.lua / tex.bin（シーンは merge-tree が競合と言っても SceneMerge で確かめる）
    CHECK(find(f3, "script.lua") && find(f3, "script.lua")->level == Level::Conflict);
    CHECK(find(f3, "assets/scenes/main.json") && find(f3, "assets/scenes/main.json")->level == Level::Conflict);
    std::printf("  merge-tree を使った: %s\n", f3.usedMergeTree ? "はい" : "いいえ（git が古い）");

    // 手元のシーンを別フィールドの変更に直して再コミット → シーンは「自動で合わせられそう」
    json ours3 = base;
    ours3["entities"][0]["light"]["intensity"] = 4.0;
    WriteText(a / "assets" / "scenes" / "main.json", ours3.dump(2) + "\n");
    CommitAll(a, "ours scene fix");
    Forecast f4 = Run(U(a));
    CHECK(find(f4, "assets/scenes/main.json") && find(f4, "assets/scenes/main.json")->level == Level::SameFile);

    // 手元の版は「git が保存する形」で比べる: 改行を LF に正規化する設定なら、CRLF の作業ツリーでも LF の内容になる
    WriteText(a / ".gitattributes", "*.txt text eol=lf\n");
    WriteText(a / "crlf.txt", "x\r\ny\r\n");
    std::string norm;
    CHECK(NormalizedWorkTreeText(U(a), "crlf.txt", norm));
    CHECK(norm == "x\ny\n");
    // 設定が無い拡張子は生のまま
    WriteText(a / "raw.dat", "x\r\ny\r\n");
    CHECK(NormalizedWorkTreeText(U(a), "raw.dat", norm) && norm == "x\r\ny\r\n");
    CHECK(!NormalizedWorkTreeText(U(a), "no_such_file.txt", norm));

    // 偽の競合が出ない: 相手の readme（LF）と、手元が CRLF に見えるだけの同じ内容は「同じ内容」になる
    WriteText(a / "readme.txt", "THEIRS\r\nline2\r\nline3\r\nline4\r\nline5\r\n");
    Forecast f5 = Run(U(a));
    CHECK(find(f5, "readme.txt") && find(f5, "readme.txt")->level == Level::SameFile);
}

int main()
{
    Test_Overlap();
    Test_JudgeScene();
    Test_ParseMergeTree();
    Test_Summary();

    if (!GitIntegration::IsGitAvailable()) { std::printf("git が無いので結合テストをスキップ\n"); }
    else
    {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const fs::path tempBase = fs::path(tmp);
        const fs::path root = tempBase / (L"uno_forecast_test_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        saferm::RemoveAll(root, ec, tempBase);
        fs::create_directories(root, ec);
        Test_Integration(root);
        saferm::RemoveAll(root, ec, tempBase);
    }
    std::printf("ConflictForecastTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
