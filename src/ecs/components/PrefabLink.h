#pragma once

// 旧 ecs/Components.h の 1235-1244 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// プレハブインスタンスと元 .prefab の紐付け（インスタンスの**ルートだけ**が持つ）。
// これがあると Inspector に「適用 / 元に戻す / 変更点」が出て、Unity のプレハブと同じ
// 往復編集ができる。持っていないエンティティは今まで通りの「展開しっぱなしのコピー」。
//
// 子エンティティには付けない。理由: サブツリー全体でひとつのインスタンスなので、
// 子ごとにリンクがあると「どこが起点か」が曖昧になり、入れ子プレハブと区別できなくなる。
struct PrefabLink
{
    std::string sourcePath;   // assets 相対（例 "prefabs/ui/hp_bar.prefab"）
};

} // namespace dx12e
