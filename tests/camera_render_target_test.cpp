// カメラのレンダーターゲット（CameraRenderTarget / 材質の "rt:<name>"）の純ロジックと配線の検査。
//   ・ParseRef: "rt:<name>" の解析
//   ・MakePlan: 名前 → スロットの安定割当 / 同名の重複 / 上限（8 本）/ 有効なカメラの優先 / 作成・作り直し・解放の判定
//   ・ShouldRender: N フレームに 1 回 / 無効の間は進まない
//   ・配線の回帰: 描画と材質解決が rt: を扱う行を落とさない（ソースをテキストで読む）
// GPU 上で本当に絵が出る / 止めると止まる / 本数別の重さは tools/bench/render_target_e2e.mjs と render_target_perf.mjs（エンジン実機）。
#include "renderer/CameraRenderTargetLogic.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace dx12e::camrt;
using dx12e::u32;

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

using Slots = std::array<SlotState, kMaxTargets>;

Request Req(const char* name, u32 w = 512, u32 h = 384, bool enabled = true, u32 every = 1)
{
    Request r; r.name = name; r.width = w; r.height = h; r.enabled = enabled; r.every = every; return r;
}

// Plan の結果を現在の状態へ適用する（Sync が資源に対してやることの純ロジック版）。
void Apply(Slots& cur, const Plan& p, const std::vector<Request>& reqs)
{
    for (u32 s : p.toFree) cur[s] = {};
    for (size_t i = 0; i < reqs.size(); ++i)
    {
        const int s = p.slotOfRequest[i];
        if (s < 0) continue;
        cur[static_cast<size_t>(s)] = { true, reqs[i].name, ClampSize(reqs[i].width), ClampSize(reqs[i].height) };
    }
}

std::string ReadSrc(const char* rel)
{
    std::ifstream f(std::string(UI_LINT_ROOT) + "/" + rel, std::ios::binary);
    std::stringstream ss; ss << f.rdbuf();
    return ss.str();
}
}

int main()
{
    // ---- ParseRef ----
    {
        std::string n;
        CHECK(ParseRef("rt:tv_kitchen", &n) && n == "tv_kitchen");
        CHECK(ParseRef("rt:  tv  ", &n) && n == "tv");
        CHECK(!ParseRef("rt:"));
        CHECK(!ParseRef("rt:   "));
        CHECK(!ParseRef("textures/rt:foo.png"));
        CHECK(!ParseRef("RT:tv"));            // 大文字小文字は区別する
        CHECK(!ParseRef(""));
        CHECK(!ParseRef("textures/brick.png"));
        CHECK(ParseRef("rt:a"));              // 名前の出力先は省略できる
    }
    // ---- 大きさの丸め ----
    {
        CHECK(ClampSize(0) == kMinSize);
        CHECK(ClampSize(100000) == kMaxSize);
        CHECK(ClampSize(512) == 512);
        CHECK(ClampEvery(0) == 1);
        CHECK(ClampEvery(1u << 30) == kMaxEvery);
    }
    // ---- 基本の割当・安定性 ----
    {
        Slots cur{};
        std::vector<Request> rq = { Req("a"), Req("b"), Req("c"), Req("d") };   // 要件: 同時に 4 本
        Plan p = MakePlan(cur, rq);
        CHECK(p.dropped == 0);
        CHECK(p.toCreate.size() == 4 && p.toFree.empty() && p.toResize.empty());
        for (int i = 0; i < 4; ++i) CHECK(p.slotOfRequest[static_cast<size_t>(i)] >= 0);
        Apply(cur, p, rq);

        // 同じ要求をもう一度: 何も作らない・壊さない・番号が動かない
        Plan p2 = MakePlan(cur, rq);
        CHECK(p2.toCreate.empty() && p2.toFree.empty() && p2.toResize.empty());
        CHECK(p2.slotOfRequest == p.slotOfRequest);

        // 順番を入れ替えても同じスロット（資源が動かない）
        std::vector<Request> rev = { Req("d"), Req("c"), Req("b"), Req("a") };
        Plan p3 = MakePlan(cur, rev);
        CHECK(p3.toCreate.empty() && p3.toFree.empty());
        CHECK(p3.slotOfRequest[0] == p.slotOfRequest[3] && p3.slotOfRequest[3] == p.slotOfRequest[0]);

        // 大きさだけ変わる → 作り直し 1 本
        std::vector<Request> rs = { Req("a", 256, 192), Req("b"), Req("c"), Req("d") };
        Plan p4 = MakePlan(cur, rs);
        CHECK(p4.toResize.size() == 1 && p4.toCreate.empty() && p4.toFree.empty());
        // 丸めた結果が同じなら作り直さない（8 未満は 8 に丸まる）
        Slots small{};
        small[0] = { true, "x", kMinSize, kMinSize };
        Plan p5 = MakePlan(small, { Req("x", 1, 1) });
        CHECK(p5.toResize.empty() && p5.toCreate.empty());

        // 1 本消える → 解放 1 本（残りは動かない）
        std::vector<Request> less = { Req("a"), Req("c"), Req("d") };
        Plan p6 = MakePlan(cur, less);
        CHECK(p6.toFree.size() == 1 && p6.toCreate.empty());
        CHECK(p6.slotOfRequest[0] == p.slotOfRequest[0] && p6.slotOfRequest[1] == p.slotOfRequest[2]);

        // 全部消える → 全部解放
        Plan p7 = MakePlan(cur, {});
        CHECK(p7.toFree.size() == 4);
    }
    // ---- 重複・空名 ----
    {
        Slots cur{};
        std::vector<Request> rq = { Req("tv"), Req("tv", 64, 64), Req("") };
        Plan p = MakePlan(cur, rq);
        CHECK(p.slotOfRequest[0] >= 0);
        CHECK(p.slotOfRequest[1] == -1);   // 同名は先の 1 台だけ
        CHECK(p.slotOfRequest[2] == -1);   // 空名は使わない
        CHECK(p.toCreate.size() == 1 && p.dropped == 0);
    }
    // ---- 上限 ----
    {
        Slots cur{};
        std::vector<Request> rq;
        for (u32 i = 0; i < kMaxTargets + 3; ++i)
            rq.push_back(Req(("rt" + std::to_string(i)).c_str(), 64, 64, /*enabled*/ i >= 2));   // 先頭 2 つは止まっている
        Plan p = MakePlan(cur, rq);
        CHECK(p.dropped == 3);
        // 止まっているカメラより、動いているカメラが先にスロットを取る
        CHECK(p.slotOfRequest[0] == -1 && p.slotOfRequest[1] == -1);
        u32 placed = 0; for (int s : p.slotOfRequest) if (s >= 0) ++placed;
        CHECK(placed == kMaxTargets);
        // 取れたスロット番号は重ならない
        std::array<int, kMaxTargets> cnt{}; for (int s : p.slotOfRequest) if (s >= 0) ++cnt[static_cast<size_t>(s)];
        for (int c : cnt) CHECK(c == 1);
        CHECK(kMaxTargets >= 4);
    }
    // ---- ShouldRender ----
    {
        u32 c = 0;
        int drawn = 0;
        for (int i = 0; i < 12; ++i) if (ShouldRender(true, 1, c)) ++drawn;
        CHECK(drawn == 12);
        c = 0; drawn = 0;
        for (int i = 0; i < 12; ++i) if (ShouldRender(true, 4, c)) ++drawn;
        CHECK(drawn == 3);                      // 0, 4, 8 フレーム目
        c = 0;
        CHECK(ShouldRender(true, 4, c));        // 初回は必ず描く
        CHECK(!ShouldRender(true, 4, c));
        // 止めている間は描かず、カウンタも進まない（再開した最初のフレームで続きから）
        c = 0;
        for (int i = 0; i < 50; ++i) CHECK(!ShouldRender(false, 1, c));
        CHECK(c == 0);
        CHECK(ShouldRender(true, 1, c));
        c = 0;
        CHECK(ShouldRender(true, 0, c));        // 0 は 1 に丸める
    }
    // ---- 配線の回帰（ソースをテキストで読む）----
    {
        const std::string pipe = ReadSrc("src/core/ApplicationPipeline.cpp");
        CHECK(!pipe.empty());
        CHECK(pipe.find("camrt::ParseRef") != std::string::npos);
        CHECK(pipe.find("m_camRtWriting") != std::string::npos);                 // 自己参照を黒にする
        CHECK(pipe.find("DXGI_FORMAT_R8G8B8A8_UNORM_SRGB") != std::string::npos);
        CHECK(pipe.find("rtVersion") != std::string::npos);                      // 構成が変わったら張り直す
        // ApplicationRender.cpp は関数単位で ApplicationRender*.cpp 系へ分割した（R5）。分割した全部を連結して探す
        std::string render = ReadSrc("src/core/ApplicationRender.cpp");
        for (const char* part : {"FrameCommands", "PrepareFrame", "DrawList", "ShadowPasses", "ScenePass", "PostChain",
                                 "FrameConstants", "ImGuiFrame", "ProbeCapture"})
            render += ReadSrc((std::string("src/core/Application") + part + ".cpp").c_str());
        CHECK(render.find("RenderCameraRenderTargets(frame)") != std::string::npos);
        CHECK(render.find("v.primary    = false") != std::string::npos);
        const std::string app = ReadSrc("src/core/Application.cpp");
        CHECK(app.find("SyncCameraRenderTargets()") != std::string::npos);
        CHECK(app.find("m_camRt.reset()") != std::string::npos);                 // 終了時に解放
        const std::string sync = ReadSrc("src/core/ApplicationCameraRt.cpp");
        CHECK(sync.find("m_sceneGeneration") != std::string::npos);              // シーン切替で解放
        CHECK(sync.find("ReleaseAll") != std::string::npos);
        const std::string ser = ReadSrc("src/scene/SceneSerializer.cpp");
        CHECK(ser.find("\"cameraRenderTarget\"") != std::string::npos);
        // 束縛の本体は ScriptEngine.cpp から ScriptEngineBind*.cpp へ移した(並列コンパイルのため)。分割した全部を連結して探す
        std::string lua = ReadSrc("src/scripting/ScriptEngine.cpp");
        for (const char* part : {"Core", "Scene", "Game", "Fx", "Physics", "EventsNet"})
            lua += ReadSrc((std::string("src/scripting/ScriptEngineBind") + part + ".cpp").c_str());
        for (const char* k : {"\"setRenderTarget\"", "\"setRenderTargetEnabled\"", "\"setMaterialTexture\""})
            if (lua.find(k) == std::string::npos) { std::printf("FAIL Lua 束縛が無い: %s\n", k); ++g_fail; }
    }

    if (g_fail == 0) std::printf("CameraRenderTargetTests: all passed\n");
    return g_fail == 0 ? 0 : 1;
}
