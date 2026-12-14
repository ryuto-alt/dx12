#pragma once
//
// VFS 公開ファサード（namespace dx12e::vfs）。
//   ゲームモード（pak マウント済み）: pak から復号 + 展開してメモリへ。
//   ディスクモード（エディタ / --validate）: AssetsDir からルーズファイルを読む（バイト等価）。
//
#include <cstdint>
#include <future>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "core/jobs/JobSystem.h"

#include "core/vfs/GameSecret.h"
#include "core/vfs/PakFormat.h"   // kPakFileName

namespace dx12e::vfs
{

// pak をマウント（GameRuntime のブート）。ファイル欠落 / 不正 / 別のゲームの exe なら false（理由は LastMountError()）。
// 鍵は実行中の exe に埋まったゲームの秘密から導く。.unopak v2 だけを読む（旧 game.pak は読まない）。
bool MountPak(const std::string& pakPath);
// ゲームの秘密を明示する版（テスト用）。
bool MountPak(const std::string& pakPath, const GameSecret& secret);
void Unmount();
const std::string& LastMountError();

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

// 平文のバイト数（ゲームモードは TOC を引くだけで復号しない。ディスクモードはファイルサイズ）。無ければ false。
// 「大きいシーンか」の判定など、読まずにサイズだけ要る場面用。
bool Size(const std::string& relPath, uint64_t& outSize);

// 列挙（BGM の一覧など）。ゲームモード: クック時に AddEnumFolder したフォルダだけ引ける（正規化パス・昇順）。
// ディスクモード: AssetsDir 配下を再帰で列挙して同じ形（assets 相対・小文字・'/' 区切り）で返す。
// 引けないフォルダは false。
bool List(const std::string& folder, std::vector<std::string>& out);

// ---- 非同期の読み ----
// ReadAsync(path) は JobSystem（src/core/jobs。Global()）のワーカーで ReadAsset と同じ読みをする。
// ハンドルの破棄は待たない（未着手なら取り消す）。読めなかった・取り消された・JobSystem が止まっていたときは空を返す（例外は出さない）。
class ReadHandle
{
public:
    ReadHandle() = default;
    bool Valid() const { return m_job.Valid(); }
    // 完了していれば true（待たない）。無効なハンドルは true。
    bool IsDone() const;
    // 完了まで待って中身への参照を返す。読めなかったら空。
    const std::vector<uint8_t>& Get() const;
    // 完了まで待って中身を取り出す（2 回目以降は空）。
    std::vector<uint8_t> Take();
private:
    friend ReadHandle ReadAsync(const std::string& relPath);
    jobs::JobHandle<std::vector<uint8_t>> m_job;
    std::vector<uint8_t> m_taken;   // Take 済みの印と、Get が失敗したときの空
};
ReadHandle ReadAsync(const std::string& relPath);

// ---- 出荷する設定の既定値（SETTINGS_ALLOWLIST.md）----
// ビルドが settings.json の許可リストのキーだけを pak へ入れる。読み手（Application::LoadPersistStore）が呼ぶ。
// ゲームモードでなければ false。
bool ReadShippedSettings(std::map<std::string, double>& out);
// ビルドが pak へ入れたキー割り当ての既定（save/PlayerFiles.h の input.bin と同じバイナリ形式）。無ければ空。
std::vector<uint8_t> ReadShippedInputBindings();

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
