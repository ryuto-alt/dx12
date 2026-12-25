#include "renderer/vfx/VfxAsset.h"
#include "core/DataDoc.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dx12e::vfx
{

using nlohmann::json;

namespace
{

// ---- パラメータの仕様（表駆動。正規化・検証・書き出しを 1 か所で行う）----
enum class PK { Float, Vec3, Vec4, Range, Bool, Enum };

struct ParamSpec
{
    const char* key;
    PK          kind;
    float       d[4];        // 既定値（Range は d[0], d[1]）
    float       lo, hi;      // 各要素の範囲
    const char* enums;       // Enum: "a|b|c"（既定は先頭）
};

struct ModuleSpec
{
    const char* name;
    bool        isInit;
    std::vector<ParamSpec> params;
};

constexpr float kBig = 1.0e6f;

const std::vector<ModuleSpec>& Specs()
{
    static const std::vector<ModuleSpec> s = {
        // ---- init ----
        { "shape", true, {
            { "kind",        PK::Enum,  {0,0,0,0}, 0, 0, "point|sphere|box|cone|disc|depthSurface" },
            { "radius",      PK::Float, {0.1f,0,0,0}, 0, 1000.0f, nullptr },
            { "innerRadius", PK::Float, {0,0,0,0}, 0, 1000.0f, nullptr },
            { "size",        PK::Vec3,  {0.1f,0.1f,0.1f,0}, 0, 1000.0f, nullptr },
            { "angle",       PK::Float, {25.0f,0,0,0}, 0, 89.0f, nullptr },
            { "length",      PK::Float, {0.0f,0,0,0}, 0, 1000.0f, nullptr },
            { "surface",     PK::Bool,  {0,0,0,0}, 0, 1, nullptr },
        }},
        { "velocity", true, {
            { "mode",      PK::Enum,  {0,0,0,0}, 0, 0, "direction|radial|shape" },
            { "direction", PK::Vec3,  {0,1,0,0}, -1000.0f, 1000.0f, nullptr },
            { "speed",     PK::Range, {1.0f,1.0f,0,0}, -1000.0f, 1000.0f, nullptr },
            { "spread",    PK::Float, {0,0,0,0}, 0, 180.0f, nullptr },
            { "inherit",   PK::Float, {0,0,0,0}, 0, 1.0f, nullptr },
        }},
        { "lifetime", true, {
            { "range", PK::Range, {1.0f,1.0f,0,0}, 0.01f, 600.0f, nullptr },
        }},
        { "size", true, {
            { "start", PK::Range, {0.1f,0.1f,0,0}, 0, 1000.0f, nullptr },
            { "end",   PK::Range, {0.1f,0.1f,0,0}, 0, 1000.0f, nullptr },
        }},
        { "color", true, {
            { "start",     PK::Vec4,  {1,1,1,1}, 0, 1000.0f, nullptr },
            { "end",       PK::Vec4,  {1,1,1,0}, 0, 1000.0f, nullptr },
            { "variation", PK::Float, {0,0,0,0}, 0, 1.0f, nullptr },
        }},
        { "rotation", true, {
            { "angle", PK::Range, {0,0,0,0}, -3600.0f, 3600.0f, nullptr },
            { "rate",  PK::Range, {0,0,0,0}, -3600.0f, 3600.0f, nullptr },
        }},
        // ---- update ----
        { "gravity", false, {
            { "value", PK::Vec3, {0,-9.8f,0,0}, -kBig, kBig, nullptr },
        }},
        { "drag", false, {
            { "coefficient", PK::Float, {1.0f,0,0,0}, 0, 1000.0f, nullptr },
        }},
        { "curlNoise", false, {
            { "strength", PK::Float, {1.0f,0,0,0}, -1000.0f, 1000.0f, nullptr },
            { "scale",    PK::Float, {1.0f,0,0,0}, 0.001f, 1000.0f, nullptr },
            { "speed",    PK::Float, {0.5f,0,0,0}, -100.0f, 100.0f, nullptr },
        }},
        { "vortex", false, {
            { "axis",     PK::Vec3,  {0,1,0,0}, -1000.0f, 1000.0f, nullptr },
            { "center",   PK::Vec3,  {0,0,0,0}, -kBig, kBig, nullptr },
            { "strength", PK::Float, {1.0f,0,0,0}, -1000.0f, 1000.0f, nullptr },
            { "radius",   PK::Float, {5.0f,0,0,0}, 0.001f, kBig, nullptr },
        }},
        { "attractor", false, {
            { "position",   PK::Vec3,  {0,0,0,0}, -kBig, kBig, nullptr },
            { "strength",   PK::Float, {1.0f,0,0,0}, -1000.0f, 1000.0f, nullptr },
            { "radius",     PK::Float, {5.0f,0,0,0}, 0.001f, kBig, nullptr },
            { "softening",  PK::Float, {0.1f,0,0,0}, 0.001f, 1000.0f, nullptr },
        }},
        { "floor", false, {
            { "height",   PK::Float, {0,0,0,0}, -kBig, kBig, nullptr },
            { "bounce",   PK::Float, {0.4f,0,0,0}, 0, 1.0f, nullptr },
            { "friction", PK::Float, {0.2f,0,0,0}, 0, 1.0f, nullptr },
            { "kill",     PK::Bool,  {0,0,0,0}, 0, 1, nullptr },
        }},
        // W2-D1: 深度による衝突（update スタックの最後に 1 個）と、画面の外でも効く平面（最大 4 枚。collision より前に置く）
        { "collision", false, {
            { "restitution", PK::Float, {0.35f,0,0,0}, 0, 1.0f, nullptr },
            { "friction",    PK::Float, {0.2f,0,0,0}, 0, 1.0f, nullptr },
            { "thickness",   PK::Float, {0.25f,0,0,0}, 0.001f, 100.0f, nullptr },
            { "radiusScale", PK::Float, {1.0f,0,0,0}, 0, 16.0f, nullptr },
            { "response",    PK::Enum,  {0,0,0,0}, 0, 0, "bounce|stop|kill" },
            { "restSpeed",   PK::Float, {0.05f,0,0,0}, 0, 100.0f, nullptr },
            { "maxSteps",    PK::Float, {1.0f,0,0,0}, 1.0f, 4.0f, nullptr },
        }},
        { "plane", false, {
            { "normal", PK::Vec3,  {0,1,0,0}, -1000.0f, 1000.0f, nullptr },
            { "d",      PK::Float, {0,0,0,0}, -kBig, kBig, nullptr },
        }},
    };
    return s;
}

const ModuleSpec* FindSpec(const std::string& name, bool isInit)
{
    for (const ModuleSpec& m : Specs())
        if (m.isInit == isInit && name == m.name) return &m;
    return nullptr;
}

std::vector<std::string> EnumList(const char* e)
{
    std::vector<std::string> v;
    std::string cur;
    for (const char* p = e; ; ++p)
    {
        if (*p == '|' || *p == 0) { v.push_back(cur); cur.clear(); if (!*p) break; }
        else cur.push_back(*p);
    }
    return v;
}

bool FiniteIn(double v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; }

// 1 つのパラメータを読んで正規形を out へ。入力が無ければ既定値。エラーなら err を埋めて false。
bool NormalizeParam(const ParamSpec& s, const json* in, json& out, std::string& err)
{
    auto fail = [&](const std::string& m) { err = std::string(s.key) + ": " + m; return false; };
    auto num = [&](const json& j, float& v) -> bool
    {
        if (!j.is_number()) return false;
        v = j.get<float>();
        return true;
    };
    switch (s.kind)
    {
    case PK::Float:
    {
        float v = s.d[0];
        if (in && !num(*in, v)) return fail("数値が要る");
        if (!FiniteIn(v, s.lo, s.hi)) return fail("範囲 [" + std::to_string(s.lo) + ", " + std::to_string(s.hi) + "] の外");
        out = v;
        return true;
    }
    case PK::Bool:
    {
        bool v = s.d[0] != 0.0f;
        if (in)
        {
            if (!in->is_boolean()) return fail("true / false が要る");
            v = in->get<bool>();
        }
        out = v;
        return true;
    }
    case PK::Enum:
    {
        const std::vector<std::string> vals = EnumList(s.enums);
        std::string v = vals.front();
        if (in)
        {
            if (!in->is_string()) return fail("文字列が要る");
            v = in->get<std::string>();
        }
        if (std::find(vals.begin(), vals.end(), v) == vals.end())
        {
            std::string all;
            for (const auto& x : vals) all += (all.empty() ? "" : " | ") + x;
            return fail("'" + v + "' は使えない（" + all + "）");
        }
        out = v;
        return true;
    }
    case PK::Vec3:
    case PK::Vec4:
    {
        const size_t n = (s.kind == PK::Vec3) ? 3 : 4;
        std::vector<float> v(s.d, s.d + n);
        if (in)
        {
            if (!in->is_array() || in->size() != n) return fail(std::to_string(n) + " 要素の配列が要る");
            for (size_t i = 0; i < n; ++i)
                if (!num((*in)[i], v[i])) return fail("数値の配列が要る");
        }
        for (float x : v)
            if (!FiniteIn(x, s.lo, s.hi)) return fail("範囲の外");
        out = v;
        return true;
    }
    case PK::Range:
    {
        float a = s.d[0], b = s.d[1];
        if (in)
        {
            if (in->is_number()) { a = b = in->get<float>(); }
            else if (in->is_array() && in->size() == 2 && (*in)[0].is_number() && (*in)[1].is_number())
            { a = (*in)[0].get<float>(); b = (*in)[1].get<float>(); }
            else return fail("数値か [最小, 最大] が要る");
        }
        if (!FiniteIn(a, s.lo, s.hi) || !FiniteIn(b, s.lo, s.hi)) return fail("範囲の外");
        if (a > b) return fail("最小が最大より大きい");
        out = std::vector<float>{a, b};
        return true;
    }
    }
    return fail("内部エラー");
}

bool NormalizeModule(const json& in, bool isInit, ModuleDesc& out, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "モジュールはオブジェクト"; return false; }
    if (!in.contains("module") || !in["module"].is_string()) { err = "\"module\" の名前が要る"; return false; }
    const std::string name = in["module"].get<std::string>();
    const ModuleSpec* spec = FindSpec(name, isInit);
    if (!spec)
    {
        std::string all;
        for (const auto& n : isInit ? InitModuleNames() : UpdateModuleNames()) all += (all.empty() ? "" : ", ") + n;
        err = "モジュール '" + name + "' は " + (isInit ? "init" : "update") + " に無い（使えるのは " + all + "）";
        return false;
    }
    out.module = name;
    out.params = json::object();
    for (const ParamSpec& p : spec->params)
    {
        const json* v = in.contains(p.key) ? &in[p.key] : nullptr;
        json norm;
        std::string perr;
        if (!NormalizeParam(p, v, norm, perr)) { err = name + "." + perr; return false; }
        out.params[p.key] = std::move(norm);
    }
    for (auto it = in.begin(); it != in.end(); ++it)
    {
        if (it.key() == "module") continue;
        bool known = false;
        for (const ParamSpec& p : spec->params) if (it.key() == p.key) { known = true; break; }
        if (!known) warnings.push_back(name + ": 未知のキー '" + it.key() + "' は無視した");
    }
    return true;
}

float F(const json& j, const char* k) { return j[k].get<float>(); }
void V3(const json& j, const char* k, float* o) { for (int i = 0; i < 3; ++i) o[i] = j[k][i].get<float>(); }
void V4(const json& j, const char* k, float* o) { for (int i = 0; i < 4; ++i) o[i] = j[k][i].get<float>(); }
float R(const json& j, const char* k, int i) { return j[k][i].get<float>(); }

int EnumIndex(const ModuleSpec& spec, const char* key, const std::string& val)
{
    for (const ParamSpec& p : spec.params)
        if (std::strcmp(p.key, key) == 0)
        {
            const auto vals = EnumList(p.enums);
            for (size_t i = 0; i < vals.size(); ++i) if (vals[i] == val) return static_cast<int>(i);
        }
    return 0;
}

bool CompileModule(const ModuleDesc& m, bool isInit, GOp& op, std::string& err)
{
    const ModuleSpec* spec = FindSpec(m.module, isInit);
    if (!spec) { err = "モジュール '" + m.module + "' が無い"; return false; }
    std::memset(&op, 0, sizeof(op));
    const json& p = m.params;
    const std::string& n = m.module;
    if (n == "shape")
    {
        const int kind = EnumIndex(*spec, "kind", p["kind"].get<std::string>());
        op.op = kOpShape;
        op.a[0] = static_cast<float>(kind);
        op.a[1] = p["surface"].get<bool>() ? 1.0f : 0.0f;
        op.a[2] = F(p, "angle");
        float size[3]; V3(p, "size", size);
        if (kind == 1 || kind == 3 || kind == 4) { op.b[0] = F(p, "radius"); }   // 2 box と 5 depthSurface は size（半寸法）
        else { op.b[0] = size[0]; op.b[1] = size[1]; op.b[2] = size[2]; }
        if (kind == 3) op.b[3] = F(p, "length");
        op.c[0] = F(p, "innerRadius");
    }
    else if (n == "velocity")
    {
        op.op = kOpVelocity;
        op.a[0] = static_cast<float>(EnumIndex(*spec, "mode", p["mode"].get<std::string>()));
        op.a[1] = F(p, "spread");
        op.a[2] = F(p, "inherit");
        V3(p, "direction", op.b);
        op.c[0] = R(p, "speed", 0); op.c[1] = R(p, "speed", 1);
    }
    else if (n == "lifetime")
    {
        op.op = kOpLifetime;
        op.c[0] = R(p, "range", 0); op.c[1] = R(p, "range", 1);
    }
    else if (n == "size")
    {
        op.op = kOpSize;
        op.b[0] = R(p, "start", 0); op.b[1] = R(p, "start", 1);
        op.b[2] = R(p, "end", 0);   op.b[3] = R(p, "end", 1);
    }
    else if (n == "color")
    {
        op.op = kOpColor;
        V4(p, "start", op.b); V4(p, "end", op.c);
        op.a[0] = F(p, "variation");
    }
    else if (n == "rotation")
    {
        op.op = kOpRotation;
        op.b[0] = R(p, "angle", 0); op.b[1] = R(p, "angle", 1);
        op.b[2] = R(p, "rate", 0);  op.b[3] = R(p, "rate", 1);
    }
    else if (n == "gravity")
    {
        op.op = kOpGravity; V3(p, "value", op.a);
    }
    else if (n == "drag")
    {
        op.op = kOpDrag; op.a[0] = F(p, "coefficient");
    }
    else if (n == "curlNoise")
    {
        op.op = kOpCurl; op.a[0] = F(p, "strength"); op.a[1] = F(p, "scale"); op.a[2] = F(p, "speed");
    }
    else if (n == "vortex")
    {
        op.op = kOpVortex;
        float axis[3]; V3(p, "axis", axis);
        const float len = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        if (len < 1e-6f) { err = "vortex.axis が 0 ベクトル"; return false; }
        for (int i = 0; i < 3; ++i) op.a[i] = axis[i] / len;
        V3(p, "center", op.b); op.b[3] = F(p, "strength");
        op.c[0] = F(p, "radius");
    }
    else if (n == "attractor")
    {
        op.op = kOpAttract;
        V3(p, "position", op.b); op.b[3] = F(p, "strength");
        op.c[0] = F(p, "radius"); op.c[1] = F(p, "softening");
    }
    else if (n == "floor")
    {
        op.op = kOpFloor;
        op.a[0] = F(p, "height"); op.a[1] = F(p, "bounce"); op.a[2] = F(p, "friction");
        op.b[0] = p["kill"].get<bool>() ? 1.0f : 0.0f;
    }
    else if (n == "collision")
    {
        op.op = kOpCollide;
        op.a[0] = F(p, "restitution"); op.a[1] = F(p, "friction"); op.a[2] = F(p, "thickness");
        op.b[0] = F(p, "radiusScale");
        op.b[1] = static_cast<float>(EnumIndex(*spec, "response", p["response"].get<std::string>()));
        op.b[2] = F(p, "restSpeed");
        const float steps = F(p, "maxSteps");
        if (steps != std::floor(steps)) { err = "collision.maxSteps は 1..4 の整数"; return false; }
        op.b[3] = steps;
    }
    else if (n == "plane")
    {
        op.op = kOpPlane;
        float nv[3]; V3(p, "normal", nv);
        const float len = std::sqrt(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]);
        if (len < 1e-6f) { err = "plane.normal が 0 ベクトル"; return false; }
        for (int i = 0; i < 3; ++i) op.a[i] = nv[i] / len;
        op.b[0] = F(p, "d") / len;   // 法線を正規化したぶん d も割る（面の位置は変わらない）
    }
    else { err = "モジュール '" + n + "' のコンパイルが未実装"; return false; }
    return true;
}

// ---- render ----
bool ParseRender(const json& in, RenderDesc& r, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "render はオブジェクト"; return false; }
    auto strEnum = [&](const char* key, const char* vals, int& idx) -> bool
    {
        idx = 0;
        if (!in.contains(key)) return true;
        if (!in[key].is_string()) { err = std::string("render.") + key + ": 文字列が要る"; return false; }
        const auto list = EnumList(vals);
        const std::string v = in[key].get<std::string>();
        const auto it = std::find(list.begin(), list.end(), v);
        if (it == list.end())
        {
            std::string all; for (const auto& x : list) all += (all.empty() ? "" : " | ") + x;
            err = std::string("render.") + key + ": '" + v + "' は使えない（" + all + "）";
            return false;
        }
        idx = static_cast<int>(it - list.begin());
        return true;
    };
    int k = 0, b = 0, f = 0, sm = 0;
    if (!strEnum("fade", "inout|none|linear|quad", f)) return false;
    if (!strEnum("softMode", "linear|contrast|sphere", sm)) return false;
    r.softMode = static_cast<SoftMode>(sm);
    int so = 0;
    if (!strEnum("sort", "auto|viewDepth|viewDistance|oldestFirst|none", so)) return false;
    r.sort = static_cast<SortMode>(so);
    if (!strEnum("kind", "sprite|flipbook", k)) return false;
    if (!strEnum("blend", "additive|alpha", b)) return false;
    r.kind  = static_cast<RenderKind>(k);
    r.blend = static_cast<Blend>(b);
    {
        static const Fade map[] = { Fade::InOut, Fade::None, Fade::Linear, Fade::Quad };
        r.fade = map[f];
    }
    auto numKey = [&](const char* key, float& v, float lo, float hi) -> bool
    {
        if (!in.contains(key)) return true;
        if (!in[key].is_number()) { err = std::string("render.") + key + ": 数値が要る"; return false; }
        const float x = in[key].get<float>();
        if (!FiniteIn(x, lo, hi)) { err = std::string("render.") + key + ": 範囲の外"; return false; }
        v = x;
        return true;
    };
    if (!numKey("softDistance", r.softDistance, 0.0f, 1000.0f)) return false;
    if (!numKey("softContrast", r.softContrast, 0.1f, 16.0f)) return false;
    if (in.contains("sortPriority"))
    {
        const json& sp = in["sortPriority"];
        if (!sp.is_number_integer()) { err = "render.sortPriority: 整数（0..15）が要る"; return false; }
        const long long v = sp.get<long long>();
        if (v < 0 || v > 15) { err = "render.sortPriority: 範囲の外（0..15）"; return false; }
        r.sortPriority = static_cast<u32>(v);
    }
    if (in.contains("nearFade"))
    {
        const json& nf = in["nearFade"];
        if (!nf.is_array() || nf.size() != 2 || !nf[0].is_number() || !nf[1].is_number()) { err = "render.nearFade: [開始 m, 長さ m] の 2 要素が要る"; return false; }
        const float a = nf[0].get<float>(), l = nf[1].get<float>();
        if (!FiniteIn(a, 0.0f, 1000.0f) || !FiniteIn(l, 0.0f, 1000.0f)) { err = "render.nearFade: 範囲の外（0..1000）"; return false; }
        r.nearFadeStart = a; r.nearFadeLen = l;
    }
    {
        int rs = static_cast<int>(Resolution::Full);   // 書かない = full（O7）
        if (in.contains("resolution") && !strEnum("resolution", "auto|full|half", rs)) return false;
        r.resolution = static_cast<Resolution>(rs);
    }
    if (in.contains("velocity"))
    {
        const json& vj = in["velocity"];
        if (!vj.is_object()) { err = "render.velocity: オブジェクト（{ write, alphaMin }）が要る"; return false; }
        if (vj.contains("write"))
        {
            if (!vj["write"].is_boolean()) { err = "render.velocity.write: 真偽値が要る"; return false; }
            r.velocityWrite = vj["write"].get<bool>();
        }
        if (vj.contains("alphaMin"))
        {
            if (!vj["alphaMin"].is_number() || !FiniteIn(vj["alphaMin"].get<float>(), 0.0f, 1.0f)) { err = "render.velocity.alphaMin: 範囲の外（0..1）"; return false; }
            r.velocityAlphaMin = vj["alphaMin"].get<float>();
        }
        for (auto it = vj.begin(); it != vj.end(); ++it)
            if (it.key() != "write" && it.key() != "alphaMin") warnings.push_back("render.velocity: 未知のキー '" + it.key() + "' は無視した");
    }
    if (!numKey("intensity", r.intensity, 0.0f, 10000.0f)) return false;
    if (!numKey("stretch", r.stretch, 0.0f, 100.0f)) return false;
    if (in.contains("texture"))
    {
        if (!in["texture"].is_string()) { err = "render.texture: 文字列が要る"; return false; }
        r.texture = in["texture"].get<std::string>();
    }
    if (in.contains("flipbook"))
    {
        const json& fb = in["flipbook"];
        if (!fb.is_object()) { err = "render.flipbook はオブジェクト"; return false; }
        if (fb.contains("cols"))
        {
            if (!fb["cols"].is_number_integer() || fb["cols"].get<int>() < 1 || fb["cols"].get<int>() > 64) { err = "render.flipbook.cols は 1..64 の整数"; return false; }
            r.flipCols = fb["cols"].get<u32>();
        }
        if (fb.contains("rows"))
        {
            if (!fb["rows"].is_number_integer() || fb["rows"].get<int>() < 1 || fb["rows"].get<int>() > 64) { err = "render.flipbook.rows は 1..64 の整数"; return false; }
            r.flipRows = fb["rows"].get<u32>();
        }
        if (fb.contains("fps"))
        {
            if (!fb["fps"].is_number() || !FiniteIn(fb["fps"].get<float>(), 0.0f, 1000.0f)) { err = "render.flipbook.fps は 0..1000"; return false; }
            r.flipFps = fb["fps"].get<float>();
        }
        if (fb.contains("frames"))
        {
            if (!fb["frames"].is_number_integer() || fb["frames"].get<int>() < 1 || fb["frames"].get<u32>() > r.flipCols * r.flipRows)
            { err = "render.flipbook.frames は 1..cols*rows の整数"; return false; }
            r.flipFrames = fb["frames"].get<u32>();
        }
        auto fnum = [&](const char* key, float& v, float lo, float hi) -> bool
        {
            if (!fb.contains(key)) return true;
            if (!fb[key].is_number() || !FiniteIn(fb[key].get<float>(), lo, hi)) { err = std::string("render.flipbook.") + key + ": 範囲の外"; return false; }
            v = fb[key].get<float>();
            return true;
        };
        auto fstr = [&](const char* key, std::string& v) -> bool
        {
            if (!fb.contains(key)) return true;
            if (!fb[key].is_string()) { err = std::string("render.flipbook.") + key + ": 文字列が要る"; return false; }
            v = fb[key].get<std::string>();
            return true;
        };
        if (!fnum("mvRange", r.flipMvRange, 0.0f, 8.0f) || !fnum("tempMin", r.flipTempMin, 500.0f, 20000.0f) ||
            !fnum("tempMax", r.flipTempMax, 500.0f, 20000.0f) || !fnum("emission", r.flipEmission, 0.0f, 1000.0f) ||
            !fnum("erodeStart", r.flipErodeStart, 0.0f, 1.0f) || !fnum("rootFade", r.flipRootFade, 0.0f, 0.5f) || !fnum("rootFadeLit", r.flipRootFadeLit, 0.0f, 0.5f) || !fnum("erodeWidth", r.flipErodeWidth, 0.001f, 1.0f) ||
            !fstr("mv", r.flipMv) || !fstr("dbf", r.flipDbf) || !fstr("channels", r.flipChannels)) return false;
        if (r.flipChannels != "fire" && r.flipChannels != "smoke6way" && r.flipChannels != "color")
        { err = "render.flipbook.channels: '" + r.flipChannels + "' は使えない（fire | smoke6way | color）"; return false; }
        if (r.kind == RenderKind::Flipbook && r.flipChannels == "smoke6way" && r.flipDbf.empty())
        { err = "render.flipbook: channels が smoke6way なら dbf が要る"; return false; }
        if (r.flipTempMax < r.flipTempMin) { err = "render.flipbook.tempMax は tempMin 以上"; return false; }
        if (fb.contains("anchor"))
        {
            const std::string a = fb["anchor"].is_string() ? fb["anchor"].get<std::string>() : std::string();
            if (a != "bottom" && a != "center") { err = "render.flipbook.anchor は bottom | center"; return false; }
            r.flipAnchorSet = true; r.flipAnchorBottom = (a == "bottom");
        }
        for (auto it = fb.begin(); it != fb.end(); ++it)
        {
            static const char* fk[] = { "cols", "rows", "fps", "frames", "channels", "dbf", "mv", "mvRange", "anchor", "tempMin", "tempMax", "emission", "erodeStart", "erodeWidth", "rootFade", "rootFadeLit" };
            bool ok = false;
            for (const char* k2 : fk) if (it.key() == k2) ok = true;
            if (!ok) warnings.push_back("render.flipbook: 未知のキー '" + it.key() + "' は無視した");
        }
    }
    for (auto it = in.begin(); it != in.end(); ++it)
    {
        static const char* known[] = { "kind", "blend", "fade", "softDistance", "softMode", "softContrast", "nearFade", "sort", "sortPriority", "resolution", "velocity", "intensity", "stretch", "texture", "flipbook" };
        bool ok = false;
        for (const char* k2 : known) if (it.key() == k2) ok = true;
        if (!ok) warnings.push_back("render: 未知のキー '" + it.key() + "' は無視した");
    }
    return true;
}

bool ParseEmitter(const json& in, EmitterDesc& e, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "エミッターはオブジェクト"; return false; }
    if (in.contains("name") && in["name"].is_string()) e.name = in["name"].get<std::string>();
    if (in.contains("maxParticles"))
    {
        if (!in["maxParticles"].is_number_integer()) { err = "maxParticles は整数"; return false; }
        const i64 v = in["maxParticles"].get<i64>();
        if (v < 1 || v > static_cast<i64>(kPoolCapacity)) { err = "maxParticles は 1.." + std::to_string(kPoolCapacity); return false; }
        e.maxParticles = static_cast<u32>(v);
    }
    if (in.contains("spawn"))
    {
        const json& s = in["spawn"];
        if (!s.is_object()) { err = "spawn はオブジェクト"; return false; }
        if (s.contains("rate"))
        {
            if (!s["rate"].is_number() || !FiniteIn(s["rate"].get<float>(), 0.0f, 1.0e6f)) { err = "spawn.rate は 0..1e6"; return false; }
            e.spawn.rate = s["rate"].get<float>();
        }
        if (s.contains("startDelay"))
        {
            if (!s["startDelay"].is_number() || !FiniteIn(s["startDelay"].get<float>(), 0.0f, 3600.0f)) { err = "spawn.startDelay は 0..3600"; return false; }
            e.spawn.startDelay = s["startDelay"].get<float>();
        }
        if (s.contains("bursts"))
        {
            if (!s["bursts"].is_array()) { err = "spawn.bursts は配列"; return false; }
            for (size_t i = 0; i < s["bursts"].size(); ++i)
            {
                const json& b = s["bursts"][i];
                if (!b.is_object() || !b.contains("t") || !b["t"].is_number() || !b.contains("count") || !b["count"].is_number_integer())
                { err = "spawn.bursts[" + std::to_string(i) + "]: { \"t\": 秒, \"count\": 整数 } が要る"; return false; }
                BurstDesc bd;
                bd.t = b["t"].get<float>();
                const i64 c = b["count"].get<i64>();
                if (!FiniteIn(bd.t, 0.0f, 3600.0f) || c < 0 || c > static_cast<i64>(kPoolCapacity))
                { err = "spawn.bursts[" + std::to_string(i) + "]: t は 0..3600、count は 0.." + std::to_string(kPoolCapacity); return false; }
                bd.count = static_cast<u32>(c);
                e.spawn.bursts.push_back(bd);
            }
            std::stable_sort(e.spawn.bursts.begin(), e.spawn.bursts.end(), [](const BurstDesc& a, const BurstDesc& b) { return a.t < b.t; });
        }
    }
    for (int stage = 0; stage < 2; ++stage)
    {
        const bool isInit = stage == 0;
        const char* key = isInit ? "init" : "update";
        auto& list = isInit ? e.init : e.update;
        if (!in.contains(key)) continue;
        if (!in[key].is_array()) { err = std::string(key) + " は配列"; return false; }
        if (in[key].size() > kMaxOpsPerStage) { err = std::string(key) + " のモジュールは " + std::to_string(kMaxOpsPerStage) + " 個まで"; return false; }
        for (size_t i = 0; i < in[key].size(); ++i)
        {
            ModuleDesc m;
            std::string merr;
            if (!NormalizeModule(in[key][i], isInit, m, merr, warnings)) { err = std::string(key) + "[" + std::to_string(i) + "]: " + merr; return false; }
            list.push_back(std::move(m));
        }
    }
    if (in.contains("render"))
    {
        std::string rerr;
        if (!ParseRender(in["render"], e.render, rerr, warnings)) { err = rerr; return false; }
    }
    for (auto it = in.begin(); it != in.end(); ++it)
    {
        static const char* known[] = { "name", "maxParticles", "spawn", "init", "update", "render" };
        bool ok = false;
        for (const char* k : known) if (it.key() == k) ok = true;
        if (!ok) warnings.push_back("emitter: 未知のキー '" + it.key() + "' は無視した");
    }
    return true;
}

// ---- layers / lights / events（docs/VFX_LAYERS.md）----
struct ObjReader
{
    const json& in;
    std::string& err;
    bool fail(const char* key, const std::string& m) { err = std::string(key) + ": " + m; return false; }
    static std::string RangeText(float lo, float hi) { json a = lo, b = hi; return "範囲 " + a.dump() + "〜" + b.dump() + " の外"; }
    bool num(const char* key, float& v, float lo, float hi)
    {
        if (!in.contains(key)) return true;
        if (!in[key].is_number()) return fail(key, "数値が要る");
        const float x = in[key].get<float>();
        if (!FiniteIn(x, lo, hi)) return fail(key, RangeText(lo, hi));
        v = x;
        return true;
    }
    bool integer(const char* key, i32& v, i32 lo, i32 hi)
    {
        if (!in.contains(key)) return true;
        if (!in[key].is_number_integer()) return fail(key, "整数が要る");
        const i64 x = in[key].get<i64>();
        if (x < lo || x > hi) return fail(key, "範囲 " + std::to_string(lo) + "〜" + std::to_string(hi) + " の外");
        v = static_cast<i32>(x);
        return true;
    }
    // minN..n 要素の数値の配列。足りないぶんは今の値のまま
    bool vec(const char* key, float* v, size_t n, float lo, float hi, size_t minN = 0)
    {
        if (!in.contains(key)) return true;
        const json& a = in[key];
        if (minN == 0) minN = n;
        if (!a.is_array() || a.size() < minN || a.size() > n) return fail(key, std::to_string(n) + " 要素の配列が要る");
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (!a[i].is_number()) return fail(key, "数値の配列が要る");
            const float x = a[i].get<float>();
            if (!FiniteIn(x, lo, hi)) return fail(key, RangeText(lo, hi));
            v[i] = x;
        }
        return true;
    }
    bool str(const char* key, std::string& v)
    {
        if (!in.contains(key)) return true;
        if (!in[key].is_string()) return fail(key, "文字列が要る");
        v = in[key].get<std::string>();
        return true;
    }
    bool envelope(const char* key, std::vector<EnvPoint>& v)
    {
        if (!in.contains(key)) return true;
        const json& a = in[key];
        if (!a.is_array() || a.size() > kMaxEnvelopePoints) return fail(key, "[[x, y], ...]（" + std::to_string(kMaxEnvelopePoints) + " 点まで）が要る");
        for (const json& p : a)
        {
            if (!p.is_array() || p.size() != 2 || !p[0].is_number() || !p[1].is_number()) return fail(key, "点は [x, y]");
            const EnvPoint e{ p[0].get<float>(), p[1].get<float>() };
            if (!FiniteIn(e.x, 0.0f, 1.0f)) return fail(key, "x は 0〜1（start から duration までの割合）");
            if (!FiniteIn(e.y, 0.0f, 1000.0f)) return fail(key, "y は 0〜1000");
            if (!v.empty() && e.x < v.back().x) return fail(key, "x は小さい順に並べる");
            v.push_back(e);
        }
        return true;
    }
    template <size_t N>
    void unknown(const char* what, const char* const (&known)[N], std::vector<std::string>& warnings) const
    {
        for (auto it = in.begin(); it != in.end(); ++it)
        {
            bool ok = false;
            for (const char* k : known) if (it.key() == k) ok = true;
            if (!ok) warnings.push_back(std::string(what) + ": 未知のキー '" + it.key() + "' は無視した");
        }
    }
};

bool ParseLayer(const json& in, LayerDesc& l, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "レイヤーはオブジェクト"; return false; }
    ObjReader r{in, err};
    if (!r.str("name", l.name) || !r.str("shader", l.shader)) return false;
    if (l.shader.empty()) return r.fail("shader", "名前が要る（shaders/vfx/fx/Fx<名前>.hlsl）");
    if (l.shader.size() > 64 || !std::all_of(l.shader.begin(), l.shader.end(), [](char c)
        { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }))
        return r.fail("shader", "'" + l.shader + "' は使えない（英数字と _ だけ、64 文字まで。Fx と拡張子は付けない）");
    if (in.contains("grid"))
    {
        const json& g = in["grid"];
        if (!g.is_array() || g.size() != 2 || !g[0].is_number_integer() || !g[1].is_number_integer()) return r.fail("grid", "[u, v] の整数が要る");
        const i64 u = g[0].get<i64>(), v = g[1].get<i64>();
        if (u < 1 || u > 1024 || v < 1 || v > 1024) return r.fail("grid", "1〜1024");
        l.gridU = static_cast<u32>(u); l.gridV = static_cast<u32>(v);
    }
    i32 inst = 1;
    if (!r.integer("instances", inst, 1, static_cast<i32>(kMaxLayerInstances))) return false;
    l.instances = static_cast<u32>(inst);
    if (u64(l.gridU) * l.gridV * l.instances > kMaxLayerCells) return r.fail("grid", "u × v × instances は " + std::to_string(kMaxLayerCells) + " まで");
    std::string s = "add";
    if (!r.str("blend", s)) return false;
    if (s == "add") l.blend = LayerBlend::Add; else if (s == "alpha") l.blend = LayerBlend::Alpha; else if (s == "solid") l.blend = LayerBlend::Solid;
    else if (s == "distort") l.blend = LayerBlend::Distort;
    else return r.fail("blend", "'" + s + "' は使えない（add | alpha | solid | distort）");
    s = "full";
    if (!r.str("resolution", s)) return false;
    if (s == "full") l.resolution = Resolution::Full; else if (s == "half") l.resolution = Resolution::Half;
    else return r.fail("resolution", "'" + s + "' は使えない（full | half）");
    if (!r.num("refine", l.refine, 0.0f, 10.0f)) return false;
    i32 own = 2;
    if (!r.integer("ownLights", own, 2, 4)) return false;
    l.ownLights = static_cast<u32>(own);
    if (l.blend == LayerBlend::Solid && l.resolution == Resolution::Half) return r.fail("resolution", "blend: solid は full だけ");
    if (l.blend == LayerBlend::Distort && l.resolution == Resolution::Half) return r.fail("resolution", "blend: distort は full だけ");
    if (!r.num("start", l.start, 0.0f, 3600.0f) || !r.num("duration", l.duration, 0.0f, 3600.0f) ||
        !r.vec("offset", l.offset, 3, -10000.0f, 10000.0f) || !r.vec("rotate", l.rotate, 3, -3600.0f, 3600.0f) || !r.vec("scale", l.scale, 3, -1000.0f, 1000.0f) ||
        !r.num("intensity", l.intensity, 0.0f, 10000.0f) || !r.envelope("envelope", l.envelope) || !r.num("softDistance", l.softDistance, 0.0f, 1000.0f) ||
        !r.integer("order", l.order, -1000, 1000) || !r.num("bounds", l.bounds, 0.0f, 10000.0f) ||
        !r.vec("colorA", l.colorA, 4, 0.0f, 1000.0f, 3) || !r.vec("colorB", l.colorB, 4, 0.0f, 1000.0f, 3) || !r.vec("colorC", l.colorC, 4, 0.0f, 1000.0f, 3)) return false;
    for (float v : l.scale) if (std::fabs(v) < 1.0e-4f) return r.fail("scale", "0 は使えない（逆行列が作れない）");
    if (in.contains("params"))
    {
        const json& pj = in["params"];
        if (!pj.is_object()) return r.fail("params", "{ \"p0\": [x, y, z, w], ... } が要る");
        std::string perr;
        ObjReader pr{pj, perr};
        static const char* const kP[] = { "p0", "p1", "p2", "p3", "p4", "p5", "p6", "p7" };
        for (size_t i = 0; i < 8; ++i)
            if (!pr.vec(kP[i], l.params[i], 4, -kBig, kBig, 1)) { err = "params." + perr; return false; }
        pr.unknown("layer.params", kP, warnings);
    }
    if (!r.str("volume", l.volume)) return false;
    if (!l.volume.empty() && (l.volume.size() > 260 || l.volume.size() < 6 || l.volume.compare(l.volume.size() - 5, 5, ".uvol") != 0 || l.volume.find("..") != std::string::npos))
        return r.fail("volume", "'" + l.volume.substr(0, 260) + "' は使えない（assets 相対の .uvol のパス）");
    if (in.contains("light"))
    {
        const json& gj = in["light"];
        if (!gj.is_object()) return r.fail("light", "{ \"res\", \"sigma\", \"edge\", \"fire\", \"margin\", \"fade\", \"rise\", \"shadow\", \"stop\" } が要る");
        if (l.volume.empty()) return r.fail("light", "volume のあるレイヤーだけで使える");
        std::string gerr;
        ObjReader gr{gj, gerr};
        i32 res = 96;
        LightGridDesc& g = l.light;
        if (!gr.integer("res", res, 32, 128) || !gr.num("sigma", g.sigma, 0.0f, 1000.0f) || !gr.vec("edge", g.edge, 2, -10.0f, 10.0f) || !gr.vec("fire", g.fire, 2, 0.0f, 100.0f) ||
            !gr.num("margin", g.margin, 0.0f, 1.0f) || !gr.num("fade", g.fade, 0.0f, 3600.0f) || !gr.num("rise", g.rise, 0.0f, 3600.0f) || !gr.num("shadow", g.shadow, 0.0f, 1.0f) || !gr.vec("stop", g.stop, 2, 0.0f, 3600.0f)) { err = "light." + gerr; return false; }
        if (g.edge[1] <= g.edge[0] || g.fire[1] <= g.fire[0]) return r.fail("light", "edge と fire は [小さい値, 大きい値]");
        g.res = static_cast<u32>(res);
        static const char* const kg[] = { "res", "sigma", "edge", "fire", "margin", "fade", "rise", "shadow", "stop" };
        gr.unknown("layer.light", kg, warnings);
    }
    static const char* const known[] = { "name", "shader", "grid", "instances", "blend", "start", "duration", "offset", "rotate", "scale", "intensity", "envelope",
                                         "softDistance", "order", "resolution", "bounds", "colorA", "colorB", "colorC", "params", "volume", "light", "refine", "ownLights" };
    r.unknown("layer", known, warnings);
    return true;
}

bool ParseLight(const json& in, LightDesc& l, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "光はオブジェクト"; return false; }
    ObjReader r{in, err};
    if (!r.vec("offset", l.offset, 3, -10000.0f, 10000.0f) || !r.vec("color", l.color, 3, 0.0f, 1000.0f) || !r.num("intensity", l.intensity, 0.0f, 100000.0f) ||
        !r.num("range", l.range, 0.01f, 1000.0f) || !r.num("radius", l.radius, 0.0f, 100.0f) || !r.num("specular", l.specular, 0.0f, 1.0f) || !r.num("start", l.start, 0.0f, 3600.0f) || !r.num("duration", l.duration, 0.0f, 3600.0f) ||
        !r.num("rise", l.rise, 0.0f, 60.0f) || !r.envelope("envelope", l.envelope)) return false;
    if (in.contains("castShadow"))
    {
        if (!in["castShadow"].is_boolean()) return r.fail("castShadow", "true か false が要る");
        l.castShadow = in["castShadow"].get<bool>();
    }
    if (in.contains("flicker"))
    {
        const json& f = in["flicker"];
        if (!f.is_object()) return r.fail("flicker", "{ \"amount\", \"speed\" } が要る");
        std::string ferr;
        ObjReader fr{f, ferr};
        if (!fr.num("amount", l.flickerAmount, 0.0f, 1.0f) || !fr.num("speed", l.flickerSpeed, 0.0f, 100.0f)) { err = "flicker." + ferr; return false; }
        static const char* const fk[] = { "amount", "speed" };
        fr.unknown("light.flicker", fk, warnings);
    }
    static const char* const known[] = { "offset", "color", "intensity", "range", "radius", "specular", "start", "duration", "rise", "envelope", "flicker", "castShadow" };
    r.unknown("light", known, warnings);
    return true;
}

bool ParseEvent(const json& in, EventDesc& e, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "イベントはオブジェクト"; return false; }
    ObjReader r{in, err};
    if (!in.contains("t")) return r.fail("t", "秒が要る");
    if (!r.num("t", e.t, 0.0f, 3600.0f) || !r.str("name", e.name) || !r.vec("offset", e.offset, 3, -10000.0f, 10000.0f) || !r.num("radius", e.radius, 0.0f, 10000.0f)) return false;
    if (e.name.empty()) return r.fail("name", "名前が要る（例 hit）");
    static const char* const known[] = { "t", "name", "offset", "radius" };
    r.unknown("event", known, warnings);
    return true;
}

constexpr const char* kScreenTypes[] = { "shake", "flash", "radialBlur", "chroma", "darken", "timeScale" };

bool ParseScreen(const json& in, ScreenDesc& s, std::string& err, std::vector<std::string>& warnings)
{
    if (!in.is_object()) { err = "画面の反応はオブジェクト"; return false; }
    ObjReader r{in, err};
    std::string type;
    if (!r.str("type", type)) return false;
    size_t k = 0;
    while (k < std::size(kScreenTypes) && type != kScreenTypes[k]) ++k;
    if (k == std::size(kScreenTypes)) return r.fail("type", "'" + type + "' は使えない（shake | flash | radialBlur | chroma | darken | timeScale）");
    s.type = static_cast<ScreenType>(k);
    if (!r.num("t", s.t, 0.0f, 3600.0f) || !r.num("duration", s.duration, 0.001f, 3600.0f) || !r.num("amount", s.amount, 0.0f, 10.0f) ||
        !r.num("radius", s.radius, 0.0f, 10000.0f) || !r.envelope("envelope", s.envelope) || !r.vec("offset", s.offset, 3, -10000.0f, 10000.0f) ||
        !r.vec("color", s.color, 3, 0.0f, 1.0f) || !r.num("speed", s.speed, 0.1f, 120.0f)) return false;
    static const char* const known[] = { "type", "t", "duration", "amount", "radius", "envelope", "offset", "color", "speed" };
    r.unknown("screen", known, warnings);
    return true;
}

template <class T, class Fn>
bool ParseList(const json& root, const char* key, u32 maxN, std::vector<T>& out, Fn parse, ParseResult& res)
{
    if (!root.contains(key)) return true;
    const json& a = root[key];
    if (!a.is_array()) { res.error = std::string(key) + " は配列"; return false; }
    if (a.size() > maxN) { res.error = std::string(key) + " は " + std::to_string(maxN) + " 個まで"; return false; }
    for (size_t i = 0; i < a.size(); ++i)
    {
        T v; std::string err;
        const size_t w0 = res.warnings.size();
        const std::string where = std::string(key) + "[" + std::to_string(i) + "]";
        if (!parse(a[i], v, err, res.warnings)) { res.error = where + "." + err; return false; }
        for (size_t w = w0; w < res.warnings.size(); ++w) res.warnings[w] = where + " " + res.warnings[w];
        out.push_back(std::move(v));
    }
    return true;
}

json EnvJson(const std::vector<EnvPoint>& v)
{
    json a = json::array();
    for (const EnvPoint& p : v) a.push_back(json::array({ p.x, p.y }));
    return a;
}
json Arr(const float* v, size_t n)
{
    json a = json::array();
    for (size_t i = 0; i < n; ++i) a.push_back(v[i]);
    return a;
}

} // namespace

const std::vector<std::string>& InitModuleNames()
{
    static const std::vector<std::string> v = [] { std::vector<std::string> r; for (const auto& m : Specs()) if (m.isInit) r.push_back(m.name); return r; }();
    return v;
}
const std::vector<std::string>& UpdateModuleNames()
{
    static const std::vector<std::string> v = [] { std::vector<std::string> r; for (const auto& m : Specs()) if (!m.isInit) r.push_back(m.name); return r; }();
    return v;
}

ParseResult ParseUvfx(const std::string& text)
{
    ParseResult res;
    json j = datadoc::Parse(text, /*allow_exceptions=*/false);
    if (j.is_discarded()) { res.error = "JSON として読めない"; return res; }
    if (!j.is_object()) { res.error = "ルートはオブジェクト"; return res; }
    if (!j.contains("uvfx") || !j["uvfx"].is_number_integer() || j["uvfx"].get<int>() != 1)
    { res.error = "\"uvfx\": 1（版）が要る"; return res; }
    VfxAsset& a = res.asset;
    if (j.contains("name") && j["name"].is_string()) a.name = j["name"].get<std::string>();
    if (j.contains("duration"))
    {
        if (!j["duration"].is_number() || !FiniteIn(j["duration"].get<float>(), 0.0f, 36000.0f)) { res.error = "duration は 0..36000"; return res; }
        a.duration = j["duration"].get<float>();
    }
    if (j.contains("loop"))
    {
        if (!j["loop"].is_boolean()) { res.error = "loop は true / false"; return res; }
        a.loop = j["loop"].get<bool>();
    }
    if (!ParseList(j, "layers", kMaxLayersPerAsset, a.layers, ParseLayer, res) || !ParseList(j, "lights", kMaxLightsPerAsset, a.lights, ParseLight, res) ||
        !ParseList(j, "events", kMaxEventsPerAsset, a.events, ParseEvent, res) || !ParseList(j, "screen", kMaxScreenPerAsset, a.screen, ParseScreen, res)) return res;
    if (j.contains("floorMirror"))
    {
        const json& m = j["floorMirror"];
        if (!m.is_object()) { res.error = "floorMirror は { \"strength\": 0..4, \"height\": m }"; return res; }
        const json s = m.value("strength", json(1.0f)), h = m.value("height", json(0.0f));
        if (!s.is_number() || !FiniteIn(s.get<float>(), 0.0f, 4.0f)) { res.error = "floorMirror.strength は 0..4"; return res; }
        if (!h.is_number() || !FiniteIn(h.get<float>(), -10000.0f, 10000.0f)) { res.error = "floorMirror.height は -10000..10000"; return res; }
        a.mirrorStrength = s.get<float>();
        a.mirrorHeight = h.get<float>();
    }
    std::stable_sort(a.events.begin(), a.events.end(), [](const EventDesc& x, const EventDesc& y) { return x.t < y.t; });
    if (!a.loop && a.duration > 0.0f)
        for (size_t i = 0; i < a.layers.size(); ++i)
            if (a.layers[i].start + a.layers[i].duration > a.duration + 1.0e-4f)
                res.warnings.push_back("layers[" + std::to_string(i) + "]: start + duration がエフェクトの duration を超えている（duration で切れる）");
    for (const ScreenDesc& s : a.screen)   // 光に敏感な人のため、1 秒に 3 回を超えて光らせない
        if (s.type == ScreenType::Flash &&
            std::count_if(a.screen.begin(), a.screen.end(), [&](const ScreenDesc& o) { return o.type == ScreenType::Flash && o.t >= s.t && o.t < s.t + 1.0f; }) > 3)
        { res.warnings.push_back("screen: flash が 1 秒に 3 回を超えている（光に敏感な人に危ない）"); break; }
    const bool canOmitEmitters = !a.layers.empty() || !a.lights.empty() || !a.screen.empty();   // 粒子の無いエフェクト
    if (!j.contains("emitters")) { if (!canOmitEmitters) { res.error = "emitters（1 個以上の配列）が要る"; return res; } j["emitters"] = json::array(); }
    if (!j["emitters"].is_array() || (j["emitters"].empty() && !canOmitEmitters)) { res.error = "emitters（1 個以上の配列）が要る"; return res; }
    if (j["emitters"].size() > kMaxEmittersPerAsset) { res.error = "emitters は " + std::to_string(kMaxEmittersPerAsset) + " 個まで"; return res; }
    for (size_t i = 0; i < j["emitters"].size(); ++i)
    {
        EmitterDesc e;
        std::string err;
        if (!ParseEmitter(j["emitters"][i], e, err, res.warnings)) { res.error = "emitters[" + std::to_string(i) + "]: " + err; return res; }
        // GPU の命令に落ちること（引数の相互チェック）も読み込み時に確かめる
        CompiledEmitter ce;
        if (!CompileEmitter(e, ce, err)) { res.error = "emitters[" + std::to_string(i) + "]: " + err; return res; }
        a.emitters.push_back(std::move(e));
    }
    for (auto it = j.begin(); it != j.end(); ++it)
    {
        static const char* known[] = { "uvfx", "name", "duration", "loop", "emitters", "layers", "lights", "events", "screen", "budget", "floorMirror" };   // budget は説明用（絵にも重さの上限にも使わない）
        bool ok = false;
        for (const char* k : known) if (it.key() == k) ok = true;
        if (!ok) res.warnings.push_back("未知のキー '" + it.key() + "' は無視した");
    }
    res.ok = true;
    return res;
}

float EmitterEndSize(const EmitterDesc& e)
{
    float best = 0.0f;
    for (const ModuleDesc& m : e.init)
    {
        if (m.module != "size" || !m.params.contains("end") || !m.params["end"].is_array()) continue;
        for (const auto& v : m.params["end"])
            if (v.is_number()) best = std::max(best, v.get<float>());
    }
    return best;
}

std::string SerializeUvfx(const VfxAsset& a)
{
    json j = json::object();
    j["uvfx"] = 1;
    j["name"] = a.name;
    j["duration"] = a.duration;
    j["loop"] = a.loop;
    j["emitters"] = json::array();
    for (const EmitterDesc& e : a.emitters)
    {
        json je = json::object();
        je["name"] = e.name;
        je["maxParticles"] = e.maxParticles;
        json sp = json::object();
        sp["rate"] = e.spawn.rate;
        sp["startDelay"] = e.spawn.startDelay;
        sp["bursts"] = json::array();
        for (const BurstDesc& b : e.spawn.bursts) sp["bursts"].push_back({ {"t", b.t}, {"count", b.count} });
        je["spawn"] = sp;
        auto mods = [](const std::vector<ModuleDesc>& v)
        {
            json arr = json::array();
            for (const ModuleDesc& m : v)
            {
                json o = json::object();
                o["module"] = m.module;
                for (auto it = m.params.begin(); it != m.params.end(); ++it) o[it.key()] = it.value();
                arr.push_back(std::move(o));
            }
            return arr;
        };
        je["init"] = mods(e.init);
        je["update"] = mods(e.update);
        json r = json::object();
        r["kind"]  = e.render.kind == RenderKind::Flipbook ? "flipbook" : "sprite";
        r["blend"] = e.render.blend == Blend::Alpha ? "alpha" : "additive";
        switch (e.render.fade)
        {
        case Fade::None:   r["fade"] = "none"; break;
        case Fade::Linear: r["fade"] = "linear"; break;
        case Fade::Quad:   r["fade"] = "quad"; break;
        default:           r["fade"] = "inout"; break;
        }
        r["softDistance"] = e.render.softDistance;
        // W2-D1: 既定のままなら書かない（既存のアセットの書き出しを変えない）
        if (e.render.softMode != SoftMode::Linear) r["softMode"] = e.render.softMode == SoftMode::Contrast ? "contrast" : "sphere";
        if (e.render.softContrast != 2.0f) r["softContrast"] = e.render.softContrast;
        // W2-D2: 既定（auto / 8）のままなら書かない
        if (e.render.sort != SortMode::Auto)
        {
            static const char* kSortNames[] = { "auto", "viewDepth", "viewDistance", "oldestFirst", "none" };
            r["sort"] = kSortNames[static_cast<int>(e.render.sort)];
        }
        if (e.render.sortPriority != 8u) r["sortPriority"] = e.render.sortPriority;
        // W2-D3: 既定（full / velocity なし）のままなら書かない
        if (e.render.resolution != Resolution::Full) r["resolution"] = e.render.resolution == Resolution::Half ? "half" : "auto";
        if (e.render.velocityWrite || e.render.velocityAlphaMin != 0.5f)
            r["velocity"] = json{ {"write", e.render.velocityWrite}, {"alphaMin", e.render.velocityAlphaMin} };
        if (e.render.nearFadeStart != 0.1f || e.render.nearFadeLen != 0.3f) r["nearFade"] = json::array({ e.render.nearFadeStart, e.render.nearFadeLen });
        r["intensity"] = e.render.intensity;
        r["stretch"] = e.render.stretch;
        if (!e.render.texture.empty()) r["texture"] = e.render.texture;
        if (e.render.kind == RenderKind::Flipbook || e.render.flipCols != 1 || e.render.flipRows != 1 || e.render.flipFps != 0.0f)
        {
            json fb = { {"cols", e.render.flipCols}, {"rows", e.render.flipRows}, {"fps", e.render.flipFps} };
            if (e.render.flipFrames != 0) fb["frames"] = e.render.flipFrames;
            if (e.render.kind == RenderKind::Flipbook)
            {
                fb["channels"] = e.render.flipChannels;
                if (!e.render.flipDbf.empty()) fb["dbf"] = e.render.flipDbf;
                if (!e.render.flipMv.empty()) fb["mv"] = e.render.flipMv;
                fb["mvRange"] = e.render.flipMvRange;
                fb["anchor"] = e.render.AnchorBottom() ? "bottom" : "center";
                fb["tempMin"] = e.render.flipTempMin; fb["tempMax"] = e.render.flipTempMax; fb["emission"] = e.render.flipEmission;
                fb["erodeStart"] = e.render.flipErodeStart; fb["erodeWidth"] = e.render.flipErodeWidth;
                fb["rootFade"] = e.render.flipRootFade;
                if (e.render.flipRootFadeLit >= 0.0f) fb["rootFadeLit"] = e.render.flipRootFadeLit;
            }
            r["flipbook"] = std::move(fb);
        }
        je["render"] = r;
        j["emitters"].push_back(std::move(je));
    }
    // 無いものはキーごと書かない（従来のファイルの正規形を変えない）
    for (const LayerDesc& l : a.layers)
    {
        static const char* const kBlend[] = { "add", "alpha", "solid", "distort" };
        json o = { {"name", l.name}, {"shader", l.shader}, {"grid", { l.gridU, l.gridV }}, {"instances", l.instances}, {"blend", kBlend[static_cast<int>(l.blend)]},
                   {"start", l.start}, {"duration", l.duration}, {"offset", Arr(l.offset, 3)}, {"rotate", Arr(l.rotate, 3)}, {"scale", Arr(l.scale, 3)},
                   {"intensity", l.intensity}, {"softDistance", l.softDistance}, {"order", l.order},
                   {"resolution", l.resolution == Resolution::Half ? "half" : "full"}, {"bounds", l.bounds},
                   {"colorA", Arr(l.colorA, 4)}, {"colorB", Arr(l.colorB, 4)}, {"colorC", Arr(l.colorC, 4)} };
        if (!l.envelope.empty()) o["envelope"] = EnvJson(l.envelope);
        json p = json::object();
        for (int i = 0; i < 8; ++i)
            if (std::any_of(l.params[i], l.params[i] + 4, [](float v) { return v != 0.0f; })) p["p" + std::to_string(i)] = Arr(l.params[i], 4);
        o["params"] = std::move(p);
        if (l.refine > 0.0f) o["refine"] = l.refine;
        if (l.ownLights != 2) o["ownLights"] = l.ownLights;
        if (!l.volume.empty()) o["volume"] = l.volume;
        if (l.light.res > 0)
            o["light"] = { {"res", l.light.res}, {"sigma", l.light.sigma}, {"edge", Arr(l.light.edge, 2)}, {"fire", Arr(l.light.fire, 2)}, {"margin", l.light.margin}, {"fade", l.light.fade}, {"rise", l.light.rise}, {"shadow", l.light.shadow} };
            if (l.light.stop[1] > 0.0f) o["light"]["stop"] = Arr(l.light.stop, 2);
        j["layers"].push_back(std::move(o));
    }
    for (const LightDesc& l : a.lights)
    {
        json o = { {"offset", Arr(l.offset, 3)}, {"color", Arr(l.color, 3)}, {"intensity", l.intensity}, {"range", l.range}, {"start", l.start}, {"duration", l.duration} };
        if (!l.envelope.empty()) o["envelope"] = EnvJson(l.envelope);
        if (l.rise != 0.0f) o["rise"] = l.rise;
        if (l.radius != 0.0f) o["radius"] = l.radius;
        if (l.specular != kLightSpecularDefault) o["specular"] = l.specular;
        if (l.flickerAmount != 0.0f || l.flickerSpeed != 8.0f) o["flicker"] = { {"amount", l.flickerAmount}, {"speed", l.flickerSpeed} };
        if (l.castShadow) o["castShadow"] = true;
        j["lights"].push_back(std::move(o));
    }
    for (const EventDesc& e : a.events)
        j["events"].push_back({ {"t", e.t}, {"name", e.name}, {"offset", Arr(e.offset, 3)}, {"radius", e.radius} });
    if (a.mirrorStrength > 0.0f) j["floorMirror"] = { {"strength", a.mirrorStrength}, {"height", a.mirrorHeight} };
    for (const ScreenDesc& s : a.screen)
    {
        json o = { {"type", kScreenTypes[static_cast<int>(s.type)]}, {"t", s.t}, {"duration", s.duration}, {"amount", s.amount}, {"radius", s.radius}, {"offset", Arr(s.offset, 3)} };
        if (!s.envelope.empty()) o["envelope"] = EnvJson(s.envelope);
        if (s.type == ScreenType::Flash) o["color"] = Arr(s.color, 3);
        if (s.type == ScreenType::Shake) o["speed"] = s.speed;
        j["screen"].push_back(std::move(o));
    }
    return j.dump(2);
}

bool CompileEmitter(const EmitterDesc& e, CompiledEmitter& out, std::string& error)
{
    out = CompiledEmitter{};
    float maxLife = 1.0f;   // lifetime モジュールが無いときの既定（1 秒）
    for (int stage = 0; stage < 2; ++stage)
    {
        const bool isInit = stage == 0;
        const auto& src = isInit ? e.init : e.update;
        auto& dst = isInit ? out.init : out.update;
        for (size_t i = 0; i < src.size(); ++i)
        {
            GOp op{};
            std::string err;
            if (!CompileModule(src[i], isInit, op, err))
            {
                error = std::string(isInit ? "init[" : "update[") + std::to_string(i) + "]: " + err;
                return false;
            }
            if (isInit && op.op == kOpLifetime) maxLife = op.c[1];
            dst.push_back(op);
        }
    }
    // W2-D1: collision は update の最後に 1 個。plane は collision の前に最大 4 枚で、collision が要る（係数を借りる）
    {
        int collIdx = -1, collCount = 0, planes = 0, lastPlane = -1;
        for (size_t i = 0; i < out.update.size(); ++i)
        {
            if (out.update[i].op == kOpCollide) { collIdx = static_cast<int>(i); ++collCount; }
            else if (out.update[i].op == kOpPlane) { ++planes; lastPlane = static_cast<int>(i); }
        }
        if (collCount > 1) { error = "update: collision は 1 個まで"; return false; }
        if (planes > static_cast<int>(kMaxPlanesPerEmitter)) { error = "update: plane は " + std::to_string(kMaxPlanesPerEmitter) + " 枚まで"; return false; }
        if (planes > 0 && collIdx < 0) { error = "update[" + std::to_string(lastPlane) + "]: plane は collision が要る（反発・摩擦などの係数を借りる）"; return false; }
        if (collIdx >= 0 && collIdx != static_cast<int>(out.update.size()) - 1)
        { error = "update[" + std::to_string(collIdx) + "]: collision は update の最後に置く"; return false; }
    }
    out.maxLife = maxLife;
    return true;
}

} // namespace dx12e::vfx
