#pragma once
// ===========================================================================
// ProjectState（R4 段 4a）: 開いているプロジェクト・「更新内容」ポップアップ・プロジェクトの切り替え先。
//   旧 Application のメンバ m_projectInfo / m_showWhatsNew / m_whatsNew* / m_loadInfo / m_pendingProjectSwitch
//   （対応表は docs/REFACTOR_MAP.md の R4 段 4）。使う側はこのヘッダだけを include して `Sub<ProjectState>()` を呼ぶ。名前は `m_` だけを外した。
//   ★GPU リソースもスレッドも持たない（m_loadThread 本体は Application に残した。ワーカーは loadInfo を読むだけで Shutdown が先に join する）。
// ===========================================================================
#include "project/Project.h"   // ProjectInfo（値メンバで持つので完全型が要る）

#include <string>

namespace dx12e
{
// Project 窓の「新規プロジェクト...」「プロジェクトを開く...」で選んだ切り替え先。
// 未保存のシーンがあれば ConfirmDiscardScene を通してから BeginProjectLoad する（フレーム境界で消化）。
struct PendingProjectSwitch
{
    bool        active = false;
    bool        isNew  = false;
    ProjectInfo info;
};

struct ProjectState
{
    ProjectInfo projectInfo;              // 現在開いているプロジェクト（rootDir 空 = 組み込みパス）

    // ---- 「更新内容」ポップアップ（版が変わった初回起動だけ表示）----
    bool showWhatsNew   = false;  // この起動で出すべきか（Initialize で版マーカーと比較して決定）
    bool whatsNewOpened = false;  // OpenPopup を1回だけ呼ぶためのラッチ
    std::string whatsNewFrom;     // 前回表示した版（shown_version.txt。空 = 初回 / 手動表示）。→ 今の版までをまとめて見せる
    bool whatsNewManual = false;  // コマンド「更新内容を表示」で開いた（全履歴・表示済みの記録は書かない）
    bool whatsNewForced = false;  // --show-whats-new で開いた（記録は書かない）
    bool whatsNewForceReq = false;
    std::string whatsNewForceFrom;

    // 非同期プロジェクトロードの入力（ワーカーへコピーして渡す元）
    ProjectInfo loadInfo;
    PendingProjectSwitch pendingProjectSwitch;
};
}
