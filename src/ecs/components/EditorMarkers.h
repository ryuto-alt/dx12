#pragma once

// 旧 ecs/Components.h の 64-82 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// ---- エディタ専用フラグ（フェーズ 1b。中身の無いタグ型。ヘルパは ecs/EditorFlags.h）----
// ★キーが無い＝従来どおり。シーン JSON には立っている時だけ書く（後方互換）。
// 子孫へは「祖先のどれかが立っていれば有効」で伝播する（ヘルパが親を辿る）。
struct EditorHidden {};     // エディタのビューポートでだけ非表示。Play / ビルドしたゲームでは無視（ゲームに影響しない）
struct EditorLocked {};     // ビューポートで選択 / ギズモ不可（ヒエラルキーからは選べる）
struct PartitionRoot {};    // 分割保存でもシーンのルートファイル（foo.json）側に置く印（JSON は "partition":"root"。docs/SCENE_FORMAT_DESIGN.md §4.3）
// 整理用のフォルダ（ヒエラルキーでフォルダとして表示。実体は空の親と同じで Play にも影響しない）。
// ★フォルダの Transform は常に単位（原点・無回転・スケール 1）。だから「フォルダ直下の子のローカル値 = ワールド値」で、
//   フォルダを挟んでも見た目も物理もスクリプトの getParent() も変わらない（getParent / children() / UI の子リストはフォルダを透過する）。
//   JSON は "folder": {"color":N, "note":"..."}（旧 "editorFolder": true も読める）。
//   color: -1 = なし / 0..7 = パレット番号 / 0x1000000 | 0xRRGGBB = 任意色。
struct EditorFolder
{
    int         color = -1;
    std::string note;
};
inline constexpr int kFolderColorCustomFlag = 0x1000000;
inline constexpr int kFolderPaletteSize     = 8;
struct EntityDisabled {};   // エンティティ無効（インスペクタの「有効」チェック）。描画などから外れる。Play にも効く

} // namespace dx12e
