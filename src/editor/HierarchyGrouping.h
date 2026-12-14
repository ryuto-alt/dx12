#pragma once

// ===== ヒエラルキーの「見た目だけの」グルーピング（純ロジック。ImGui にも GPU にも依存しない）=====
// データは一切変えない。表示行（Row）に「仮想ノード」を差し込むだけ。
//   1. 連番名の自動グループ  … 同じ親の兄弟のうち、名前が「共通の語幹 + 末尾の数字」の物が 4 つ以上あれば 1 つの仮想ノード
//      「R_Wall ×128」にまとめる（折りたたみ。クリックで全員選択）。フォルダは対象外（整理用なので）。
//   2. 表示モード 種類別      … 実体の親子を無視し、主コンポーネントで「カメラ / ライト / UI / モデル / …」に仕分ける（各分類の中でも 1 を適用）。
// 行の組み立て（BuildRowsEx）は構造が変わらない間は使い回す（呼び出し側がキャッシュする）。

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <entt/entt.hpp>

#include "editor/HierarchyLogic.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/NameTag.h"

namespace dx12e::hier
{

// ===================== 語幹（stem）=====================
struct StemResult
{
    std::string stem;          // 語幹（末尾の数字と区切りを落としたもの）。空 = グループ対象外
    bool        numbered = false;   // 末尾に数字があったか
};

namespace detail
{
inline bool IsSepByte(unsigned char c) { return c == ' ' || c == '_' || c == '-' || c == '.'; }

// 末尾の数字 1 文字（ASCII か全角数字）の長さを返す。数字でなければ 0。
inline size_t TrailingDigitLen(std::string_view s)
{
    if (s.empty()) return 0;
    const unsigned char c = static_cast<unsigned char>(s.back());
    if (c >= '0' && c <= '9') return 1;
    if (s.size() >= 3 && static_cast<unsigned char>(s[s.size() - 3]) == 0xEF && static_cast<unsigned char>(s[s.size() - 2]) == 0xBC
        && c >= 0x90 && c <= 0x99)
        return 3;   // 全角数字 U+FF10..FF19
    return 0;
}

// 末尾の区切り（空白 _ - . と全角空白 U+3000）を落とす
inline void TrimTrailingSeps(std::string& s)
{
    for (;;)
    {
        if (!s.empty() && IsSepByte(static_cast<unsigned char>(s.back()))) { s.pop_back(); continue; }
        if (s.size() >= 3 && static_cast<unsigned char>(s[s.size() - 3]) == 0xE3 && static_cast<unsigned char>(s[s.size() - 2]) == 0x80
            && static_cast<unsigned char>(s.back()) == 0x80) { s.resize(s.size() - 3); continue; }
        break;
    }
}
} // namespace detail

// 名前 → 語幹。
//   "R_Wall_12" / "R_Wall12" / "R_Wall 12" / "R_Wall-12" / "R_Wall (12)" / "壁_03" → 語幹 "R_Wall" / "壁"、numbered=true。
//   "Wall"（数字なし）→ 語幹 "Wall"、numbered=false（同じ語幹の連番と一緒になら群に入れる）。
//   数字だけの名前 "123" / 空 → 語幹 空（対象外）。
inline StemResult StemOf(const std::string& name)
{
    StemResult r;
    std::string s = name;
    detail::TrimTrailingSeps(s);
    if (s.empty()) return r;

    // "Name (12)" 形式（複製の連番）
    if (s.back() == ')')
    {
        const size_t open = s.rfind('(');
        if (open != std::string::npos && open + 2 <= s.size() - 0 && s.size() - open >= 3)
        {
            bool allDigits = true;
            for (size_t i = open + 1; i + 1 < s.size(); ++i)
                if (s[i] < '0' || s[i] > '9') { allDigits = false; break; }
            if (allDigits)
            {
                std::string st = s.substr(0, open);
                detail::TrimTrailingSeps(st);
                if (!st.empty()) { r.stem = std::move(st); r.numbered = true; }
                return r;
            }
        }
    }

    size_t digits = 0;
    for (;;)
    {
        const size_t d = detail::TrailingDigitLen(std::string_view(s).substr(0, s.size() - digits));
        if (d == 0) break;
        digits += d;
    }
    if (digits == 0) { r.stem = s; r.numbered = false; return r; }
    std::string st = s.substr(0, s.size() - digits);
    detail::TrimTrailingSeps(st);
    if (st.empty()) return r;   // 数字だけ
    r.stem = std::move(st);
    r.numbered = true;
    return r;
}

// ===================== 仮想ノード / 表示モード =====================
enum class ViewMode : unsigned char { Tree = 0, ByKind = 1 };

enum RowKind : unsigned char
{
    kRowEntity    = 0,   // 実体の行（Row::e）
    kRowStemGroup = 1,   // 連番名の自動グループ（Row::gid → VGroup）
    kRowCategory  = 2,   // 種類別の分類（Row::gid → VGroup）
};

enum Category : int { kCatCamera, kCatLight, kCatUi, kCatModel, kCatPhysics, kCatParticle, kCatAudio, kCatScript, kCatFolder, kCatOther, kCatCount };

inline const char* CategoryLabel(int c)
{
    static const char* const kLabels[kCatCount] = {"カメラ", "ライト", "UI", "モデル", "コライダー・物理", "パーティクル", "音", "スクリプト", "フォルダ", "その他"};
    return (c >= 0 && c < kCatCount) ? kLabels[c] : "";
}

// 主コンポーネントによる分類（先に当たった物が主。メッシュ + コライダー + スクリプトを持つ物は「モデル」）。
inline int ClassifyPrimary(const entt::registry& reg, entt::entity e)
{
    const unsigned m = ClassifyTypes(reg, e);
    if (m & kTCamera)  return kCatCamera;
    if (m & kTLight)   return kCatLight;
    if (m & kTUi)      return kCatUi;
    if (m & kTMesh)    return kCatModel;
    if (m & kTPhysics) return kCatPhysics;
    if (m & kTEffect)  return kCatParticle;
    if (m & kTAudio)   return kCatAudio;
    if (m & kTScript)  return kCatScript;
    if (m & kTFolder)  return kCatFolder;
    return kCatOther;
}

struct VGroup
{
    RowKind                   kind = kRowStemGroup;
    std::string               stem;       // 語幹（Category のときは空）
    int                       category = -1;
    uint64_t                  key = 0;    // 開閉の状態を持つための安定した鍵（親の guid + 語幹 / 分類）
    std::vector<entt::entity> members;    // 選択の対象（グループに入っている全員）
};

struct GroupModel
{
    std::vector<VGroup>                          groups;
    std::unordered_map<entt::entity, uint32_t>   memberGroup;   // 連番グループに入っている実体 → groups の番号（選択行を露出する用）
    std::unordered_map<entt::entity, uint32_t>   categoryOf;    // 種類別: 実体 → 分類グループの番号
    void Clear() { groups.clear(); memberGroup.clear(); categoryOf.clear(); }
};

struct GroupOptions
{
    bool     autoGroup = true;
    ViewMode mode = ViewMode::Tree;
    size_t   minGroup = 4;
};

inline uint64_t HashStr(std::string_view s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}
inline uint64_t HashMix(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 1099511628211ull;
}

// 兄弟 [p, p+n) を「実体 / 連番グループ」の並びにする（out の要素は {entity, gid or ~0}）。
// parentKey: グループの鍵に混ぜる親の識別（guid など。ルート / 分類は 0 や分類番号）。
struct SiblingItem { entt::entity e; uint32_t gid; };   // gid == ~0u なら実体
inline constexpr uint32_t kNoGroup = 0xFFFFFFFFu;

inline void GroupSiblings(const entt::registry& reg, const entt::entity* p, size_t n, uint64_t parentKey,
                          const GroupOptions& opt, GroupModel& model, std::vector<SiblingItem>& out)
{
    out.clear();
    if (!opt.autoGroup || n < opt.minGroup)
    {
        for (size_t i = 0; i < n; ++i) out.push_back({p[i], kNoGroup});
        return;
    }
    struct Info { std::string stem; bool numbered = false; };
    std::vector<Info> info(n);
    struct Tally { size_t numbered = 0, bare = 0; };
    std::unordered_map<std::string, Tally> tally;
    tally.reserve(n);
    for (size_t i = 0; i < n; ++i)
    {
        const entt::entity e = p[i];
        const NameTag* nt = reg.try_get<NameTag>(e);
        if (!nt || eflags::Self<EditorFolder>(reg, e)) continue;   // フォルダは対象外
        StemResult sr = StemOf(nt->name);
        if (sr.stem.empty()) continue;
        Tally& t = tally[sr.stem];
        (sr.numbered ? t.numbered : t.bare)++;
        info[i].stem = std::move(sr.stem);
        info[i].numbered = sr.numbered;
    }
    // 成立する語幹: 連番が 1 つ以上 + 合計が minGroup 以上
    std::unordered_map<std::string, uint32_t> made;   // 語幹 → groups の番号
    for (size_t i = 0; i < n; ++i)
    {
        const std::string& st = info[i].stem;
        if (st.empty()) { out.push_back({p[i], kNoGroup}); continue; }
        const Tally& t = tally[st];
        if (t.numbered == 0 || t.numbered + t.bare < opt.minGroup) { out.push_back({p[i], kNoGroup}); continue; }
        auto it = made.find(st);
        if (it == made.end())
        {
            VGroup g;
            g.kind = kRowStemGroup;
            g.stem = st;
            g.key = HashMix(HashStr(st), parentKey ^ 0x5717ull);
            g.members.reserve(t.numbered + t.bare);
            const uint32_t gid = static_cast<uint32_t>(model.groups.size());
            model.groups.push_back(std::move(g));
            it = made.emplace(st, gid).first;
            out.push_back({entt::null, gid});   // グループ本体はここに 1 回だけ置く
        }
        model.groups[it->second].members.push_back(p[i]);
        model.memberGroup[p[i]] = it->second;
    }
}

// 行の構築。entity 行の depth は階層の深さ + グループの 1 段。
//   openNodes  … 開いている実体（Tree モードの子の展開）
//   openGroups … 開いている仮想ノード（VGroup::key）
//   openAll    … 全部開く（検索中の「すべて展開」用）
inline void BuildRowsEx(const entt::registry& reg, const Index& idx, const std::unordered_set<entt::entity>& openNodes,
                        std::unordered_set<uint64_t>& openGroups, bool openAllGroups, const GroupOptions& opt,
                        std::vector<Row>& rows, GroupModel& model)
{
    rows.clear();
    model.Clear();
    auto guidOf = [&](entt::entity e) -> uint64_t {
        if (e == entt::null) return 0;
        const auto* g = reg.try_get<EntityGuid>(e);
        return (g && g->value != 0) ? g->value : static_cast<uint64_t>(entt::to_integral(e)) | 0x8000000000000000ull;
    };

    struct Item { entt::entity e; uint32_t gid; int depth; RowKind kind; };
    std::vector<Item> stack;
    stack.reserve(64);
    std::vector<SiblingItem> sib;

    // 兄弟リストを depth でスタックへ積む（逆順）
    auto pushSiblings = [&](const entt::entity* p, size_t n, uint64_t parentKey, int depth) {
        GroupSiblings(reg, p, n, parentKey, opt, model, sib);
        for (size_t i = sib.size(); i-- > 0;)
        {
            if (sib[i].gid == kNoGroup) stack.push_back({sib[i].e, kNoGroup, depth, kRowEntity});
            else                        stack.push_back({entt::null, sib[i].gid, depth, kRowStemGroup});
        }
    };

    if (opt.mode == ViewMode::ByKind)
    {
        // 全実体を DFS 順に集めて分類する
        std::vector<std::vector<entt::entity>> byCat(kCatCount);
        {
            std::vector<entt::entity> st;
            for (auto it = idx.roots.rbegin(); it != idx.roots.rend(); ++it) st.push_back(*it);
            while (!st.empty())
            {
                const entt::entity e = st.back(); st.pop_back();
                if (reg.valid(e)) byCat[static_cast<size_t>(ClassifyPrimary(reg, e))].push_back(e);
                const auto [cp, cn] = idx.Children(e);
                for (size_t i = cn; i-- > 0;) st.push_back(cp[i]);
            }
        }
        for (int c = 0; c < kCatCount; ++c)
        {
            if (byCat[static_cast<size_t>(c)].empty()) continue;
            VGroup g;
            g.kind = kRowCategory;
            g.category = c;
            g.key = HashMix(0xCA7E60ull, static_cast<uint64_t>(c));
            g.members = byCat[static_cast<size_t>(c)];
            const uint32_t gid = static_cast<uint32_t>(model.groups.size());
            for (entt::entity m : g.members) model.categoryOf[m] = gid;
            const uint64_t key = g.key;
            model.groups.push_back(std::move(g));
            rows.push_back({entt::null, 0, kRowCategory, gid});
            if (openAllGroups) openGroups.insert(key);
            if (!openGroups.count(key)) continue;
            // 分類の中は連番グルーピングを適用（実体は葉として並べる）
            GroupSiblings(reg, byCat[static_cast<size_t>(c)].data(), byCat[static_cast<size_t>(c)].size(), key, opt, model, sib);
            const std::vector<SiblingItem> local = sib;
            for (const SiblingItem& s : local)
            {
                if (s.gid == kNoGroup) { rows.push_back({s.e, 1, kRowEntity, 0}); continue; }
                rows.push_back({entt::null, 1, kRowStemGroup, s.gid});
                if (openAllGroups) openGroups.insert(model.groups[s.gid].key);
                if (!openGroups.count(model.groups[s.gid].key)) continue;
                for (entt::entity m : model.groups[s.gid].members) rows.push_back({m, 2, kRowEntity, 0});
            }
        }
        return;
    }

    pushSiblings(idx.roots.data(), idx.roots.size(), 0, 0);
    while (!stack.empty())
    {
        const Item it = stack.back();
        stack.pop_back();
        if (it.kind == kRowStemGroup)
        {
            rows.push_back({entt::null, it.depth, kRowStemGroup, it.gid});
            const VGroup& g = model.groups[it.gid];
            if (openAllGroups) openGroups.insert(g.key);
            if (!openGroups.count(g.key)) continue;
            for (size_t i = g.members.size(); i-- > 0;) stack.push_back({g.members[i], kNoGroup, it.depth + 1, kRowEntity});
            continue;
        }
        rows.push_back({it.e, it.depth, kRowEntity, 0});
        if (openNodes.empty() || !openNodes.count(it.e)) continue;
        const auto [cp, cn] = idx.Children(it.e);
        if (cn == 0) continue;
        pushSiblings(cp, cn, guidOf(it.e), it.depth + 1);
    }
}

// フォルダの中身の数（フォルダでない子孫の数。入れ子のフォルダは数えず、その中身を数える）。
inline size_t CountLeafDescendants(const entt::registry& reg, const Index& idx, entt::entity folder)
{
    size_t n = 0;
    std::vector<entt::entity> st{folder};
    while (!st.empty())
    {
        const entt::entity c = st.back(); st.pop_back();
        const auto [p, k] = idx.Children(c);
        for (size_t i = 0; i < k; ++i)
        {
            if (eflags::Self<EditorFolder>(reg, p[i])) st.push_back(p[i]);
            else { ++n; st.push_back(p[i]); }
        }
    }
    return n;
}

} // namespace dx12e::hier
