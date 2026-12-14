#pragma once

// 旧 ecs/Components.h の 842-879 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// UI矩形: レイアウトノード(UnityのRectTransform相当)。全UI要素に必須。
// 解決式（親矩形からの実ピクセル矩形の求め方）:
//   rectMin = parentMin + parentSize*anchorMin + offsetMin
//   rectMax = parentMin + parentSize*anchorMax + offsetMax
// Unity 同様、常に offsetMin/offsetMax(px) で保持する
// (アンカー一致時は offsetMin=pos-size*pivot, offsetMax=pos+size*(1-pivot) に相当)。
struct UIRect
{
    DirectX::XMFLOAT2 anchorMin{0.5f, 0.5f};  // 親矩形内の正規化アンカー
    DirectX::XMFLOAT2 anchorMax{0.5f, 0.5f};
    DirectX::XMFLOAT2 pivot{0.5f, 0.5f};
    DirectX::XMFLOAT2 offsetMin{-50.0f, -50.0f};
    DirectX::XMFLOAT2 offsetMax{50.0f, 50.0f};
    bool visible = true;   // false なら自分と子孫を描画しない
    // 兄弟間の並び順(小さいほど先に描く = 奥)。UIエディタの階層ツリーの D&D 並べ替えが
    // 書き換える。同値は registry 走査順を維持(stable)。UIRect を持たない中間ノードは 0 扱い。
    int order = 0;
    // 視覚回転(度、時計回り正)。レイアウト解決後に pivot 点回りへ掛かり、子孫にも階層合成で
    // 効く（斜め配置パネル・傾けた強調テキスト用）。レイアウト自体は軸平行のまま。
    float rotation = 0.0f;
    // 横スキュー(度)。平行四辺形のバナー/ボタン用。UIScrollView ノード自身では rotation と
    // ともに無視される（軸平行クリップと両立しないため）。
    float skewX = 0.0f;
    // 子ツリーを自分の解決済み矩形でクリップ(マスク)する。ワイプ公開・マーキー・
    // ゲージ内スクロール等の「はみ出しを隠す」表現用。UIScrollView と同じ軸平行 GPU
    // シザーなので、このノード自身の rotation/skewX は無視される(ScrollView と同じ制限)。
    bool clipChildren = false;

    // 視覚スケール(pivot 点回り)。rotation/skewX と同じくレイアウト矩形は変えず、自分と子孫の
    // 見た目だけを拡縮する。Unity RectTransform の localScale 相当。
    // UIAnimator/UiTween の実行時スケール(_curScale*)とは**掛け算**で合流するので、
    // 「静的に 0.8 倍で置いた要素」にポップ演出を足しても互いを壊さない。
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    // 視覚アルファ。自分と子孫にまとめて掛かる(グループ透過)。UIImage/UIText の color.w とは
    // 別枠 = 「パネルごとフェード」と「この文字だけ薄く」を独立に指定できる。
    float alpha = 1.0f;
};

} // namespace dx12e
