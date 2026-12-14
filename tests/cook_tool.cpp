// UnoCookTool — プロジェクトの assets フォルダをまるごとクックして一時フォルダへ書き、件数・サイズ・失敗・「JSON 残り = 0」を報告する。
//   使い方: UnoCookTool <assetsDir> <outDir> [--exclude=<glob>]... [--copy-passthrough] [--meshes]
//   --meshes は .unomesh も作る（GPU デバイスが要る。窓は出さない）。無しなら、モデルは数えるだけ。
//   終了コード: 0 = 失敗 0 かつ JSON 残り 0 / 1 = どちらかが非 0 / 2 = 使い方の誤り。
//   ★ApplicationBuild.cpp（レーン L2）は触らない。ビルドからの呼び出しはこの CookProjectFolder を使う。
#include <cstdio>
#include <string>

#include "scene/Cook.h"
#include "scene/CookModel.h"

using namespace dx12e;

int main(int argc, char** argv)
{
    if (argc < 3) { std::printf("usage: UnoCookTool <assetsDir> <outDir> [--exclude=glob]... [--copy-passthrough] [--meshes]\n"); return 2; }
    cook::ProjectCookOptions opt;
    bool meshes = false;
    for (int i = 3; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a.rfind("--exclude=", 0) == 0) opt.classify.excludeGlobs.push_back(a.substr(10));
        else if (a == "--copy-passthrough") opt.copyPassThrough = true;
        else if (a == "--meshes") meshes = true;
        else { std::printf("unknown option: %s\n", a.c_str()); return 2; }
    }
    std::unique_ptr<cook::ModelCookSession> session;
    if (meshes)
    {
        session = std::make_unique<cook::ModelCookSession>();
        if (!session->Ok()) { std::printf("GPU デバイスを作れません: %s\n", session->Error().c_str()); return 1; }
        opt.meshCooker = [&](const std::string& p) { return session->Cook(p); };
    }
    const cook::ProjectCookReport rep = cook::CookProjectFolder(argv[1], argv[2], opt);
    std::printf("%s", rep.Summary().c_str());
    return (rep.failures.empty() && rep.jsonLeft == 0) ? 0 : 1;
}
