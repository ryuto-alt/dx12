#pragma once
// CsmCacheLogic.h — W2-C5 LS-04: CSM の静的キャッシュ（トロイダル・スクロール）の純関数。
//   ヘッダだけ（GPU / D3D 不要）。性質は tests/csm_cache_test.cpp が固定する。CsmStaticCache.cpp と Application 側はここの関数だけを使う。
//
//   座標の約束（カスケード c ごと）:
//     光の基底 R（右）/ D（下）/ L（光の進む向き）と、基準点 O（無効化のときに決めて固定）。
//     ワールド点 p のライト空間テクセル座標 = ( dot(p-O,R)/texel , dot(p-O,D)/texel )。texel [m] はカスケードごとに固定。
//     静的層のテクセル (px,py) は、ライト空間テクセル t を res で割った余り（トロイダル）。
//     originTexel = 窓の左上のライト空間テクセル。窓 = [origin, origin+res)。窓の外は有効な深度が無い。
//   D（右手系の「下」）を使うのは、画素行がそのままライト空間 y に比例するようにして、帯の矩形の計算から y の反転を消すため。

#include "core/Types.h"

#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace dx12e::csmcache
{

inline constexpr u32 kCascades            = 3;       // 静的層のカスケード数（Epic の動的 CSM と同じ）
inline constexpr f32 kLightDirDegrees     = 0.03f;   // これを超える光の方向の変化で全面を描き直す
inline constexpr f32 kSunStepDegrees      = 0.25f;   // 走る太陽（sunMode=1、High）の段階更新の刻み
inline constexpr u32 kStaticAfterFrames   = 120;     // 動かなくなってからこのフレーム数で静的層へ移る
inline constexpr u32 kCrossfadeFrames     = 8;       // 段階更新の新旧のクロスフェード
inline constexpr u32 kEpicFullPeriod      = 4;       // Epic の静的層の全面更新を何フレームに償却するか
inline constexpr u32 kScrollFullDivisor   = 4;       // |Δ| がこの解像度の 1/4 以上なら全面
inline constexpr f32 kWindowMargin        = 1.0f / 16.0f;   // 窓を動的カスケードの球より何割広く取るか（スクロールの遅れの余裕）
inline constexpr u32 kScrollStepDivisor   = 64;      // 目標の原点との差がこの解像度の 1/64 以上になってから動かす（帯を細かくしすぎない）

// ---- モード / 解像度 ----
inline constexpr u32 kModeOff = 0, kModeEpic = 1, kModeHigh = 2;

inline u32 FloorPow2(u32 v) { u32 p = 256; while (p * 2 <= v && p < 4096) p *= 2; return p; }
// 実効の解像度。Epic（1）= 1024（要求が 256 / 512 のときだけそれ）、High（2）= 4096（要求が 2048 以上のときだけそれ）。
inline u32 EffectiveRes(u32 mode, u32 requested)
{
    if (mode == kModeEpic) return (requested >= 256 && requested < 1024) ? FloorPow2(requested) : 1024u;
    if (mode == kModeHigh) return (requested >= 2048) ? FloorPow2(requested) : 4096u;
    return 0u;
}
// 静的層のバイト数（D16 × 3）。
inline u64 LayerBytes(u32 res) { return static_cast<u64>(res) * res * kCascades * 2u; }

// ---- 無効化 ----
enum class Invalidate : u8
{
    None = 0,
    ModeChanged,     // staticCacheMode が変わった
    ResChanged,      // 解像度が変わった
    SceneSwitch,     // シーンの切り替え
    LightDir,        // 光の方向が 0.03°超 変わった
    CascadeShape,    // 動的カスケードの球が窓に収まらなくなった / 大きく縮んだ
    ZRange,          // 静的な物の境界が固定の Z の範囲を出た
    GroupChanged,    // GPU インスタンス群（境界が分からない）が変わった
    Count
};
inline constexpr const char* InvalidateName(Invalidate r)
{
    switch (r)
    {
    case Invalidate::None:         return "none";
    case Invalidate::ModeChanged:  return "mode";
    case Invalidate::ResChanged:   return "res";
    case Invalidate::SceneSwitch:  return "scene";
    case Invalidate::LightDir:     return "lightDir";
    case Invalidate::CascadeShape: return "cascadeShape";
    case Invalidate::ZRange:       return "zRange";
    case Invalidate::GroupChanged: return "group";
    default:                       return "?";
    }
}

inline f32 AngleDegrees(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b)
{
    const f32 d = std::clamp(a.x * b.x + a.y * b.y + a.z * b.z, -1.0f, 1.0f);
    return std::acos(d) * (180.0f / 3.14159265358979f);
}

struct InvalidateInputs
{
    bool  haveState = false;           // 前回の状態がある（無ければ最初の構築）
    u32   modePrev = 0, modeNow = 0;
    u32   resPrev = 0, resNow = 0;
    int   scenePrev = 0, sceneNow = 0;
    DirectX::XMFLOAT3 lightPrev{0, -1, 0}, lightNow{0, -1, 0};   // 正規化済み
    bool  sunContinuous = false;       // sunMode=1（時刻で連続に動く太陽）
    bool  groupHashChanged = false;
};
// 全面無効化の理由。None = 無効化しない。光の方向の閾値は固定の太陽 0.03°、走る太陽は 0.25° の刻み。
inline Invalidate DecideInvalidate(const InvalidateInputs& in)
{
    if (!in.haveState) return Invalidate::None;   // 初回は「無効化」ではなく構築（呼び出し側が全面を描く）
    if (in.modePrev != in.modeNow) return Invalidate::ModeChanged;
    if (in.resPrev != in.resNow)   return Invalidate::ResChanged;
    if (in.scenePrev != in.sceneNow) return Invalidate::SceneSwitch;
    const f32 th = in.sunContinuous ? kSunStepDegrees : kLightDirDegrees;
    if (AngleDegrees(in.lightPrev, in.lightNow) > th) return Invalidate::LightDir;
    if (in.groupHashChanged) return Invalidate::GroupChanged;
    return Invalidate::None;
}

// Epic の静的層で走る太陽（sunMode=1）のときの全面の更新の開始条件。前の内容は読まれ続けるので、新しい内容が全部描けるまで古い内容を有効のまま持つ。
// 光の方向が閾値を超えて動き、前の更新が終わっていて（待ちが無い）、前の開始から kEpicFullPeriod フレーム以上たっていること。
//   High（段階更新）は thresholdDegrees = kSunStepDegrees（0.25°）、Epic は既定の 0.03°。
inline bool EpicRollingDue(f32 angleDegrees, u32 framesSinceLastStart, bool anyPending, f32 thresholdDegrees = kLightDirDegrees)
{
    return angleDegrees > thresholdDegrees && !anyPending && framesSinceLastStart >= kEpicFullPeriod;
}

// 動的カスケードの球の半径（now）が、保存した半径（cached）の窓に収まるか。広がったら無効化。極端に縮んだときも（無駄なので）無効化。
inline bool CascadeShapeOk(f32 cachedRadius, f32 nowRadius)
{
    if (!(cachedRadius > 0.0f) || !(nowRadius > 0.0f)) return false;
    return nowRadius <= cachedRadius * 1.0001f && nowRadius >= cachedRadius * 0.5f;
}

// ---- Z の範囲の固定 ----
struct ZRange { f32 zMin = 0.0f, zMax = 1.0f; };
// 静的な物の境界（光の向きの座標の最小 / 最大）から範囲を決める。余白は境界の幅の 10% と 1m の大きいほう。
inline ZRange FixZRange(f32 boundsMin, f32 boundsMax)
{
    if (!(boundsMax > boundsMin)) { boundsMin -= 1.0f; boundsMax += 1.0f; }
    const f32 pad = (std::max)((boundsMax - boundsMin) * 0.1f, 1.0f);
    return {boundsMin - pad, boundsMax + pad};
}
// 固定した範囲が今の境界を覆っているか。覆っていなければ無効化（カメラが動いただけでは境界は変わらない）。
inline bool ZRangeCovers(const ZRange& z, f32 boundsMin, f32 boundsMax)
{
    return boundsMin >= z.zMin && boundsMax <= z.zMax;
}

// ---- 窓 / スクロール ----
struct Int2 { int x = 0, y = 0; bool operator==(const Int2& o) const { return x == o.x && y == o.y; } };
struct RectI   // [x0,x1) × [y0,y1)
{
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool Empty() const { return x1 <= x0 || y1 <= y0; }
    i64  Area() const { return Empty() ? 0 : static_cast<i64>(x1 - x0) * (y1 - y0); }
    bool operator==(const RectI& o) const { return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1; }
};
// 静的層 1 枚の中の 1 つの描画片。px / py は画素（0..res）。kx / ky は「ライト空間テクセル = 画素 + k*res」の k（トロイダルの周回）。
struct Piece
{
    RectI px;
    int   kx = 0, ky = 0;
    bool operator==(const Piece& o) const { return px == o.px && kx == o.kx && ky == o.ky; }
};

inline int FloorDiv(int a, int b) { int q = a / b; return ((a % b) != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
inline int PosMod(int a, int b)   { const int m = a % b; return m < 0 ? m + b : m; }

// サンプル用の UV のオフセット（brief の offset_c）。窓の相対 UV（0..1）へ足して frac するとテクスチャの UV になる。
inline DirectX::XMFLOAT2 WrapOffset(Int2 origin, int res)
{
    return {static_cast<f32>(PosMod(origin.x, res)) / static_cast<f32>(res), static_cast<f32>(PosMod(origin.y, res)) / static_cast<f32>(res)};
}

// ライト空間テクセルの矩形（窓の座標）を、res の周回の境で割って「静的層の中の片」にする。矩形は窓（res 四方）の中にあること。
inline void SplitToPieces(const RectI& world, int res, std::vector<Piece>& out)
{
    if (world.Empty()) return;
    const int kx0 = FloorDiv(world.x0, res), kx1 = FloorDiv(world.x1 - 1, res);
    const int ky0 = FloorDiv(world.y0, res), ky1 = FloorDiv(world.y1 - 1, res);
    for (int ky = ky0; ky <= ky1; ++ky)
        for (int kx = kx0; kx <= kx1; ++kx)
        {
            const int tx0 = (std::max)(world.x0, kx * res), tx1 = (std::min)(world.x1, (kx + 1) * res);
            const int ty0 = (std::max)(world.y0, ky * res), ty1 = (std::min)(world.y1, (ky + 1) * res);
            Piece p;
            p.px = {tx0 - kx * res, ty0 - ky * res, tx1 - kx * res, ty1 - ky * res};
            p.kx = kx; p.ky = ky;
            if (!p.px.Empty()) out.push_back(p);
        }
}

enum class ScrollKind : u8 { None, Strips, Full };
struct ScrollPlan
{
    ScrollKind kind = ScrollKind::None;
    Int2 delta;
    std::vector<Piece> pieces;   // Strips のときだけ。新しく見えた L 字の 2 本の帯（周回で割った片）
    i64 texels = 0;              // 描き直す画素数（Full は res*res）
};
// 原点が old → now に動いたときの描き直し。|Δ| のどちらかが res/4 以上なら全面。同じなら何もしない。
inline ScrollPlan PlanScroll(Int2 oldOrigin, Int2 newOrigin, int res)
{
    ScrollPlan plan;
    plan.delta = {newOrigin.x - oldOrigin.x, newOrigin.y - oldOrigin.y};
    const int dx = plan.delta.x, dy = plan.delta.y;
    if (dx == 0 && dy == 0) return plan;
    if (std::abs(dx) >= res / static_cast<int>(kScrollFullDivisor) || std::abs(dy) >= res / static_cast<int>(kScrollFullDivisor))
    {
        plan.kind = ScrollKind::Full;
        plan.texels = static_cast<i64>(res) * res;
        return plan;
    }
    plan.kind = ScrollKind::Strips;
    const int nx = newOrigin.x, ny = newOrigin.y;
    // x の帯（窓の全高）
    RectI bx{0, 0, 0, 0};
    if (dx > 0)      bx = {nx + res - dx, ny, nx + res, ny + res};
    else if (dx < 0) bx = {nx, ny, nx - dx, ny + res};
    // y の帯（x の帯と重ならない幅）
    RectI by{0, 0, 0, 0};
    const int xl = (dx < 0) ? nx - dx : nx;          // x の帯を除いた左端
    const int xr = (dx > 0) ? nx + res - dx : nx + res;
    if (dy > 0)      by = {xl, ny + res - dy, xr, ny + res};
    else if (dy < 0) by = {xl, ny, xr, ny - dy};
    SplitToPieces(bx, res, plan.pieces);
    SplitToPieces(by, res, plan.pieces);
    plan.texels = bx.Area() + by.Area();
    return plan;
}

// 目標の原点（動的カスケードの中心をライト空間テクセルにしたもの）から、窓の原点を決める。
//   現在の原点が目標から res/64 未満しかずれていないときは動かさない（帯が毎フレーム 1 テクセルになるのを避ける）。
inline Int2 TargetOrigin(f32 centerTexX, f32 centerTexY, int res)
{
    return {static_cast<int>(std::floor(centerTexX)) - res / 2, static_cast<int>(std::floor(centerTexY)) - res / 2};
}
inline Int2 ScrollOrigin(Int2 current, Int2 target, int res)
{
    const int step = (std::max)(res / static_cast<int>(kScrollStepDivisor), 1);
    const bool moved = std::abs(target.x - current.x) >= step || std::abs(target.y - current.y) >= step;
    return moved ? target : current;
}
// 窓の相対 UV の有効範囲。窓の縁から inset テクセル内側。
inline bool InWindow(f32 relU, f32 relV, f32 insetTexels, int res)
{
    const f32 e = insetTexels / static_cast<f32>(res);
    return relU >= e && relU <= 1.0f - e && relV >= e && relV <= 1.0f - e;
}

// ---- 汚れた矩形 ----
// 球（ワールド）をライト空間テクセルの矩形へ（1 テクセルの余裕つき）。
inline RectI SphereToTexelRect(f32 cx, f32 cy, f32 radiusTex)
{
    return {static_cast<int>(std::floor(cx - radiusTex)) - 1, static_cast<int>(std::floor(cy - radiusTex)) - 1,
            static_cast<int>(std::ceil(cx + radiusTex)) + 1, static_cast<int>(std::ceil(cy + radiusTex)) + 1};
}
inline RectI Intersect(const RectI& a, const RectI& b)
{
    return {(std::max)(a.x0, b.x0), (std::max)(a.y0, b.y0), (std::min)(a.x1, b.x1), (std::min)(a.y1, b.y1)};
}
inline RectI Union(const RectI& a, const RectI& b)
{
    if (a.Empty()) return b;
    if (b.Empty()) return a;
    return {(std::min)(a.x0, b.x0), (std::min)(a.y0, b.y0), (std::max)(a.x1, b.x1), (std::max)(a.y1, b.y1)};
}
inline bool Overlaps(const RectI& a, const RectI& b) { return !Intersect(a, b).Empty(); }
// 窓へ切り詰めた汚れ矩形を、描き直しの片にする。
inline void DirtyToPieces(const RectI& dirty, Int2 origin, int res, std::vector<Piece>& out)
{
    const RectI window{origin.x, origin.y, origin.x + res, origin.y + res};
    SplitToPieces(Intersect(dirty, window), res, out);
}

// ---- 行列 ----
struct Basis
{
    DirectX::XMFLOAT3 R, D, L;   // 右 / 下 / 光の進む向き（互いに直交、右手系ではなく R x D = L の左手系でもよい。内積しか使わない）
};
// 光の向きから基底を作る。up が光とほぼ平行なら代わりの軸を使う。
inline Basis MakeBasis(const DirectX::XMFLOAT3& lightDir)
{
    using namespace DirectX;
    const XMVECTOR l = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMVECTOR up = XMVectorSet(0, 1, 0, 0);
    if (std::fabs(XMVectorGetX(XMVector3Dot(l, up))) > 0.99f) up = XMVectorSet(0, 0, 1, 0);
    const XMVECTOR r = XMVector3Normalize(XMVector3Cross(up, l));
    const XMVECTOR d = XMVector3Normalize(XMVector3Cross(l, r));   // 光に垂直で、up の反対側（下）
    Basis b;
    XMStoreFloat3(&b.R, r); XMStoreFloat3(&b.D, d); XMStoreFloat3(&b.L, l);
    return b;
}
inline f32 Dot3(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// 点 p のライト空間テクセル座標（x, y）と光の向きの距離 z[m]。
struct LightTexel { f32 x, y, z; };
inline LightTexel ToLightTexel(const Basis& b, const DirectX::XMFLOAT3& O, const DirectX::XMFLOAT3& p, f32 texel)
{
    const DirectX::XMFLOAT3 d{p.x - O.x, p.y - O.y, p.z - O.z};
    return {Dot3(d, b.R) / texel, Dot3(d, b.D) / texel, Dot3(d, b.L)};
}

// 1 カスケードの描画 / サンプル用の viewProj（行優先、world*VP 用。非転置）。
//   shift = 画素 0 に当たるライト空間テクセル。サンプル用は窓の原点、描画の片は (kx*res, ky*res)。
//   NDC: x = 2*(tx - shift.x)/res - 1、y = 1 - 2*(ty - shift.y)/res（画素行が ty に比例）、z = (lz - zMin)/(zMax - zMin)。
inline DirectX::XMFLOAT4X4 BuildViewProj(const Basis& b, const DirectX::XMFLOAT3& O, f32 texel, int res, Int2 shift, const ZRange& z)
{
    using namespace DirectX;
    const f32 inv = 1.0f / texel;
    const f32 k   = 2.0f / static_cast<f32>(res);
    const f32 iz  = 1.0f / (z.zMax - z.zMin);
    const f32 oR = Dot3(O, b.R), oD = Dot3(O, b.D), oL = Dot3(O, b.L);
    // ライト空間テクセル (tx, ty, lz) = p · (R/t, D/t, L) - (O·R/t, O·D/t, O·L)
    XMFLOAT4X4 m{};
    m._11 = b.R.x * inv * k;   m._12 = -b.D.x * inv * k;  m._13 = b.L.x * iz;  m._14 = 0.0f;
    m._21 = b.R.y * inv * k;   m._22 = -b.D.y * inv * k;  m._23 = b.L.y * iz;  m._24 = 0.0f;
    m._31 = b.R.z * inv * k;   m._32 = -b.D.z * inv * k;  m._33 = b.L.z * iz;  m._34 = 0.0f;
    m._41 = (-oR * inv - static_cast<f32>(shift.x)) * k - 1.0f;
    m._42 = -((-oD * inv - static_cast<f32>(shift.y)) * k) + 1.0f;
    m._43 = (-oL - z.zMin) * iz;
    m._44 = 1.0f;
    return m;
}
// 描画の片を NDC の矩形で絞ったカリング用の viewProj（片の外の caster を落とすための錐台）。
//   piece の画素矩形 [x0,x1)×[y0,y1) が NDC の [-1,1] 全体に広がるよう、vp の後ろへスケール / オフセットを掛ける。
inline DirectX::XMFLOAT4X4 BuildPieceCullViewProj(const DirectX::XMFLOAT4X4& vp, const RectI& px, int res)
{
    using namespace DirectX;
    const f32 fres = static_cast<f32>(res);
    // 画素 → NDC: nx = 2*x/res - 1、ny = 1 - 2*y/res
    const f32 nx0 = 2.0f * px.x0 / fres - 1.0f, nx1 = 2.0f * px.x1 / fres - 1.0f;
    const f32 ny0 = 1.0f - 2.0f * px.y1 / fres, ny1 = 1.0f - 2.0f * px.y0 / fres;   // ny0 < ny1
    const f32 sx = 2.0f / (nx1 - nx0), sy = 2.0f / (ny1 - ny0);
    const f32 ox = -(nx0 + nx1) / (nx1 - nx0), oy = -(ny0 + ny1) / (ny1 - ny0);
    XMMATRIX s = XMMatrixSet(sx, 0, 0, 0,   0, sy, 0, 0,   0, 0, 1, 0,   ox, oy, 0, 1);
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, XMLoadFloat4x4(&vp) * s);
    return out;
}

// ---- クロスフェード / 償却 ----
// 新しい層の重み（0 → 1 に単調）。elapsed = 段階更新が始まってからのフレーム数。
inline f32 CrossfadeWeight(u32 elapsed, u32 total = kCrossfadeFrames)
{
    if (total == 0 || elapsed >= total) return 1.0f;
    const f32 t = static_cast<f32>(elapsed) / static_cast<f32>(total);
    return t * t * (3.0f - 2.0f * t);
}
// 1 フレームに全面を描き直すカスケードは 1 本まで。待ちの mask の最小の番号を返す（無ければ kCascades）。
inline u32 PickFullRedrawCascade(u32 pendingMask, u32 frame)
{
    // 近いほう（番号の小さいほう）を優先するが、同じ番号が続けて飢えないよう、先頭を frame で回す。
    for (u32 i = 0; i < kCascades; ++i)
    {
        const u32 c = (i + frame) % kCascades;
        if (pendingMask & (1u << c)) return c;
    }
    return kCascades;
}

// ---- 静的 / 動的の振り分け ----
// 静的層へ移す条件: 静的な不透明（RT の IsRaytracedItem と同じ。ただしスキンド・ノードアニメ・動いた物は除く）で、
// 最後に動いてから kStaticAfterFrames 以上。
inline bool IsStaticCaster(bool staticOpaque, u32 framesSinceMoved)
{
    return staticOpaque && framesSinceMoved >= kStaticAfterFrames;
}
// GPU インスタンス群の振り分け。moved は「前フレームから動いた」だけなので、描画より遅い更新（固定ステップの物理など）で
// moved が true / false を行き来しても静的に混ざらないよう、個々の物と同じ 120 フレームのヒステリシスを通す。
// framesSinceChange = moved が最後に true だった、またはワールド / 内容のハッシュが最後に変わってからのフレーム数。
inline bool IsStaticGroup(bool movedNow, u32 framesSinceChange)
{
    return !movedNow && framesSinceChange >= kStaticAfterFrames;
}

} // namespace dx12e::csmcache
