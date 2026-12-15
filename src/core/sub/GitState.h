#pragma once
// ===========================================================================
// GitState（R4 段 4b）: Git / GitHub の UI 側の状態・ワーカー・シーンのディスク監視。
//   旧 Application のメンバ m_git* / m_gh* / m_sceneDisk* ほか（対応表は docs/REFACTOR_MAP.md の R4 段 4）。
//   使う側はこのヘッダだけを include して `Sub<GitState>()` を呼ぶ。名前は旧メンバから `m_` だけを外した（gitOutput / ghUser / sceneDisk …）。
//   ★スレッドを持つ（gitThread = RunGitAsync のワーカー / gitSvc の内部ワーカー / gitUi の補助ワーカー / gitMergeCountSlot に書く使い捨てスレッド）。
//     Application::Shutdown の表 #3 の位置（gitAbort を立てる → gitThread.join → gitSvc.Stop → ShutdownGitUi）で、元と同じ順に止める。
//     ワーカーのラムダは `this`（Application）経由で Sub<GitState>() を読み書きするだけで、m_sub は Application の破棄まで動かない。
//   ★メンバの宣言順は旧 Application の宣言順のまま。逆順の破棄でスレッド（gitThread）が先に壊れる向き（書き込まれる側が後）になっている。
//     std::mutex / std::atomic を持つのでコピー・ムーブ不可（SubsystemSet は new で 1 回確保して動かさない）。
// ===========================================================================
#include "core/Types.h"
#include "project/GitStatusService.h"   // GitStatusService / GitSnapshot / GitIntegration.h（GitRepoState / LfsInfo / GitFileChange / GitLargeFile）/ GitParse.h

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dx12e
{
struct GitUiState;   // core/ApplicationGitUi.cpp の中だけで定義（shared_ptr なので不完全型のままでよい）

// 非同期 git 操作の状態（バナー）
enum class GitOpStatus { None, Running, Success, Failure };

// シーンのディスク上の版（サイズ・更新時刻・ハッシュ）
struct SceneDiskFile { std::string path; std::uint64_t size = 0; std::int64_t mtime = 0; std::uint64_t hash = 0; bool exists = false; };

struct GitState
{
    // 「不具合を報告」: シーン画面をクリップボードへ（フレーム境界で実行）
    bool ghShotRequested = false;
    std::uint64_t ghTreeGen = 0;             // 作業ツリーを変える Git 操作が終わった回数（GitHub 窓が環境・一覧を取り直す合図）

    // Git 段階 2 の画面側（ApplicationGitUi.cpp）
    std::shared_ptr<GitUiState> gitUi;

    // ---- プロジェクト管理 / バージョン管理(Git) ----
    bool        gitChecked   = false;   // git/gh の存在チェック済みか
    bool        gitAvailable = false;
    bool        ghAvailable  = false;
    std::array<char, 512>  gitRemoteBuf{};    // リモート URL 入力
    std::array<char, 256>  gitCommitMsgBuf{}; // コミットメッセージ入力
    std::string gitOutput;              // 直近コマンドの出力ログ
    bool        gitRepoCache = false;   // IsRepo の簡易キャッシュ
    std::string gitBranchCache;         // ブランチ名キャッシュ
    std::string gitRemoteCache;         // origin URL キャッシュ
    bool        gitForceRefresh = false; // 操作直後に git 状態を再取得するワンショットフラグ

    // GitHub ログイン状態（gh）
    std::string ghUser;                 // gh ログインユーザー（空=未ログイン）
    bool        ghUserChecked = false;  // ログイン状態を取得済みか（重いので一度だけ）

    // GitHub に新規作成するリポジトリ名（初回はプロジェクト名で事前入力、編集可）
    std::array<char, 100> gitNewRepoNameBuf{};

    // ブランチ操作
    std::vector<std::string> gitBranches;     // ローカル + リモート（origin）のブランチ名
    std::vector<gitparse::GitBranchRef> gitBranchRefs;   // 同じ一覧。ローカルにあるか・リモートにしか無いかの区別つき
    std::array<char, 128>    gitNewBranchBuf{}; // 新規ブランチ名入力
    // ブランチの名前変更 / 削除（コンボの各行を右クリックすると出るメニューの受け皿）。
    // ポップアップはコンボを閉じてから開く必要があるので、対象と要求を 1 フレーム持ち越す。
    std::string              gitBranchOpTarget;    // 操作対象のブランチ名
    std::array<char, 128>    gitRenameBranchBuf{}; // 新しい名前の入力
    int                      gitBranchOpRequest = 0; // 0=なし 1=名前変更 2=削除 3=マージ
    // マージのダイアログ用。取り込むコミット数は git を 1 回起動して取るので、
    // 毎フレームではなくダイアログを開く瞬間だけ計算してここに置く（-1=不明）。
    bool                     gitMergeNoFF = true;   // --no-ff（マージコミットを必ず残す）
    int                      gitMergeCount = -1;    // 取り込まれるコミット数

    // ---- 変更一覧の自動追従 ----
    // 専用ワーカー GitStatusService が担当する（ReadDirectoryChangesW + 300ms まとめ待ち、窓が見えている間だけ動く）。
    // メインスレッドは出来上がったスナップショットを git* へ写すだけで、git のプロセスは起動しない。
    GitStatusService         gitSvc;
    // マージで取り込まれるコミット数の数え直し（git を起動するので別スレッド）。
    // std::future（std::async）は再代入で前の完了を待ってしまうので、結果の置き場を共有して待たずに差し替える。
    // 値は kMergeCountPending（計算中）/ -1（取得できなかった）/ 0 以上（件数）。数え直した後に届く古い結果は、別の置き場に書かれるので混ざらない。
    std::shared_ptr<std::atomic<int>> gitMergeCountSlot;
    std::string              gitSvcRoot;              // gitSvc に渡したルート（プロジェクトが変わったら状態を捨てる）
    bool                     gitHasSnap     = false;   // スナップショットを 1 回でも受け取ったか
    bool                     gitWinSeen     = false;   // 今フレーム、Git 窓が見えていたか（UpdateGitOp が次フレームで SetActive に渡す）
    bool                     gitDetached    = false;
    std::string              gitUpstream;
    GitRepoState             gitRepoState   = GitRepoState::None;
    bool                     gitLfsInstalled = false;  // git-lfs の有無
    LfsInfo                  gitLfs;
    bool                     gitAutoFetch   = true;    // 5 分ごとの自動フェッチ（設定 git_auto_fetch）
    bool                     gitAutoFetchLoaded = false;
    bool                     gitUseLfsNew   = true;    // 新規リポジトリで LFS を使う（git-lfs があるとき既定 ON）
    std::string              gitStatusError;
    // 進捗とキャンセル（ネットワーク操作）
    std::atomic<bool>        gitCancel{false};
    std::atomic<bool>        gitCkptTimedOut{false};   // 操作の直前の保存点が時間切れ（ワーカーが立て、完了時にトーストを出す）
    std::mutex               gitProgMutex;
    std::string              gitProgress;              // 直近の進捗行（ワーカーが書く）
    // プッシュ失敗の分類（バナーの案内ボタンに使う）
    gitparse::PushErrorKind  gitLastPushError = gitparse::PushErrorKind::None;
    // 100MB 以上のファイルでコミットが止まったときの一覧
    std::vector<GitLargeFile> gitLargeBlocked;
    std::vector<GitLargeFile> gitLargeWarned;
    bool                     gitLfsRenormalize = false;
    // 1-E: ツリーを書き換える操作とシーンの同期
    bool                     gitOpTreeChange = false;
    bool                     gitOpTreeChangeRunning = false;
    std::vector<GitLargeFile> gitPendingLarge;     // ワーカーが書く（done 後にメインが読む）
    std::vector<GitLargeFile> gitPendingWarned;
    int                      gitPendingExit = 0;
    std::vector<SceneDiskFile> sceneDisk;          // 自分が知っているディスク上のシーンの版
    bool                     sceneDiskValid = false;
    std::string              sceneDiskPath;
    float                    sceneStatTimer    = 0.0f;   // 外部変更の確認（stat のみ）を回す間隔のタイマ
    float                    sceneGoneRecheck  = -1.0f;  // ファイルが見えなくなったときの再確認までの残り秒（負 = 待っていない）
    bool                     sceneGonePending  = false;  // 「ファイルが無い」を 1 回見た（再確認で確定する）
    bool                     sceneCheckPending = false;
    // index.lock の案内（時間切れ・キャンセルの後に .git/index.lock が残っているとき）
    std::string              gitIndexLock;               // 残っている index.lock のパス（空 = 無い）
    bool                     gitIndexLockAsk   = false;  // 削除の確認ダイアログを開く要求
    bool                     sceneChangeModal = false;   // 確認待ち（この間は MCP 自動保存を止める）

    // upstream に対する未送信/未取得コミット数（VS の ↑/↓ 表示用。-1=upstream無し/未取得）
    int         gitAhead  = -1;
    int         gitBehind = -1;
    std::array<char, 512> gitCloneBuf{};      // クローン元 URL 入力
    std::vector<GitFileChange> gitChanges;    // 変更ファイル一覧（VS の「変更」ツリー用）

    // マージコンフリクト（pull 等で発生）
    bool                     gitMergeInProgress = false; // .git/MERGE_HEAD の有無
    std::vector<std::string> gitConflicts;               // 未解消ファイルのパス一覧

    // ---- 非同期 git 操作（メインスレッドを固めないためのワーカー） ----
    std::thread        gitThread;
    std::atomic<bool>  gitOpDone{false};       // ワーカー→メインの完了フラグ（happens-before バリア）
    std::atomic<bool>  gitAbort{false};        // シャットダウン要求（ログインポーリングを早期中断）
    bool               gitOpRunning = false;   // メインスレッドのみが触る UI ゲート
    bool               gitPendingOk = false;   // ワーカーが書く: 成否
    bool               gitOpIsLogin = false;   // ログインポーリング中か（完了で ghUser 更新）
    bool               gitOpCancellable = false; // 実行中の操作が［キャンセル］できるネットワーク操作か
    std::string        gitPendingOutput;       // ワーカーが書く: 出力（done 後にメインが読む）
    GitOpStatus        gitOpStatus = GitOpStatus::None; // 直近操作の状態（バナー）
    std::string        gitOpLabel;             // 直近操作名（"プッシュ" 等）
    float              gitSpin = 0.0f;         // 実行中スピナーのアニメ時間
    bool               gitInstallPending = false; // Git インストール中→完了後に gitChecked を再評価
};
}
