#pragma once
// ===== UI v2 / ImGui 描画の守り（GPU に渡す前に「0 や範囲外のアドレス・ハンドル」を弾く。純ロジック。D3D12 を知らない）=====
//
// v3.8.0 で RTX 5060 の実機が「GPU ページフォールト（va = 0x0）→ DEVICE_HUNG」で落ちた。DRED の最後の操作は UI の描画（ImGui のコマンドの途中）。
// GPU が null のアドレスを読むと、その場でデバイスが消えて復帰できない。CPU 側で 0 や範囲外を弾けば、図形やアイコンが 1 つ欠けるだけで済む。
//   ・BatchInRange        : 形の層のバッチが、このフレームにアップロードした図形の範囲に収まっているか
//   ・DescriptorInRange   : ImGui のテクスチャ ID（= SRV ヒープの GPU ハンドルそのもの）が、ヒープの中の刻みの合った位置か
//   ・SanitizeTextureIds  : ImDrawData の全コマンドを見て、範囲外・0 の ID のコマンドを「描かない」（ElemCount = 0）にする
// 守りが発動したら呼び出し側が Logger に 1 回だけ警告する（GuardStats の fixed / firstBad）。

#include <cstdint>

struct ImDrawData;

namespace dx12e::ui::v2::guard
{

// [first, first + count) が 0..uploaded に収まる（count 0 は不可）。uint32 の桁あふれも弾く。
bool BatchInRange(uint32_t first, uint32_t count, uint32_t uploaded);

// ptr が [base, base + stride * capacity) の中で、stride の倍数だけ離れた位置にある。base / stride / capacity が 0 のものは無効扱い。
bool DescriptorInRange(uint64_t ptr, uint64_t base, uint32_t stride, uint32_t capacity);

struct SanitizeResult
{
    uint32_t checked = 0;   // 調べた（コールバックでない）コマンドの数
    uint32_t fixed = 0;     // 弾いた数
    uint64_t firstBad = 0;  // 最初に弾いた ID（0 を含む）。fixed == 0 のときは 0
};

// ImDrawData の各コマンドの ID を調べる。
//   ・ImGui 自身が管理するテクスチャ（ImTextureData。フォント等。バックエンドが同じヒープから作る）は調べない。
//   ・生の ID（TexRef._TexID。エンジンが GetGpuHandle(i).ptr を渡すもの）が範囲外・0 なら、ID を base（ヒープ内の有効な位置）に
//     差し替え、ElemCount を 0 にする＝画素シェーダが走らないので、その位置のディスクリプタが空でも読まれない。
// base / stride / capacity は SRV ヒープの GPU 先頭・1 個の大きさ・個数。
SanitizeResult SanitizeTextureIds(ImDrawData* dd, uint64_t base, uint32_t stride, uint32_t capacity);

} // namespace dx12e::ui::v2::guard
