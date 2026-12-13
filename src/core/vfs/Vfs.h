#pragma once
//
// VFS 公開ファサード（namespace dx12e::vfs）。
//   ゲームモード（pak マウント済み）: pak から復号 + 展開してメモリへ。
//   ディスクモード（エディタ / --validate）: AssetsDir からルーズファイルを読む（バイト等価）。
//
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dx12e::vfs
{

// pak をマウント（GameRuntime のブート）。ファイル欠落 / 不正なら false（呼び出し側はディスクモード可）。
bool MountPak(const std::string& pakPath);
void Unmount();

// pak がマウントされていれば true（= 出荷ゲーム）。エディタ / --validate では false（ディスクモード）。
bool InGameMode();

// ASSETS 相対パス（例 "textures/foo.png", "scenes/title.json"）でアセットを読む。
// ゲームモード: pak から復号 + 展開。ディスクモード: AssetsDir のルーズファイル。
// ミス / 失敗時は空ベクタ。
std::vector<uint8_t> ReadAsset(const std::string& relPath);

// エンジン同梱のアセット（"engine/noise/stbn_scalar_64x64x32.dds" や "engine/light/*"）を読む。
// ゲームモード: pak から（PackAssets が assets/engine/noise・engine/light をプロジェクトに無ければ pak へ足す）。
// ディスクモード: まずプロジェクトの assets（ReadAsset と同じ）→ 無ければエンジン同梱の assets（PathResolver::EngineAssetsDir()）。
// ★エンジンが固定名で読む assets は std::ifstream(PathResolver::AssetsDir() + ...) ではなく、必ずこれか ReadAsset で読むこと
//   （配布ゲームでは assets がディスクに無い。tests/vfs_direct_read_lint が src/renderer などの直読みを禁じる）。
std::vector<uint8_t> ReadEngineAsset(const std::string& relPath);

// 絶対パス（ローダが AssetsDir()+rel で組むもの）を受け、AssetsDir プレフィックスを剥がして
// 相対キーを復元してから ReadAsset する。テクスチャ系の wstring オーバーロードも提供。
std::vector<uint8_t> ReadAssetAbs(const std::string& absPath);
std::vector<uint8_t> ReadAssetAbs(const std::wstring& absPath);

// ---- 起動時の先読み（ゲームモードだけ。resource/AssetPrefetch が使う）----
// 裏のスレッドが pak から読んだ中身を PrefetchPut で預けると、ReadAsset が同じ相対パスの要求で 1 度だけ返す
// （返した分は消える）。キーは大文字小文字・区切り・"x/../" を無視して比べる。スレッドセーフ。
//   uses = 何回まで返すか（モデルの glb のように何度か読まれるものは 2 以上。最後の 1 回は移動で返す）。
void   PrefetchPut(const std::string& relPath, std::vector<uint8_t>&& bytes, int uses = 1);
bool   PrefetchContains(const std::string& relPath);
size_t PrefetchBytes();                // 預かっている合計バイト数
void   PrefetchClear();                // 引き取られなかった分を全部捨てる
// 先読みを通さず pak から直接読む（先読みスレッドが自分で読むとき用。ディスクモードは空）。
std::vector<uint8_t> ReadAssetNoPrefetch(const std::string& relPath);

bool Exists(const std::string& relPath);

// 絶対パス版 Exists。ReadAssetAbs と同じプレフィックス剥がしで相対キーへ正規化してから
// 存在確認する（ゲームモード: pak の TOC 照会のみで復号しない。ディスクモード: ファイル存在）。
bool ExistsAbs(const std::string& absPath);
bool ExistsAbs(const std::wstring& absPath);

// pak の "__manifest__" エントリから読むブート設定（ゲームモード）。ディスクモードでは false。
struct BootConfig
{
    std::string title;
    std::string startScene;
    int         windowWidth  = 1280;
    int         windowHeight = 720;
    // ★UI の既定フォント（assets 相対、例 "fonts/NotoSansJP-400.ttf"）。空なら未設定。
    //   これが無いと配布ゲームは C:\Windows\Fonts の Yu Gothic / Meiryo を直読みするしかなく、
    //   その 2 つが入っていない環境（日本語 SKU 以外の素の Windows）では ImGui が
    //   ProggyClean（ASCII のみ）へフォールバックして**日本語が全部消える / □になる**。
    std::string uiFont;
};
bool ReadBootConfig(BootConfig& out);

} // namespace dx12e::vfs
