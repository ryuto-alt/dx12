#pragma once

// 旧 ecs/Components.h の 57-62 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

// タグ集合。固定命名(filter="Player" 等)を一般化する汎用ラベル。
// 群(RTS)管理・対象指定・クエリに使う。scene.QueryByTag("enemy") で列挙。データのみ。
struct Tag
{
    std::vector<std::string> tags;
};

} // namespace dx12e
