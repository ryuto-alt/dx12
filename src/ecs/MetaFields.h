#pragma once

// 部品の項目を「名前」で読み書きする道具（entt::meta の上。Play 中の変更を残す E1 が使う）。
//   部品名 = ComponentMeta.cpp の型名（"PointLight" など）。疑似部品 "MeshRenderer"（metallic / roughness / opacity /
//   emissiveIntensity の上書き値）と "LuaScript"（公開プロパティ。項目名 = プロパティ名）も同じ口で扱う。
//   値は nlohmann::json（数値 / 真偽 / 文字列 / 配列）。表せない型の項目は Fields に出さない。

#include <string>
#include <vector>

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

namespace dx12e::metafield
{

// meta の型 id（entt::resolve<T>().id()）から部品名へ。対応しない型は nullptr。
const char* NameFromMetaId(entt::id_type id);

// 読み書きできる部品名の全部（疑似部品 "MeshRenderer" / "LuaScript" を含む）。MCP の dryRun 差分（core/mcp/McpSceneDiff.h）が使う。
std::vector<std::string> ComponentNames();

bool Has(entt::registry& reg, entt::entity e, const std::string& comp);
std::vector<std::string> Fields(entt::registry& reg, entt::entity e, const std::string& comp);
bool Read(entt::registry& reg, entt::entity e, const std::string& comp, const std::string& field, nlohmann::json& out);
bool Write(entt::registry& reg, entt::entity e, const std::string& comp, const std::string& field, const nlohmann::json& v);

// 同じ型の 2 つの値（Undo コマンドの before / after）を比べ、違う項目を返す。
struct FieldDiff { std::string comp; std::string field; nlohmann::json before; nlohmann::json after; };
std::vector<FieldDiff> DiffMeta(const entt::meta_any& before, const entt::meta_any& after);

// Inspector の行ラベル（"Intensity" / "強さ Intensity" など）から項目名を当てる。一意に決まらなければ空。
std::string MatchFieldByLabel(const std::string& comp, const std::string& label);

// 型 T の部品名（meta 未登録なら nullptr）。
template <class T>
const char* NameOf() { return NameFromMetaId(entt::resolve<T>().id()); }

} // namespace dx12e::metafield
