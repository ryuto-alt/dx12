// 参照元と未使用アセット（E2）の判定の単体テスト。GPU 不要。
//   一時フォルダに小さなプロジェクト（シーン・プレハブ・マテリアル・.gltf・Lua・各種アセット）を作って
//   (1) UsersOf: ファイル別の参照元 + シーンのエンティティ名 / 表記ゆれ（大小・\ ・assets/ 接頭辞）
//   (2) FindUnused: 未使用 / Lua から参照の可能性 / モデルの付属の可能性、種類別・大きい順
//   (3) クックの依存解析と同じ式（cook::IsAssetPathString）を使っていること
#include "editor/AssetUsageLogic.h"
#include "core/SafeRemove.h"

#include <chrono>
#include <cstdio>
#include <fstream>

using namespace dx12e;
namespace au = dx12e::assetusage;
namespace fs = std::filesystem;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

void Put(const fs::path& root, const std::string& rel, const std::string& text)
{
    const fs::path p = root / rel;
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f << text;
}

bool HasHolder(const std::vector<au::Ref>& v, const std::string& holder)
{
    for (const auto& r : v) if (r.holder == holder) return true;
    return false;
}
const au::UnusedItem* FindItem(const std::vector<au::UnusedItem>& v, const std::string& rel)
{
    for (const auto& u : v) if (u.rel == rel) return &u;
    return nullptr;
}
} // namespace

int main()
{
    const fs::path root = fs::temp_directory_path() / ("uno_asset_usage_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path assets = root / "assets";
    // シーン: Player が models/hero.glb とマテリアル、Radio が sounds/radio.ogg を参照
    Put(assets, "scenes/main.json", R"({"entities":[
        {"name":"Player","guid":"00000000000000a1","meshRenderer":{"modelPath":"models/hero.glb","material":"materials/hero.dxmat"}},
        {"name":"Radio","guid":"00000000000000a2","audioSource":{"clip":"Assets\\sounds\\Radio.ogg"}},
        {"name":"Empty","guid":"00000000000000a3"}]})");
    Put(assets, "prefabs/crate.prefab", R"({"entities":[{"name":"Crate","meshRenderer":{"modelPath":"models/crate.glb"}}]})");
    Put(assets, "materials/hero.dxmat", R"({"albedo":"textures/hero_albedo.png","normal":"textures/hero_normal.png"})");
    Put(assets, "models/ext.gltf", R"({"images":[{"uri":"tex/ext_color.png"}],"buffers":[{"uri":"ext.bin"},{"uri":"data:application/octet-stream;base64,AAAA"}]})");
    Put(assets, "scripts/level.lua", "audio:play(\"sounds/ambient.ogg\")\nlocal p = \"music/\" .. name .. \".ogg\"\n");
    // 実体（中身は何でもよい。大きさだけ違える）
    Put(assets, "models/hero.glb", std::string(300, 'x'));
    Put(assets, "models/crate.glb", std::string(100, 'x'));
    Put(assets, "models/unused_big.glb", std::string(5000, 'x'));
    Put(assets, "models/unused_small.glb", std::string(50, 'x'));
    Put(assets, "textures/hero_albedo.png", std::string(40, 'x'));
    Put(assets, "textures/hero_normal.png", std::string(40, 'x'));
    Put(assets, "textures/orphan.png", std::string(900, 'x'));
    Put(assets, "models/tex/ext_color.png", std::string(40, 'x'));   // .gltf の uri は .gltf のフォルダからの相対
    Put(assets, "sounds/radio.ogg", std::string(70, 'x'));
    Put(assets, "sounds/ambient.ogg", std::string(70, 'x'));
    Put(assets, "sounds/lost.ogg", std::string(70, 'x'));
    Put(assets, "music/theme.ogg", std::string(70, 'x'));
    Put(assets, "models/fbxdir/ship.fbx", std::string(70, 'x'));
    Put(assets, "models/fbxdir/ship_diffuse.png", std::string(70, 'x'));
    Put(assets, ".hidden/secret.png", std::string(70, 'x'));

    const au::Index idx = au::Build(assets);
    CHECK(idx.holdersScanned >= 4);

    // (1) 参照元
    {
        const auto users = au::UsersOf(idx, "models/hero.glb");
        CHECK(users.size() == 1 && users[0].holder == "scenes/main.json" && users[0].isScene);
        CHECK(users.size() == 1 && users[0].entities.size() == 1 && users[0].entities[0].name == "Player" && users[0].entities[0].guid == "00000000000000a1");
        // 表記ゆれ: 大小・\ ・assets/ 接頭辞
        const auto radio = au::UsersOf(idx, "SOUNDS/radio.ogg");
        CHECK(radio.size() == 1 && radio[0].entities.size() == 1 && radio[0].entities[0].name == "Radio");
        CHECK(!au::UsersOf(idx, "assets/models/hero.glb").empty());
        // マテリアルからテクスチャ、プレハブからモデル、.gltf から外部画像
        CHECK(HasHolder(au::UsersOf(idx, "textures/hero_albedo.png"), "materials/hero.dxmat"));
        CHECK(HasHolder(au::UsersOf(idx, "models/crate.glb"), "prefabs/crate.prefab"));
        CHECK(HasHolder(au::UsersOf(idx, "models/tex/ext_color.png"), "models/ext.gltf"));
        CHECK(au::UsersOf(idx, "textures/orphan.png").empty());
        // 参照元のマテリアルを持つシーンのエンティティは 1 件（同じエンティティの重複は足さない）
        const auto mat = au::UsersOf(idx, "materials/hero.dxmat");
        CHECK(mat.size() == 1 && mat[0].entities.size() == 1);
    }

    // (2) 未使用
    {
        const auto un = au::FindUnused(idx);
        const auto* big = FindItem(un, "models/unused_big.glb");
        const auto* tiny = FindItem(un, "models/unused_small.glb");
        const auto* orphan = FindItem(un, "textures/orphan.png");
        CHECK(big && big->cls == au::UnusedClass::Unused && big->kind == "モデル");
        CHECK(tiny && tiny->cls == au::UnusedClass::Unused);
        CHECK(orphan && orphan->cls == au::UnusedClass::Unused && orphan->kind == "テクスチャ");
        CHECK(!FindItem(un, "models/hero.glb"));                 // 参照されている
        CHECK(!FindItem(un, "textures/hero_normal.png"));        // マテリアルが参照
        CHECK(!FindItem(un, "models/tex/ext_color.png"));             // .gltf が参照
        CHECK(!FindItem(un, ".hidden/secret.png"));              // 隠しフォルダは見ない
        CHECK(!FindItem(un, "scripts/level.lua"));               // コードは候補にしない
        const auto* lost = FindItem(un, "sounds/lost.ogg");
        CHECK(lost && lost->cls == au::UnusedClass::Unused);
        const auto* amb = FindItem(un, "sounds/ambient.ogg");    // Lua のリテラルに完全一致
        CHECK(amb && amb->cls == au::UnusedClass::LuaMaybe);
        const auto* theme = FindItem(un, "music/theme.ogg");     // "music/" .. name の接頭辞
        CHECK(theme && theme->cls == au::UnusedClass::LuaMaybe);
        const auto* sib = FindItem(un, "models/fbxdir/ship_diffuse.png");   // .fbx と同じフォルダのテクスチャ
        CHECK(sib && sib->cls == au::UnusedClass::ModelSibling);
        // 並び: 同じ分類・同じ種類では大きい順
        size_t ib = 0, is = 0;
        for (size_t i = 0; i < un.size(); ++i) { if (un[i].rel == "models/unused_big.glb") ib = i; if (un[i].rel == "models/unused_small.glb") is = i; }
        CHECK(ib < is);
        // 確実な未使用が先、可能性は後ろ
        size_t firstMaybe = un.size(), lastSure = 0;
        for (size_t i = 0; i < un.size(); ++i)
            if (un[i].cls == au::UnusedClass::Unused) lastSure = i; else if (firstMaybe == un.size()) firstMaybe = i;
        CHECK(lastSure < firstMaybe);
    }

    // (3) クックと同じ式
    CHECK(cook::IsAssetPathString("models/a.glb"));
    CHECK(!cook::IsAssetPathString("hello world"));
    CHECK(cook::NormalizeAssetRef("Assets\\Models\\A.GLB") == "models/a.glb");

    saferm::RemoveAll(root, fs::temp_directory_path());
    std::printf("AssetUsageTests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
