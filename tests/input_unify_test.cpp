// 入力の統一（レーン I）の単体テスト: 割り当ての符号化と名前、軸の合成とデッドゾーン、斜めの正規化、
// 最後に使ったデバイスの判定、保存と読み込み。InputSystem / GPU / Lua 非依存。

#include "engine/input/ActionBindingsIO.h"
#include "engine/input/ActionMap.h"

#include <cmath>
#include <cstdio>
#include <set>

using namespace dx12e;
using namespace dx12e::inputbind;

namespace
{
int g_failures = 0;
int g_checks   = 0;
bool feq(float a, float b) { return std::fabs(a - b) <= 1e-4f; }
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

int main()
{
    // ---- 符号化と名前 ----
    CHECK(ParseBinding("KEY_W") == 'W');
    CHECK(ParseBinding("w") == 'W');
    CHECK(ParseBinding("KEY_SPACE") == 0x20);
    CHECK(ParseBinding("mouse_left") == 1);
    CHECK(ParseBinding("MOUSE_RIGHT") == 2);
    CHECK(ParseBinding("PAD_A") == PadButtonKey(0x1000));
    CHECK(ParseBinding("PAD_DPAD_UP") == PadButtonKey(0x0001));
    CHECK(ParseBinding("PAD_LX+") == PadAxisKey(kAxisLX, true));
    CHECK(ParseBinding("PAD_LX-") == PadAxisKey(kAxisLX, false));
    CHECK(ParseBinding("PAD_RT") == PadAxisKey(kAxisRT, true));
    CHECK(!ParseBinding("NOPE").has_value());
    CHECK(!ParseBinding("").has_value());
    // 全ての名前が往復する
    for (int vk : {0x57, 0x20, 0x1B, 0x70, 0x7B, 1, 2, 4, 0x30, 0x25})
        CHECK(ParseBinding(FormatBinding(vk)) == vk);
    for (const PadButtonName& b : kPadButtons) CHECK(ParseBinding(FormatBinding(PadButtonKey(b.mask))) == PadButtonKey(b.mask));
    for (int a = 0; a < kAxisCount; ++a)
        for (bool pos : {true, false})
        {
            if (a >= kAxisLT && !pos) continue;
            const int k = PadAxisKey(a, pos);
            CHECK(ParseBinding(FormatBinding(k)) == k);
        }
    // 符号化は互いに重ならず、ハードウェアの擬似キーとも重ならない
    std::set<int> seen;
    for (const PadButtonName& b : kPadButtons) CHECK(seen.insert(PadButtonKey(b.mask)).second);
    for (int a = 0; a < kAxisCount; ++a) for (bool p : {true, false}) CHECK(seen.insert(PadAxisKey(a, p)).second);
    for (int k : seen) { CHECK(k >= 256); CHECK(k < kHwKeyBase); CHECK(IsValidEncodedKey(k)); }
    CHECK(!IsValidEncodedKey(300));
    CHECK(!IsValidEncodedKey(-1));
    CHECK(PadButtonMask(PadButtonKey(0x8000)) == 0x8000);

    // ---- 割り当ての解決（キー + パッドのボタン + 軸の方向）----
    {
        ActionMap m;
        m.Bind("jump", ' ');
        m.Bind("jump", PadButtonKey(0x1000));
        m.Bind("fire", PadAxisKey(kAxisRT, true), {1, 0, 0}, 0.3f);
        std::set<int> down;
        float rt = 0.0f;
        auto kd = [&](int k) { return down.count(k) > 0; };
        auto an = [&](int a) { return a == kAxisRT ? rt : 0.0f; };
        CHECK(!m.Active("jump", kd, an));
        down.insert(PadButtonKey(0x1000));
        CHECK(m.Active("jump", kd, an));            // パッドの A だけでも押された扱い
        down.clear(); down.insert(' ');
        CHECK(m.Active("jump", kd, an));            // キーでも
        rt = 0.2f;  CHECK(!m.Active("fire", kd, an));   // しきい値 0.3 未満
        rt = 0.31f; CHECK(m.Active("fire", kd, an));
        // pressed（しきい値を越えた瞬間だけ）
        auto prev = [&](int a) { return a == kAxisRT ? 0.1f : 0.0f; };
        CHECK(m.Active("fire", kd, an, prev));
        auto prev2 = [&](int a) { return a == kAxisRT ? 0.5f : 0.0f; };
        CHECK(!m.Active("fire", kd, an, prev2));
        // 同じ (action, key) は積み増さずしきい値だけ更新
        m.Bind("fire", PadAxisKey(kAxisRT, true), {1, 0, 0}, 0.9f);
        CHECK(m.BindingCount("fire") == 1);
        rt = 0.5f; CHECK(!m.Active("fire", kd, an));
        // 従来の KEY だけの呼び方は変わらない
        ActionMap legacy; legacy.Bind("move", 'W', {0, 1, 0});
        down = {'W'};
        auto r = legacy.Evaluate("move", kd);
        CHECK(feq(r.y, 1.0f));
        // リバインド / 削除
        CHECK(m.Rebind("jump", 0, 'E'));
        CHECK(m.Bindings().at("jump")[0].key == 'E');
        CHECK(!m.Rebind("jump", 5, 'E'));
        CHECK(!m.Rebind("nope", 0, 'E'));
        CHECK(m.RemoveAt("jump", 0));
        CHECK(m.BindingCount("jump") == 1);
        CHECK(m.RemoveAt("jump", 0));
        CHECK(!m.HasAction("jump"));
    }

    // ---- 軸の合成とデッドゾーン ----
    {
        CHECK(feq(ApplyDeadzone(0.1f, 0.2f), 0.0f));
        CHECK(feq(ApplyDeadzone(-0.1f, 0.2f), 0.0f));
        CHECK(feq(ApplyDeadzone(1.0f, 0.2f), 1.0f));
        CHECK(feq(ApplyDeadzone(0.6f, 0.2f), 0.5f));
        CHECK(feq(ApplyDeadzone(-0.6f, 0.2f), -0.5f));
        ActionMap m;
        ActionMap::AxisDef d;
        d.neg.push_back({'A', {1, 0, 0}}); d.pos.push_back({'D', {1, 0, 0}});
        d.axis = kAxisLX; d.deadzone = 0.2f;
        m.SetAxis("x", d);
        std::set<int> down; float lx = 0.0f;
        auto kd = [&](int k) { return down.count(k) > 0; };
        auto an = [&](int a) { return a == kAxisLX ? lx : 0.0f; };
        CHECK(feq(m.AxisValue("x", kd, an), 0.0f));
        down = {'D'}; CHECK(feq(m.AxisValue("x", kd, an), 1.0f));
        down = {'A'}; CHECK(feq(m.AxisValue("x", kd, an), -1.0f));
        down = {'A', 'D'}; CHECK(feq(m.AxisValue("x", kd, an), 0.0f));   // 両方押しは打ち消す
        down.clear(); lx = 0.15f; CHECK(feq(m.AxisValue("x", kd, an), 0.0f));   // デッドゾーン内
        lx = 0.6f; CHECK(feq(m.AxisValue("x", kd, an), 0.5f));
        lx = -1.0f; CHECK(feq(m.AxisValue("x", kd, an), -1.0f));
        lx = 0.6f; down = {'D'}; CHECK(feq(m.AxisValue("x", kd, an), 1.0f));   // 絶対値が大きい方
        lx = 5.0f; down.clear(); CHECK(feq(m.AxisValue("x", kd, an), 1.0f));  // 1 に丸める
        CHECK(feq(m.AxisValue("none", kd, an), 0.0f));
    }

    // ---- 2D（斜めは長さ 1）----
    {
        ActionMap m;
        m.Bind("move", 'W', {0, 1, 0}); m.Bind("move", 'S', {0, -1, 0});
        m.Bind("move", 'A', {-1, 0, 0}); m.Bind("move", 'D', {1, 0, 0});
        ActionMap::AxisDef dx; dx.axis = kAxisLX; m.SetAxis("move.x", dx);
        ActionMap::AxisDef dy; dy.axis = kAxisLY; m.SetAxis("move.y", dy);
        std::set<int> down; float lx = 0, ly = 0;
        auto kd = [&](int k) { return down.count(k) > 0; };
        auto an = [&](int a) { return a == kAxisLX ? lx : a == kAxisLY ? ly : 0.0f; };
        auto v = m.Vector("move", kd, an);
        CHECK(feq(v.x, 0) && feq(v.y, 0));
        down = {'W', 'D'};
        v = m.Vector("move", kd, an);
        CHECK(feq(std::sqrt(v.x * v.x + v.y * v.y), 1.0f));
        CHECK(feq(v.x, 0.70710678f) && feq(v.y, 0.70710678f));
        down = {'W'}; v = m.Vector("move", kd, an);
        CHECK(feq(v.x, 0) && feq(v.y, 1));
        down.clear(); lx = 0.5f; ly = 0.5f;   // 左スティックだけ（デッドゾーン 0.2 を引いて伸ばす）
        v = m.Vector("move", kd, an);
        CHECK(feq(v.x, 0.375f) && feq(v.y, 0.375f));
        down = {'W', 'D'}; lx = 1.0f; ly = 1.0f;   // 両方入っても 1 を超えない
        v = m.Vector("move", kd, an);
        CHECK(std::sqrt(v.x * v.x + v.y * v.y) <= 1.0001f);
    }

    // ---- 最後に使ったデバイス ----
    {
        LastDeviceTracker t;
        CHECK(t.Current() == Device::Keyboard);
        CHECK(!t.Update(false, false));
        CHECK(t.Update(false, true));  CHECK(t.Current() == Device::Gamepad);
        CHECK(!t.Update(false, true)); // 変わらなければ通知しない
        CHECK(!t.Update(true, true));  CHECK(t.Current() == Device::Gamepad);   // 同時はちらつかせない
        CHECK(t.Update(true, false));  CHECK(t.Current() == Device::Keyboard);
        CHECK(DeviceOfKey('W') == Device::Keyboard);
        CHECK(DeviceOfKey(PadButtonKey(0x1000)) == Device::Gamepad);
        CHECK(DeviceOfKey(PadAxisKey(kAxisLX, true)) == Device::Gamepad);
        CHECK(!DeviceOfKey(kHwKeyBase + 1).has_value());
        CHECK(std::string(DeviceName(Device::Gamepad)) == "gamepad");
        CHECK(GlyphLabel(0x20) == "Space");
        CHECK(GlyphLabel('W') == "W");
        CHECK(GlyphLabel(PadButtonKey(0x1000)) == "A");
        CHECK(GlyphLabel(PadAxisKey(kAxisLX, true)) == "LS Right");
        CHECK(GlyphLabel(PadAxisKey(kAxisRT, true)) == "RT");
        CHECK(GlyphLabel(1) == "Left Click");
    }

    // ---- 保存と読み込み ----
    {
        ActionMap m;
        m.Bind("jump", ' ');
        m.Bind("jump", PadButtonKey(0x1000));
        m.Bind("move", 'W', {0, 1, 0});
        m.Bind("fire", PadAxisKey(kAxisRT, true), {1, 0, 0}, 0.25f);
        m.Bind("hw", kHwKeyBase + 3);   // ハードウェアの擬似キーは書かない
        ActionMap::AxisDef d;
        d.neg.push_back({'A', {1, 0, 0}}); d.pos.push_back({'D', {1, 0, 0}});
        d.pos.push_back({PadAxisKey(kAxisLX, true), {1, 0, 0}, 0.4f});
        d.axis = kAxisLX; d.deadzone = 0.3f;
        m.SetAxis("move.x", d);

        const nlohmann::json j = actionio::ToJson(m);
        CHECK(j.contains("jump") && j["jump"].size() == 2);
        CHECK(!j.contains("hw"));
        CHECK(j["jump"][0]["key"] == 0x20);   // 従来どおり key が正
        CHECK(j.contains("$axes"));

        ActionMap m2;
        std::vector<std::string> warnings;
        actionio::FromJson(m2, nlohmann::json::parse(j.dump()), &warnings);
        CHECK(warnings.empty());
        CHECK(m2.BindingCount("jump") == 2);
        CHECK(m2.Bindings().at("jump")[1].key == PadButtonKey(0x1000));
        CHECK(m2.Bindings().at("fire")[0].key == PadAxisKey(kAxisRT, true));
        CHECK(feq(m2.Bindings().at("fire")[0].thr, 0.25f));
        CHECK(feq(m2.Bindings().at("move")[0].c.y, 1.0f));
        CHECK(m2.HasAxis("move.x"));
        const auto& a2 = m2.Axes().at("move.x");
        CHECK(a2.axis == kAxisLX && feq(a2.deadzone, 0.3f));
        CHECK(a2.neg.size() == 1 && a2.pos.size() == 2);
        CHECK(feq(a2.pos[1].thr, 0.4f));
        // 軸なしの書き出し（ユーザー上書き用）
        CHECK(!actionio::ToJson(m, false).contains("$axes"));
        // 往復で同じ JSON
        CHECK(actionio::ToJson(m2) == j);

        // 旧形式（key だけ）はそのまま読める
        ActionMap m3;
        actionio::FromJson(m3, nlohmann::json::parse(R"({"move":[{"key":87,"c":[0,1,0]},{"key":65,"c":[-1,0,0]}]})"), &warnings);
        CHECK(warnings.empty() && m3.BindingCount("move") == 2);
        // 名前だけ（bind）でも読める
        ActionMap m4;
        actionio::FromJson(m4, nlohmann::json::parse(R"({"a":[{"bind":"PAD_X"},{"bind":"KEY_E"}]})"), &warnings);
        CHECK(warnings.empty() && m4.Bindings().at("a")[0].key == PadButtonKey(0x4000));
        // 壊れた項目は捨てて理由を返し、他は読む
        ActionMap m5;
        warnings.clear();
        actionio::FromJson(m5, nlohmann::json::parse(R"({"a":[{"key":99999},{"bind":"???"},5,{"key":32}],"$axes":{"b":{"axis":"PAD_ZZ"}}})"), &warnings);
        CHECK(warnings.size() == 4);
        CHECK(m5.BindingCount("a") == 1);
        CHECK(!m5.HasAxis("b"));
        // 配列でないトップレベルは無視
        ActionMap m6;
        actionio::FromJson(m6, nlohmann::json::parse(R"([1,2])"));
        CHECK(m6.Bindings().empty());
    }

    std::printf("input_unify_test: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
