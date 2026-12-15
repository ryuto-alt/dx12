// 保存まわりの単体テスト（W05-12）。
//   ・SceneFileNameFromInput（editor/SceneFileName.h）: 禁止文字 / 予約名 / 末尾の空白とドット / .json の重複
//   ・既存ファイルの検出（Windows は大文字小文字を区別しない）
//   ・ProjectManager::SaveLastOpenedScene が実在しないパスを記録しない
// GPU / ImGui は不要。editor_state.json は DX12E_DATA_DIR で temp 配下へ向ける。
#include "editor/SceneFileName.h"
#include "editor/ToolDocLogic.h"
#include "project/Project.h"
#include "project/ProjectManager.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace dx12e;
namespace fs = std::filesystem;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                            \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                      \
    } while (0)

bool NameIs(std::string_view in, const char* expect)
{
    const auto r = SceneFileNameFromInput(in);
    return r && *r == expect;
}
bool NameRejected(std::string_view in) { return !SceneFileNameFromInput(in).has_value(); }

void TestNames()
{
    CHECK(NameIs("Forest", "Forest.json"));
    CHECK(NameIs("Forest.json", "Forest.json"));
    CHECK(NameIs("Forest.JSON", "Forest.json"));
    CHECK(NameIs("Forest.json.json", "Forest.json"));
    CHECK(NameIs("  Forest  ", "Forest.json"));
    CHECK(NameIs("Forest...", "Forest.json"));
    CHECK(NameIs("Forest. .", "Forest.json"));
    CHECK(NameIs("森 の シーン", "森 の シーン.json"));
    CHECK(NameIs("a.b", "a.b.json"));
    CHECK(NameIs("CONSOLE", "CONSOLE.json"));       // 予約名の前方一致は不可ではない
    CHECK(NameIs("COM10", "COM10.json"));
    CHECK(NameIs("LPT0", "LPT0.json"));

    CHECK(NameRejected(""));
    CHECK(NameRejected("   "));
    CHECK(NameRejected("..."));
    CHECK(NameRejected(".json"));
    CHECK(NameRejected(" .json "));
    CHECK(NameRejected("a/b"));
    CHECK(NameRejected("a\\b"));
    CHECK(NameRejected("a:b"));
    CHECK(NameRejected("a*b"));
    CHECK(NameRejected("a?b"));
    CHECK(NameRejected("a\"b"));
    CHECK(NameRejected("a<b"));
    CHECK(NameRejected("a>b"));
    CHECK(NameRejected("a|b"));
    CHECK(NameRejected(std::string_view("a\x01" "b")));
    CHECK(NameRejected("CON"));
    CHECK(NameRejected("con"));
    CHECK(NameRejected("Prn"));
    CHECK(NameRejected("AUX.json"));
    CHECK(NameRejected("nul"));
    CHECK(NameRejected("COM1"));
    CHECK(NameRejected("com9"));
    CHECK(NameRejected("LPT3"));
    CHECK(NameRejected("CON.txt"));
    CHECK(NameRejected(std::string(300, 'a')));
}

void TestExistence(const fs::path& root)
{
    const fs::path f = root / "Forest.json";
    { std::ofstream o(f, std::ios::binary); o << "{}"; }
    std::error_code ec;
    CHECK(fs::exists(f, ec));
    CHECK(!fs::exists(root / "Meadow.json", ec));
    // 大文字小文字だけ違う名前は Windows では同じファイル
    CHECK(fs::exists(root / "FOREST.JSON", ec));
    CHECK(fs::equivalent(f, root / "forest.json", ec));
}

void TestLastOpened(const fs::path& root)
{
    const fs::path real = root / "Real.json";
    { std::ofstream o(real, std::ios::binary); o << "{}"; }
    const std::string realStr = real.string();

    ProjectManager::SaveLastOpenedScene(realStr);
    CHECK(ProjectManager::LoadLastOpenedScene() == realStr);

    // 実在しないパスは記録しない（直前の値が残る）
    ProjectManager::SaveLastOpenedScene((root / "Ghost.json").string());
    CHECK(ProjectManager::LoadLastOpenedScene() == realStr);
    ProjectManager::SaveLastOpenedScene("");
    CHECK(ProjectManager::LoadLastOpenedScene() == realStr);
}
}  // namespace

// ---- ツール窓（VFX / UI アニメ / スプライトシート）の共通ロジック（editor/ToolDocLogic.h）----
std::string StemOf(const char* in, const char* ext = ".json")
{
    const auto r = tooldoc::StemFromInput(in, ext);
    return r.Ok() ? r.stem : std::string("<") + std::to_string(static_cast<int>(r.error)) + ">";
}

void TestToolDoc(const fs::path& root)
{
    using tooldoc::NameError;
    CHECK(StemOf("Fire") == "Fire");
    CHECK(StemOf("Fire.json") == "Fire");
    CHECK(StemOf("Fire.JSON.json") == "Fire");
    CHECK(StemOf("  Fire.  ") == "Fire");
    CHECK(StemOf("森の炎") == "森の炎");
    CHECK(StemOf("clip", ".uianim") == "clip");
    CHECK(StemOf("clip.uianim", ".uianim") == "clip");
    CHECK(StemOf("a.b") == "a.b");

    CHECK(tooldoc::StemFromInput("", ".json").error == NameError::Empty);
    CHECK(tooldoc::StemFromInput(" ... ", ".json").error == NameError::Empty);
    CHECK(tooldoc::StemFromInput(".json", ".json").error == NameError::Empty);
    CHECK(tooldoc::StemFromInput("a/b", ".json").error == NameError::Separator);
    CHECK(tooldoc::StemFromInput("../x", ".json").error == NameError::Separator);
    CHECK(tooldoc::StemFromInput("a\\b", ".json").error == NameError::Separator);
    CHECK(tooldoc::StemFromInput("a..b", ".json").error == NameError::DotDot);
    CHECK(tooldoc::StemFromInput("C:x", ".json").error == NameError::DriveSpec);
    CHECK(tooldoc::StemFromInput("c:", ".json").error == NameError::DriveSpec);
    CHECK(tooldoc::StemFromInput("ab:c", ".json").error == NameError::IllegalChar);   // ドライブ指定ではない位置の ':'
    CHECK(tooldoc::StemFromInput("a*b", ".json").error == NameError::IllegalChar);
    CHECK(tooldoc::StemFromInput("a?b", ".json").error == NameError::IllegalChar);
    CHECK(tooldoc::StemFromInput("a|b", ".json").error == NameError::IllegalChar);
    CHECK(tooldoc::StemFromInput("a\"b", ".json").error == NameError::IllegalChar);
    CHECK(tooldoc::StemFromInput("a<b>", ".json").error == NameError::IllegalChar);
    CHECK(tooldoc::StemFromInput(std::string_view("a\x01" "b"), ".json").error == NameError::IllegalChar);
    CHECK(tooldoc::StemFromInput("CON", ".json").error == NameError::Reserved);
    CHECK(tooldoc::StemFromInput("lpt1.txt", ".json").error == NameError::Reserved);
    CHECK(tooldoc::StemFromInput(std::string(200, 'a'), ".json").error == NameError::TooLong);
    CHECK(std::string(tooldoc::NameErrorMessage(NameError::DotDot)).size() > 0);
    CHECK(std::string(tooldoc::NameErrorMessage(NameError::None)).empty());

    // 上書き確認: 既存で、開いているファイル自身でなければ必要
    const fs::path a = root / "fx_a.json", b = root / "fx_b.json";
    { std::ofstream(a) << "{}"; std::ofstream(b) << "{}"; }
    CHECK(!tooldoc::NeedsOverwriteConfirm(false, (root / "nope.json").string(), ""));
    CHECK(tooldoc::NeedsOverwriteConfirm(true, a.string(), ""));                       // 新規 → 既存の名前
    CHECK(tooldoc::NeedsOverwriteConfirm(true, a.string(), b.string()));               // 別のファイルを開いていて、既存の名前へ
    CHECK(!tooldoc::NeedsOverwriteConfirm(true, a.string(), a.string()));              // 開いているファイル自身
    std::string upper = a.string();
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    CHECK(!tooldoc::NeedsOverwriteConfirm(true, upper, a.string()));                   // 大文字小文字違いでも同じファイル（Windows）

    CHECK(!tooldoc::IsDirty("x", "x"));
    CHECK(tooldoc::IsDirty("x", "y"));

    // 未保存かの判定は、同じフレームの間は 1 回しか計算しない（毎フレーム何度も直列化しない）
    {
        tooldoc::DirtyCache cache;
        int calls = 0;
        auto compute = [&] { ++calls; return true; };
        CHECK(cache.Get(10, compute));
        CHECK(cache.Get(10, compute));
        CHECK(cache.Get(10, compute));
        CHECK(calls == 1);                       // 同じフレームでは 1 回だけ
        auto computeFalse = [&] { ++calls; return false; };
        CHECK(cache.Get(10, computeFalse));      // 同じフレームでは前の結果を返す
        CHECK(calls == 1);
        CHECK(!cache.Get(11, computeFalse));     // フレームが進めば計算し直す
        CHECK(calls == 2);
        cache.Invalidate();                      // 保存・読み込みで基準が変わったら捨てる
        CHECK(cache.Get(11, compute));
        CHECK(calls == 3);
        CHECK(cache.computeCount == 3);
    }
}

// 既存のファイルがあるフォルダへ CreateDefaultStructure を呼んでも、シーン・スクリプトを上書きしない（Project 窓の新規作成の二重防御）。
void TestCreateDefaultStructureKeepsExisting(const fs::path& root)
{
    const fs::path proj = root / "proj_existing";
    fs::create_directories(proj / "assets" / "scenes");
    fs::create_directories(proj / "scripts");
    const fs::path mainScene = proj / "assets" / "scenes" / "main.json";
    const fs::path gameLua   = proj / "scripts" / "game.lua";
    { std::ofstream(mainScene) << "MY_SCENE"; std::ofstream(gameLua) << "-- my script"; }

    ProjectInfo info;
    info.name = "proj_existing";
    info.rootDir = proj.string();
    info.assetsDir = (proj / "assets").string() + "/";
    info.scriptsDir = (proj / "scripts").string() + "/";
    info.defaultScene = "scenes/main.json";
    info.templateId = "empty";
    Project::CreateDefaultStructure(info);

    auto slurp = [](const fs::path& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); };
    CHECK(slurp(mainScene) == "MY_SCENE");
    CHECK(slurp(gameLua) == "-- my script");

    // 空のフォルダなら今までどおり作る
    const fs::path fresh = root / "proj_fresh";
    info.rootDir = fresh.string();
    info.assetsDir = (fresh / "assets").string() + "/";
    info.scriptsDir = (fresh / "scripts").string() + "/";
    Project::CreateDefaultStructure(info);
    CHECK(fs::exists(fresh / "assets" / "scenes" / "main.json"));

    // 新規プロジェクトには Lua の型定義（LuaLS 用）が配置される（L1-D / E-09）。
    CHECK(fs::exists(fresh / ".dx12" / "lua-defs" / "dx12e.lua"));
    CHECK(fs::exists(fresh / ".dx12" / "lua-defs" / "dx12e-prelude.lua"));
    CHECK(fs::exists(fresh / ".luarc.json"));
    CHECK(fs::exists(fresh / ".vscode" / "extensions.json"));
    {
        std::ifstream f(fresh / ".luarc.json", std::ios::binary);
        const std::string luarc((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(luarc.find(".dx12/lua-defs") != std::string::npos);
    }
}

int main()
{
    const fs::path root = fs::temp_directory_path() / ("scene_save_paths_test_" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    fs::create_directories(root / "data");
    // Win32 の環境と CRT の環境の両方へ入れる（CRT のコピーは SetEnvironmentVariable では更新されない）
    SetEnvironmentVariableA("DX12E_DATA_DIR", (root / "data").string().c_str());
    SetEnvironmentVariableA("DX12E_LUA_DEFS_DIR", DX12E_LUA_DEFS_SRC_DIR);   // 型定義の配置元（ソースツリーの tools/lua-defs）
    _putenv_s("DX12E_DATA_DIR", (root / "data").string().c_str());
    _putenv_s("DX12E_LUA_DEFS_DIR", DX12E_LUA_DEFS_SRC_DIR);

    // 回帰: 差し替えが効いていなければ、実ユーザーのデータに書く前に止める（実 editor_state.json を壊した事故の再発防止）
    {
        const fs::path got = fs::weakly_canonical(fs::path(dx12e::ProjectManager::DataDir()));
        const fs::path want = fs::weakly_canonical(root / "data");
        if (got != want)
        {
            std::printf("scene_save_paths_test: DataDir() が DX12E_DATA_DIR の差し替えに従わない（%s）。実データを守るため中止\n", got.string().c_str());
            return 1;
        }
    }

    TestNames();
    TestExistence(root);
    TestLastOpened(root);
    TestToolDoc(root);
    TestCreateDefaultStructureKeepsExisting(root);

    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("scene_save_paths_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
