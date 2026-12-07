// renderer/EditorFillPost.h（編集用の照らし込み = エディタ表示だけのポスト補正）の単体テスト。
// ヘッダオンリー。実行: ctest --output-on-failure

#include "renderer/EditorFillPost.h"

#include <cmath>
#include <cstdio>

using namespace dx12e;

namespace { int g_failures = 0, g_checks = 0; }

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace
{
bool Near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }

// ホラー想定のシーン設定
PostProcessSettings Horror()
{
    PostProcessSettings s;
    s.vignetteOn = true;  s.vignette = 0.85f;
    s.grainOn = true;     s.grain = 0.3f;
    s.saturationOn = true; s.saturation = 0.62f;
    s.contrastOn = true;  s.contrast = 1.15f;
    s.chromaticOn = true; s.chromatic = 0.1f;
    return s;
}
}

int main()
{
    // fill = 0 は不変
    {
        PostProcessSettings s = Horror();
        const PostProcessSettings before = s;
        ApplyEditorFillToPost(s, 0.0f);
        CHECK(s.vignetteOn && s.grainOn && s.chromaticOn);
        CHECK(Near(s.saturation, before.saturation, 0.0f));
        CHECK(Near(s.contrast, before.contrast, 0.0f));
        CHECK(!s.exposureOn && Near(s.exposure, 1.0f, 0.0f));
    }
    // fill > 0（従来モード）
    {
        const PostProcessSettings scene = Horror();
        PostProcessSettings s = scene;           // 描画用コピー
        ApplyEditorFillToPost(s, 0.35f);
        CHECK(!s.vignetteOn && !s.grainOn && !s.chromaticOn && !s.scanlineOn);
        CHECK(Near(s.saturation, 1.0f, 0.0f));
        CHECK(Near(s.contrast, 1.0f, 0.0f));
        CHECK(s.exposureOn && Near(s.exposure, 1.35f, 1e-5f));
        // 元のシーン設定（コピー元）は変わらない
        CHECK(scene.vignetteOn && scene.grainOn && scene.chromaticOn);
        CHECK(Near(scene.saturation, 0.62f, 0.0f) && Near(scene.contrast, 1.15f, 0.0f));
        CHECK(!scene.exposureOn && Near(scene.exposure, 1.0f, 0.0f));
    }
    // 元が exposureOn なら倍率を掛ける / 彩度・コントラストの上げ方向は保つ
    {
        PostProcessSettings s;
        s.exposureOn = true; s.exposure = 2.0f;
        s.saturationOn = true; s.saturation = 1.4f;
        s.contrastOn = true; s.contrast = 0.8f;
        ApplyEditorFillToPost(s, 1.0f);
        CHECK(Near(s.exposure, 4.0f, 1e-5f));
        CHECK(Near(s.saturation, 1.4f, 0.0f));
        CHECK(Near(s.contrast, 0.8f, 0.0f));
    }
    // 物理露出モード: evComp に +log2(1+fill)
    {
        PostProcessSettings s;
        s.exposureMode = 2; s.evComp = -1.0f;
        ApplyEditorFillToPost(s, 1.0f);
        CHECK(Near(s.evComp, 0.0f, 1e-5f));
        CHECK(!s.exposureOn);
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
