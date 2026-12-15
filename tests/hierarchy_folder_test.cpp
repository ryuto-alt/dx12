// ヒエラルキーのフォルダ / 連番名の自動グループ / 種類別ビュー の単体テスト（GPU も窓も不要）。
//   ・StemOf: 連番名の語幹（Wall / Wall_01 / Wall01 / Wall 2 / 日本語 / 混在 / コピー接尾辞 / 数字だけ）
//   ・GroupSiblings / BuildRowsEx: 4 個以上でだけグループ / フォルダは対象外 / 種類別の仕分け / 開閉
//   ・ClassifyPrimary: 主コンポーネントによる分類
//   ・CreateFolder / UngroupFolders: 入れ子 + 回転 + スケールの親の下でもワールド位置を保つ / 1 回の Undo・Redo
//   ・保存: JSON 往復 / バイナリスナップショット往復 / 単位でないフォルダ Transform は読み込み時に子へ焼き込む
//   ・EffectiveParent（Lua / UI がフォルダを透過する窓口）
#include "editor/HierarchyLogic.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/EntityRefs.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include "editor/HierarchyGrouping.h"
#include "editor/HierarchyActions.h"
#include "editor/HierarchyCommands.h"
#include "editor/EditorContext.h"
#include "editor/FolderStyle.h"
#include "editor/UndoSystem.h"
#include "ecs/EditorFlags.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "scene/FolderOps.h"
#include "renderer/Mesh.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace dx12e;
using namespace dx12e::hier;

namespace
{
int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                 \
    } while (0)

entt::entity Make(entt::registry& reg, const std::string& name, entt::entity parent = entt::null)
{
    const entt::entity e = reg.create();
    reg.emplace<NameTag>(e, NameTag{name});
    static uint64_t s_guid = 0x1000;
    reg.emplace<EntityGuid>(e, EntityGuid{++s_guid});   // Undo は guid で相手を引く（実エディタのエンティティは必ず持つ）
    Transform t;
    t.parent = parent;
    reg.emplace<Transform>(e, t);
    return e;
}

DirectX::XMFLOAT3 WorldPos(const entt::registry& reg, entt::entity e)
{
    DirectX::XMFLOAT3 p;
    DirectX::XMStoreFloat3(&p, ComputeWorldMatrix(reg, e).r[3]);
    return p;
}
bool Near(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b, float eps = 1e-3f)
{
    return std::fabs(a.x - b.x) < eps && std::fabs(a.y - b.y) < eps && std::fabs(a.z - b.z) < eps;
}
// ワールド行列の全要素が近いか（回転・スケールも含めて保たれているか）
bool SameWorld(const entt::registry& reg, entt::entity e, const DirectX::XMFLOAT4X4& ref, float eps = 1e-3f)
{
    DirectX::XMFLOAT4X4 m;
    DirectX::XMStoreFloat4x4(&m, ComputeWorldMatrix(reg, e));
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            if (std::fabs(m.m[i][j] - ref.m[i][j]) > eps) return false;
    return true;
}
DirectX::XMFLOAT4X4 WorldMat(const entt::registry& reg, entt::entity e)
{
    DirectX::XMFLOAT4X4 m;
    DirectX::XMStoreFloat4x4(&m, ComputeWorldMatrix(reg, e));
    return m;
}

// ---------------------------------------------------------------- StemOf
void TestStem()
{
    auto S = [](const char* n) { return StemOf(n); };
    CHECK(S("Wall").stem == "Wall" && !S("Wall").numbered || S("Wall").stem.empty());   // 数字の無い名前は numbered=false
    CHECK(!S("Wall").numbered);
    CHECK(S("Wall_1").numbered && S("Wall_1").stem == "Wall");
    CHECK(S("Wall_01").numbered && S("Wall_01").stem == "Wall");
    CHECK(S("Wall01").numbered && S("Wall01").stem == "Wall");
    CHECK(S("Wall 2").numbered && S("Wall 2").stem == "Wall");
    CHECK(S("Wall-128").numbered && S("Wall-128").stem == "Wall");
    CHECK(S("R_Wall_128").stem == "R_Wall");
    CHECK(S("R_Col_216").stem == "R_Col");
    CHECK(S("Wall (3)").numbered && S("Wall (3)").stem == "Wall");   // コピーの接尾辞
    CHECK(S("壁_12").numbered && S("壁_12").stem == "壁");            // 日本語
    CHECK(S("柱１２").numbered && S("柱１２").stem == "柱");          // 全角数字
    CHECK(S("12").stem.empty() && !S("12").numbered);                 // 数字だけは対象外
    CHECK(S("_5").stem.empty());                                       // 語幹が空になる名前も対象外
    CHECK(S("Wall_1").stem == S("Wall01").stem && S("Wall_1").stem == S("Wall 2").stem);   // 混在は同じ語幹にまとまる
    CHECK(S("Level2_Wall").numbered == false);                         // 途中の数字は見ない（末尾だけ）
    CHECK(S("").stem.empty() && !S("").numbered);
}

// ---------------------------------------------------------------- GroupSiblings / BuildRowsEx
void AddWalls(entt::registry& reg, const char* stem, int n, entt::entity parent = entt::null)
{
    for (int i = 1; i <= n; ++i) Make(reg, std::string(stem) + "_" + std::to_string(i), parent);
}

void TestGrouping()
{
    entt::registry reg;
    AddWalls(reg, "R_Wall", 5);
    AddWalls(reg, "S_Wall", 3);                    // 3 個は 4 未満 → グループにしない
    Make(reg, "Player");
    const entt::entity fol = Make(reg, "Folder_7");   // フォルダは連番でもグループにしない
    reg.emplace<EditorFolder>(fol);
    for (int i = 0; i < 6; ++i) { const auto f = Make(reg, "Box_" + std::to_string(i)); reg.emplace<EditorFolder>(f); }

    Index idx; idx.Build(reg);
    std::unordered_set<entt::entity> open;
    std::unordered_set<uint64_t> openG;
    std::vector<Row> rows; GroupModel gm;
    GroupOptions go;
    BuildRowsEx(reg, idx, open, openG, false, go, rows, gm);

    int stemRows = 0, entityRows = 0;
    for (const Row& r : rows) { if (r.vk == kRowStemGroup) ++stemRows; else if (r.vk == kRowEntity) ++entityRows; }
    CHECK(stemRows == 1);                           // R_Wall だけ
    CHECK(gm.groups.size() == 1 && gm.groups[0].stem == "R_Wall" && gm.groups[0].members.size() == 5);
    CHECK(entityRows == 3 + 1 + 1 + 6);             // S_Wall×3 + Player + Folder_7 + Box×6（フォルダ）。R_Wall は畳まれて見えない
    CHECK(rows.size() == 1 + 3 + 1 + 1 + 6);

    // 開くと中身が 1 段深く並ぶ
    openG.insert(gm.groups[0].key);
    BuildRowsEx(reg, idx, open, openG, false, go, rows, gm);
    int inner = 0;
    for (const Row& r : rows) if (r.vk == kRowEntity && r.depth == 1) ++inner;
    CHECK(inner == 5);

    // 自動グループ OFF → 仮想ノードは出ない
    go.autoGroup = false;
    std::unordered_set<uint64_t> none;
    BuildRowsEx(reg, idx, open, none, false, go, rows, gm);
    CHECK(gm.groups.empty());
    for (const Row& r : rows) CHECK(r.vk == kRowEntity);

    // ちょうど 4 個は対象 / 3 個は対象外
    entt::registry r4;
    AddWalls(r4, "P", 4);
    Index i4; i4.Build(r4);
    go.autoGroup = true;
    BuildRowsEx(r4, i4, open, none, false, go, rows, gm);
    CHECK(gm.groups.size() == 1);
    entt::registry r3;
    AddWalls(r3, "P", 3);
    Index i3; i3.Build(r3);
    BuildRowsEx(r3, i3, open, none, false, go, rows, gm);
    CHECK(gm.groups.empty());

    // 親ごとに別々に数える（別の親の下の同名は合算しない）
    entt::registry rp;
    const auto pa = Make(rp, "A"), pb = Make(rp, "B");
    AddWalls(rp, "W", 2, pa);
    AddWalls(rp, "W", 2, pb);
    Index ip; ip.Build(rp);
    std::unordered_set<entt::entity> openAB{pa, pb};
    BuildRowsEx(rp, ip, openAB, none, false, go, rows, gm);
    CHECK(gm.groups.empty());

    // 「すべて開く」は出会った仮想ノードを全部開く
    std::unordered_set<uint64_t> openAll;
    BuildRowsEx(reg, idx, open, openAll, true, GroupOptions{}, rows, gm);
    CHECK(!openAll.empty());
}

void TestByKind()
{
    entt::registry reg;
    const auto cam = Make(reg, "Cam");   reg.emplace<CameraComponent>(cam);
    const auto lgt = Make(reg, "Sun");   reg.emplace<DirectionalLight>(lgt);
    const auto msh = Make(reg, "Rock");  reg.emplace<MeshRenderer>(msh);
    const auto fol = Make(reg, "Props"); reg.emplace<EditorFolder>(fol);
    const auto oth = Make(reg, "Empty");
    CHECK(ClassifyPrimary(reg, cam) == kCatCamera);
    CHECK(ClassifyPrimary(reg, lgt) == kCatLight);
    CHECK(ClassifyPrimary(reg, msh) == kCatModel);
    CHECK(ClassifyPrimary(reg, fol) == kCatFolder);
    CHECK(ClassifyPrimary(reg, oth) == kCatOther);
    // 優先順位: カメラ > モデル（メッシュ + カメラ持ちはカメラ）
    reg.emplace<MeshRenderer>(cam);
    CHECK(ClassifyPrimary(reg, cam) == kCatCamera);

    Index idx; idx.Build(reg);
    std::unordered_set<entt::entity> open;
    std::unordered_set<uint64_t> openG;
    std::vector<Row> rows; GroupModel gm;
    GroupOptions go; go.mode = ViewMode::ByKind;
    BuildRowsEx(reg, idx, open, openG, false, go, rows, gm);
    int cats = 0;
    for (const Row& r : rows) { CHECK(r.vk == kRowCategory); ++cats; }   // 全部畳んだ状態: 分類の行だけ
    CHECK(cats == 5);                                                       // カメラ / ライト / モデル / フォルダ / その他
}

// ---------------------------------------------------------------- フォルダ: まとめる / 解除（ワールド保存 + Undo）
void TestWrapUnwrap()
{
    entt::registry reg;
    EditorContext ctx;
    // 回転 + スケールのある入れ子の親
    const auto root = Make(reg, "Root");
    reg.get<Transform>(root).position = {10, -2, 5};
    reg.get<Transform>(root).rotation = {0, 90, 0};
    reg.get<Transform>(root).scale    = {2, 2, 2};
    const auto mid = Make(reg, "Mid", root);
    reg.get<Transform>(mid).position = {1, 2, 3};
    reg.get<Transform>(mid).rotation = {30, 0, 15};
    reg.get<Transform>(mid).scale    = {1, 3, 1};
    const auto a = Make(reg, "A", mid);
    const auto b = Make(reg, "B", mid);
    reg.get<Transform>(a).position = {4, 0, -1};
    reg.get<Transform>(a).rotation = {0, 45, 0};
    reg.get<Transform>(b).position = {-3, 1, 2};
    reg.get<Transform>(b).scale    = {0.5f, 1, 2};
    const auto c = Make(reg, "C");   // 別の親（ルート）→ 親が混ざる
    reg.get<Transform>(c).position = {7, 7, 7};
    reg.get<Transform>(c).rotation = {10, 20, 30};

    const auto wa = WorldMat(reg, a), wb = WorldMat(reg, b), wc = WorldMat(reg, c);

    // 同じ親の 2 つ → フォルダは mid の下
    entt::entity f1 = CreateFolder(reg, ctx, {a, b}, "F1");
    CHECK(f1 != entt::null && eflags::Self<EditorFolder>(reg, f1));
    CHECK(reg.get<Transform>(f1).parent == mid);
    CHECK(reg.get<Transform>(a).parent == f1 && reg.get<Transform>(b).parent == f1);
    CHECK(fops::IsIdentityTransform(reg.get<Transform>(f1)));
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb));
    // 子のローカル値はそのまま（同じ親の下 → 丸め誤差を入れない）
    CHECK(reg.get<Transform>(a).position.x == 4.0f && reg.get<Transform>(a).rotation.y == 45.0f);

    // 親の混ざる選択 → ルートに作り、ワールドは保つ
    const entt::entity f2 = CreateFolder(reg, ctx, {f1, c}, "F2");
    CHECK(reg.get<Transform>(f2).parent == entt::null);
    CHECK(reg.get<Transform>(f1).parent == f2 && reg.get<Transform>(c).parent == f2);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb) && SameWorld(reg, c, wc));

    // 解除（f1 を 1 段）: 中身は f2 の下へ
    const uint64_t g1 = reg.get<EntityGuid>(f1).value, g2 = reg.get<EntityGuid>(f2).value;
    const auto moved = UngroupFolders(reg, ctx, {f1});
    CHECK(moved.size() == 2);
    CHECK(!reg.valid(f1));
    CHECK(reg.get<Transform>(a).parent == f2 || reg.get<Transform>(a).parent == mid);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb));

    // Undo / Redo（解除 → まとめる の順で戻る）。作り直されたフォルダは entt の id が変わるので guid で引く
    ctx.undoSystem.Undo();    // 解除を戻す
    f1 = FindEntityByGuid(reg, g1);
    CHECK(f1 != entt::null && reg.valid(f1) && eflags::Self<EditorFolder>(reg, f1));
    CHECK(reg.get<Transform>(a).parent == f1 && reg.get<Transform>(b).parent == f1);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb));
    ctx.undoSystem.Redo();
    CHECK(FindEntityByGuid(reg, g1) == entt::null);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb));
    ctx.undoSystem.Undo();    // 解除を戻す
    f1 = FindEntityByGuid(reg, g1);
    ctx.undoSystem.Undo();    // f2 を戻す
    CHECK(FindEntityByGuid(reg, g2) == entt::null);
    CHECK(f1 != entt::null && reg.get<Transform>(f1).parent == mid && reg.get<Transform>(c).parent == entt::null);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb) && SameWorld(reg, c, wc));
    ctx.undoSystem.Undo();    // f1 を戻す
    CHECK(FindEntityByGuid(reg, g1) == entt::null);
    CHECK(reg.get<Transform>(a).parent == mid && reg.get<Transform>(b).parent == mid);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb));
    ctx.undoSystem.Redo();    // f1 を作り直す（同じ guid で）
    CHECK(FindEntityByGuid(reg, g1) != entt::null);
    CHECK(SameWorld(reg, a, wa) && SameWorld(reg, b, wb));

    // 入れ子のフォルダを解除 → フォルダだけ消え、孫は祖父の下へ
    entt::registry r2;
    EditorContext c2;
    const auto x = Make(r2, "X");
    r2.get<Transform>(x).position = {1, 1, 1};
    r2.get<Transform>(x).scale = {3, 3, 3};
    const auto y = Make(r2, "Y", x);
    r2.get<Transform>(y).position = {2, 0, 0};
    const auto wy = WorldMat(r2, y);
    const auto fo = CreateFolder(r2, c2, {y}, "Inner");
    const auto fo2 = CreateFolder(r2, c2, {fo}, "Outer");
    CHECK(r2.get<Transform>(fo2).parent == x && r2.get<Transform>(fo).parent == fo2 && r2.get<Transform>(y).parent == fo);
    UngroupFolders(r2, c2, {fo, fo2});
    CHECK(r2.get<Transform>(y).parent == x);
    CHECK(SameWorld(r2, y, wy));
}

// ---------------------------------------------------------------- 保存
void TestSerialization()
{
    Scene src;
    auto& r = src.GetRegistry();
    const auto fA = Make(r, "FA");
    const auto fB = Make(r, "FB", fA);
    r.emplace<EditorFolder>(fA, EditorFolder{2, "memo"});
    r.emplace<EditorFolder>(fB, EditorFolder{kFolderColorCustomFlag | 0xABCDEF, ""});
    const auto leaf = Make(r, "Leaf", fB);
    r.get<Transform>(leaf).position = {5, 6, 7};

    auto check = [&](Scene& dst, const char* what)
    {
        auto& d = dst.GetRegistry();
        entt::entity dA = entt::null, dB = entt::null, dL = entt::null;
        for (auto [e, n] : d.view<NameTag>().each())
        {
            if (n.name == "FA") dA = e; else if (n.name == "FB") dB = e; else if (n.name == "Leaf") dL = e;
        }
        std::printf("  [%s]\n", what);
        CHECK(dA != entt::null && dB != entt::null && dL != entt::null);
        if (dA == entt::null || dB == entt::null || dL == entt::null) return;
        CHECK(d.all_of<EditorFolder>(dA) && d.all_of<EditorFolder>(dB) && !d.all_of<EditorFolder>(dL));
        CHECK(d.get<EditorFolder>(dA).color == 2 && d.get<EditorFolder>(dA).note == "memo");
        CHECK(d.get<EditorFolder>(dB).color == (kFolderColorCustomFlag | 0xABCDEF));
        CHECK(d.get<Transform>(dB).parent == dA && d.get<Transform>(dL).parent == dB);
    };

    // JSON（ファイル）
    const std::string path = "hier_folder_test_scene.json";
    CHECK(SceneSerializer::Save(src, path, ""));
    { Scene dst; CHECK(SceneSerializer::Load(dst, path, "")); check(dst, "json"); }
    std::remove(path.c_str());

    // 内部スナップショット（バイナリ）
    {
        const std::string snap = SceneSerializer::SnapshotScene(src, "");
        CHECK(SceneSerializer::IsBinarySnapshot(snap));
        Scene dst;
        CHECK(SceneSerializer::LoadFromString(dst, snap, ""));
        check(dst, "binary snapshot");
    }

    // 旧 JSON の "editorFolder": true はフォルダとして読む（後方互換）
    {
        const std::string js = R"({"entities":[{"name":"Old","editorFolder":true}]})";
        Scene dst;
        CHECK(SceneSerializer::LoadFromString(dst, js, ""));
        int n = 0;
        for (auto e : dst.GetRegistry().view<EditorFolder>()) { (void)e; ++n; }
        CHECK(n == 1);
    }

    // 単位でないフォルダ Transform は、読み込み時に子へ焼き込まれてフォルダは単位になる（ワールドは保たれる）
    {
        Scene bad;
        auto& br = bad.GetRegistry();
        const auto f = Make(br, "BadFolder");
        br.emplace<EditorFolder>(f);
        br.get<Transform>(f).position = {10, 0, 0};
        br.get<Transform>(f).rotation = {0, 90, 0};
        br.get<Transform>(f).scale    = {2, 2, 2};
        const auto k = Make(br, "Kid", f);
        br.get<Transform>(k).position = {1, 0, 0};
        const auto want = WorldMat(br, k);
        const std::string snap = SceneSerializer::SnapshotScene(bad, "");
        Scene dst;
        CHECK(SceneSerializer::LoadFromString(dst, snap, ""));
        auto& d = dst.GetRegistry();
        entt::entity df = entt::null, dk = entt::null;
        for (auto [e, n] : d.view<NameTag>().each()) { if (n.name == "BadFolder") df = e; else if (n.name == "Kid") dk = e; }
        CHECK(df != entt::null && dk != entt::null);
        if (df != entt::null && dk != entt::null)
        {
            CHECK(fops::IsIdentityTransform(d.get<Transform>(df)));
            CHECK(SameWorld(d, dk, want));
        }
        // 直接呼ぶ版（入れ子の単位フォルダが、外側の焼き込みで非単位になる場合も収束する）
        entt::registry rr;
        const auto o = Make(rr, "O"); rr.emplace<EditorFolder>(o); rr.get<Transform>(o).position = {3, 0, 0};
        const auto i = Make(rr, "I", o); rr.emplace<EditorFolder>(i);
        const auto leaf2 = Make(rr, "L", i); rr.get<Transform>(leaf2).position = {1, 1, 1};
        const auto w0 = WorldMat(rr, leaf2);
        const int fixed = fops::BakeFolderTransforms(rr);
        CHECK(fixed >= 1);
        CHECK(fops::IsIdentityTransform(rr.get<Transform>(o)) && fops::IsIdentityTransform(rr.get<Transform>(i)));
        CHECK(SameWorld(rr, leaf2, w0));
    }
}

// ---------------------------------------------------------------- フォルダの透過（Lua / UI）
void TestEffectiveParent()
{
    entt::registry reg;
    const auto p = Make(reg, "P");
    const auto f1 = Make(reg, "F1", p);  reg.emplace<EditorFolder>(f1);
    const auto f2 = Make(reg, "F2", f1); reg.emplace<EditorFolder>(f2);
    const auto k = Make(reg, "K", f2);
    const auto top = Make(reg, "Top", f1);
    CHECK(eflags::EffectiveParent(reg, k) == p);
    CHECK(eflags::EffectiveParent(reg, top) == p);
    CHECK(eflags::EffectiveParent(reg, p) == entt::null);
    const auto g = Make(reg, "G"); reg.emplace<EditorFolder>(g);
    const auto m = Make(reg, "M", g);
    CHECK(eflags::EffectiveParent(reg, m) == entt::null);   // フォルダしか親がいない → ルート扱い
}

// ---------------------------------------------------------------- 色
void TestColor()
{
    float rgb[3] = {};
    CHECK(!folderstyle::ColorRgb(-1, rgb));
    CHECK(folderstyle::ColorRgb(0, rgb));
    CHECK(folderstyle::ColorRgb(kFolderColorCustomFlag | 0xFF0000, rgb) && rgb[0] > 0.99f && rgb[1] < 0.01f);
    CHECK(folderstyle::ParseColor("none") == -1);
    CHECK(folderstyle::ParseColor("red") == 0);
    CHECK(folderstyle::ParseColor("#00ff00") == (kFolderColorCustomFlag | 0x00FF00));
    CHECK(folderstyle::ParseColor("zzz") == -2);
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("stem\n");     TestStem();
    std::printf("grouping\n"); TestGrouping();
    std::printf("bykind\n");   TestByKind();
    std::printf("wrap\n");     TestWrapUnwrap();
    std::printf("serial\n");   TestSerialization();
    std::printf("effective\n"); TestEffectiveParent();
    std::printf("color\n");    TestColor();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
