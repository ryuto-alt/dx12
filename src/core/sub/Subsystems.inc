// サブシステム（Application の状態をまとめた struct）の登録表（R4。docs/REFACTOR_R4_DESIGN.md §3 / §5）。
//   1 サブシステム = 次の 4 行（ブロックの中へ足す）:
//     #ifdef UNO_SUBSYSTEM_INCLUDES
//     #include "core/sub/NameState.h"
//     #endif
//     SUBSYSTEM(Name, StateType, "core/sub/NameState.h")
//   Name      … SubsystemSet のメンバ名（core/sub/SubsystemSet.h）
//   StateType … 状態 struct の名前（namespace dx12e。前方宣言と Sub<> の特殊化の宣言は Application.h が展開で出す）
//   第 3 引数 … 状態 struct のヘッダ（読む人向けの記録。マクロは使わない。include は上の #ifdef 側が担当する:
//               #include はマクロから出せないので、SubsystemSet.h が UNO_SUBSYSTEM_INCLUDES を立てて 1 回だけこの表を読む）
//   使う側は "core/sub/NameState.h" だけを include して `Sub<StateType>()`（Application の private メンバ。AppAccess / friend 経由も可）を呼ぶ。
//   core/sub/SubsystemSet.h を使う側が include してはいけない（全 State が連鎖する）。include するのは SubsystemSet.cpp だけ。
//   各レーンは自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
// ==== r4 begin ====
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/PlayState.h"
#endif
SUBSYSTEM(Play, PlayState, "core/sub/PlayState.h")   // 段 1: PlaySession / ActionMap / 決定論キャプチャ
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/McpIoState.h"
#endif
SUBSYSTEM(McpIo, McpIoState, "core/sub/McpIoState.h")   // 段 2a: MCP の入出口（ブリッジ / 遅延応答 / スクショ / 仮想入力の待ち）
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/McpJobState.h"
#endif
SUBSYSTEM(McpJob, McpJobState, "core/sub/McpJobState.h")   // 段 2b: MCP の仕事（Git ジョブ / 知覚 / Undo 追跡 / 冪等キー / ディスパッチ表）
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/VgState.h"
#endif
SUBSYSTEM(Vg, VgState, "core/sub/VgState.h")   // 段 3: 仮想ジオメトリ（m_vg ほか m_vg* 一式）
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/GpuInstState.h"
#endif
SUBSYSTEM(GpuInst, GpuInstState, "core/sub/GpuInstState.h")   // 段 3: GPU 駆動のインスタンス群（旧 m_gpuInst）
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/ProjectState.h"
#endif
SUBSYSTEM(Project, ProjectState, "core/sub/ProjectState.h")   // 段 4a: 開いているプロジェクト / 更新内容 / 切り替え先
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/BuildState.h"
#endif
SUBSYSTEM(Build, BuildState, "core/sub/BuildState.h")   // 段 4a: ゲームビルドの裏ジョブ
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/GitState.h"
#endif
SUBSYSTEM(Git, GitState, "core/sub/GitState.h")   // 段 4b: Git / GitHub の UI 側の状態・ワーカー・シーンのディスク監視
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/LightingState.h"
#endif
SUBSYSTEM(Lighting, LightingState, "core/sub/LightingState.h")   // 段 5: クラスタ / デカール / クッキー・IES / IBL セット LRU
#ifdef UNO_SUBSYSTEM_INCLUDES
#include "core/sub/LoadingState.h"
#endif
SUBSYSTEM(Loading, LoadingState, "core/sub/LoadingState.h")   // 段 6: シーン読み込み（状態機械 / ロード演出 / 段階ロードのジョブ / 非同期先読み）
// ==== r4 end ====
// ==== lane-A begin ====
// ==== lane-A end ====
// ==== lane-B begin ====
// ==== lane-B end ====
// ==== lane-C begin ====
// ==== lane-C end ====
// ==== lane-D begin ====
// ==== lane-D end ====
