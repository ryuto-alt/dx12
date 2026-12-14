#pragma once

// 旧 ecs/Components.h の 33-36 行を逐語で移したもの(docs/REFACTOR_MAP.md)。
#include "ecs/components/ComponentCommon.h"

namespace dx12e
{

struct NameTag
{
    std::string name;
};

} // namespace dx12e
