// CookTests — クック（.unoscene / UNOB / DataDoc / 分類 / フォルダごとのクック）の検証。GPU 不要。
//   使い方: CookTests [<assets フォルダ>...]
//   引数の assets フォルダごとに:
//     ・登録済みの JSON 系ファイルすべてについて、DataDoc（JSON テキスト）と UNOB の読み結果が一致すること
//     ・scenes/ の全シーンについて、「元を Load した結果」と「クックしたシーンを Load した結果」が一致すること
//       （分割保存・インスタンス群のサイドカー込み。デバイスが無いので Spawn が要るキーは両方から外す）
//   引数なしなら合成データだけを検査する。
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "scene/Cook.h"
#include "ecs/Components.h"
#include "renderer/Mesh.h"
#include "ecs/InstanceGroup.h"
#include "core/DataDoc.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <Windows.h>

using namespace dx12e;
namespace fs = std::filesystem;
using json = nlohmann::json;

static int g_checks = 0, g_failures = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("FAIL %s:%d: %s -- ", __FILE__, __LINE__, #cond);      \
            std::printf("" __VA_ARGS__);                                       \
            std::printf("\n");                                                 \
        }                                                                      \
    } while (0)

static std::string ReadAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void WriteAll(const fs::path& p, const std::string& s)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(s.data(), static_cast<std::streamsize>(s.size()));
}
static double MsSince(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ---------------------------------------------------------------- UNOB / DataDoc の合成検査
static void TestDataDocSynthetic()
{
    json j = json::object();
    j["i"] = -5; j["u"] = 18446744073709551615ull; j["zero"] = 0; j["neg"] = -9223372036854775807ll;
    j["f32"] = 0.5; j["f64"] = 0.1; j["big"] = 1e300; j["negz"] = -0.0;
    j["s"] = "日本語 \"quote\" \n tab\t"; j["empty"] = ""; j["t"] = true; j["f"] = false; j["n"] = nullptr;
    j["arr"] = json::array({1, 2.5, "x", nullptr, json::array(), json::object()});
    j["vec"] = json::array({0.5, 0.25, 1.0, -3.0});          // f32 配列で保存される
    j["mixed"] = json::array({0.5, 0.1});                    // 0.1 は float で表せない = 通常の配列
    j["nested"] = {{"a", {{"b", {{"c", json::array({1, 2, 3})}}}}}};
    const std::string bytes = datadoc::EncodeUnob(j, datadoc::Kind::Material);
    CHECK(datadoc::IsUnob(bytes));
    json back;
    datadoc::Kind k{};
    CHECK(datadoc::DecodeUnob(bytes.data(), bytes.size(), back, &k));
    CHECK(back == j, "UNOB の往復で値が変わった");
    CHECK(k == datadoc::Kind::Material);
    // 型の別（整数 / 符号なし / 実数）まで保つ
    CHECK(back["i"].is_number_integer() && !back["i"].is_number_unsigned());
    CHECK(back["u"].is_number_unsigned());
    CHECK(back["f64"].is_number_float() && back["f64"].get<double>() == 0.1);
    CHECK(std::signbit(back["negz"].get<double>()));
    // DataDoc: JSON テキストと UNOB が同じ値
    CHECK(datadoc::Parse(j.dump()) == datadoc::Parse(bytes));
    // 先頭 N バイトで切った入力は、落ちずに失敗する
    for (size_t n = 0; n < bytes.size(); n += 3)
    {
        json t;
        CHECK(!datadoc::DecodeUnob(bytes.data(), n, t) || n == bytes.size());
    }
    // 壊れた UNOB: allow_exceptions=false なら discarded、true なら parse_error（既存の try/catch が効く）
    std::string bad = bytes.substr(0, bytes.size() / 2);
    CHECK(datadoc::Parse(bad, false).is_discarded());
    bool threw = false;
    try { datadoc::Parse(bad, true); } catch (const json::parse_error&) { threw = true; }
    CHECK(threw);
    // 新しすぎる版 / 古すぎる版
    std::string newer = bytes;
    newer[6] = 9;   // minReader = 9
    json t;
    std::string err;
    CHECK(!datadoc::DecodeUnob(newer.data(), newer.size(), t, nullptr, &err) && !err.empty());
    // ordered_json は並びを保つ
    {
        nlohmann::ordered_json o = nlohmann::ordered_json::parse(R"({"z":1,"a":2,"m":{"y":1,"b":2}})");
        const std::string ob = datadoc::EncodeUnobT<nlohmann::ordered_json>(o);
        nlohmann::ordered_json ob2 = datadoc::ParseT<nlohmann::ordered_json>(ob.begin(), ob.end());
        CHECK(ob2.dump() == o.dump(), "ordered_json の並びが変わった: %s", ob2.dump().c_str());
    }
}

// ---------------------------------------------------------------- 分類
static void TestClassify()
{
    using cook::AssetClass;
    auto c = [](const char* p, const cook::ClassifyOptions& o = {}) { return cook::ClassifyAssetForShipping(p, o); };
    CHECK(c("scenes/main.json") == AssetClass::CookScene);
    CHECK(c("scenes/sub/x.json") == AssetClass::CookScene);
    CHECK(c("scenes\\main.json") == AssetClass::CookScene);
    CHECK(c("scenes/main.parts/cell_0_0.json") == AssetClass::AbsorbedIntoScene);
    CHECK(c("materials/a.dxmat") == AssetClass::CookDataDoc);
    CHECK(c("m/a.dxmg") == AssetClass::CookDataDoc);
    CHECK(c("v/a.uvfx") == AssetClass::CookDataDoc);
    CHECK(c("s/a.dxseq") == AssetClass::CookDataDoc);
    CHECK(c("u/a.uianim") == AssetClass::CookDataDoc);
    CHECK(c("u/a.spranim") == AssetClass::CookDataDoc);
    CHECK(c("u/a.animfsm") == AssetClass::CookDataDoc);
    CHECK(c("t/a.terrainlayers") == AssetClass::CookDataDoc);
    CHECK(c("p/a.prefab") == AssetClass::CookDataDoc);
    CHECK(c("scenes/main.inst/0123456789abcdef.jsonl") == AssetClass::CookDataDoc);
    CHECK(c("models/a.glb.import.json") == AssetClass::CookDataDoc);
    CHECK(c("sceneflow.json") == AssetClass::CookDataDoc);
    CHECK(c("splash.json") == AssetClass::CookDataDoc);
    CHECK(c("loading.json") == AssetClass::CookDataDoc);
    CHECK(c("network.json") == AssetClass::CookDataDoc);
    CHECK(c("hardware.json") == AssetClass::CookDataDoc);
    CHECK(c("scripting.json") == AssetClass::CookDataDoc);
    CHECK(c("input_bindings.json") == AssetClass::CookDataDoc);
    CHECK(c("__manifest__") == AssetClass::CookDataDoc);
    CHECK(c("models/a.glb") == AssetClass::CookMesh);
    CHECK(c("models/a.FBX") == AssetClass::CookMesh);
    CHECK(c("models/a.obj") == AssetClass::CookMesh);
    CHECK(c("tex/a.png") == AssetClass::PassThrough);
    CHECK(c("scripts/a.lua") == AssetClass::PassThrough);
    CHECK(c("tools/balance.json") == AssetClass::RejectUnregisteredJson);
    cook::ClassifyOptions ex;
    ex.excludeGlobs = {"tools/*.json", "data/balance.json"};
    CHECK(c("tools/balance.json", ex) == AssetClass::Excluded);
    CHECK(c("tools/sub/x.json", ex) == AssetClass::Excluded);
    CHECK(c("data/balance.json", ex) == AssetClass::Excluded);
    CHECK(c("data/other.json", ex) == AssetClass::RejectUnregisteredJson);
}

// ---------------------------------------------------------------- 実ファイル
static int g_dataDocFiles = 0, g_dataDocSkipped = 0;

static void CheckDataDocFile(const fs::path& abs, const std::string& rel)
{
    const std::string text = ReadAll(abs);
    const cook::CookResult r = cook::CookDataDocBytes(rel, text);
    const datadoc::Kind kind = datadoc::KindForPath(rel);
    json textDoc = datadoc::ParseT<json>(text.begin(), text.end(), false, true);
    if (kind == datadoc::Kind::InstSidecar)
    {
        CHECK(r.ok, "%s", rel.c_str());
        if (!r.ok) return;
        const auto a = instgroup::ParseSidecar(text);
        const auto b = instgroup::ParseSidecar(r.bytes);
        CHECK(a && b && a->items.size() == b->items.size(), "%s: 個数が違う", rel.c_str());
        if (a && b && a->items.size() == b->items.size())
            CHECK(std::memcmp(a->items.data(), b->items.data(), a->items.size() * sizeof(a->items[0])) == 0, "%s: 中身が違う", rel.c_str());
        ++g_dataDocFiles;
        return;
    }
    if (textDoc.is_discarded())
    {
        // 元から JSON として読めないファイルはクックも失敗するのが正しい（ローダーも同じく読めない）
        CHECK(!r.ok, "%s: 壊れた JSON のクックが成功した", rel.c_str());
        ++g_dataDocSkipped;
        return;
    }
    CHECK(r.ok, "%s: クックに失敗", rel.c_str());
    if (!r.ok) return;
    CHECK(datadoc::IsUnob(r.bytes), "%s: UNOB ではない", rel.c_str());
    const json unob = datadoc::Parse(r.bytes);
    CHECK(unob == textDoc, "%s: JSON と UNOB の読み結果が違う", rel.c_str());
    CHECK(datadoc::Parse(text, false, true) == unob, "%s: DataDoc の 2 経路が違う", rel.c_str());
    ++g_dataDocFiles;
}

// guid が無い元データは読むたびに乱数で振られるので、並びからの連番 guid を先に振って決定論にしてから保存する
static std::string DumpScene(Scene& s, const std::string& assets)
{
    auto& reg = s.GetRegistry();
    uint64_t n = 0;
    for (auto [e, nt] : reg.view<NameTag>().each())
    {
        (void)nt;
        ++n;
        auto* g = reg.try_get<EntityGuid>(e);
        if (!g) reg.emplace<EntityGuid>(e, EntityGuid{0x9e3779b97f4a7c15ull * n | 1ull});
        else if (g->value == 0) g->value = 0x9e3779b97f4a7c15ull * n | 1ull;
    }
    return SceneSerializer::SaveToString(s, assets);
}

static void SanitizeEntities(json& root)
{
    if (!root.is_object() || !root.contains("entities") || !root["entities"].is_array()) return;
    for (auto& ej : root["entities"])
        if (ej.is_object())
            for (const char* k : {"primitive", "primitiveSize", "primitiveSubdiv", "gridPlane", "terrain", "sculpt"}) ej.erase(k);
}

static void TestAssetsDir(const fs::path& assets, const fs::path& tmpRoot, int idx)
{
    std::printf("== %s\n", assets.string().c_str());
    // 1. DataDoc: 登録済みの種類をすべて
    for (fs::recursive_directory_iterator it(assets, fs::directory_options::skip_permission_denied), end; it != end; ++it)
    {
        if (it->is_directory()) { if (it->path().filename().string().rfind('.', 0) == 0) it.disable_recursion_pending(); continue; }
        const std::string rel = fs::relative(it->path(), assets).generic_string();
        if (cook::ClassifyAssetForShipping(rel) != cook::AssetClass::CookDataDoc) continue;
        if (fs::file_size(it->path()) > 64ull * 1024 * 1024) continue;
        CheckDataDocFile(it->path(), rel);
    }

    // 2. シーン: 元を Load / クックして Load
    const fs::path scenesDir = assets / "scenes";
    if (!fs::is_directory(scenesDir)) return;
    const fs::path src = tmpRoot / ("src" + std::to_string(idx)) / "assets";
    const fs::path out = tmpRoot / ("out" + std::to_string(idx)) / "assets";
    int copied = 0;
    for (fs::recursive_directory_iterator it(scenesDir), end; it != end; ++it)
    {
        if (!it->is_regular_file()) continue;
        const fs::path rel = fs::relative(it->path(), assets);
        const std::string relS = rel.generic_string();
        const auto cls = cook::ClassifyAssetForShipping(relS);
        if (cls == cook::AssetClass::CookScene || cls == cook::AssetClass::AbsorbedIntoScene)
        {
            json j = json::parse(ReadAll(it->path()), nullptr, false);
            if (j.is_discarded()) continue;
            SanitizeEntities(j);
            WriteAll(src / rel, j.dump());
            ++copied;
        }
        else if (cls == cook::AssetClass::CookDataDoc) { WriteAll(src / rel, ReadAll(it->path())); }
    }
    cook::ProjectCookOptions opt;
    const cook::ProjectCookReport rep = cook::CookProjectFolder(src.string(), out.string(), opt);
    std::printf("%s", rep.Summary().c_str());
    CHECK(rep.failures.empty(), "クックの失敗あり");
    CHECK(rep.jsonLeft == 0, "JSON が残っている");

    const std::string srcAssets = src.string() + "/", outAssets = out.string() + "/";
    for (const auto& kv : fs::recursive_directory_iterator(src / "scenes"))
    {
        if (!kv.is_regular_file()) continue;
        const std::string rel = fs::relative(kv.path(), src).generic_string();
        if (cook::ClassifyAssetForShipping(rel) != cook::AssetClass::CookScene) continue;
        Scene a, b;
        const auto t0 = std::chrono::steady_clock::now();
        const bool okA = SceneSerializer::Load(a, kv.path().string(), srcAssets);
        const double msA = MsSince(t0);
        const auto t1 = std::chrono::steady_clock::now();
        const bool okB = SceneSerializer::Load(b, (out / rel).string(), outAssets);
        const double msB = MsSince(t1);
        CHECK(okA == okB, "%s: Load の成否が違う (%d / %d)", rel.c_str(), okA, okB);
        if (!okA || !okB) continue;
        const std::string sa = DumpScene(a, srcAssets);
        const std::string sb = DumpScene(b, srcAssets);
        CHECK(sa == sb, "%s: クック前後でシーンが違う (%zu / %zu bytes)", rel.c_str(), sa.size(), sb.size());
        // バイナリ側は JSON テキストを持たない: 先頭が UNOS で、{ や [ で始まらない
        const std::string cooked = ReadAll(out / rel);
        CHECK(cook::IsUnoscene(cooked), "%s: UNOS ではない", rel.c_str());
        std::printf("scene %-40s entities=%zu  load src %.1f ms / cooked %.1f ms  (src %zu B -> %zu B)\n", rel.c_str(),
                    a.GetRegistry().view<NameTag>().size(), msA, msB, static_cast<size_t>(fs::file_size(kv.path())), cooked.size());
    }

    // 2b. 段階ロード（BeginLoad / LoadIncremental）が一括の Load と同じ結果になること（元のシーンも、クック済みも）
    for (const auto& kv : fs::recursive_directory_iterator(src / "scenes"))
    {
        if (!kv.is_regular_file()) continue;
        const std::string rel = fs::relative(kv.path(), src).generic_string();
        if (cook::ClassifyAssetForShipping(rel) != cook::AssetClass::CookScene) continue;
        for (int variant = 0; variant < 2; ++variant)
        {
            const fs::path file = variant == 0 ? kv.path() : (out / rel);
            const std::string& ad = variant == 0 ? srcAssets : outAssets;
            Scene one;
            CHECK(SceneSerializer::Load(one, file.string(), ad));
            const std::string expect = DumpScene(one, srcAssets);
            for (double budget : {0.0, 0.3, 2.0})
            {
                Scene inc;
                auto job = SceneSerializer::BeginLoad(inc, file.string(), ad);
                SceneSerializer::LoadProgress p;
                int calls = 0;
                size_t lastDone = 0;
                bool monotonic = true;
                do
                {
                    p = SceneSerializer::LoadIncremental(*job, budget);
                    ++calls;
                    if (p.entitiesDone < lastDone) monotonic = false;
                    lastDone = p.entitiesDone;
                } while (!p.done && calls < 1000000);
                CHECK(p.done && p.ok, "%s: 段階ロードが完了しない", rel.c_str());
                CHECK(monotonic);
                CHECK(p.entitiesDone == p.entitiesTotal);
                CHECK(DumpScene(inc, srcAssets) == expect, "%s: 段階ロード(budget %.1f, %d 回)と一括で結果が違う", rel.c_str(), budget, calls);
                if (budget == 0.0 && p.entitiesTotal > 2)
                    CHECK(calls > 2, "%s: 予算 0 でも 1 回で終わっている (%d)", rel.c_str(), calls);
                // 終わった job を呼び続けても無害
                CHECK(SceneSerializer::LoadIncremental(*job, 1.0).done);
            }
        }
    }
    {   // 失敗: 存在しないファイル / 壊れた JSON は done + !ok、Scene は触らない
        Scene s;
        auto job = SceneSerializer::BeginLoad(s, (src / "scenes" / "no_such_scene.json").string(), srcAssets);
        auto p = SceneSerializer::LoadIncremental(*job, 1.0);
        CHECK(p.done && !p.ok);
        WriteAll(src / "scenes" / "broken_cut.json", "{\"entities\":[{\"name\":");
        auto job2 = SceneSerializer::BeginLoad(s, (src / "scenes" / "broken_cut.json").string(), srcAssets);
        auto p2 = SceneSerializer::LoadIncremental(*job2, 1.0);
        CHECK(p2.done && !p2.ok && !SceneSerializer::LastLoadError().empty());
        std::error_code ec2;
        fs::remove(src / "scenes" / "broken_cut.json", ec2);
    }

    // 3. エディタのキャッシュ（.dx12/cache/scenes/<hash>.unoscene）
    SceneSerializer::SetEditorSceneCacheEnabled(true);
    for (const auto& kv : fs::recursive_directory_iterator(src / "scenes"))
    {
        if (!kv.is_regular_file()) continue;
        const std::string rel = fs::relative(kv.path(), src).generic_string();
        if (cook::ClassifyAssetForShipping(rel) != cook::AssetClass::CookScene) continue;
        Scene a, b, c;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(SceneSerializer::Load(a, kv.path().string(), srcAssets));   // 初回: キャッシュを作る
        const double ms1 = MsSince(t0);
        const auto t1 = std::chrono::steady_clock::now();
        CHECK(SceneSerializer::Load(b, kv.path().string(), srcAssets));   // 2 回目: キャッシュから
        const double ms2 = MsSince(t1);
        SceneSerializer::SetEditorSceneCacheEnabled(false);
        CHECK(SceneSerializer::Load(c, kv.path().string(), srcAssets));   // キャッシュ無し
        SceneSerializer::SetEditorSceneCacheEnabled(true);
        const std::string sa = DumpScene(a, srcAssets);
        CHECK(sa == DumpScene(b, srcAssets), "%s: キャッシュ経由で違う", rel.c_str());
        CHECK(sa == DumpScene(c, srcAssets), "%s: キャッシュ無しと違う", rel.c_str());
        std::printf("cache %-40s first %.1f ms / second %.1f ms\n", rel.c_str(), ms1, ms2);
    }
    SceneSerializer::SetEditorSceneCacheEnabled(false);
    std::error_code ec;
    CHECK(fs::exists(src.parent_path() / ".dx12" / "cache" / "scenes", ec), "キャッシュのフォルダができていない");
    (void)copied;
}

// 古い版・壊れたクックの拒否
static void TestUnosRejects()
{
    json root = json::parse(R"({"version":1,"entities":[{"name":"a","guid":"0123456789abcdef","transform":{"position":[1,2,3]}}]})");
    cook::CookResult r = cook::BuildUnoscene(root, false, "", "00112233445566778899aabbccddeeff");
    CHECK(r.ok);
    json back; bool parts = true; std::string err;
    CHECK(cook::DecodeUnoscene(r.bytes.data(), r.bytes.size(), back, parts, err), "%s", err.c_str());
    CHECK(back == root, "UNOS の往復で木が変わった: %s", back.dump().c_str());
    CHECK(!parts);
    // JSON テキストを持たない（"transform" のようなキーは文字列表にあるが、{ " で始まる本文は無い）
    CHECK(r.bytes.find("{\"") == std::string::npos);
    // 依存のハッシュ違い
    CHECK(!cook::DecodeUnoscene(r.bytes.data(), r.bytes.size(), back, parts, err, nullptr, "ffffffffffffffffffffffffffffffff"));
    // 古い版（minReader = 0 / version = 0 のつもり）と新しすぎる版
    std::string older = r.bytes; older[4] = 0; older[5] = 0;
    CHECK(!cook::DecodeUnoscene(older.data(), older.size(), back, parts, err) && err.find("再クック") != std::string::npos, "%s", err.c_str());
    std::string newer = r.bytes; newer[6] = 9;
    CHECK(!cook::DecodeUnoscene(newer.data(), newer.size(), back, parts, err) && err.find("新しすぎ") != std::string::npos, "%s", err.c_str());
    std::string oldSer = r.bytes; oldSer[8] = 77;
    CHECK(!cook::DecodeUnoscene(oldSer.data(), oldSer.size(), back, parts, err) && err.find("再クック") != std::string::npos, "%s", err.c_str());
    // 途中で切れたものは落ちずに失敗する
    for (size_t n = 0; n < r.bytes.size(); n += 7)
    {
        json t; bool p; std::string e;
        cook::DecodeUnoscene(r.bytes.data(), n, t, p, e);
    }
    // 同じ入力は同じバイト列（決定論）
    cook::CookResult r2 = cook::BuildUnoscene(root, false, "", "00112233445566778899aabbccddeeff");
    CHECK(r.bytes == r2.bytes);
    // 使う機能 / アセット参照表
    json r3 = json::parse(R"({"entities":[{"name":"w","waterBody":{"a":1},"meshRenderer":{"modelPath":"models/x.glb","opacity":0.5}},{"name":"s","animator":{"clip":"a"},"luaScript":{"scriptPath":"scripts/a.lua"}}]})");
    cook::UnosInfo info;
    cook::CookResult c3 = cook::BuildUnoscene(r3, true, "", "00112233445566778899aabbccddeeff", &info);
    CHECK(c3.ok);
    auto has = [&](const char* f) { for (const auto& s : info.features) if (s == f) return true; return false; };
    CHECK(has("water") && has("skinning") && has("alpha"));
    CHECK(info.assets.size() == 2 && info.entityCount == 2 && info.chunkCount >= 3);
    cook::UnosInfo info2;
    json t; bool hp = false; std::string e;
    CHECK(cook::DecodeUnoscene(c3.bytes.data(), c3.bytes.size(), t, hp, e, &info2) && hp);
    CHECK(info2.assets.size() == 2 && info2.features == info.features);
    CHECK(t == r3);
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestDataDocSynthetic();
    TestClassify();
    TestUnosRejects();
    const fs::path tmpRoot = fs::temp_directory_path() / ("uno_cook_test_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);
    int idx = 0;
    for (int i = 1; i < argc; ++i) TestAssetsDir(argv[i], tmpRoot, ++idx);
    fs::remove_all(tmpRoot, ec);   // 片づけ
    std::printf("DataDoc files checked: %d (invalid JSON skipped: %d)\n", g_dataDocFiles, g_dataDocSkipped);
    std::printf("COOK checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
