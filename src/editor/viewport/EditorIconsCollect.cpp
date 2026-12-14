#include "editor/viewport/EditorIconsCollect.h"

#include <algorithm>
#include <cmath>

#include "ecs/components/AudioSource.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/EditorMarkers.h"
#include "ecs/components/Lights.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/ParticleEmitter.h"
#include "ecs/components/ReflectionProbe.h"
#include "ecs/components/Transform.h"
#include "ecs/components/Trigger.h"
#include <entt/entt.hpp>
#include "ecs/EditorFlags.h"
#include "editor/EditorContext.h"
#include "editor/EditorTheme.h"
#include "editor/ScenePick.h"
#include "editor/ThemeGraphite.gen.h"
#include "editor/viewport/ViewportIcons.gen.h"
#include "renderer/Mesh.h"

using namespace DirectX;

namespace dx12e::editoricons
{
namespace
{
using V3 = XMFLOAT3;

uint32_t Pack(const ImVec4& c, float aMul = 1.0f) { return PackColor(c.x, c.y, c.z, c.w * aMul); }

struct Builder
{
    std::vector<IconInstance>& icons;
    std::vector<LineInstance>& lines;
    CollectStats& st;
    float wThin, wThick;

    void Icon(const V3& p, int cell, uint32_t color, bool selected)
    {
        if (icons.size() >= EditorIconsDraw::kMaxIcons) return;
        IconInstance i{};
        i.center[0] = p.x; i.center[1] = p.y; i.center[2] = p.z;
        i.cell = static_cast<uint32_t>(cell);
        i.color = color;
        i.flags = selected ? IconInstance::kFlagSelected : 0u;
        i.scale = 1.0f;
        icons.push_back(i);
        ++st.icons;
    }

    void Seg(const V3& a, const V3& b, uint32_t color, float width, float s0 = 0.0f, float period = 0.0f, float duty = 0.6f)
    {
        if (lines.size() >= EditorIconsDraw::kMaxLines) return;
        LineInstance l{};
        l.p0[0] = a.x; l.p0[1] = a.y; l.p0[2] = a.z; l.s0 = s0;
        l.p1[0] = b.x; l.p1[1] = b.y; l.p1[2] = b.z;
        const float len = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) + (b.z - a.z) * (b.z - a.z));
        l.s1 = s0 + len;
        l.color = color; l.widthPx = width; l.period = period; l.duty = duty;
        lines.push_back(l);
        ++st.lineSegments;
    }

    // 円（中心 c、面を張る 2 軸 u / v の単位ベクトル、半径 r）。破線のときは累積の長さを持ち回る。
    void Circle(const V3& c, const V3& u, const V3& v, float r, uint32_t color, float width, int n = 64, float period = 0.0f, float duty = 0.6f)
    {
        float s = 0.0f;
        V3 prev{c.x + u.x * r, c.y + u.y * r, c.z + u.z * r};
        const float step = XM_2PI / static_cast<float>(n);
        for (int i = 1; i <= n; ++i)
        {
            const float a = step * static_cast<float>(i);
            const float cs = std::cos(a) * r, sn = std::sin(a) * r;
            const V3 p{c.x + u.x * cs + v.x * sn, c.y + u.y * cs + v.y * sn, c.z + u.z * cs + v.z * sn};
            Seg(prev, p, color, width, s, period, duty);
            s += std::sqrt((p.x - prev.x) * (p.x - prev.x) + (p.y - prev.y) * (p.y - prev.y) + (p.z - prev.z) * (p.z - prev.z));
            prev = p;
        }
    }

    void Sphere3(const V3& c, float r, uint32_t color, float width, int n = 48)
    {
        Circle(c, {1, 0, 0}, {0, 0, 1}, r, color, width, n);
        Circle(c, {1, 0, 0}, {0, 1, 0}, r, color, width, n);
        Circle(c, {0, 1, 0}, {0, 0, 1}, r, color, width, n);
    }

    void BoxEdges(const V3 p[8], const int e[12][2], uint32_t color, float width, float period = 0.0f)
    {
        for (int i = 0; i < 12; ++i) Seg(p[e[i][0]], p[e[i][1]], color, width, 0.0f, period);
    }

    // 範囲 = 「真下の地面に投影した円」（final の viewportRules.ranges）。球 ∩ 地面の円（半径 √(r² − h²)）+ 垂線。
    // 地面が範囲の外（h >= r）のときは、光源の高さの水平の円を薄く出して範囲の大きさが読めるようにする。
    // 半径 1 つ = 実線、2 つ = 内側実線 + 外側破線（dashedRing）。垂線は常に点線。
    void GroundRange(const V3& c, float radius, float groundY, uint32_t color, float width, bool dashedRing = false, bool plumb = true)
    {
        if (!(radius > 0.0f)) return;
        const float h = std::fabs(c.y - groundY);
        const float ringPeriod = dashedRing ? 0.5f : 0.0f;
        if (h < radius)
        {
            const float rr = std::sqrt(radius * radius - h * h);
            Circle({c.x, groundY, c.z}, {1, 0, 0}, {0, 0, 1}, rr, color, width, 64, ringPeriod, 0.6f);
        }
        else
        {
            Circle(c, {1, 0, 0}, {0, 0, 1}, radius, color, width, 64, ringPeriod, 0.6f);
        }
        if (plumb && h > 0.05f) Seg(c, {c.x, groundY, c.z}, color, width, 0.0f, 0.25f, 0.5f);   // 垂線（点線）
    }

    void Arrow(const V3& o, const V3& dir, float len, uint32_t color, float width, float headLen = 0.35f, float headR = 0.12f)
    {
        XMVECTOR d = XMVector3Normalize(XMLoadFloat3(&dir));
        const XMVECTOR O = XMLoadFloat3(&o);
        const XMVECTOR tip = O + d * len;
        V3 tipF; XMStoreFloat3(&tipF, tip);
        Seg(o, tipF, color, width);
        XMVECTOR up = XMVectorSet(0, 1, 0, 0);
        if (std::fabs(XMVectorGetX(XMVector3Dot(d, up))) > 0.99f) up = XMVectorSet(1, 0, 0, 0);
        const XMVECTOR p1 = XMVector3Normalize(XMVector3Cross(d, up));
        const XMVECTOR p2 = XMVector3Cross(d, p1);
        const XMVECTOR base = tip - d * headLen;
        for (const XMVECTOR& pv : {p1, p2})
        {
            V3 h1, h2;
            XMStoreFloat3(&h1, base + pv * headR);
            XMStoreFloat3(&h2, base - pv * headR);
            Seg(tipF, h1, color, width);
            Seg(tipF, h2, color, width);
        }
    }
};

V3 WorldPos(const entt::registry& reg, entt::entity e, const Transform& tf)
{
    if (tf.parent != entt::null && reg.valid(tf.parent))
    {
        V3 p; XMStoreFloat3(&p, ComputeWorldMatrix(reg, e).r[3]);
        return p;
    }
    return tf.position;
}

XMFLOAT4 CameraQuat(const Transform& tf)
{
    if (tf.useQuaternion) return tf.quaternion;
    XMFLOAT4 q;
    XMStoreFloat4(&q, XMQuaternionRotationRollPitchYaw(XMConvertToRadians(tf.rotation.x), XMConvertToRadians(tf.rotation.y), XMConvertToRadians(tf.rotation.z)));
    return q;
}

void Frustum(Builder& b, const V3& pos, const XMFLOAT4& quat, float fovDeg, float farClip, bool ortho, float orthoSize, uint32_t color)
{
    const float nearDraw = 0.3f, farDraw = (std::min)(farClip, 6.0f), aspect = 16.0f / 9.0f;
    float hn, wn, hf, wf;
    if (ortho) { hn = hf = orthoSize; wn = wf = orthoSize * aspect; }
    else
    {
        const float t = std::tan(XMConvertToRadians(fovDeg) * 0.5f);
        hn = t * nearDraw; wn = hn * aspect; hf = t * farDraw; wf = hf * aspect;
    }
    const XMMATRIX rot = XMMatrixRotationQuaternion(XMLoadFloat4(&quat));
    const XMVECTOR R = rot.r[0], U = rot.r[1], F = rot.r[2], P = XMLoadFloat3(&pos);
    V3 n[4], f[4];
    const float sx[4] = {-1, 1, 1, -1}, sy[4] = {1, 1, -1, -1};
    for (int i = 0; i < 4; ++i)
    {
        XMStoreFloat3(&n[i], P + F * nearDraw + U * (hn * sy[i]) + R * (wn * sx[i]));
        XMStoreFloat3(&f[i], P + F * farDraw + U * (hf * sy[i]) + R * (wf * sx[i]));
    }
    for (int i = 0; i < 4; ++i)
    {
        b.Seg(n[i], n[(i + 1) % 4], color, b.wThin);
        b.Seg(f[i], f[(i + 1) % 4], color, b.wThin);
        b.Seg(n[i], f[i], color, b.wThin);
    }
    // 視点から錐台の近面の角へ（カメラの位置がわかるように）
    for (int i = 0; i < 4; ++i) b.Seg(pos, n[i], color, b.wThin, 0.0f, 0.25f, 0.5f);
}
} // namespace

float ScreenDist2(const CollectView& v, const XMFLOAT3& p, float sx, float sy)
{
    const XMMATRIX vp = XMLoadFloat4x4(&v.viewProj);
    const XMVECTOR clip = XMVector4Transform(XMVectorSet(p.x, p.y, p.z, 1.0f), vp);
    const float cw = XMVectorGetW(clip);
    if (cw <= 1e-4f) return -1.0f;
    const float x = v.vpLeft + (XMVectorGetX(clip) / cw * 0.5f + 0.5f) * v.vpW;
    const float y = v.vpTop + (0.5f - XMVectorGetY(clip) / cw * 0.5f) * v.vpH;
    return (x - sx) * (x - sx) + (y - sy) * (y - sy);
}

void CollectIconsAndLines(entt::registry& reg, const EditorContext& ctx, entt::entity viewThroughCamera, const CollectView& view,
                          std::vector<IconInstance>& icons, std::vector<LineInstance>& lines, CollectStats& st)
{
    namespace gg = dx12e::theme::gg;
    namespace th = dx12e::theme;
    namespace vi = dx12e::vpicons;
    st = CollectStats{};
    icons.clear(); lines.clear();
    Builder b{icons, lines, st, kStrokeLogical * view.dpi, kStrokeThickLogical * view.dpi};

    const bool hideActive = !ctx.isPlaying && eflags::AnyOf<EditorHidden>(reg);
    const uint32_t cNeutral = Pack(gg::kViewport.icon);
    const uint32_t cLight   = Pack(th::TypeLight);
    const uint32_t cCamera  = Pack(th::TypeCamera);
    const uint32_t cCamOff  = Pack(gg::kViewport.iconDim);
    const uint32_t cAudio   = Pack(th::TypeAudio);
    const uint32_t cPhysics = Pack(th::TypePhysics);
    const uint32_t cRange   = Pack(gg::kViewport.lightRange);
    const uint32_t cFrustum = Pack(gg::kViewport.frustum);
    const uint32_t cAudioR  = Pack(gg::kViewport.audioRange);
    const uint32_t cColl    = Pack(gg::kViewport.collider);

    std::vector<std::pair<size_t, entt::entity>> iconOwner;   // icons[i] の持ち主（ホバーの付与用）
    auto addIcon = [&](entt::entity e, const V3& p, int cell, uint32_t color)
    {
        const size_t before = icons.size();
        b.Icon(p, cell, color, ctx.IsSelected(e));
        if (icons.size() != before) iconOwner.emplace_back(before, e);
    };
    auto skip = [&](entt::entity e) { return hideActive && eflags::IsHidden(reg, e); };

    // --- Camera ---
    for (auto [e, tf, cam] : reg.view<const Transform, const CameraComponent>().each())
    {
        if (skip(e)) continue;
        const bool selected = ctx.IsSelected(e);
        const V3 p = WorldPos(reg, e, tf);
        const XMFLOAT4 q = CameraQuat(tf);
        if (e != viewThroughCamera) { ++st.cameraIcons; addIcon(e, p, vi::kVpIcon_i_cam, cam.isActive ? cCamera : cCamOff); }
        const bool pausedActive = ctx.paused && cam.isActive && !selected;
        if ((selected || pausedActive) && e != viewThroughCamera)
        {
            ++st.frustums;
            const float farVis = pausedActive ? (std::min)(cam.farClip, 6.0f) : cam.farClip;
            Frustum(b, p, q, cam.fovDegrees, farVis, cam.projection == CameraProjection::Orthographic, cam.orthoSize, cFrustum);
        }
    }
    // --- DirectionalLight ---
    for (auto [e, tf, dl] : reg.view<const Transform, const DirectionalLight>().each())
    {
        if (skip(e)) continue;
        const V3 p = WorldPos(reg, e, tf);
        addIcon(e, p, vi::kVpIcon_vp_sun, cLight);
        if (ctx.IsSelected(e))
        {
            b.Arrow(p, dl.direction, 2.0f, cRange, b.wThick);
            XMVECTOR d = XMVector3Normalize(XMLoadFloat3(&dl.direction));
            XMVECTOR up = XMVectorSet(0, 1, 0, 0);
            if (std::fabs(XMVectorGetX(XMVector3Dot(d, up))) > 0.99f) up = XMVectorSet(1, 0, 0, 0);
            const XMVECTOR s = XMVector3Normalize(XMVector3Cross(d, up));
            for (float off : {-0.6f, 0.6f})
            {
                V3 a, c;
                XMStoreFloat3(&a, XMLoadFloat3(&p) + s * off);
                XMStoreFloat3(&c, XMLoadFloat3(&p) + s * off + d * 1.2f);
                b.Seg(a, c, cRange, b.wThin, 0.0f, 0.25f, 0.6f);
            }
        }
    }
    // --- PointLight ---
    for (auto [e, tf, pl] : reg.view<const Transform, const PointLight>().each())
    {
        if (skip(e)) continue;
        const V3 p = WorldPos(reg, e, tf);
        addIcon(e, p, vi::kVpIcon_vp_bulb, cLight);   // 電球（i-light は太陽の形で、平行光源と区別が付かない）
        if (ctx.IsSelected(e)) b.GroundRange(p, (std::min)(pl.range, 200.0f), view.groundY, cRange, b.wThin);
    }
    // --- SpotLight ---
    for (auto [e, tf, sl] : reg.view<const Transform, const SpotLight>().each())
    {
        if (skip(e)) continue;
        const V3 p = WorldPos(reg, e, tf);
        addIcon(e, p, vi::kVpIcon_vp_spot, cLight);
        if (!ctx.IsSelected(e)) continue;
        const float len = (std::min)(sl.range, 20.0f);
        const XMVECTOR d = XMVector3Normalize(XMLoadFloat3(&sl.direction));
        XMVECTOR up = XMVectorSet(0, 1, 0, 0);
        if (std::fabs(XMVectorGetX(XMVector3Dot(d, up))) > 0.99f) up = XMVectorSet(1, 0, 0, 0);
        const XMVECTOR u = XMVector3Normalize(XMVector3Cross(d, up));
        const XMVECTOR v = XMVector3Cross(d, u);
        V3 end, uu, vv;
        XMStoreFloat3(&end, XMLoadFloat3(&p) + d * len);
        XMStoreFloat3(&uu, u); XMStoreFloat3(&vv, v);
        const float rOut = len * std::tan(XMConvertToRadians((std::min)(sl.outerConeDeg, 89.0f)));
        const float rIn  = len * std::tan(XMConvertToRadians((std::min)(sl.innerConeDeg, 89.0f)));
        b.Circle(end, uu, vv, rOut, cRange, b.wThin, 48);
        b.Circle(end, uu, vv, rIn, cRange, b.wThin, 48, 0.3f, 0.5f);
        for (int i = 0; i < 4; ++i)
        {
            const float a = XM_PIDIV2 * static_cast<float>(i);
            V3 rim;
            XMStoreFloat3(&rim, XMLoadFloat3(&end) + u * (std::cos(a) * rOut) + v * (std::sin(a) * rOut));
            b.Seg(p, rim, cRange, b.wThin);
        }
        b.Seg(p, end, cRange, b.wThin, 0.0f, 0.4f, 0.6f);
        const float gh = std::fabs(p.y - view.groundY);
        if (gh > 0.05f) b.Seg(p, {p.x, view.groundY, p.z}, cRange, b.wThin, 0.0f, 0.5f, 0.6f);   // 垂線
    }
    // --- AudioSource ---
    for (auto [e, tf, as] : reg.view<const Transform, const AudioSource>().each())
    {
        if (skip(e)) continue;
        const V3 p = WorldPos(reg, e, tf);
        addIcon(e, p, vi::kVpIcon_i_audio, cAudio);
        if (ctx.IsSelected(e) && as.spatial)
        {
            // 半径が 2 つ: 内側（minDistance）実線 + 外側（maxDistance）破線。どちらも真下の地面へ投影した円。
            b.GroundRange(p, (std::min)(as.maxDistance, 200.0f), view.groundY, cAudioR, b.wThin, true, true);
            if (as.minDistance > 0.0f && as.minDistance < as.maxDistance) b.GroundRange(p, (std::min)(as.minDistance, 200.0f), view.groundY, cAudioR, b.wThin, false, false);
        }
    }
    // --- ParticleEmitter ---
    for (auto [e, tf, pe] : reg.view<const Transform, const ParticleEmitter>().each())
    {
        (void)pe;
        if (skip(e)) continue;
        addIcon(e, WorldPos(reg, e, tf), vi::kVpIcon_i_particle, cNeutral);   // エフェクトは無彩色（kind.vfx は作らない）
    }
    // --- Trigger ---
    for (auto [e, tf, tr] : reg.view<const Transform, const Trigger>().each())
    {
        if (skip(e)) continue;
        const V3 w = WorldPos(reg, e, tf);
        const V3 c{w.x + tr.offset.x, w.y + tr.offset.y, w.z + tr.offset.z};
        addIcon(e, w, vi::kVpIcon_vp_trigger, cPhysics);   // アイコンは ScenePick の当たり（Transform 原点）と同じ位置。範囲線だけ offset を含む
        if (!ctx.IsSelected(e)) continue;
        if (tr.shape == static_cast<int>(TriggerShape::Sphere))
        {
            const float sc = (std::max)((std::max)(tf.scale.x, tf.scale.y), tf.scale.z);
            b.Sphere3(c, tr.radius * sc, cColl, b.wThin);
        }
        else
        {
            const float hx = tr.halfExtents.x * tf.scale.x, hy = tr.halfExtents.y * tf.scale.y, hz = tr.halfExtents.z * tf.scale.z;
            const V3 p[8] = {{c.x - hx, c.y - hy, c.z - hz}, {c.x + hx, c.y - hy, c.z - hz}, {c.x + hx, c.y - hy, c.z + hz}, {c.x - hx, c.y - hy, c.z + hz},
                             {c.x - hx, c.y + hy, c.z - hz}, {c.x + hx, c.y + hy, c.z - hz}, {c.x + hx, c.y + hy, c.z + hz}, {c.x - hx, c.y + hy, c.z + hz}};
            const int ed[12][2] = {{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}};
            b.BoxEdges(p, ed, cColl, b.wThin);
        }
    }
    // --- Decal ---
    for (auto [e, tf, dc] : reg.view<const Transform, const DecalComponent>().each())
    {
        (void)dc;
        if (skip(e)) continue;
        const XMMATRIX world = tf.parent != entt::null && reg.valid(tf.parent) ? ComputeWorldMatrix(reg, e) : tf.GetWorldMatrix();
        V3 top;
        XMStoreFloat3(&top, XMVector3TransformCoord(XMVectorSet(0.0f, 0.5f, 0.0f, 1.0f), world));
        V3 origin;
        XMStoreFloat3(&origin, world.r[3]);
        addIcon(e, origin, vi::kVpIcon_vp_decal, cNeutral);   // ScenePick の当たり（Transform 原点）と同じ位置
        if (!ctx.IsSelected(e)) continue;
        V3 p[8];
        for (int i = 0; i < 8; ++i)
            XMStoreFloat3(&p[i], XMVector3TransformCoord(XMVectorSet((i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f, 1.0f), world));
        const int ed[12][2] = {{0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7}};
        b.BoxEdges(p, ed, cNeutral, b.wThin);
        V3 dirDown;
        XMStoreFloat3(&dirDown, XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f), world)));
        b.Arrow(top, dirDown, (std::max)(tf.scale.y, 0.01f) * 0.6f, cNeutral, b.wThick);
    }
    // --- ReflectionProbe ---
    for (auto [e, tf, rp] : reg.view<const Transform, const ReflectionProbe>().each())
    {
        if (skip(e)) continue;
        const V3 c = WorldPos(reg, e, tf);
        addIcon(e, c, vi::kVpIcon_vp_probe, cNeutral);
        if (!ctx.IsSelected(e)) continue;
        const float hx = rp.halfExtents.x, hy = rp.halfExtents.y, hz = rp.halfExtents.z;
        const V3 p[8] = {{c.x - hx, c.y - hy, c.z - hz}, {c.x + hx, c.y - hy, c.z - hz}, {c.x + hx, c.y - hy, c.z + hz}, {c.x - hx, c.y - hy, c.z + hz},
                         {c.x - hx, c.y + hy, c.z - hz}, {c.x + hx, c.y + hy, c.z - hz}, {c.x + hx, c.y + hy, c.z + hz}, {c.x - hx, c.y + hy, c.z + hz}};
        const int ed[12][2] = {{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}};
        b.BoxEdges(p, ed, cFrustum, b.wThin, 0.5f);
    }
    // --- 選択中メッシュのワールド AABB（表示 > バウンディングボックス。既定 OFF）---
    if (ctx.vpPrefs.showBounds)
    {
        constexpr size_t kMaxOutlines = 256;
        size_t drawn = 0;
        for (entt::entity e : ctx.selectedEntities)
        {
            if (drawn >= kMaxOutlines) break;
            if (!reg.valid(e)) continue;
            const auto* mr = reg.try_get<MeshRenderer>(e);
            if (!mr || mr->meshes.empty()) continue;
            const XMMATRIX world = ComputeWorldMatrix(reg, e);
            XMVECTOR mn = XMVectorReplicate(1e30f), mx = XMVectorReplicate(-1e30f);
            bool any = false;
            for (size_t mi = 0; mi < mr->meshes.size(); ++mi)
            {
                const Mesh* mesh = mr->meshes[mi];
                if (!mesh) continue;
                XMMATRIX mw = world;
                if (mi < mr->meshNodeTransforms.size()) mw = XMLoadFloat4x4(&mr->meshNodeTransforms[mi]) * world;
                const XMFLOAT3 lmn = mesh->GetAABBMin(), lmx = mesh->GetAABBMax();
                for (int i = 0; i < 8; ++i)
                {
                    const XMVECTOR w = XMVector3TransformCoord(XMVectorSet((i & 1) ? lmx.x : lmn.x, (i & 2) ? lmx.y : lmn.y, (i & 4) ? lmx.z : lmn.z, 1.0f), mw);
                    mn = XMVectorMin(mn, w); mx = XMVectorMax(mx, w); any = true;
                }
            }
            if (!any) continue;
            const float pad = (std::max)(0.001f, XMVectorGetX(XMVector3Length(XMVectorSubtract(mx, mn))) * 0.006f);
            mn = XMVectorSubtract(mn, XMVectorReplicate(pad)); mx = XMVectorAdd(mx, XMVectorReplicate(pad));
            V3 a, c; XMStoreFloat3(&a, mn); XMStoreFloat3(&c, mx);
            const V3 p[8] = {{a.x, a.y, a.z}, {c.x, a.y, a.z}, {a.x, c.y, a.z}, {c.x, c.y, a.z}, {a.x, a.y, c.z}, {c.x, a.y, c.z}, {a.x, c.y, c.z}, {c.x, c.y, c.z}};
            const int ed[12][2] = {{0,1},{1,3},{3,2},{2,0},{4,5},{5,7},{7,6},{6,4},{0,4},{1,5},{2,6},{3,7}};
            b.BoxEdges(p, ed, Pack(e == ctx.selectedEntity ? gg::kViewport.selOutline : gg::kViewport.selOutline2), b.wThin);
            ++drawn;
        }
    }

    // --- ホバー: マウスの下でいちばん近いアイコン（当たりの半径 = ピッキングと同じ定数）---
    if (view.hasMouse && !icons.empty())
    {
        const float R = IconPickRadiusPx(view.dpi);
        float best = R * R;
        size_t bestIdx = icons.size();
        for (size_t i = 0; i < icons.size(); ++i)
        {
            const XMFLOAT3 p{icons[i].center[0], icons[i].center[1], icons[i].center[2]};
            const float d2 = ScreenDist2(view, p, view.mouseX, view.mouseY);
            if (d2 >= 0.0f && d2 <= best) { best = d2; bestIdx = i; }
        }
        if (bestIdx < icons.size())
        {
            icons[bestIdx].flags |= IconInstance::kFlagHover;
            for (const auto& [idx, ent] : iconOwner) if (idx == bestIdx) { st.hovered = ent; break; }
        }
    }
}

} // namespace dx12e::editoricons
