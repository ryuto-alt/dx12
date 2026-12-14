// UnoCookTool — プロジェクトの assets フォルダをまるごとクックして一時フォルダへ書き、件数・サイズ・失敗・「JSON 残り = 0」を報告する。
//   使い方: UnoCookTool <assetsDir> <outDir> [--exclude=<glob>]... [--copy-passthrough] [--skip-meshes] [--no-cache] [--mesh-cache=<dir>]
//   既定で .unomesh も作る（GPU デバイスが要る。窓は出さない）。GPU が無い用途で承知のうえ飛ばすなら --skip-meshes（件数だけ数え、出荷物にモデルは入らない）。
//   メッシュのキャッシュ: 既定は <assetsDir の親>/.dx12/cache/meshes（鍵 = モデルのバイト列 + import.json + クッカーの版）。--no-cache で無効。
//   クックできない元モデルは失敗にせず、元のファイルを出荷して警告一覧に出す（実行時は従来どおり Assimp が読む）。
//   終了コード: 0 = 失敗 0 かつ JSON 残り 0 / 1 = どちらかが非 0 / 2 = 使い方の誤り。
//   ★ApplicationBuild.cpp（レーン L2）は触らない。ビルドからの呼び出しはこの CookProjectFolder を使う。
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "scene/Cook.h"
#include "scene/CookModel.h"

using namespace dx12e;

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: UnoCookTool <assetsDir> <outDir> [--exclude=glob]... [--copy-passthrough] [--skip-meshes] [--no-cache] [--mesh-cache=dir]\n");
        return 2;
    }
    cook::ProjectCookOptions opt;
    bool skipMeshes = false, noCache = false;
    std::string cacheDir;
    for (int i = 3; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a.rfind("--exclude=", 0) == 0) opt.classify.excludeGlobs.push_back(a.substr(10));
        else if (a == "--copy-passthrough") opt.copyPassThrough = true;
        else if (a == "--skip-meshes") skipMeshes = true;
        else if (a == "--meshes") skipMeshes = false;   // 旧オプション（既定になった）
        else if (a == "--no-cache") noCache = true;
        else if (a.rfind("--mesh-cache=", 0) == 0) cacheDir = a.substr(13);
        else { std::printf("unknown option: %s\n", a.c_str()); return 2; }
    }
    std::unique_ptr<cook::ModelCookSession> session;
    if (skipMeshes) opt.allowSkipMeshes = true;
    else
    {
        session = std::make_unique<cook::ModelCookSession>();
        if (!session->Ok()) { std::printf("GPU デバイスを作れません: %s（モデルを飛ばすなら --skip-meshes）\n", session->Error().c_str()); return 1; }
        opt.meshCooker = [&](const std::string& p) { return session->Cook(p); };
        if (!noCache)
        {
            if (cacheDir.empty())
            {
                const std::filesystem::path ad = std::filesystem::absolute(std::filesystem::path(argv[1])).lexically_normal();
                const std::filesystem::path base = ad.has_filename() ? ad : ad.parent_path();
                cacheDir = (base.parent_path() / ".dx12" / "cache" / "meshes").string();
            }
            opt.meshCacheDir = cacheDir;
        }
    }
    const cook::ProjectCookReport rep = cook::CookProjectFolder(argv[1], argv[2], opt);
    std::printf("%s", rep.Summary().c_str());
    return (rep.failures.empty() && rep.jsonLeft == 0) ? 0 : 1;
}
