#pragma once

// シーンの 3-way マージ（純関数。GPU・ファイル・git に依存しない）。docs/GIT_POWERUP_DESIGN.md 2-E。
//
// 入力は 3 つのシーン JSON（ルート。entities 配列を持つもの）: base（共通の祖先）/ ours（自分）/ theirs（相手）。
// 分割保存のセルファイルや .prefab も 1 枚の JSON としてそのまま渡せる。
//
// ■ 入力の準備
//   ・version >= 2 は scenefmt::InflateScene で省略された既定値を補ってから比べる（片側だけ既定値に戻した、
//     のような変更も本物の「値の変更」として扱える）。数値は NormalizeFloats で最短の float 表記にそろえる。
//   ・エンティティは "guid" で突き合わせる。guid の無いもの（旧形式 v1・.prefab）は「名前 + 同じ名前の中での
//     出現順」で突き合わせる（SceneDiff の EntityKeys と同じ規則）。旧形式の "parent"（配列番号）は
//     マージ中は親の識別子へ置き換え、結果で番号へ戻す。
//
// ■ 規則（SceneMerge の「どちらかの値」とは、同じ項目について base と違う値のこと）
//   ・エンティティ  : 片側だけの追加・削除・変更はそのまま取り込む。
//                     片側で削除・もう片側で変更 → 競合（type = "entity"）。結果は ours の状態（ours が削除なら削除のまま）。
//   ・コンポーネント: 両側にあればフィールド単位。片側が削除・もう片側が変更 → 競合（type = "component"）。結果は ours の状態。
//   ・フィールド    : 同じフィールドを両側で別の値にした時だけ競合（type = "field"）。結果は ours の値。
//                     エンティティ直下の値（"name" "parentGuid" など）は component が空・field がキー名。
//   ・並び順        : ours の並びを基準にする。theirs で追加されたエンティティは「theirs での直前のエンティティ」
//                     （結果にいる最も近いもの）の直後へ入れる。直前が無ければ先頭。theirs の並べ替えは取り込まない。
//   ・ルート設定    : entities 以外のキー。キー単位で同じ規則（両側がオブジェクトなら 1 段だけ子のキー単位）。
//                     競合は type = "setting"（component = キー、field = 子のキーまたは空）。
//                     "version" は ours（無ければ theirs / base）。"parts"（分割保存の目次）は file 名で和集合
//                     （ours の並び + theirs で増えた分 − theirs で消えた分。count は呼び出し側が数え直す）。
//                     "seq"（セルファイルの並び位置）は結果から捨てる（増減と合わなくなるため）。競合にはしない。
//                     入力のどれにも entities 配列が無い JSON には、entities も version も書き足さない。
//   ・整合性        : マージ後に (a) 親が消えた子 → 親のエンティティを結果へ戻し（子のローカル座標が飛ばない）、
//                     type = "entity"・key = 親の識別子で競合にする。(b) 親子の循環 → 循環の中で ours と違う親を持つ
//                     エンティティを ours の親へ戻し、type = "field"（field = "parentGuid"。旧形式は "parentKey"）で競合にする。
//   ・旧形式の安全側: guid の無いエンティティで、同名のものが片側で増減している（名前ごとの個数が 3 つで食い違い、
//                     どれかが 2 以上）ときは自動マージしない。その名前は ours のまま、key = "~名前"（"#" なし）の
//                     type = "entity" の競合にする（base / ours / theirs は同名エンティティの配列）。
//   ・旧形式の親    : 競合の値に出るエンティティの親は "parentKey"（親の識別子の文字列）。内部名は出さない。
//
// ■ 結果
//   merged は「補完済みの完全形」（v1 の保存と同じ形）。ファイルへ書くときは、v2 なら
//   scenefmt::ConvertToV2 → DumpSceneV2 を通す（SerializeMerged がそれをする）。
//   競合したものは ours の値で書かれている。競合の一覧は SceneConflict の配列。

#include <string>
#include <vector>

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e::scenemerge
{

using json = nlohmann::json;

// 競合 1 件。base / ours / theirs は、その項目の値（フィールドなら値、コンポーネントなら丸ごと、エンティティなら丸ごと）。
// hasBase / hasOurs / hasTheirs が false の側は「そこには無かった（追加前・削除済み）」を表し、値は null。
struct SceneConflict
{
    std::string type;          // "field" | "component" | "entity" | "setting"
    std::string key;           // エンティティの識別子（guid。旧形式は "~名前#出現順"）。setting は空
    std::string guid;          // guid（旧形式は空）
    std::string entityName;    // 表示用（ours の名前。無ければ theirs / base）
    std::string component;     // field/component/setting のとき。エンティティ直下の値は空
    std::string field;         // field のとき。component の競合・entity の競合は空
    json        base, ours, theirs;
    bool        hasBase = false, hasOurs = false, hasTheirs = false;
};

struct MergeResult
{
    json                       merged;        // 補完済みの完全形（ours の値で競合を解決済み）
    std::vector<SceneConflict> conflicts;
    bool   legacyMatching = false;            // guid の無いエンティティがあり、名前 + 出現順で突き合わせた
    size_t takenFromOurs = 0, takenFromTheirs = 0;   // 片側だけの変更として取り込んだエンティティの数（theirs 側 = 追加・変更・削除）
    size_t mergedBothSides = 0;               // 両側が同じエンティティを変えて、競合なく合成できた数
    bool Clean() const { return conflicts.empty(); }
};

// 3-way マージ。入力は書き換えない。
MergeResult Merge(const json& base, const json& ours, const json& theirs);

// 競合の 1 件を、merged（補完済みの完全形）へ選んだ側の値で書き換える。
// field / component / setting: takeTheirs = false は ours のままなので何もしない。
// entity: 選んだ側の状態へそろえる（その側にあれば入れ替え・無ければ消す。無い側を選ぶとエンティティが消える）。
//   旧形式の同名群（key = "~名前"）は群ごと入れ替える。旧形式の親の番号は入れ替え後に振り直す。
// 戻り値 false = 対象のエンティティが見つからない。
bool ApplyConflictChoice(json& merged, const SceneConflict& c, bool takeTheirs);

// merged を保存する形の文字列にする。asV2 = true は ConvertToV2 + DumpSceneV2、false は dump(2) + 改行（v1・.prefab）。
std::string SerializeMerged(json merged, bool asV2);

// 競合の一覧 ↔ JSON（配列）。値が無い側（has* = false）は base / ours / theirs のキーごと省く。
json ConflictsToJson(const std::vector<SceneConflict>& conflicts);
bool ConflictsFromJson(const json& arr, std::vector<SceneConflict>& out);

} // namespace dx12e::scenemerge
