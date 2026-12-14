#pragma once

// 旧 renderer/DdgiVolume.h の 38-80 行を逐語で移したもの(docs/REFACTOR_MAP.md)。元のヘッダはこれを include する。
#include "core/Types.h"

namespace dx12e
{

// シーン JSON に保存する設定。
struct DdgiSettings
{
    bool  enabled = false;          // ★既定 OFF
    // プローブ格子。屋内 1 部屋なら 8x4x8 = 256 個で十分。
    int   probeCountX = 8, probeCountY = 4, probeCountZ = 8;
    float spacing   = 2.0f;         // プローブ間隔(m)
    float originX = -8.0f, originY = 0.5f, originZ = -8.0f;   // 格子の最小コーナー
    float rayLength  = 30.0f;       // プローブレイの最大距離(m)
    float hysteresis = 0.97f;       // 履歴の保持率。大きいほど滑らかで応答が遅い
    float intensity  = 1.0f;
    float normalBias = 0.02f;       // 影レイ始点の法線オフセット(m)
    // 多重バウンスの強さ（段階3）。0 = 1 バウンスのみ＝段階2 までと同じ絵。
    // プローブレイのヒット点で【前フレームのプローブ】を引いて足す量。
    // ★1.0 を超えさせないこと。収束値は E/(1-ρ·b) の幾何級数なので、
    //   アルベド ρ とこの b の積が 1 に近づくと発散する（アルベド側も 0.9 で潰してある）。
    float bounceIntensity = 0.0f;
    // ---- GI S4（GI モード New だけが読む。Legacy は無視）----
    // true = カメラ追従のスクロール格子 + 2 カスケード。probeCountX/Y/Z = 1 カスケードの格子数、spacing = カスケード 0（近景）の間隔、
    //   originX/Y/Z は無視（窓はカメラに合わせて間隔単位でスナップして動く）。false = 従来の固定ボリューム（origin から spacing 刻み）。
    //   JSON のキーが無い = false（旧シーン互換）。新規シーンの既定は true（GiMigration）。
    bool  followCamera = false;
    float spacing1   = 2.0f;    // カスケード 1（遠景）の間隔(m)。followCamera のときだけ使う
    float budgetMs   = 1.0f;    // 1 フレームの DDGI の GPU 予算(ms)。実測から更新するプローブ数を決める（超えそうなら間引く）
    // カスケード数（1..4）。followCamera のときだけ使う（固定ボリュームは 1 段）。間隔: c0 = spacing / c1 = max(spacing1, spacing*1.25) /
    //   c2 以降は直前の段の 2 倍。JSON のキーが無い = 2（従来と同じ絵）。
    int   cascadeCount = 2;
};

// シーン単位の GI モード。Scene が保持し、保存 / 読込 / Undo を通る。
//   Legacy: 既存シーンの挙動。DDGI もフォワードも 1 ビットも変わらない（A5）。
//   New   : プローブ分類・再配置・空の可視率・ヒット面の多重バウンス（空の項の置き換え）と、
//           フォワードの環境光の DDGI 置換・鏡面遮蔽・SSGI のミス → DDGI。
enum class GiMode : u8
{
    Legacy = 0,
    New    = 1,
};

struct GiSettings
{
    GiMode mode = GiMode::Legacy;   // ★既定 Legacy（キーが無い = Legacy）
};

} // namespace dx12e
