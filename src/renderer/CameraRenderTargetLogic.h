#pragma once
// ===========================================================================
// カメラのレンダーターゲット（CameraRenderTarget）の純ロジック。GPU にも entt にも依存しない。
//   ・材質のテクスチャパス "rt:<name>" の解析
//   ・カメラ側の要求（名前 / 大きさ / 有効 / 間引き）→ 固定本数のスロットへの割当（安定割当・上限・重複）
//   ・「N フレームに 1 回描く」の判定
// GPU 資源の確保 / 解放は CameraRenderTargets.{h,cpp}。テストは tests/camera_render_target_test.cpp。
// ===========================================================================
#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "core/Types.h"

namespace dx12e::camrt
{

constexpr u32 kMaxTargets = 8;     // 同時に持てるレンダーターゲットの上限（要件は 4 本以上）
constexpr u32 kMinSize    = 8;
constexpr u32 kMaxSize    = 2048;
constexpr u32 kMaxEvery   = 3600;  // N フレームに 1 回の上限（1 分ぶん。0 や極端な値の丸め）

// 材質のテクスチャパスが "rt:<名前>" か。名前（前後の空白は無視）が空なら false。
inline bool ParseRef(const std::string& path, std::string* nameOut = nullptr)
{
    if (path.size() < 4 || path.compare(0, 3, "rt:") != 0) return false;
    size_t b = 3, e = path.size();
    while (b < e && (path[b] == ' ' || path[b] == '\t')) ++b;
    while (e > b && (path[e - 1] == ' ' || path[e - 1] == '\t')) --e;
    if (b >= e) return false;
    if (nameOut) *nameOut = path.substr(b, e - b);
    return true;
}

inline u32 ClampSize(u32 v) { return std::clamp(v, kMinSize, kMaxSize); }
inline u32 ClampEvery(u32 v) { return std::clamp(v, 1u, kMaxEvery); }

// カメラ 1 台ぶんの要求。
struct Request
{
    std::string name;
    u32  width = 512, height = 384;
    bool enabled = true;
    u32  every = 1;
    u32  owner = 0;          // 呼び出し側の識別子（entity id など。ここでは意味を持たない）
};

struct SlotState
{
    bool        used = false;
    std::string name;
    u32         width = 0, height = 0;
};

// 割当の結果。slotOfRequest[i] = 要求 i が入ったスロット（-1 = 入れなかった: 名前が空 / 重複 / 上限超え）。
struct Plan
{
    std::vector<int> slotOfRequest;
    std::vector<u32> toCreate;    // 新しく確保する（資源を作る）スロット
    std::vector<u32> toResize;    // 同じ名前のまま大きさが変わったので作り直すスロット
    std::vector<u32> toFree;      // どの要求にも使われなくなったので解放するスロット
    u32 dropped = 0;              // 上限超えで入れなかった要求の数（重複・空名は数えない）
};

// 要求列をスロット（kMaxTargets 本）へ割り当てる。
//  ・同じ名前の要求が複数あれば最初の 1 つだけが取る（残りは -1）。
//  ・既存スロットは同じ名前なら同じ番号を保つ（毎フレーム呼んでも資源が動かない）。
//  ・上限を超えるなら、有効（enabled）な要求を先に入れる（止めているカメラが動いているカメラを押し出さない）。
inline Plan MakePlan(const std::array<SlotState, kMaxTargets>& cur, const std::vector<Request>& reqs)
{
    Plan p;
    p.slotOfRequest.assign(reqs.size(), -1);

    // 有効な要求を先に、同順位では元の順で。
    std::vector<size_t> order;
    order.reserve(reqs.size());
    for (size_t i = 0; i < reqs.size(); ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return reqs[a].enabled && !reqs[b].enabled;
    });

    std::array<bool, kMaxTargets> taken{};
    std::vector<std::string> seen;
    // まず既存スロットと同名の要求へ同じ番号を割る（安定割当）。
    std::vector<size_t> pending;
    for (size_t oi : order)
    {
        const Request& r = reqs[oi];
        if (r.name.empty()) continue;
        if (std::find(seen.begin(), seen.end(), r.name) != seen.end()) continue;   // 重複
        seen.push_back(r.name);
        int found = -1;
        for (u32 s = 0; s < kMaxTargets; ++s)
            if (cur[s].used && !taken[s] && cur[s].name == r.name) { found = static_cast<int>(s); break; }
        if (found >= 0) { p.slotOfRequest[oi] = found; taken[static_cast<size_t>(found)] = true; }
        else pending.push_back(oi);
    }
    // 残りは空きスロットへ。
    for (size_t oi : pending)
    {
        int slot = -1;
        for (u32 s = 0; s < kMaxTargets; ++s)
            if (!taken[s]) { slot = static_cast<int>(s); break; }
        if (slot < 0) { ++p.dropped; continue; }
        p.slotOfRequest[oi] = slot;
        taken[static_cast<size_t>(slot)] = true;
    }

    for (u32 s = 0; s < kMaxTargets; ++s)
    {
        if (!taken[s]) { if (cur[s].used) p.toFree.push_back(s); continue; }
        // このスロットへ入った要求
        for (size_t i = 0; i < reqs.size(); ++i)
        {
            if (p.slotOfRequest[i] != static_cast<int>(s)) continue;
            if (!cur[s].used) p.toCreate.push_back(s);
            else if (cur[s].width != ClampSize(reqs[i].width) || cur[s].height != ClampSize(reqs[i].height))
                p.toResize.push_back(s);
            break;
        }
    }
    return p;
}

// 「N フレームに 1 回描く」。counter はスロットごとに持つ（初回は必ず描く）。無効のときは進めない。
inline bool ShouldRender(bool enabled, u32 every, u32& counter)
{
    if (!enabled) return false;
    const u32 n = ClampEvery(every);
    const bool now = (counter % n) == 0;
    ++counter;
    return now;
}

} // namespace dx12e::camrt
