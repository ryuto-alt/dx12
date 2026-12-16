#pragma once

// ===========================================================================
// エンジン更新の「適用」の部品（Updater.cpp と tests/update_apply_test.cpp が使う。Logger・ネットワーク非依存）
//   1. MakePlan     … 展開した新版 srcDir とインストール先 installDir を比べ、置き換わる / 追加される / 新版で消える ファイルを決める
//   2. CreateBackup … 置き換わるファイルの旧版を <install>\.update_backup\<旧版>\ へ退避する（上書きの前・本体が動いている間に行う）
//   3. BuildBatch   … 本体の終了を待って上書きし、失敗したら退避から戻し、結果を書いて再起動する更新バッチ（UTF-8 + chcp 65001）を作る
// バッチは「上書き → 成功なら新版で消えたファイルを削除・manifest 更新 / 失敗なら退避から戻して追加分を消す」を行う。
// ===========================================================================

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace dx12e::updateapply
{

struct Plan
{
    std::vector<std::string> newFiles;    // 新版の全ファイル（インストール先からの相対パス・'/' 区切り）
    std::vector<std::string> replaced;    // インストール先にもあるもの（すべて退避する。大きさ・更新日時が同じでも省かない）
    std::vector<std::string> added;       // 新版にだけあるもの（失敗したら消す）
    std::vector<std::string> addedDirs;   // 新版で新しく作られるフォルダ（失敗したら深い順に、空のものだけ消す）
    uint64_t                 backupBytes = 0;   // 退避するファイルの合計
    uint64_t                 growBytes   = 0;   // 上書き・追加で増える分（新版の合計 - 置き換わる旧版の合計。負にはしない）
    std::vector<std::string> obsolete;    // 旧 manifest にあって新版に無いもの（成功したら消す）
    bool                     hadOldManifest = false;   // 旧 manifest が無いときは obsolete を作らない（ユーザーのファイルを消さないため）
};

// インストール先に置く manifest のファイル名
inline constexpr const char* kManifestName = ".update_manifest.txt";
// 退避の置き場（インストール先の直下）
inline constexpr const char* kBackupDirName = ".update_backup";

// unchanged: 新版にも入っているが、インストール先と内容が同じなので srcDir から外した（または最初から落としていない）ファイルの相対パス。
//   newFiles（新版の全ファイル = manifest の元）には入れるが、replaced / added / 退避には入れない（触らない）。
//   差分更新（UpdateDelta.h）と、全体取得後の PruneUnchanged の結果を渡す。省略すれば従来どおり srcDir の全ファイルが対象。
Plan MakePlan(const std::filesystem::path& srcDir, const std::filesystem::path& installDir,
              const std::vector<std::string>& unchanged = {});

// 展開した新版の中に、更新が自分で管理する場所（.update_backup/ と .update_manifest.txt）を指すファイルがあれば、その相対パス。
// 空でなければ更新を拒否する（zip でこれらを上書き・汚染されないように）。
std::vector<std::string> FindForbiddenPaths(const std::filesystem::path& srcDir);

// 退避と上書きに要る空き容量がインストール先にあるか。足りなければ false と理由（必要量・空き）。
bool CheckDiskSpace(const Plan& plan, const std::filesystem::path& installDir, std::string& err);

// 置き換わるファイルの旧版を backupDir へコピーする。いったん backupDir + ".tmp" へ作り、すべて成功してから
// 古い退避（ほかの版のフォルダ）を消して名前を付け替える＝途中で失敗しても前回の退避は残る。成功後には 1 世代だけが残る。
// 1 つでも退避できなければ false（上書きを始めない）。err に理由。
bool CreateBackup(const Plan& plan, const std::filesystem::path& installDir,
                  const std::filesystem::path& backupDir, std::string& err);

struct BatchParams
{
    unsigned long         pid = 0;              // 終了を待つ本体の PID
    std::filesystem::path srcDir;               // 展開した新版
    std::filesystem::path installDir;
    std::filesystem::path backupDir;            // CreateBackup と同じ場所
    std::filesystem::path tmpRoot;              // 終了後に消す一時フォルダ（PID 付き）
    std::filesystem::path resultFile;           // status=... を書く（次回起動時に読む）
    std::filesystem::path newManifestFile;      // 成功したら <install>\.update_manifest.txt へ置く
    std::string           tag;                  // vX.Y.Z（結果ファイルに書く）
    std::string           fromVersion;          // 更新前の版（結果ファイルの from_version）。rollback_failed のあと同じ版なら更新を始めないために使う
    std::filesystem::path restartExe;           // 空なら再起動しない（テスト用）
    const Plan*           plan = nullptr;
    int                   copyRetries = 20;     // robocopy /R:
    int                   copyWaitSec = 1;      // robocopy /W:
    int                   copyAttempts = 2;     // robocopy 全体のやり直し回数（これで失敗なら戻す）
    int                   waitPidTries = 50;    // 本体終了を待つ最大回数（1 回 約 1 秒）
    std::filesystem::path applyingFile;         // 適用中を示す目印。空でなければ、再起動の前（成功・ロールバック共通）に消す
};

// 本体の終了を待つ行（tasklist | find ... || goto apply）。cmd の引用の数え方で壊れない形（実装のコメント参照）。
std::string BuildWaitLine(unsigned long pid);

// 適用中の目印（update_applying.txt）の中身と、起動時の新しさの判定。
std::string BuildApplyingMarkerText(const std::string& tag, long long unixSeconds);
bool        IsApplyingMarkerFresh(const std::string& text, long long nowUnixSeconds, int maxAgeSec);

// UTF-8（BOM 無し）のバッチ本文。先頭で chcp 65001 を実行するので、日本語・韓国語のパスでも動く。
std::string BuildBatch(const BatchParams& p);

// バッチを書き出す。
bool WriteTextFile(const std::filesystem::path& path, const std::string& utf8, std::string& err);

// 新版の全ファイル一覧から manifest の本文を作る（UpdateIntegrity::SerializeManifest）。
std::string BuildManifestText(const Plan& plan);

// UTF-8 ↔ path
std::string PathToUtf8(const std::filesystem::path& p);

} // namespace dx12e::updateapply
