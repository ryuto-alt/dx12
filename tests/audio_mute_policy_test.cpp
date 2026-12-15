// --background / --headless の無音ポリシー（audio/AudioMutePolicy.h）の単体テスト。ヘッダのみ（音声デバイス不要）。
#include "audio/AudioMutePolicy.h"

#include <cstdio>

using namespace dx12e::audiopolicy;

namespace { int g_failures = 0; }
#define CHECK(c) do { if (!(c)) { ++g_failures; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    // 起動時に無音にするか: --background か --headless のどちらかがあり、--audio が無いとき
    CHECK(!StartupMuted(false, false, false));   // 普通の起動は鳴る
    CHECK(StartupMuted(true, false, false));
    CHECK(StartupMuted(false, true, false));
    CHECK(StartupMuted(true, true, false));
    CHECK(!StartupMuted(true, false, true));     // --audio で明示すれば鳴る
    CHECK(!StartupMuted(false, true, true));
    CHECK(!StartupMuted(false, false, true));

    // 固定していないときは何もしない
    {
        MasterLock l;
        bool rej = true;
        CHECK(l.Apply(1.0f, rej) == 1.0f && !rej);
        CHECK(l.Apply(0.3f, rej) == 0.3f && !rej);
    }
    // 固定中: 上げる要求は 0 に丸められて rejected、下げる / 0 は通る
    {
        MasterLock l;
        l.Lock();
        bool rej = false;
        CHECK(l.Locked());
        CHECK(l.Apply(1.0f, rej) == 0.0f && rej);
        CHECK(l.Apply(4.0f, rej) == 0.0f && rej);
        CHECK(l.Apply(0.0f, rej) == 0.0f && !rej);
        CHECK(l.Apply(-1.0f, rej) == -1.0f && !rej);   // 負値は呼び出し側の clamp に任せる（上げてはいない）
        // 警告は 1 回だけ
        CHECK(l.ShouldWarn());
        CHECK(!l.ShouldWarn());
        l.Unlock();                                    // 解除すると戻る
        CHECK(!l.Locked() && l.Apply(0.8f, rej) == 0.8f && !rej);
        l.Lock();
        CHECK(l.ShouldWarn());                         // 解除でリセットされ、再固定で再び 1 回出る
    }
    // --audio の状態は既定 false
    CHECK(!ExplicitAudio());
    ExplicitAudio() = true;
    CHECK(!StartupMuted(true, true, ExplicitAudio()));
    ExplicitAudio() = false;

    if (g_failures == 0) std::printf("AudioMutePolicyTests: all passed\n");
    return g_failures == 0 ? 0 : 1;
}
