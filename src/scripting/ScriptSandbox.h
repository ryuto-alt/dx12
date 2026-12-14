#pragma once
// Lua のサンドボックス。ゲームのスクリプト（人が書いたもの・配布物・AI が書いたもの）から
// OS のコマンドやプロジェクトの外のファイルを触れないようにする。
//
//   ApplySandbox(lua)  … 危険な関数を消す
//       io / os / package / require / debug / dofile / loadfile / string.dump を使えなくし、
//       load は「テキストのチャンクだけ」（mode "t" 固定）に置き換える。
//       ★バイトコードを load できると、検査をすり抜けた不正なチャンクで Lua VM を壊せる。
//   RegisterFs(lua, cfg) … 代わりの薄いファイル API（グローバル fs）
//       fs.read(rel) / fs.write(rel, text) / fs.exists(rel) / fs.list(rel)
//       - rel は assets 相対（"kart/track.txt"）。絶対パス・'..'・ドライブ指定・'\' ・制御文字は拒否。
//       - 読み取り: assets 配下は vfs 経由（配布ゲームでは game.unopak の中身）。
//         "saves/" で始まるパスはセーブ置き場（SaveService と同じ saves ディレクトリ）の中を読む。
//       - 書き込み: "saves/" で始まるパスだけ（セーブ置き場の中）。assets へは書けない。
//       - シンボリックリンクなどで実体がルートの外へ出るものは拒否する。
//       失敗は例外ではなく nil, エラー文 / false, エラー文 を返す。
//
// エンジン本体に依存しない（読み書きの実体は FsConfig で差し替えられる＝tests/lua_sandbox_test.cpp）。

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace sol { class state; }

namespace dx12e::luasandbox
{

struct FsConfig
{
    // assets 相対の読み取り（vfs）。失敗は false。
    std::function<bool(const std::string& rel, std::vector<std::uint8_t>& out)> readAsset;
    // assets 相対の存在確認
    std::function<bool(const std::string& rel)> existsAsset;
    // assets 相対のフォルダの一覧（名前だけ。フォルダは末尾 '/'）。引けなければ空
    std::function<std::vector<std::string>(const std::string& relDir)> listAsset;
    // セーブ置き場（書き込み先）。空 path なら書き込み不可
    std::function<std::filesystem::path()> savesRoot;
    // 1 回で読める / 書けるバイト数の上限
    std::size_t maxReadBytes  = 64u * 1024u * 1024u;
    std::size_t maxWriteBytes = 16u * 1024u * 1024u;
    // saves/ 全体の上限（容量とファイル数）。ゲームの暴走でディスクを埋めない
    std::uint64_t maxTotalBytes = 256ull * 1024u * 1024u;
    std::size_t   maxFiles      = 1000;
    // 原子的な書き込み（一時ファイル → 検証 → 置き換え）。root の外へ出ないことも確かめる。
    // 空なら core/AtomicFile の WriteFileConfined を使う。失敗は false と why。
    std::function<bool(const std::filesystem::path& root, const std::filesystem::path& dst,
                       std::string_view bytes, std::string& why)> writeFile;
};

// ---- Lua のメモリの上限 ----
// lua_newstate に渡すアロケーター。使用量が limit を超える確保は失敗させる（Lua は「not enough memory」
// のエラーにする。解放・縮小は常に通る）。sol::state lua(sol::default_at_panic, LimitedAlloc, &mem) で使う。
struct MemoryLimit
{
    std::size_t limit = 512u * 1024u * 1024u;   // 既定 512MB
    std::size_t used  = 0;
    std::size_t peak  = 0;
    std::size_t failures = 0;   // 上限で断った確保の回数
    // 使用量が上限の 80% を下回るまでは 1 回しか呼ばない（エディタへの通知用。確保の失敗の最中に呼ばれる）
    std::function<void(const MemoryLimit&)> onExceeded;
    bool reported = false;
};
void* LimitedAlloc(void* ud, void* ptr, std::size_t osize, std::size_t nsize);

// Lua のエラー文を、利用者向けの説明へ（"not enough memory" → スクリプトのメモリが上限を超えました）
std::string DescribeError(const std::string& luaError);

// string.rep の結果の上限 / パターン系（find・match・gmatch・gsub）の対象文字列とパターンの長さの上限。
// ★C の関数の中は命令数フックが効かない。壊滅的なバックトラックは完全には防げないので、入力の長さで抑える。
//   正規表現でない（記号を含まない）パターンは線形なので、対象文字列の上限は掛けない。
constexpr std::size_t kMaxRepBytes     = 64u * 1024u * 1024u;
constexpr std::size_t kMaxPatternSubject = 4u * 1024u * 1024u;
constexpr std::size_t kMaxPatternLength  = 256;

void ApplySandbox(sol::state& lua);
void RegisterFs(sol::state& lua, FsConfig cfg);

// ---- 純関数（単体テスト用に公開）----
// saves ルート配下の rel（"saves/" を除いた残り）を実パスへ解決する。
// root の外へ出る（'..'・絶対パス・シンボリックリンク / ジャンクション経由）なら false で why に理由。
bool ResolveInsideRoot(const std::filesystem::path& root, const std::string& rel,
                       std::filesystem::path& out, std::string& why);

// UTF-8 の相対パス → std::filesystem::path（ACP を通さない）
std::filesystem::path PathFromUtf8(const std::string& s);

} // namespace dx12e::luasandbox
