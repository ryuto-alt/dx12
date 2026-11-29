#pragma once
// UI 効果音（エディタ専用バス）の公開口。宣言だけ（W2-BD-B0 の IF）。本体は BD-B6（EditorSfx.cpp / EditorSfxLogic.h）。
// ウィジェット側（W3 の RM-B5 の結線）は ui::sfx::Play(Cue) の 1 関数だけを呼ぶ。群・モード・重なり・音量はすべて本体側で決める。
#include "core/Types.h"
#include "editor/EditorSfxCues.gen.h"

namespace dx12e::ui::sfx
{
// 27 種。列挙子は EditorSfxCues.gen.h の UNO_EDITOR_SFX_CUE_LIST から作る（NB-B1 の生成物で置き換わっても形は同じ）。
enum class Cue : u8
{
#define UNO_SFX_CUE_ENUM(name, id) name,
    UNO_EDITOR_SFX_CUE_LIST(UNO_SFX_CUE_ENUM)
#undef UNO_SFX_CUE_ENUM
    Count
};

// 切 / 控えめ（既定。A 群だけ -6dB）/ 標準（A+B）/ 詳細（A+B+C）。
enum class Mode : u8 { Off, Subtle, Standard, Detailed };

// 1 件を鳴らす要求。モード・重なり・同時発音の判定を通らなければ何もしない。--background / --headless では判定の記録だけ。
void Play(Cue);
}
