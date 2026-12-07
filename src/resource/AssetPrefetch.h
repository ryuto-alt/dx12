#pragma once
// 起動時のシーン読み込みの先読み（ゲームモード = pak 配布だけ。エディタ / ディスクモードでは何もしない）。
//
// 開始シーンの読み込みは、モデル 1 つごとに「pak から読む（復号 + 展開）→ Assimp で解析 → テクスチャを読む → 解析（透明の有無など）
// → GPU へ転送」を 1 本のスレッドで順に行うため、モデルが数百あると数秒かかる。そのうち GPU を触らない部分
// （pak の読み出し・Assimp の解析・テクスチャの解析）を、シーンの JSON を読んだ直後に裏のスレッドで先回りして済ませる。
//
//   ・pak から読んだ中身は vfs の先読みキャッシュ（vfs::PrefetchPut）へ預ける。ReadAsset が引き取る。
//   ・Assimp の解析結果（Importer ごと）はここ（TakeImported）で預かる。ModelLoader::LoadFromFile が同じ後処理フラグのときだけ引き継ぐ。
//   ・BC 圧縮済み DDS の解析は TextureLoader::PrefetchAnalysis が先に済ませる。
// 先回りしすぎてメモリを食わないよう、読み込み側（メインスレッド）が使った位置から一定数だけ先を読む。
// 先読みが間に合っていない / 外れたものは、従来どおりメインスレッドが自分で読む（結果は同じ）。
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <assimp/Importer.hpp>

struct aiScene;

namespace dx12e::prefetch
{

struct ImportedScene
{
    std::unique_ptr<Assimp::Importer> importer;     // scene の持ち主（SetIOHandler 済み）
    const aiScene*                    scene     = nullptr;
    bool                              fromCache = false;   // modelcache（解析済みキャッシュ）から読んだ
    unsigned int                      flags     = 0;       // 解析に使った Assimp の後処理フラグ
};

// 先読みを始める。modelAbsPaths は読み込まれる順（Scene::Spawn に渡す絶対パスと同じ形）。ゲームモード以外では何もしない。
void BeginScene(const std::vector<std::string>& modelAbsPaths);

// ModelLoader::LoadFromFile から: 先読みした解析結果を引き取る。まだ始まっていないモデルは false（呼び出し側が自分で読む。
// その分は先読みの対象から外れる）、解析中なら終わるまで待つ。flags が食い違うときも false。
bool TakeImported(const std::string& modelAbsPath, unsigned int flags, ImportedScene& out);

// 開始シーンの読み込みが終わった。スレッドを止めて、預かっている物（引き取られなかった分）を全部捨てる。多重呼び出し可。
void EndScene();

bool IsActive();

} // namespace dx12e::prefetch
