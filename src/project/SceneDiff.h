#pragma once

// シーンの意味の差分（純関数。GPU・ファイル・git に依存しない）。docs/GIT_POWERUP_DESIGN.md 2-B。
//
// 2 つのシーン JSON（ルート。entities 配列を持つもの）を比べ、エンティティ単位で
//   追加 / 削除 / 名前の変更 / 親の変更 / コンポーネントの追加・削除 / フィールドの変更（旧値 → 新値）
// と、ルート設定（entities 以外のキー）の変更を返す。
//
// 入力の扱い:
//   ・version >= 2 のシーンは scenefmt::InflateScene で省略された既定値を補ってから比べる
//     （片方だけ既定値に戻した、のような差も正しく「値の変更」として出る）。v1 / v2 の混在も比べられる。
//   ・数値は scenefmt::NormalizeFloats で最短の float 表記にそろえてから比べる（float32 で等しければ等しい）。
//   ・分割保存のシーンは scenepart::ReadSceneFileMerged でつなげた後のルートを渡す。セルファイル 1 枚や
//     .prefab（guid が無い）もそのまま比べられる。
// 突き合わせ:
//   ・エンティティは "guid" で突き合わせる。
//   ・guid の無いエンティティ（旧形式 v1・.prefab）は「名前 + 同じ名前の中での出現順」で突き合わせる（縮退）。
//     この場合、名前の変更は「削除 + 追加」になる。DiffResult::legacyMatching が true になる。
//   ・親は parentGuid（無ければ parent の配列番号が指す先）で比べる。
// 比べない/特別扱いするキー:
//   ・エンティティの "guid" "parent" "_eid" は差分に出さない。"name" は renamed、"parentGuid"/"parent" は parentChanged。
//   ・ルートの "version" "parts" "seq" は差分に出さない（保存形式の都合で変わるだけのキー）。

#include <string>
#include <vector>

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e::scenediff
{

using json = nlohmann::json;

// 1 つのフィールドの変更。component が空のときはエンティティ直下の値（"name" 以外の非オブジェクトのキー）。
struct FieldChange
{
    std::string component;     // "transform" / "meshRenderer" など
    std::string field;         // "position" / "modelPath" など（コンポーネントが丸ごと値のときは空）
    json        before;        // hasBefore が false のとき null
    json        after;
    bool        hasBefore = false;   // false = 旧版にこのフィールドは無かった（追加）
    bool        hasAfter = false;    // false = 新版からこのフィールドが消えた（削除）
};

enum class EntityChangeKind { Added, Removed, Modified };

struct EntityChange
{
    EntityChangeKind kind = EntityChangeKind::Modified;
    std::string      guid;          // 無いときは空
    std::string      name;          // 新版の名前（Removed は旧版の名前）
    std::string      oldName;       // 旧版の名前（Added は空）
    bool             renamed = false;

    bool             parentChanged = false;
    std::string      oldParent;     // 親の識別子（guid。無いときは "名前#出現順"）。ルートは空
    std::string      newParent;

    std::vector<std::string> addedComponents;     // 新版にだけあるコンポーネントのキー
    std::vector<std::string> removedComponents;   // 旧版にだけあるキー
    std::vector<FieldChange> fields;              // 両方にあるコンポーネントの中のフィールドの変更

    int              newIndex = -1; // 新版の entities の添字（Removed は -1）
    int              oldIndex = -1; // 旧版の entities の添字（Added は -1）
};

// ルート設定（entities 以外のキー）の変更。オブジェクトは 1 段だけ子のキーまで分けて返す。
struct SettingChange
{
    std::string key;           // "postProcess"
    std::string field;         // "bloom"（キー全体が値なら空）
    json        before;
    json        after;
    bool        hasBefore = false;
    bool        hasAfter = false;
};

struct DiffResult
{
    std::vector<EntityChange>  entities;   // 新版の並び順の Added / Modified の後に、旧版の並び順の Removed
    std::vector<SettingChange> settings;
    bool   orderChanged = false;           // 両方にあるエンティティの相対的な並びが変わった（内容の変更ではない）
    bool   legacyMatching = false;         // guid の無いエンティティがあり、名前 + 出現順で突き合わせた
    size_t added = 0, removed = 0, modified = 0;   // エンティティの件数
    size_t fieldChanges = 0;               // fields の合計

    bool Empty() const { return entities.empty() && settings.empty() && !orderChanged; }
};

// 比べる。before / after は書き換えない（中で複製して補完・正規化する）。
DiffResult Diff(const json& before, const json& after);

// 結果を JSON にする（MCP の git_diff 用。値は旧 → 新をそのまま入れる）。
json ToJson(const DiffResult& r);

// 値を 1 行の短い文字列にする（窓の表示・テスト用）。長いものは maxLen 文字で "…" に切る。
std::string DescribeValue(const json& v, size_t maxLen = 60);

// エンティティの識別子（guid、無ければ "名前#出現順"）を entities 配列の全員ぶん作る。
// SceneDiff / SceneMerge が同じ規則で突き合わせるための共通部品。
std::vector<std::string> EntityKeys(const json& entities, bool* anyLegacy = nullptr);

} // namespace dx12e::scenediff
