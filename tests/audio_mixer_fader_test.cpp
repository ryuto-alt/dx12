// ミキサーのフェーダーの純関数と保存（BUG-40 / W2-A9）。GPU 不要。
//   ・reverb が −99.9 dB（実効ゲイン 0）のとき、表示は −99.9、つまみは最小（左端 / 下端）。以前は音量そのままで 0 dB の位置にあった。
//   ・表示の dB とつまみの位置は同じ実効ゲインから出る（0 dB = 線形 1.0 = 範囲の半分）。
//   ・フェーダーを動かして保存 → 開き直すと同じ値（EditorPrefs の "audio.bus.<名前>.volume" を、別の保存先ファイルを読み直して確かめる）。
#include "editor/EditorPrefs.h"
#include "editor/panels/AudioMixerPanel.h"

#include <cmath>
#include <cstdio>
#include <filesystem>

namespace
{
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)
#define CHECKF(cond, ...) do { if (!(cond)) { std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); ++g_fail; } } while (0)
bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
} // namespace

int main()
{
    using namespace dx12e;

    // reverb が −99.9 dB: 実効ゲイン 0（ミュート / スナップショットで 0）→ 表示 −99.9、つまみは最小
    CHECK(Near(FaderDisplayDb(0.0f), -99.9f));
    CHECK(Near(FaderPosition(0.0f), 0.0f));
    CHECK(Near(FaderDisplayDb(-1.0f), -99.9f) && Near(FaderPosition(-1.0f), 0.0f));   // 負・NaN でも最小
    CHECK(Near(FaderDisplayDb(std::nanf("")), -99.9f) && Near(FaderPosition(std::nanf("")), 0.0f));
    CHECK(Near(FaderDisplayDb(1e-9f), -99.9f));                                       // −99.9 dB を下回る値は −99.9 に丸める
    // 0 dB（実効 1.0）はつまみが範囲の半分、+6 dB（約 2.0）は上端
    CHECK(Near(FaderDisplayDb(1.0f), 0.0f, 1e-3f));
    CHECK(Near(FaderPosition(1.0f), kFaderMax * 0.5f));
    CHECK(Near(FaderPosition(5.0f), kFaderMax));
    // 表示の dB が小さいほどつまみも低い（単調）
    float prevDb = -1000.0f, prevPos = -1.0f;
    for (float g : { 0.0f, 0.001f, 0.1f, 0.5f, 1.0f, 1.5f, 2.0f })
    {
        const float db = FaderDisplayDb(g), pos = FaderPosition(g);
        CHECKF(db >= prevDb && pos >= prevPos, "monotonic at %.3f", g);
        prevDb = db; prevPos = pos;
    }

    // つまみ → 保存する音量（スナップショット補正で割り戻す。補正がほぼ 0 のときは掛けない）
    CHECK(Near(FaderToVolume(1.0f, 0.5f), 2.0f));
    CHECK(Near(FaderToVolume(0.8f, 1.0f), 0.8f));
    CHECK(Near(FaderToVolume(0.8f, 0.0f), 0.8f));
    CHECK(Near(FaderToVolume(2.0f, 0.1f), kFaderMax));   // 補正が小さくても従来の範囲（0..2）を超えない
    CHECK(Near(FaderToVolume(-1.0f, 1.0f), 0.0f));
    CHECK(!FaderEditable(true, 1.0f) && !FaderEditable(false, 0.0f) && FaderEditable(false, 1.0f));

    // 保存 → 開き直し（別の保存先ファイルを読み直す）
    {
        namespace fs = std::filesystem;
        const fs::path tmp = fs::temp_directory_path() / "dx12_audio_mixer_fader_test.json";
        std::error_code ec;
        fs::remove(tmp, ec);
        const std::string tmp8 = tmp.string();
        prefs::SetPathForTests(tmp8);
        prefs::SetWriteEnabled(true);
        const std::string key = FaderPrefKey("reverb");
        CHECK(key == "audio.bus.reverb.volume");
        prefs::SetFloat(key.c_str(), 0.37f);
        prefs::FlushNow();
        // 読み直し: 保存先を空にして戻し、同じファイルを指し直す
        prefs::SetPathForTests("");
        prefs::SetPathForTests(tmp8);
        CHECK(prefs::Has(key.c_str()));
        CHECKF(Near(prefs::GetFloat(key.c_str(), -1.0f), 0.37f), "reopened value %.4f", prefs::GetFloat(key.c_str(), -1.0f));
        prefs::SetPathForTests("");
        fs::remove(tmp, ec);
    }

    if (g_fail) { std::printf("AudioMixerFaderTests: %d 件の失敗\n", g_fail); return 1; }
    std::printf("AudioMixerFaderTests: OK\n");
    return 0;
}
