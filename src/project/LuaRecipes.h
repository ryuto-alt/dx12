#pragma once
// Lua のレシピ集（docs/LUA_COOKBOOK.md。docs/LUA_POWERUP_PLAN.md E-16）。
// properties つきのコンポーネント（回転・追従・体力・ドア・範囲トリガー）と、それぞれの --lua-test 用テストの組。
// 新規プロジェクトの作成（Project.cpp CreateDefaultStructure）が、どのテンプレートにも assets/components/ と tests/ へ書き出す。
#include "project/ProjectTemplates.h"

namespace dx12e::templates
{
// relPath はプロジェクトルートからの相対（"assets/components/Door.lua" / "tests/Door.test.lua"）。
const std::vector<TemplateFile>& GetLuaRecipeFiles();
} // namespace dx12e::templates
