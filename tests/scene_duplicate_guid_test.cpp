// 読み込み時の guid の重複（分割保存のセルをまたいだマージの重複など）の扱いのテスト。GPU 不要。
// 2 体とも残り、後から来た方に新しい guid が振られる。親子の解決（parentGuid）は先に読んだ方。

#include "ecs/components/ComponentCommon.h"
#include "ecs/components/EntityGuid.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "renderer/Mesh.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"


#include <cstdio>
#include <string>

using namespace dx12e;

static int g_failed = 0, g_checks = 0;
#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) { std::printf("FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); ++g_failed; } \
    } while (0)

int main()
{
    const std::string json = R"({
  "version": 1,
  "entities": [
    {"guid":"00000000000000aa","name":"First","transform":{"position":[1,0,0]}},
    {"guid":"00000000000000aa","name":"Second","transform":{"position":[2,0,0]}},
    {"guid":"00000000000000bb","name":"Child","parentGuid":"00000000000000aa","transform":{"position":[0,1,0]}}
  ]
})";
    Scene scene;
    CHECK(SceneSerializer::LoadFromString(scene, json, "."));
    auto& reg = scene.GetRegistry();

    entt::entity first = entt::null, second = entt::null, child = entt::null;
    size_t count = 0;
    for (auto e : reg.view<NameTag>())
    {
        ++count;
        const std::string& n = reg.get<NameTag>(e).name;
        if (n == "First") first = e;
        else if (n == "Second") second = e;
        else if (n == "Child") child = e;
    }
    CHECK(count == 3);                                   // 捨てずに全員残る
    CHECK(first != entt::null && second != entt::null && child != entt::null);
    if (first == entt::null || second == entt::null || child == entt::null) return 1;

    CHECK(reg.all_of<EntityGuid>(first) && reg.all_of<EntityGuid>(second));
    CHECK(reg.get<EntityGuid>(first).value == 0xaaull);   // 先に読んだ方はそのまま
    CHECK(reg.get<EntityGuid>(second).value != 0ull);
    CHECK(reg.get<EntityGuid>(second).value != reg.get<EntityGuid>(first).value);   // 後から来た方は別の guid
    CHECK(reg.get<Transform>(child).parent == first);     // 親子の解決は先勝ち

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
