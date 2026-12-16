#pragma once

// Undo コマンドが「自分はどの部品のどの項目を、どう変えたか」を Play 中の変更を残す機能（E1）へ教える口。
// 編集コマンドが mixin として継承する（IUndoCommand 自体は変えない）。観測側は dynamic_cast で見つける。
//   OnMeta  … 部品の前後の値（meta 登録済みの型。項目ごとの差は観測側が取る）
//   OnField … 疑似部品（MeshRenderer の上書き値 / Lua プロパティ）の 1 項目。値は JSON の文字列

#include <string>

#include <entt/entt.hpp>

#include "core/Types.h"

namespace dx12e
{

class IPlayEditSink
{
public:
    virtual ~IPlayEditSink() = default;
    virtual void OnMeta(u64 guid, const entt::meta_any& before, const entt::meta_any& after) = 0;
    virtual void OnField(u64 guid, const char* comp, const std::string& field,
                         const std::string& beforeJson, const std::string& afterJson) = 0;
};

class IPlayEditSource
{
public:
    virtual ~IPlayEditSource() = default;
    virtual void DescribePlayEdit(IPlayEditSink& sink) const = 0;
};

} // namespace dx12e
