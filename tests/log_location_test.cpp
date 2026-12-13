// 配布ゲームのログ・crash の出力先（core/LogLocation.h）の純ロジックのテスト。
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/LogLocation.h"
#include "core/SafeRemove.h"

namespace ll = dx12e::loglocation;

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

int main()
{
    CHECK(ll::SanitizeFolderName("My Game") == "My Game");
    CHECK(ll::SanitizeFolderName("a:b/c\\d*e?f\"g<h>i|j") == "a_b_c_d_e_f_g_h_i_j");
    CHECK(ll::SanitizeFolderName("  spaced  ") == "spaced");
    CHECK(ll::SanitizeFolderName("dots...") == "dots");
    CHECK(ll::SanitizeFolderName("") == "Game");
    CHECK(ll::SanitizeFolderName("...") == "Game");
    CHECK(ll::SanitizeFolderName("CON") == "_CON");
    CHECK(ll::SanitizeFolderName("nul.txt") == "_nul.txt");
    CHECK(ll::SanitizeFolderName("COM1") == "_COM1");
    CHECK(ll::SanitizeFolderName("CONSOLE") == "CONSOLE");
    // 日本語・韓国語はそのまま（UTF-8）
    CHECK(ll::SanitizeFolderName("\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88") == "\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88");
    CHECK(ll::SanitizeFolderName("\xEC\x9B\x8C\xEB\x8B\x88") == "\xEC\x9B\x8C\xEB\x8B\x88");
    // 長すぎる題名は UTF-8 の途中で切らない
    {
        std::string longName;
        for (int i = 0; i < 40; ++i) longName += "\xE3\x83\x86";   // 3 バイト x 40 = 120
        const std::string r = ll::SanitizeFolderName(longName);
        CHECK(r.size() <= 64 && r.size() % 3 == 0 && !r.empty());
    }

    const std::filesystem::path d = ll::GameLogDir(std::filesystem::path(L"C:\\Users\\x\\AppData\\Local"), "My:Game");
    CHECK(d == std::filesystem::path(L"C:\\Users\\x\\AppData\\Local\\My_Game\\logs"));

    // ANSI コードページ（日本語環境は cp932）で表せない名前（韓国語の一部の字・絵文字）でも、wide のパスなら作れて書ける・読める。
    // Logger はこの形（fs::path で ofstream を開く）でログを書く。
    {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::string title = "\xEC\x9B\x8C\xEB\x8B\x88 \xED\x95\xA0! \xF0\x9F\x8E\xAE \xE2\x82\xAC";   // 워니 할! 🎮 €
        const std::filesystem::path base = std::filesystem::path(tmp) / (L"dx12_logloc_test_" + std::to_wstring(GetCurrentProcessId()));
        const std::filesystem::path dir = ll::GameLogDir(base, title);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        CHECK(!ec && std::filesystem::is_directory(dir));
        ll::CurrentDirRef() = dir;
        const std::filesystem::path logFile = ll::Resolve("dx12_engine.log");
        {
            std::ofstream out(logFile, std::ios::binary | std::ios::trunc);
            CHECK(out.is_open());
            out << "hello\n";
        }
        std::ifstream in(logFile, std::ios::binary);
        std::string line;
        std::getline(in, line);
        CHECK(line == "hello");
        ll::CurrentDirRef().clear();
        saferm::RemoveAll(base, ec, base.parent_path());   // このテストが作った一時フォルダだけ（PID 付きの名前）
    }

    // 既定は CWD（エディタ）: Resolve は相対名のまま
    CHECK(ll::CurrentDir().empty());
    CHECK(ll::Resolve("dx12_engine.log") == std::filesystem::path("dx12_engine.log"));
    ll::CurrentDirRef() = std::filesystem::path(L"C:\\logs");
    CHECK(ll::Resolve("dx12_engine.log") == std::filesystem::path(L"C:\\logs\\dx12_engine.log"));
    ll::CurrentDirRef().clear();

    std::printf("LogLocationTests: %d failures\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
