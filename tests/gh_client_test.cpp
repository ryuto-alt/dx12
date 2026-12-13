// GhClient のうち、ネットワークを使わない部分（リリースの zip 作成・フォルダの一覧）の結合テスト。
// 一時フォルダに日本語名・除外対象を含むファイルを作り、tar.exe（Windows 標準）で zip にして中身を確かめる。
// gh を実行するもの（一覧・作成・公開など）は ctest に入れない（ネットワーク・認証が要るため）。
// tar.exe が無い環境ではスキップして成功にする。

#include "project/GhClient.h"
#include "core/SafeRemove.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace dx12e;

static int g_failures = 0;
static int g_checks   = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

static void Touch(const fs::path& p, const std::string& body = "x")
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f << body;
}

static std::string U8(const fs::path& p)
{
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

int main()
{
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    const fs::path tar = fs::path(sys) / L"tar.exe";
    std::error_code ec;
    if (!fs::exists(tar, ec)) { std::printf("tar.exe が無いのでスキップ\n"); return 0; }

    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    const fs::path root = fs::path(tmp) / (L"gh_client_test_" + std::to_wstring(GetCurrentProcessId()));
    const fs::path tempBase = fs::path(tmp);
    saferm::RemoveAll(root, ec, tempBase);   // 前回の残りがあれば（%TEMP% の中だけを消す）
    const fs::path src = root / L"game";
    Touch(src / L"Game.exe", "exe");
    Touch(src / L"Game.PDB", "pdb");
    Touch(src / L"assets" / L"a.png", "png");
    Touch(src / L"assets" / L"sub" / L"b.wav", "wav");
    Touch(src / (L"データ") / (L"日本語のファイル.dat"), "jp");
    Touch(src / L".git" / L"config", "git");
    Touch(src / L"logs" / L"run.LOG", "log");
    Touch(src / L"Thumbs.db", "db");
    Touch(src / L"-dash.txt", "d");
    Touch(src / L".env", "KEY=1");
    Touch(src / L"keys" / L"Server.PEM", "pem");
    Touch(src / L"api_Token.txt", "tok");
    // ジャンクション（権限が要らないリンク）。外のフォルダを指す。作れない環境ではこの検査を飛ばす
    Touch(root / L"outside" / L"outside.txt", "out");
    const bool junction = GitIntegration::RunArgs("cmd.exe", { "/c", "mklink", "/J", U8(src / L"linkdir"), U8(root / L"outside") }, U8(root), {}).ok();

    // フォルダの一覧
    const std::vector<ghclient::ReleaseFileEntry> files = ghclient::ListFolderFiles(U8(src));
    CHECK(files.size() == size_t(12 + (junction ? 1 : 0)));
    if (junction)
    {
        CHECK(std::any_of(files.begin(), files.end(), [](const auto& f) { return f.relPath == "linkdir" && f.symlink; }));
        CHECK(!std::any_of(files.begin(), files.end(), [](const auto& f) { return f.relPath.find("outside.txt") != std::string::npos; }));
    }
    const ghclient::ReleasePlan plan = ghclient::SelectReleaseFiles(files);
    std::vector<std::string> links;
    for (const auto& f : files) if (f.symlink) links.push_back(f.relPath);
    auto hasRel = [&](const std::string& rel) { return std::any_of(files.begin(), files.end(), [&](const auto& f) { return f.relPath == rel; }); };
    CHECK(hasRel("assets/sub/b.wav"));
    CHECK(hasRel(U8(fs::path(L"データ") / L"日本語のファイル.dat")) || hasRel(U8(fs::path(L"データ")) + "/" + U8(fs::path(L"日本語のファイル.dat"))));
    CHECK(ghclient::ListFolderFiles(U8(root / L"nothing")).empty());

    // zip
    const fs::path zip = root / L"out" / L"game.zip";
    const auto r = ghclient::BuildReleaseZip(U8(src), U8(zip), {}, links);
    CHECK(r.ok);
    if (!r.ok) std::printf("  error: %s\n", r.error.c_str());
    CHECK(r.value > 0);
    CHECK(fs::exists(zip, ec));

    // 中身（tar -tf）
    const GitResult lr = GitIntegration::RunArgs(U8(tar), { "-tf", U8(zip) }, U8(root), {});
    CHECK(lr.ok());
    const std::string& list = lr.out;
    auto in = [&](const char* s) { return list.find(s) != std::string::npos; };
    CHECK(in("Game.exe"));
    CHECK(in("assets/a.png"));
    CHECK(in("assets/sub/b.wav"));
    CHECK(in("-dash.txt"));
    // 日本語名は tar -tf の出力がコードページ依存なので、展開して確かめる
    const fs::path ex = root / L"extract";
    fs::create_directories(ex, ec);
    CHECK(GitIntegration::RunArgs(U8(tar), { "-xf", U8(zip), "-C", U8(ex) }, U8(root), {}).ok());
    CHECK(fs::exists(ex / L"データ" / L"日本語のファイル.dat", ec));
    CHECK(fs::exists(ex / L"assets" / L"sub" / L"b.wav", ec));
    CHECK(!fs::exists(ex / L"Game.PDB", ec));
    CHECK(!in("Game.PDB"));          // 大文字小文字を区別せず除外
    CHECK(!in(".git/config"));
    CHECK(!in("run.LOG"));
    CHECK(!in("Thumbs.db"));
    // 秘密情報らしいファイルと、リンクの先は入らない
    CHECK(!in(".env"));
    CHECK(!in("Server.PEM"));
    CHECK(!in("api_Token"));
    CHECK(!in("outside.txt"));
    CHECK(!fs::exists(ex / L"linkdir", ec));
    CHECK(!fs::exists(ex / L"keys" / L"Server.PEM", ec));
    // 実際の中身が予定と一致する（公開直前の照合）
    const auto vz = ghclient::VerifyZip(U8(zip), plan);
    CHECK(vz.ok);
    if (!vz.ok) std::printf("  verify: %s\n", vz.error.c_str());
    // 予定と違う zip（秘密のファイルが予定に無いのに入っている想定）は止める
    ghclient::ReleasePlan wrong = plan;
    wrong.included.pop_back();
    wrong.includedSizes.pop_back();
    CHECK(!ghclient::VerifyZip(U8(zip), wrong).ok);

    // 空のフォルダ・存在しないフォルダは失敗
    fs::create_directories(root / L"empty", ec);
    CHECK(!ghclient::BuildReleaseZip(U8(root / L"empty"), U8(root / L"e.zip"), {}).ok);
    CHECK(!ghclient::BuildReleaseZip(U8(root / L"nothing"), U8(root / L"n.zip"), {}).ok);
    CHECK(!fs::exists(root / L"e.zip", ec));

    // OpenUrl は https 以外を拒否する
    CHECK(!ghclient::OpenUrl("http://example.com/"));
    CHECK(!ghclient::OpenUrl("file:///c:/windows/system32/calc.exe"));

    saferm::RemoveAll(root, ec, tempBase);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
