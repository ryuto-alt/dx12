// シーンのマージドライバ（DX12Engine.exe --git-merge-scene）を本物の git で確かめる結合テスト。
//
// 一時フォルダにリポジトリを作り、.gitattributes と merge.unoscene.driver を設定して 2 ブランチをマージする。
//   (1) 別のエンティティを変えた            → 競合なしで両方入る
//   (2) 同じエンティティの別フィールドを変えた → 競合なしで両方入る
//   (3) 同じフィールドを別の値にした          → 競合として止まり、競合の一覧が <project>/.dx12/merge-conflicts/ に書かれる
//   (4) 削除と変更                           → 競合（entity）
// 使い方: GitMergeDriverTests <DX12Engine.exe のパス>。git が無い環境ではスキップ（終了コード 0）。
// 窓も GPU も使わない（--git-merge-scene はヘッドレス入口）。

#include "core/SafeRemove.h"
#include "scene/SceneFormatV2.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace
{
int g_failures = 0;
int g_checks   = 0;
fs::path g_repo;
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

static int Sh(const std::string& cmd)
{
#ifdef _WIN32
    return std::system(("\"" + cmd + "\"").c_str());   // cmd /c "..." の外側の引用符
#else
    return std::system(cmd.c_str());
#endif
}

// 作業ツリーで git を実行する。出力は out へ（null なら捨てる）
static int Git(const std::string& args, const fs::path& out = {})
{
#ifdef _WIN32
    std::string cmd = "cd /d \"" + g_repo.string() + "\" && git " + args;
    cmd += out.empty() ? " > nul 2>&1" : " > \"" + out.string() + "\" 2>&1";
#else
    std::string cmd = "cd \"" + g_repo.string() + "\" && git " + args;
    cmd += out.empty() ? " > /dev/null 2>&1" : " > \"" + out.string() + "\" 2>&1";
#endif
    return Sh(cmd);
}

static std::string ReadFile(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void WriteText(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

static const fs::path kScene = "assets/scenes/main.json";

// v2 の形（保存と同じ）で書く
static void WriteScene(const json& scene)
{
    json j = scene;
    dx12e::scenefmt::ConvertToV2(j);
    WriteText(g_repo / kScene, dx12e::scenefmt::DumpSceneV2(j));
}

static json ReadScene()
{
    json j = json::parse(ReadFile(g_repo / kScene), nullptr, false);
    if (j.is_object()) dx12e::scenefmt::InflateScene(j);
    return j;
}

static json* FindEnt(json& scene, const std::string& guid)
{
    for (auto& e : scene["entities"])
        if (e.value("guid", "") == guid) return &e;
    return nullptr;
}

static json Ent(const std::string& guid, const std::string& name, double x, double y, double z)
{
    return json{{"guid", guid}, {"name", name}, {"transform", {{"position", json::array({x, y, z})}}}};
}

static bool Commit(const std::string& msg)
{
    return Git("add -A") == 0 && Git("commit -q -m \"" + msg + "\"") == 0;
}

static void Run(const std::string& exePath)
{
    // ---- リポジトリを作る ----
    if (Git("init -q") != 0) { CHECK(false); return; }
    Git("symbolic-ref HEAD refs/heads/main");
    Git("config user.email test@example.com");
    Git("config user.name test");
    Git("config commit.gpgsign false");
    Git("config core.autocrlf false");

    // ドライバの登録（設計書 2-E と同じ形）。git config の値を .git/config へ直接書く（引用符・% のエスケープを避けるため）
    std::string exe = exePath;
    for (char& c : exe) if (c == '\\') c = '/';
    {
        std::ofstream cfg(g_repo / ".git" / "config", std::ios::app | std::ios::binary);
        cfg << "[merge \"unoscene\"]\n"
            << "\tname = Uno scene merge\n"
            << "\tdriver = \\\"" << exe << "\\\" --git-merge-scene %O %A %B %P\n";
    }
    WriteText(g_repo / ".gitattributes", "assets/scenes/**/*.json merge=unoscene\n*.prefab merge=unoscene\n");
    WriteText(g_repo / ".gitignore", ".dx12/\n");
    WriteText(g_repo / "game.dx12proj", "{}\n");

    json base = json::object();
    base["version"] = 2;
    base["postProcess"] = {{"bloom", 0.5}, {"exposure", 1.0}};
    base["entities"] = json::array({Ent("00000000000000a1", "A", 0, 0, 0), Ent("00000000000000b2", "B", 0, 0, 0),
                                    Ent("00000000000000c3", "C", 0, 0, 0)});
    WriteScene(base);
    CHECK(Commit("base"));

    const fs::path conflictList = g_repo / ".dx12" / "merge-conflicts" / "assets_scenes_main.json.json";

    // ---- (1) 別のエンティティを変えた ----
    CHECK(Git("checkout -q -b theirs1") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000b2"))["transform"]["position"] = json::array({0, 2, 0});
        s["postProcess"]["exposure"] = 2.0;
        WriteScene(s);
        CHECK(Commit("theirs1: B moved"));
    }
    CHECK(Git("checkout -q main") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000a1"))["transform"]["position"] = json::array({1, 0, 0});
        s["entities"].push_back(Ent("00000000000000d4", "D", 7, 7, 7));
        WriteScene(s);
        CHECK(Commit("ours1: A moved, D added"));
    }
    const int rc1 = Git("merge theirs1 --no-edit");
    CHECK(rc1 == 0);
    {
        json s = ReadScene();
        CHECK(s.is_object());
        if (s.is_object())
        {
            CHECK((*FindEnt(s, "00000000000000a1"))["transform"]["position"] == json::array({1, 0, 0}));
            CHECK((*FindEnt(s, "00000000000000b2"))["transform"]["position"] == json::array({0, 2, 0}));
            CHECK(FindEnt(s, "00000000000000d4") != nullptr);
            CHECK(s["postProcess"]["exposure"] == 2.0 && s["postProcess"]["bloom"] == 0.5);
            CHECK(s["entities"].size() == 4);
        }
        CHECK(!fs::exists(conflictList));
        // v2 のまま（1 行 1 体）で保存されている
        const std::string text = ReadFile(g_repo / kScene);
        CHECK(text.find("\"version\": 2") != std::string::npos);
        size_t lines = 0;
        for (char c : text) if (c == '\n') ++lines;
        CHECK(lines < 30);
    }

    // ---- (2) 同じエンティティの別フィールド ----
    CHECK(Git("checkout -q -b theirs2") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000c3"))["meshRenderer"] = {{"modelPath", "models/box.glb"}};
        WriteScene(s);
        CHECK(Commit("theirs2: C gets mesh"));
    }
    CHECK(Git("checkout -q main") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000c3"))["transform"]["position"] = json::array({0, 0, 9});
        WriteScene(s);
        CHECK(Commit("ours2: C moved"));
    }
    CHECK(Git("merge theirs2 --no-edit") == 0);
    {
        json s = ReadScene();
        json* c = s.is_object() ? FindEnt(s, "00000000000000c3") : nullptr;
        CHECK(c != nullptr);
        if (c)
        {
            CHECK((*c)["transform"]["position"] == json::array({0, 0, 9}));
            CHECK((*c)["meshRenderer"]["modelPath"] == "models/box.glb");
        }
        CHECK(!fs::exists(conflictList));
    }

    // ---- (3) 同じフィールドを別の値に → 競合 ----
    CHECK(Git("checkout -q -b theirs3") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000b2"))["transform"]["position"] = json::array({9, 9, 9});
        WriteScene(s);
        CHECK(Commit("theirs3: B -> 9,9,9"));
    }
    CHECK(Git("checkout -q main") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000b2"))["transform"]["position"] = json::array({5, 5, 5});
        WriteScene(s);
        CHECK(Commit("ours3: B -> 5,5,5"));
    }
    const int rc3 = Git("merge theirs3 --no-edit");
    CHECK(rc3 != 0);   // 競合として止まる
    {
        const fs::path unmerged = g_repo / "unmerged.txt";
        Git("ls-files -u", unmerged);
        CHECK(ReadFile(unmerged).find("assets/scenes/main.json") != std::string::npos);
        fs::remove(unmerged);

        CHECK(fs::exists(conflictList));
        const json list = json::parse(ReadFile(conflictList), nullptr, false);
        CHECK(list.is_object() && list.value("format", 0) == 1 && list.value("scene", "") == "assets/scenes/main.json");
        if (list.is_object() && list.contains("conflicts") && list["conflicts"].is_array())
        {
            CHECK(list["conflicts"].size() == 1);
            if (list["conflicts"].size() == 1)
            {
                const json& c = list["conflicts"][0];
                CHECK(c["type"] == "field" && c["component"] == "transform" && c["field"] == "position");
                CHECK(c["guid"] == "00000000000000b2" && c["entityName"] == "B");
                CHECK(c["ours"] == json::array({5, 5, 5}) && c["theirs"] == json::array({9, 9, 9}));
                CHECK(c["base"] == json::array({0, 2, 0}));
            }
        }
        // ファイルには ours の値で書かれている
        json s = ReadScene();
        CHECK(s.is_object() && (*FindEnt(s, "00000000000000b2"))["transform"]["position"] == json::array({5, 5, 5}));
    }
    CHECK(Git("merge --abort") == 0);

    // ---- (4) 削除と変更 → 競合（entity） ----
    fs::remove(conflictList);
    CHECK(Git("checkout -q -b theirs4") == 0);
    {
        json s = ReadScene();
        json::array_t& ents = *s["entities"].get_ptr<json::array_t*>();
        for (size_t i = 0; i < ents.size(); ++i)
            if (ents[i].value("guid", "") == "00000000000000d4") { ents.erase(ents.begin() + static_cast<std::ptrdiff_t>(i)); break; }
        WriteScene(s);
        CHECK(Commit("theirs4: D removed"));
    }
    CHECK(Git("checkout -q main") == 0);
    {
        json s = ReadScene();
        (*FindEnt(s, "00000000000000d4"))["name"] = "D2";
        WriteScene(s);
        CHECK(Commit("ours4: D renamed"));
    }
    CHECK(Git("merge theirs4 --no-edit") != 0);
    {
        CHECK(fs::exists(conflictList));
        const json list = json::parse(ReadFile(conflictList), nullptr, false);
        bool sawEntity = false;
        if (list.is_object() && list.contains("conflicts"))
            for (const auto& c : list["conflicts"])
                if (c.value("type", "") == "entity" && c.value("guid", "") == "00000000000000d4" && !c.contains("theirs") && c.contains("ours"))
                    sawEntity = true;
        CHECK(sawEntity);
        json s = ReadScene();
        CHECK(s.is_object() && FindEnt(s, "00000000000000d4") != nullptr);   // ours のまま残る
    }
    Git("merge --abort");
}

int main(int argc, char** argv)
{
    if (Sh("git --version > nul 2>&1") != 0)
    {
        std::printf("git が見つからないのでスキップします\n");
        return 0;
    }
    if (argc < 2 || !fs::exists(argv[1]))
    {
        std::printf("FAIL: DX12Engine.exe のパスが渡されていません（引数 1）\n");
        return 1;
    }
    const fs::path tmpBase = fs::temp_directory_path();
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    g_repo = tmpBase / ("uno_git_merge_it_" + std::to_string(pid));
    saferm::RemoveAll(g_repo, tmpBase);
    fs::create_directories(g_repo);

    Run(fs::absolute(argv[1]).string());   // 作業ツリーの中から呼ばれるので絶対パスにする

    saferm::RemoveAll(g_repo, tmpBase);
    std::printf("GitMergeDriver: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
