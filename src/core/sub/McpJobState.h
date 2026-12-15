#pragma once
// ===========================================================================
// McpJobState（R4 段 2b）: MCP の「仕事」の状態。Git ジョブ・知覚・Undo の追跡・冪等キー・ディスパッチ表。
//   旧 Application のメンバ（対応表は docs/REFACTOR_MAP.md の R4 段 2 の節）。
//   使う側はこのヘッダだけを include して `Sub<McpJobState>()` を呼ぶ。
//   ★GPU リソースもスレッドも持たない（perceive は CPU 側のジョブ状態だけ。GPU は Application::m_perceptionPass）。
//     gitCancel は std::atomic（コピー・ムーブ不可）。SubsystemSet は new で確保して動かさないので問題ない。
// ===========================================================================
#include "core/Types.h"
#include "core/mcp/McpDeferred.h"
#include "core/mcp/McpHandler.h"
#include "core/mcp/McpMeta.h"
#include "core/mcp/McpPerceive.h"
#include "core/mcp/McpUndoTrack.h"
#include "project/GitStatusService.h"   // GitResult / GitRunOptions

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace dx12e
{
// ---- MCP の Git ジョブ（M-4。mcp/ApplicationMcpGit.cpp）----
// 長い操作（push / pull / fetch / checkout / merge / commit / gh_*）を Git ワーカー（RunGitAsync）で走らせ、メインスレッドで git / gh を
// 同期実行しない。method は遅延応答（完了時に ServiceMcpGitJob が送る）。background:true なら即座に {started, opId} を返し、
// git_op_status で進捗と結果を読む。GUI の Git 操作・GitHub 書き込みとはワーカーを共有する＝同時には走らない（E_GIT_BUSY）。
using McpGitTask = std::function<GitResult(nlohmann::json& data, const GitRunOptions& opt)>;
using McpGitFinish = std::function<void(nlohmann::json& result, const GitResult& r)>;
struct McpGitJobSpec
{
    std::string  method;            // MCP method 名（応答・状態に載せる）
    std::string  label;             // バナー表示名（日本語）
    bool         treeChange = false;   // 作業ツリーを書き換える（保存点・シーン読み直し・changedFiles を付ける）
    bool         network    = false;   // ネットワークに出る（時間制限なし・キャンセル可）。false は 10 分の上限
    McpGitTask   task;              // ワーカー上で実行。data へ操作固有の結果を書く
    McpGitFinish finish;            // メインスレッドで result を整える（任意。McpError を投げると失敗応答になる）
};
struct McpGitJob
{
    bool         active = false;
    bool         background = false;
    McpDeferred  reply;             // client==0: 遅延応答なし（background）
    std::string  opId, method, label;
    bool         treeChange = false;
    bool         network = false;
    std::chrono::steady_clock::time_point startedAt;
    std::int64_t startedUnix = 0;
    std::shared_ptr<nlohmann::json> data;   // ワーカーが書く（完了後にメインが読む）
    McpGitFinish finish;
    // 完了後、シーンの読み直しを待っている間
    bool         waitingReload = false;
    int          genBefore = 0;
    int          waitFrames = 0;
    nlohmann::json pending;         // 待っている間の結果
    GitResult    gitResult;
};

// method 名 → ハンドラ（EnsureMcpMethodTable が初回に 1 度だけ組む。#30 / N37 の根治）。
struct McpMethodEntry
{
    // 受け付ける params のキー表 "key:type,key:type,..."（type は bool/int/number/string/vec3/object/any）。
    // dx12_describe_mcp_params がそのまま返す。**本文で読むキーと一致させること。**
    const char* paramSpec = "";
    McpHandler  fn;
    // マニフェスト用のメタ情報（core/mcp/McpMeta.h）。EnsureMcpMethodTable の最後に
    // ApplyMcpManifest() が全 method へ流し込む（データ表 or paramSpec からの自動導出）。
    // meta を McpDefine へ直接渡した method は登録時から入っていて、params は中央検査される。
    McpMeta     meta;
    bool        hasMeta = false;
    bool        derived = false;   // データ表に無く paramSpec から導出した（ctest は 0 件を要求する）
};

// フレーム境界で処理する undo / redo / commit / rollback（受けた順に処理する）
struct McpUndoRequest
{
    enum class Kind { Undo, Redo, Commit, Rollback } kind = Kind::Undo;
    bool        onlyAi = true;
    McpDeferred reply;
};

struct McpJobState
{
    // ---- Git ジョブ ----
    McpGitJob      gitJob;
    nlohmann::json gitLast;        // 直近に終わったジョブ {opId, method, ok, finishedAt, result|error}
    std::uint64_t  gitSeq = 0;
    std::atomic<bool> gitCancel{false};   // MCP の Git ジョブ専用の取り消し（git_op_cancel。GUI の Sub<GitState>().gitCancel とは分ける）

    // dx12_perceive の状態（null = 受け付けていない）。GPU 側（PerceptionPass）は Application::m_perceptionPass。
    std::unique_ptr<McpPerceiveJob> perceive;

    // ---- MCP の Undo（McpUndoRouter は EditorContext::mcpUndo。ここはエンジン側の部品）----
    McpUndoTracker undoTrack;      // 呼び出し 1 回ぶんの値スナップショット
    std::vector<McpUndoRequest> undoRequests;

    std::unordered_map<std::string, uint32_t> idempotency;   // idempotency_key -> 生成済み entityId

    // ---- ディスパッチ表 ----
    std::unordered_map<std::string, McpMethodEntry> methods;
    std::string manifestHash;      // 表を組んだ時に 1 度だけ計算（ping / describe_mcp_manifest が読む）
};
}
