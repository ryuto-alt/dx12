// CommitSuggest（コミットメッセージの提案）の単体テスト。git は起動しない。

#include "project/CommitSuggest.h"

#include <cstdio>
#include <string>

using namespace dx12e::commitsuggest;
using dx12e::scenediff::json;

static int g_failures = 0;
static int g_checks   = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)
#define CHECK_EQ(actual, expected) do { ++g_checks; const std::string a_ = (actual), e_ = (expected); \
    if (a_ != e_) { std::printf("FAIL %s:%d: got [%s] want [%s]\n", __FILE__, __LINE__, a_.c_str(), e_.c_str()); ++g_failures; } } while (0)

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

static void Test_Classify()
{
    CHECK(ClassifyPath("assets/scenes/main.json") == FileKind::Scene);
    CHECK(ClassifyPath("assets/scenes/main.parts/c0.json") == FileKind::Scene);
    CHECK(ClassifyPath("assets\\scripts\\player.lua") == FileKind::Script);
    CHECK(ClassifyPath("assets/textures/a.PNG") == FileKind::Asset);
    CHECK(ClassifyPath("assets/models/m.glb") == FileKind::Asset);
    CHECK(ClassifyPath(".gitattributes") == FileKind::Settings);
    CHECK(ClassifyPath("settings.json") == FileKind::Settings);
    CHECK(ClassifyPath("notes/readme.txt") == FileKind::Other);
    CHECK_EQ(SceneNameOf("assets/scenes/main.json"), "main");
    CHECK_EQ(SceneNameOf("assets/scenes/main.parts/c0.json"), "main");
}

static void Test_FieldLabel()
{
    CHECK_EQ(FieldLabel("light", "intensity"), "強さ");
    CHECK_EQ(FieldLabel("transform", "position"), "位置");
    CHECK_EQ(FieldLabel("custom", "weird"), "weird");
    CHECK_EQ(FieldLabel("meshRenderer", ""), "meshRenderer");
}

static void Test_SceneSentence()
{
    const json before = Scene(json::array({
        Ent("g-light", "Light", json{{"light", {{"intensity", 1.0}}}}),
        Ent("g-rock", "Rock", json{{"transform", {{"position", {0, 0, 0}}}}}),
    }));
    const json after = Scene(json::array({
        Ent("g-light", "Light", json{{"light", {{"intensity", 3.0}}}}),
        Ent("g-rock", "Rock", json{{"transform", {{"position", {0, 0, 0}}}}}),
        Ent("g-player", "Player"),
    }));
    Input in;
    in.files.push_back({ "assets/scenes/main.json", 'M' });
    in.scenes.push_back(SummarizeScene("main", dx12e::scenediff::Diff(before, after)));
    CHECK_EQ(Compose(in), "シーン main: Player を追加、Light の強さを変更");
}

static void Test_ManyAndRemoved()
{
    json be = json::array(), af = json::array();
    for (int i = 0; i < 5; ++i) af.push_back(Ent("n" + std::to_string(i), "Enemy_0" + std::to_string(i)));
    be.push_back(Ent("old", "Gone"));
    Input in;
    in.scenes.push_back(SummarizeScene("arena", dx12e::scenediff::Diff(Scene(be), Scene(af))));
    CHECK_EQ(Compose(in), "シーン arena: Enemy_00・Enemy_01・Enemy_02 ほか 2 件を追加、Gone を削除");

    // 3 項目以上の変更は項目名を並べず「を変更」。4 体以上は ほか N 件
    json b2 = json::array(), a2 = json::array();
    for (int i = 0; i < 5; ++i)
    {
        b2.push_back(Ent("e" + std::to_string(i), "E" + std::to_string(i), json{{"transform", {{"position", {0, 0, 0}}, {"scale", {1, 1, 1}}}}}));
        a2.push_back(Ent("e" + std::to_string(i), "E" + std::to_string(i), json{{"transform", {{"position", {1, 0, 0}}, {"scale", {2, 1, 1}}}}}));
    }
    Input in2;
    in2.scenes.push_back(SummarizeScene("m", dx12e::scenediff::Diff(Scene(b2), Scene(a2))));
    CHECK_EQ(Compose(in2), "シーン m: E0 の位置・大きさを変更、E1 の位置・大きさを変更、E2 の位置・大きさを変更、ほか 2 件を変更");
}

static void Test_Files()
{
    Input in;
    in.files.push_back({ "assets/scripts/player.lua", 'M' });
    in.files.push_back({ "assets/scripts/enemy.lua", 'A' });
    in.files.push_back({ "assets/textures/a.png", 'A' });
    in.files.push_back({ "assets/textures/b.png", 'D' });
    in.files.push_back({ ".gitattributes", 'M' });
    in.files.push_back({ "assets/scenes/main.json", 'M' });   // 中身を読めなかったシーンはファイル名の文
    CHECK_EQ(Compose(in),
        "シーン main を変更／スクリプト enemy.lua を追加、player.lua を変更／素材 a.png を追加、b.png を削除／設定 .gitattributes を変更");

    Input many;
    for (int i = 0; i < 6; ++i) many.files.push_back({ "assets/textures/t" + std::to_string(i) + ".png", 'A' });
    CHECK_EQ(Compose(many), "素材 t0.png・t1.png・t2.png ほか 3 件を追加");

    Input none;
    CHECK(Compose(none).empty());

    // 分割保存のセルは親のシーン名で 1 件にまとまる
    Input parts;
    parts.files.push_back({ "assets/scenes/town.parts/c0.json", 'M' });
    parts.files.push_back({ "assets/scenes/town.parts/c1.json", 'M' });
    CHECK_EQ(Compose(parts), "シーン town を変更");
}

static void Test_OrderOnlyAndSettings()
{
    const json a = Scene(json::array({ Ent("1", "A"), Ent("2", "B") }));
    const json b = Scene(json::array({ Ent("2", "B"), Ent("1", "A") }));
    Input in;
    in.scenes.push_back(SummarizeScene("s", dx12e::scenediff::Diff(a, b)));
    CHECK_EQ(Compose(in), "シーン s を更新");

    json c = a;
    c["postProcess"] = { {"bloom", 1.0} };
    Input in2;
    in2.scenes.push_back(SummarizeScene("s", dx12e::scenediff::Diff(a, c)));
    CHECK_EQ(Compose(in2), "シーン s: シーン設定を変更");
}

int main()
{
    Test_Classify();
    Test_FieldLabel();
    Test_SceneSentence();
    Test_ManyAndRemoved();
    Test_Files();
    Test_OrderOnlyAndSettings();
    std::printf("CommitSuggestTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
