#pragma once

// 起動画面の表題欄（図番・版情報の行・シーン名）を --splash-selftest が読むための検査専用の写し。
// スプラッシュのスレッドが組み立てた値のコピーを、SetTestNoShow(true) のときだけ置く（本番では何も置かない・外へ出さない）。
// SplashScreen.h（凍結）には口を足さず、定義は SplashScreen.cpp に置く。

#include <string>
#include <vector>

namespace dx12e::splash
{

struct TitleBlockSnapshot
{
    bool valid = false;
    std::wstring drawingNo;                // 例: UN-3.0.1
    std::vector<std::wstring> verLines;    // [0] ビルド / [1] GPU 行 / [2] 前回
    std::wstring sceneName;
    std::wstring adapterName;
    bool warp = false;
    double driverQueryMs = 0.0;
};

// valid=false は「まだスプラッシュのスレッドが置いていない / 検査用でない」
TitleBlockSnapshot GetTitleBlockSnapshotForTest();

} // namespace dx12e::splash
