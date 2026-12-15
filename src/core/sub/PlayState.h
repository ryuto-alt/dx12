#pragma once
// ===========================================================================
// PlayState（R4 段 1）: Play / キー割り当て / 決定論キャプチャの状態。
//   旧 Application のメンバ: m_actionMap / m_playSession / m_deterministicCapture / m_deterministicFramesLeft
//   （対応表は docs/REFACTOR_MAP.md の R4 節）。使う側はこのヘッダだけを include して `Sub<PlayState>()` を呼ぶ。
//   ★メンバの宣言順は旧 Application の宣言の逆順の破棄に合わせてある（actionMap → session の順に壊れる。旧は session → actionMap だったが、
//     どちらも他を参照しない純データ。ScriptEngine が &actionMap を持つが、保持するだけで破棄時に触らない）。
// ===========================================================================
#include "core/PlaySession.h"        // Play 1 回ぶんの記録（値メンバで持つので完全型が要る）
#include "engine/input/ActionMap.h"  // キーリバインド（値メンバで持つので完全型が要る）

namespace dx12e
{
struct PlayState
{
    ActionMap   actionMap;   // キー割り当て（アプリ寿命）
    // Play 1 回ぶんの記録（人間の操作 + ログ + カメラ/FPS サンプル）。
    // Stop 後も次の Play まで残す＝遊び終えてから MCP で取りに来られる。
    PlaySession session;

    // 決定論キャプチャ（#31）の一時モード。意味・注意は Application.h の「決定論キャプチャ」の節（kDeterministicTime の隣）。
    bool deterministicCapture    = false;
    int  deterministicFramesLeft = 0;   // 収束させる残りフレーム
};
}
