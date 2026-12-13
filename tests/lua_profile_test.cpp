// スクリプト別の処理時間の集計（scripting/ScriptProfile.cpp + ScriptBudget.cpp の Guard）のテスト。
// docs/LUA_POWERUP_PLAN.md E-08 A。
//
// 守りたいこと:
//  - Guard のいちばん外側だけが (スクリプト, コールバック) ごとに時間を足す（入れ子は二重に数えない）
//  - NextFrame で 1 フレームぶんが平均に畳まれ、Top が frameMs の降順で返る
//  - SetEnabled(false) で集計を止められる
//  - 常時 ON でも Guard 1 回あたりの追加コストが小さい（ベンチ。LuaSandboxTests の Guard 性能比較は別に残す）

#include "scripting/ScriptBudget.h"
#include "scripting/ScriptProfile.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#ifndef SOL_ALL_SAFETIES_ON
#define SOL_ALL_SAFETIES_ON 1
#endif
#include <sol/sol.hpp>
#pragma warning(pop)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace dx12e;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, msg) do { ++g_checks; if (!(cond)) { ++g_failed; std::printf("  NG: %s  (%s:%d)\n", msg, __FILE__, __LINE__); } } while (0)

namespace
{
const scriptprofile::Entry* Find(const std::vector<scriptprofile::Entry>& v, const char* script, const char* cb)
{
    for (const auto& e : v)
        if (e.script == script && e.callback == cb) return &e;
    return nullptr;
}
}

int main()
{
    sol::state lua;
    lua.open_libraries(sol::lib::base, sol::lib::math, sol::lib::string, sol::lib::table, sol::lib::coroutine);
    scriptbudget::Install(lua.lua_state());
    scriptbudget::SetLimitMs(60000);

    // ---- 集計の基本 ----
    {
        scriptprofile::Reset();
        scriptprofile::SetEnabled(true);
        const std::string a = "components/A.lua", b = "components/B.lua";
        for (int f = 0; f < 5; ++f)
        {
            scriptprofile::NextFrame();
            scriptprofile::Record(&a, "OnUpdate", 2.0);
            scriptprofile::Record(&b, "OnUpdate", 0.5);
            scriptprofile::Record(&b, "OnUpdate", 0.5);   // 同じ項目へ 2 回
        }
        auto top = scriptprofile::Top(10);
        CHECK(top.size() == 2, "項目は (スクリプト, コールバック) ごとに 2 件");
        CHECK(top.size() == 2 && top[0].script == a, "frameMs の大きい A が先頭");
        const auto* ea = Find(top, "components/A.lua", "OnUpdate");
        const auto* eb = Find(top, "components/B.lua", "OnUpdate");
        CHECK(ea && ea->calls == 5, "A の呼び出し回数 5");
        CHECK(eb && eb->calls == 10, "B の呼び出し回数 10（1 フレーム 2 回 × 5）");
        CHECK(ea && ea->avgMs > 1.99 && ea->avgMs < 2.01, "A の 1 回あたり平均 2.0ms");
        CHECK(ea && ea->maxMs >= 2.0, "A の最大 2.0ms 以上");
        CHECK(eb && eb->avgMs > 0.49 && eb->avgMs < 0.51, "B の 1 回あたり平均 0.5ms");
        CHECK(ea && eb && ea->frameMs > eb->frameMs, "A の frameMs が B より大きい");
        CHECK(scriptprofile::Top(1).size() == 1, "Top(1) は 1 件");
        CHECK(scriptprofile::TotalFrameMs() > 0.0, "合計 frameMs が正");

        // コールバック違いは別項目
        scriptprofile::Record(&a, "OnStart", 1.0);
        CHECK(scriptprofile::Top(10).size() == 3, "コールバックが違えば別項目");

        // 呼ばれなくなった項目の frameMs は減っていく
        const double before = ea->frameMs;
        for (int f = 0; f < 30; ++f) scriptprofile::NextFrame();
        const auto* ea2 = Find(scriptprofile::Top(10), "components/A.lua", "OnUpdate");
        CHECK(ea2 && ea2->frameMs < before * 0.5, "呼ばれなくなった項目の frameMs は減衰する");

        scriptprofile::Reset();
        CHECK(scriptprofile::Top(10).empty(), "Reset で空になる");
    }

    // ---- Guard との連携: いちばん外側だけが数える ----
    {
        scriptprofile::Reset();
        const std::string path = "components/Slow.lua";
        const std::string inner = "inner";
        {
            scriptbudget::Guard outer(lua.lua_state(), &path, "OnUpdate");
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            {
                scriptbudget::Guard in(lua.lua_state(), &inner, "event");
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }
        }
        auto top = scriptprofile::Top(10);
        CHECK(top.size() == 1, "入れ子の内側は別項目にならない");
        const auto* e = Find(top, "components/Slow.lua", "OnUpdate");
        CHECK(e && e->calls == 1, "外側の 1 回だけ数える");
        CHECK(e && e->avgMs >= 10.0, "外側の時間に内側が含まれる（12ms 前後）");

        // profileScript で名前を差し替えられる
        scriptprofile::Reset();
        const std::string label = "events:hit";
        const std::string prof  = "components/Door.lua";
        {
            scriptbudget::Guard g(lua.lua_state(), &label, "event", &prof);
        }
        CHECK(Find(scriptprofile::Top(10), "components/Door.lua", "event") != nullptr, "profileScript が集計名になる");

        // callback 省略は other、label 無しは (unknown)
        scriptprofile::Reset();
        {
            scriptbudget::Guard g(lua.lua_state());
        }
        CHECK(Find(scriptprofile::Top(10), "(unknown)", "other") != nullptr, "label も callback も無いときは (unknown) / other");
    }

    // ---- Guard は名前を持ち主にしない（呼び出し中に元の std::string が壊れても読まない）----
    {
        scriptprofile::Reset();
        scriptprofile::SetEnabled(true);
        auto* dying = new std::string("components/Gone.lua");
        {
            scriptbudget::Guard g(lua.lua_state(), dying, "OnUpdate");
            delete dying;   // Door のように、呼び出しの途中でコンポーネントが消えて名前の元が解放される
            dying = nullptr;
        }
        CHECK(Find(scriptprofile::Top(10), "components/Gone.lua", "OnUpdate") != nullptr, "名前は構築時に確保したものを使う（解放後でも記録される）");
        const std::string* p1 = scriptprofile::Intern("components/Same.lua");
        const std::string* p2 = scriptprofile::Intern(std::string("components/Same.lua"));
        CHECK(p1 == p2 && *p1 == "components/Same.lua", "Intern は同じ文字列に同じポインタを返す");
    }

    // ---- 無効化 ----
    {
        scriptprofile::Reset();
        scriptprofile::SetEnabled(false);
        const std::string path = "components/X.lua";
        { scriptbudget::Guard g(lua.lua_state(), &path, "OnUpdate"); }
        scriptprofile::NextFrame();
        CHECK(scriptprofile::Top(10).empty(), "SetEnabled(false) の間は数えない");
        scriptprofile::SetEnabled(true);
        { scriptbudget::Guard g(lua.lua_state(), &path, "OnUpdate"); }
        CHECK(scriptprofile::Top(10).size() == 1, "SetEnabled(true) で再開");
    }

    // ---- 上限・古い項目の掃除 ----
    {
        scriptprofile::Reset();
        for (int i = 0; i < scriptprofile::kMaxEntries + 100; ++i)
        {
            const std::string n = "s" + std::to_string(i);
            scriptprofile::Record(&n, "OnUpdate", 0.1);
        }
        CHECK(static_cast<int>(scriptprofile::Top(100000).size()) == scriptprofile::kMaxEntries, "項目数は上限で止まる");
        // 満杯でも、重い項目は入る（frameMs が最小のものを追い出す）。新しい重いスクリプトが計測から消えない
        const std::string heavy = "components/Heavy.lua";
        scriptprofile::Record(&heavy, "OnUpdate", 50.0);
        CHECK(static_cast<int>(scriptprofile::Top(100000).size()) == scriptprofile::kMaxEntries, "追い出しても項目数は上限のまま");
        CHECK(Find(scriptprofile::Top(100000), "components/Heavy.lua", "OnUpdate") != nullptr, "満杯でも重い項目は追い出しで入る");
        for (int f = 0; f < scriptprofile::kStaleFrames + 400; ++f) scriptprofile::NextFrame();
        CHECK(scriptprofile::Top(100000).empty(), "長く呼ばれない項目は掃除される");
    }

    // ---- ベンチ: Guard 1 回あたりの追加コスト（常時 ON の重さ）----
    {
        scriptprofile::Reset();
        const int kN = 200000;
        std::vector<std::string> names;
        for (int i = 0; i < 1000; ++i) names.push_back("components/Script" + std::to_string(i) + ".lua");
        auto run = [&](bool profile) {
            scriptprofile::SetEnabled(profile);
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < kN; ++i)
            {
                scriptbudget::Guard g(lua.lua_state(), &names[static_cast<std::size_t>(i) % names.size()], "OnUpdate");
            }
            return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / kN;
        };
        run(true);   // ウォームアップ
        // ctest -j で他のテストと並走しても揺れで落ちないよう、何回か測って一番速いものを取る
        double off = run(false), on = run(true);
        for (int k = 0; k < 6; ++k) { off = (std::min)(off, run(false)); on = (std::min)(on, run(true)); }
        std::printf("  計測: Guard 1 回 集計なし %.0f ns / あり %.0f ns（差 %.0f ns。1000 本で毎フレーム %.3f ms）\n",
                    off, on, on - off, (on - off) * 1000.0 * 1.0e-6);
        CHECK(on - off < 1000.0, "集計の追加コストは Guard 1 回あたり 1 マイクロ秒未満（1000 本で 1ms 未満）");
        scriptprofile::SetEnabled(true);

        // 実行時間の重い Lua を回したとき、集計 ON/OFF で速度が変わらない（Guard の外側の 1 回だけ数えるので当然だが確認）
        const char* heavy = "local s = 0 for i = 1, 20000000 do s = s + (i % 7) * 2 end return s";
        auto runLua = [&](bool profile) {
            scriptprofile::SetEnabled(profile);
            const std::string label = "components/Heavy.lua";
            const auto t0 = std::chrono::steady_clock::now();
            {
                scriptbudget::Guard g(lua.lua_state(), &label, "OnUpdate");
                lua.safe_script(heavy);
            }
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        };
        runLua(true);
        double loff = runLua(false), lon = runLua(true);
        for (int k = 0; k < 5; ++k) { loff = (std::min)(loff, runLua(false)); lon = (std::min)(lon, runLua(true)); }
        std::printf("  計測: 重い Lua 集計なし %.1f ms / あり %.1f ms（%+.1f%%）\n", loff, lon, (lon - loff) / loff * 100.0);
        CHECK(lon < loff * 1.15, "重い Lua は集計 ON でも +15% 以内（実測は ±5% の揺れ。並走時の測定ぶれの余裕を含む）");
        scriptprofile::SetEnabled(true);
    }

    scriptbudget::Uninstall();
    if (g_failed == 0)
    {
        std::printf("LuaProfileTests: %d チェックすべて通過\n", g_checks);
        return 0;
    }
    std::printf("LuaProfileTests: %d 件 NG（%d チェック中）\n", g_failed, g_checks);
    return 1;
}
