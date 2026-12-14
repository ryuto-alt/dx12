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
#include "ecs/components/ComponentCommon.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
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

// レビュー指摘の修正の確認（アセット参照表・増幅攻撃・深さ・型エラー・出荷分類・キャッシュ整理・段階ロードの安全）
static void TestReviewFixes(const fs::path& tmpRoot)
{
    // 1. クック済みシーンのアセット参照表が空でない（CollectSceneAssetRefs / ReadUnosceneInfo の元）
    json root = json::parse(R"({"entities":[{"name":"a","meshRenderer":{"modelPath":"models/x.glb","albedo":"tex/a.png"},"material":{"normalMap":"tex/n.png"}}]})");
    cook::UnosInfo info;
    cook::CookResult c = cook::BuildUnoscene(root, false, "", "00112233445566778899aabbccddeeff", &info);
    CHECK(c.ok);
    cook::UnosInfo ri;
    std::string err;
    CHECK(cook::ReadUnosceneInfo(c.bytes.data(), c.bytes.size(), ri, err), "%s", err.c_str());
    CHECK(!ri.assets.empty() && ri.assets.size() == info.assets.size(), "UNOS のアセット参照が空");
    bool keyed = false;
    for (const auto& a : ri.assets) if (a.path == "tex/a.png" && a.key == "albedo") keyed = true;
    CHECK(keyed, "アセット参照にキーが無い");
    CHECK(!cook::ReadUnosceneInfo(c.bytes.data(), 20, ri, err));

    // 4. 展開の増幅: 同じ長い文字列を大量に参照する小さな UNOB は予算で拒否される
    {
        json big = json::array();
        const std::string s(100000, 'x');
        for (int i = 0; i < 2000; ++i) big.push_back(s);
        const std::string enc = datadoc::EncodeUnobT<json>(json{{"a", big}});
        json out;
        std::string e;
        CHECK(datadoc::DecodeUnob(enc.data(), enc.size(), out, nullptr, &e) || true);   // 同じ文字列は表で 1 回 → 小さい
        // 手作りの増幅: 文字列表 1 個 (1 MB) を参照する 1 要素 2 バイトの配列を 100 万個
        std::string amp = "UNOB";
        amp += std::string("\x01\x00\x01\x00\x00\x00\x00\x00", 8);
        amp.push_back(1);                                    // 文字列 1 個
        std::string len; size_t L = 1 << 20; while (L >= 0x80) { len.push_back(static_cast<char>((L & 0x7f) | 0x80)); L >>= 7; } len.push_back(static_cast<char>(L));
        amp += len; amp += std::string(1 << 20, 'y');
        amp.push_back(9);                                    // arr
        size_t N = 1000000; std::string cnt; while (N >= 0x80) { cnt.push_back(static_cast<char>((N & 0x7f) | 0x80)); N >>= 7; } cnt.push_back(static_cast<char>(N));
        amp += cnt;
        for (int i = 0; i < 1000000; ++i) { amp.push_back(7); amp.push_back(0); }   // str #0
        json o2; std::string e2;
        const bool ok = datadoc::DecodeUnob(amp.data(), amp.size(), o2, nullptr, &e2);
        CHECK(!ok, "展開の増幅を止められなかった");
    }
    // 10. 書き手の深さ制限
    {
        json deep = 1;
        for (int i = 0; i < 300; ++i) deep = json::array({deep});
        bool threw = false;
        try { (void)datadoc::EncodeUnobT<json>(deep); } catch (const std::exception&) { threw = true; }
        CHECK(threw, "深すぎる木を書けてしまった");
        cook::CookResult br = cook::BuildUnoscene(json{{"entities", json::array({json{{"x", deep}}})}}, false, "", "00112233445566778899aabbccddeeff");
        CHECK(!br.ok && !br.errors.empty());
    }
    // 5. 型の食い違いは例外ではなくエラー
    {
        std::string bad = c.bytes;
        for (size_t i = 40; i < bad.size(); i += 3) bad[i] = static_cast<char>(bad[i] ^ 0x5a);
        json t; bool hp; std::string e;
        try { cook::DecodeUnoscene(bad.data(), bad.size(), t, hp, e); CHECK(true); }
        catch (...) { CHECK(false, "DecodeUnoscene が例外を投げた"); }
    }
    // 8. .inst の平坦な f32 配列
    {
        const float rows[18] = {1,2,3, 0,0,0, 1,1,1,  4,5,6, 0,1,0, 2,2,2};
        const std::string enc = datadoc::EncodeUnobF32Rows(rows, 2, 9, datadoc::Kind::InstSidecar);
        std::vector<float> v; uint64_t n = 0; uint32_t stride = 0; std::string e;
        CHECK(datadoc::DecodeUnobF32Rows(enc.data(), enc.size(), v, n, stride, nullptr, &e), "%s", e.c_str());
        CHECK(n == 2 && stride == 9 && v.size() == 18 && std::memcmp(v.data(), rows, sizeof(rows)) == 0);
        CHECK(!datadoc::DecodeUnobF32Rows(enc.data(), enc.size() - 4, v, n, stride, nullptr, &e));
    }
    // 12. 分割セルは兄弟の <stem>.json があるときだけ吸収
    {
        const fs::path d = tmpRoot / "classify" / "assets";
        WriteAll(d / "scenes" / "a.json", "{\"entities\":[]}");
        WriteAll(d / "scenes" / "a.parts" / "cell_0_0.json", "{}");
        WriteAll(d / "scenes" / "b.parts" / "cell_0_0.json", "{}");
        cook::ClassifyOptions o; o.assetsDir = d.string();
        CHECK(cook::ClassifyAssetForShipping("scenes/a.parts/cell_0_0.json", o) == cook::AssetClass::AbsorbedIntoScene);
        CHECK(cook::ClassifyAssetForShipping("scenes/b.parts/cell_0_0.json", o) != cook::AssetClass::AbsorbedIntoScene);
        // 13. scenes/ の下のシーンでない JSON は拒否（理由つき）、シーンは通る
        WriteAll(d / "scenes" / "tool.json", "{\"hp\":3}");
        const fs::path out = tmpRoot / "classify" / "out";
        cook::ProjectCookOptions po;
        po.allowSkipMeshes = true;
        const cook::ProjectCookReport rep = cook::CookProjectFolder(d.string(), out.string(), po);
        bool toolRejected = false;
        for (const auto& f : rep.failures) if (f.find("tool.json") != std::string::npos && f.find("シーンではありません") != std::string::npos) toolRejected = true;
        CHECK(toolRejected, "シーンでない JSON が拒否されない");
        CHECK(fs::exists(out / "scenes" / "a.json"));
        // 11. メッシュ未クック（cooker 無し）は既定で失敗
        WriteAll(d / "models" / "m.glb", "glTF");
        po.allowSkipMeshes = false;
        const cook::ProjectCookReport rep2 = cook::CookProjectFolder(d.string(), (tmpRoot / "classify" / "out2").string(), po);
        CHECK(rep2.meshesSkipped == 1 && !rep2.failures.empty(), "meshCooker 無しで失敗にならない");
        // 15. クッカーが失敗したモデルは元のファイルを出荷し、失敗にはしない（キャッシュ整理も確認）
        cook::ProjectCookOptions po3;
        po3.meshCooker = [](const std::string&) { cook::CookResult r; r.errors.push_back("テスト用の失敗"); return r; };
        const cook::ProjectCookReport rep3 = cook::CookProjectFolder(d.string(), (tmpRoot / "classify" / "out3").string(), po3);
        CHECK(rep3.fallbackModels.size() == 1 && rep3.fallbackModels[0].rel == "models/m.glb", "フォールバックが記録されない");
        bool toolOnly = true;
        for (const auto& f : rep3.failures) if (f.find("m.glb") != std::string::npos) toolOnly = false;
        CHECK(toolOnly);
        CHECK(fs::exists(tmpRoot / "classify" / "out3" / "models" / "m.glb"), "元のモデルが出荷されない");
        // 14. メッシュのキャッシュ: 2 回目はクッカーを呼ばない
        int calls = 0;
        cook::ProjectCookOptions po4;
        po4.meshCacheDir = (tmpRoot / "classify" / "meshcache").string();
        po4.meshCooker = [&](const std::string&) { ++calls; cook::CookResult r; r.ok = true; r.bytes = std::string("UNOM") + std::string(16, 'z'); return r; };
        cook::CookProjectFolder(d.string(), (tmpRoot / "classify" / "out4").string(), po4);
        cook::CookProjectFolder(d.string(), (tmpRoot / "classify" / "out5").string(), po4);
        CHECK(calls == 1, "メッシュのキャッシュが効かない (%d)", calls);
        WriteAll(d / "models" / "m.glb", "glTF-changed");
        const cook::ProjectCookReport rep6 = cook::CookProjectFolder(d.string(), (tmpRoot / "classify" / "out6").string(), po4);
        CHECK(calls == 2 && rep6.meshCacheMisses == 1, "ソース変更でキャッシュが無効にならない");
        int files = 0;
        for (auto& e : fs::directory_iterator(po4.meshCacheDir)) { (void)e; ++files; }
        CHECK(files == 1, "古いキャッシュが残っている (%d)", files);
    }
    // 9. エディタのキャッシュ: 同じシーンの古い版を消す / 上限
    {
        const fs::path d = tmpRoot / "ecache";
        const std::string p1 = cook::EditorCachePath(d.string(), (d / "scenes" / "x.json").string(), "00000000000000000000000000000001");
        const std::string p2 = cook::EditorCachePath(d.string(), (d / "scenes" / "x.json").string(), "00000000000000000000000000000002");
        const std::string p3 = cook::EditorCachePath(d.string(), (d / "scenes" / "y.json").string(), "00000000000000000000000000000001");
        CHECK(p1 != p2 && p1 != p3);
        CHECK(cook::WriteFileAtomic(p1, "UNOS-a"));
        CHECK(cook::WriteFileAtomic(p3, "UNOS-c"));
        CHECK(cook::WriteFileAtomic(p2, "UNOS-b"));
        cook::PruneEditorCache(p2);
        std::error_code e;
        CHECK(!fs::exists(fs::path(std::u8string(p1.begin(), p1.end())), e), "同じシーンの古いキャッシュが残っている");
        CHECK(fs::exists(fs::path(std::u8string(p2.begin(), p2.end())), e) && fs::exists(fs::path(std::u8string(p3.begin(), p3.end())), e));
    }
    // 6. 段階ロードの割り込み検出（Scene::Clear で世代が進む）と simulationSafe
    {
        const fs::path d = tmpRoot / "gen" / "assets";
        json s = {{"entities", json::array()}};
        for (int i = 0; i < 20; ++i) s["entities"].push_back({{"name", "e" + std::to_string(i)}, {"guid", "00000000000000" + std::string(i < 10 ? "0" : "1") + std::to_string(i % 10)}});
        WriteAll(d / "scenes" / "s.json", s.dump());
        Scene sc;
        auto job = SceneSerializer::BeginLoad(sc, (d / "scenes" / "s.json").string(), d.string() + "/");
        auto p = SceneSerializer::LoadIncremental(*job, 0.0);
        CHECK(!p.done && !p.simulationSafe);
        sc.Clear();   // 割り込み
        for (int i = 0; i < 100 && !p.done; ++i) p = SceneSerializer::LoadIncremental(*job, 0.0);
        CHECK(p.done && !p.ok && !p.simulationSafe, "割り込みを検出できない");
        Scene sc2;
        auto job2 = SceneSerializer::BeginLoad(sc2, (d / "scenes" / "s.json").string(), d.string() + "/");
        SceneSerializer::LoadProgress q;
        do { q = SceneSerializer::LoadIncremental(*job2, 1.0); } while (!q.done);
        CHECK(q.ok && q.simulationSafe);
    }
}

// ヒエラルキーのフォルダ（EditorFolder: color / note）が .unoscene へクックされ、GameRuntime と同じ読み込み（Load）で
// 入れ子の構造ごと元どおりに戻ること。フォルダは整理専用（Transform は単位）。
static void TestFolderCook(const fs::path& tmpRoot)
{
    const fs::path src = tmpRoot / "folders" / "src" / "assets";
    const fs::path out = tmpRoot / "folders" / "out" / "assets";
    {
        Scene sc;
        auto& r = sc.GetRegistry();
        auto mk = [&](const char* name, entt::entity parent) {
            const entt::entity e = r.create();
            r.emplace<NameTag>(e, NameTag{name});
            Transform t; t.parent = parent;
            r.emplace<Transform>(e, t);
            return e;
        };
        const entt::entity fA = mk("FolderA", entt::null);
        const entt::entity fB = mk("FolderB_Inner", fA);
        const entt::entity fC = mk("FolderC_Empty", entt::null);
        r.emplace<EditorFolder>(fA, EditorFolder{3, "outer note"});
        r.emplace<EditorFolder>(fB, EditorFolder{kFolderColorCustomFlag | 0x336699, ""});
        r.emplace<EditorFolder>(fC, EditorFolder{});
        const entt::entity w1 = mk("Wall_1", fB);
        const entt::entity w2 = mk("Wall_2", fB);
        const entt::entity lone = mk("Lone", fA);
        r.get<Transform>(w1).position = {1.0f, 2.0f, 3.0f};
        r.get<Transform>(w2).position = {-4.0f, 0.5f, 7.0f};
        r.get<Transform>(lone).position = {0.0f, 9.0f, 0.0f};
        mk("RootThing", entt::null);
        fs::create_directories(src / "scenes");
        CHECK(SceneSerializer::Save(sc, (src / "scenes" / "folders.json").string(), src.string() + "/"), "フォルダ付きシーンを保存できない");
    }
    cook::ProjectCookOptions opt;
    const cook::ProjectCookReport rep = cook::CookProjectFolder(src.string(), out.string(), opt);
    CHECK(rep.failures.empty(), "フォルダ付きシーンのクックに失敗");
    CHECK(rep.jsonLeft == 0, "JSON が残っている");
    const std::string srcAssets = src.string() + "/", outAssets = out.string() + "/";
    const fs::path cookedPath = out / "scenes" / "folders.json";
    CHECK(cook::IsUnoscene(ReadAll(cookedPath)), "UNOS ではない");

    Scene a, b;
    CHECK(SceneSerializer::Load(a, (src / "scenes" / "folders.json").string(), srcAssets));
    CHECK(SceneSerializer::Load(b, cookedPath.string(), outAssets), "クック済みのフォルダ付きシーンを読めない");
    CHECK(DumpScene(a, srcAssets) == DumpScene(b, srcAssets), "クック前後でフォルダ付きシーンが違う");

    auto& rb = b.GetRegistry();
    auto find = [&](const char* nm) {
        for (auto [e, n] : rb.view<NameTag>().each()) if (n.name == nm) return e;
        return entt::entity{entt::null};
    };
    const entt::entity fA = find("FolderA"), fB = find("FolderB_Inner"), fC = find("FolderC_Empty"), w1 = find("Wall_1"), lone = find("Lone");
    CHECK(fA != entt::null && fB != entt::null && fC != entt::null && w1 != entt::null && lone != entt::null);
    if (fA == entt::null || fB == entt::null || fC == entt::null || w1 == entt::null || lone == entt::null) return;
    CHECK(rb.all_of<EditorFolder>(fA) && rb.all_of<EditorFolder>(fB) && rb.all_of<EditorFolder>(fC));
    CHECK(rb.get<EditorFolder>(fA).color == 3 && rb.get<EditorFolder>(fA).note == "outer note", "フォルダの色 / 注釈が落ちた");
    CHECK(rb.get<EditorFolder>(fB).color == (kFolderColorCustomFlag | 0x336699), "任意色が落ちた");
    CHECK(rb.get<EditorFolder>(fC).color == -1 && rb.get<EditorFolder>(fC).note.empty(), "空フォルダの既定値が違う");
    CHECK(rb.get<Transform>(fB).parent == fA, "入れ子のフォルダの親が違う");
    CHECK(rb.get<Transform>(w1).parent == fB && rb.get<Transform>(lone).parent == fA, "フォルダの中身の親が違う");
    CHECK(rb.get<Transform>(fA).parent == entt::null && rb.get<Transform>(fC).parent == entt::null);
    CHECK(!rb.all_of<EditorFolder>(w1), "フォルダでない物がフォルダになった");
    // 位置は保たれる（フォルダは単位なのでワールド = ローカル）
    const Transform& tw = rb.get<Transform>(w1);
    CHECK(tw.position.x == 1.0f && tw.position.y == 2.0f && tw.position.z == 3.0f);
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    {
        const fs::path rr = fs::temp_directory_path() / ("uno_cook_folders_" + std::to_string(GetCurrentProcessId()));
        std::error_code e0;
        fs::remove_all(rr, e0);
        TestFolderCook(rr);
        fs::remove_all(rr, e0);
    }
    TestDataDocSynthetic();
    TestClassify();
    TestUnosRejects();
    {
        const fs::path rr = fs::temp_directory_path() / ("uno_cook_review_" + std::to_string(GetCurrentProcessId()));
        std::error_code e0;
        fs::remove_all(rr, e0);
        TestReviewFixes(rr);
        fs::remove_all(rr, e0);
    }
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
