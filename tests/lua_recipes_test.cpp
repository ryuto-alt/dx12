// Lua のレシピ集（src/project/LuaRecipes.cpp / docs/LUA_COOKBOOK.md。docs/LUA_POWERUP_PLAN.md E-16）のテスト。
//  - レシピを一時プロジェクトへ書き出して --lua-test の実行器で走らせ、全部通る（= ドキュメントのコードは実際に動く）
//  - どの部品も properties を持ち、部品ごとにテストがある
//  - docs/LUA_COOKBOOK.md に、同じコードがそのまま載っている

#include "project/LuaRecipes.h"
#include "scripting/LuaTestRunner.h"
#include "core/SafeRemove.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

#ifndef LUA_COOKBOOK_PATH
#error "LUA_COOKBOOK_PATH が要る"
#endif

namespace fs = std::filesystem;
using namespace dx12e;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            std::printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);      \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

static std::string Normalize(std::string s)
{
    std::string out;
    for (char c : s) if (c != '\r') out.push_back(c);
    return out;
}

int main()
{
    const auto& files = templates::GetLuaRecipeFiles();
    CHECK(files.size() == 10, "レシピは 5 部品 × (部品 + テスト) = 10 ファイル");

    // 1. 一時プロジェクトへ書き出して全部走らせる
    const fs::path base = fs::temp_directory_path();
    const fs::path root = base / ("luarecipes_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (const auto& f : files)
    {
        const fs::path p = root / f.relPath;
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary | std::ios::trunc) << f.content;
    }
    std::ofstream(root / "recipes.dx12proj", std::ios::binary | std::ios::trunc) << "{}\n";   // RunProject は .dx12proj があるフォルダだけ走らせる
    const auto rep = luatest::RunProject(root.generic_string(), "");
    for (const auto& c : rep.cases) if (!c.passed) std::printf("  NG: %s :: %s -> %s\n", c.file.c_str(), c.name.c_str(), c.message.c_str());
    for (const auto& e : rep.errors) std::printf("  error: %s\n", e.c_str());
    CHECK(rep.errors.empty(), "ファイル単位のエラーが無い");
    CHECK(rep.failed == 0, "レシピのテストが全部通る");
    CHECK(rep.passed >= 10, "テストは 10 件以上ある");
    CHECK(rep.files.size() == 5, "テストファイルは部品ごとに 1 本");
    {
        std::error_code ec;
        saferm::RemoveAll(root, ec, base);
    }

    // 2. 部品の形
    std::set<std::string> comps, tests;
    for (const auto& f : files)
    {
        const std::string rel = f.relPath;
        const std::string body = f.content;
        if (rel.rfind("assets/components/", 0) == 0)
        {
            comps.insert(rel.substr(18, rel.size() - 18 - 4));
            CHECK(body.find("properties = {") != std::string::npos, "部品は properties を宣言している");
            CHECK(body.find("function OnStart(self)") != std::string::npos || body.find("function OnUpdate(self, dt)") != std::string::npos,
                  "部品は OnStart / OnUpdate のどちらかを持つ");
        }
        else if (rel.rfind("tests/", 0) == 0)
            tests.insert(rel.substr(6, rel.size() - 6 - 9));
    }
    CHECK(comps == tests, "部品ごとにテストがある");
    CHECK(comps.count("Rotator") && comps.count("Follower") && comps.count("Health") && comps.count("Door") && comps.count("TriggerZone"),
          "回転・追従・体力・ドア・範囲トリガーが揃っている");

    // 3. ドキュメントに同じコードが載っている
    std::ifstream ifs(LUA_COOKBOOK_PATH, std::ios::binary);
    CHECK(static_cast<bool>(ifs), "docs/LUA_COOKBOOK.md を読める");
    std::stringstream ss;
    ss << ifs.rdbuf();
    const std::string doc = Normalize(ss.str());
    for (const auto& f : files)
    {
        const bool in = doc.find(Normalize(f.content)) != std::string::npos;
        if (!in) std::printf("  ドキュメントに無い: %s\n", f.relPath);
        CHECK(in, "LUA_COOKBOOK.md に同じコードが載っている");
    }

    if (g_failed == 0) std::printf("LuaRecipesTests: %d checks passed\n", g_checks);
    else               std::printf("LuaRecipesTests: %d / %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
