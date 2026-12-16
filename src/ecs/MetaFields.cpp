#include "ecs/MetaFields.h"

#include <cctype>
#include <cstdint>
#include <cstring>

#include "ecs/ComponentMeta.h"
#include "ecs/components/AudioReverbZone.h"
#include "ecs/components/AudioSource.h"
#include "ecs/components/Brain.h"
#include "ecs/components/CameraComponent.h"
#include "ecs/components/CharacterController.h"
#include "ecs/components/Colliders.h"
#include "ecs/components/DecalComponent.h"
#include "ecs/components/FootIK.h"
#include "ecs/components/Lights.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/MeshRenderer.h"
#include "ecs/components/RigidBody.h"
#include "ecs/components/Sprite2D.h"
#include "ecs/components/SpriteAnimator.h"
#include "ecs/components/TrailRenderer.h"
#include "ecs/components/Transform.h"
#include "ecs/components/UIAnimator.h"
#include "ecs/components/UIButton.h"
#include "ecs/components/UICanvas.h"
#include "ecs/components/UIImage.h"
#include "ecs/components/UILayout.h"
#include "ecs/components/UIRect.h"
#include "ecs/components/UIScrollView.h"
#include "ecs/components/UISlider.h"
#include "ecs/components/UIText.h"
#include "ecs/components/UIToggle.h"

namespace dx12e::metafield
{

using json = nlohmann::json;
using namespace DirectX;

namespace
{

using HandleFn = entt::meta_any (*)(entt::registry&, entt::entity);

template <class T>
entt::meta_any HandleOf(entt::registry& reg, entt::entity e)
{
    if (e == entt::null || !reg.valid(e)) return {};
    T* p = reg.try_get<T>(e);
    if (!p) return {};
    return entt::forward_as_meta(*p);
}

struct Entry { const char* name; HandleFn fn; };

// core/SequencerApply.cpp の CompTable と同じ並び（meta 登録済みの「実体を持つ部品」）。
const std::vector<Entry>& Table()
{
    static const std::vector<Entry> t = {
        { "Transform", &HandleOf<Transform> },
        { "PointLight", &HandleOf<PointLight> },
        { "DirectionalLight", &HandleOf<DirectionalLight> },
        { "SpotLight", &HandleOf<SpotLight> },
        { "CameraComponent", &HandleOf<CameraComponent> },
        { "RigidBody", &HandleOf<RigidBody> },
        { "BoxCollider", &HandleOf<BoxCollider> },
        { "SphereCollider", &HandleOf<SphereCollider> },
        { "CapsuleCollider", &HandleOf<CapsuleCollider> },
        { "CharacterController", &HandleOf<CharacterController> },
        { "AudioReverbZone", &HandleOf<AudioReverbZone> },
        { "AudioSource", &HandleOf<AudioSource> },
        { "Sprite2D", &HandleOf<Sprite2D> },
        { "TrailRenderer", &HandleOf<TrailRenderer> },
        { "DecalComponent", &HandleOf<DecalComponent> },
        { "UICanvas", &HandleOf<UICanvas> },
        { "UIRect", &HandleOf<UIRect> },
        { "UIImage", &HandleOf<UIImage> },
        { "UIText", &HandleOf<UIText> },
        { "UIButton", &HandleOf<UIButton> },
        { "UISlider", &HandleOf<UISlider> },
        { "UIScrollView", &HandleOf<UIScrollView> },
        { "UILayout", &HandleOf<UILayout> },
        { "UIToggle", &HandleOf<UIToggle> },
        { "UIAnimator", &HandleOf<UIAnimator> },
        { "SpriteAnimator", &HandleOf<SpriteAnimator> },
        { "FootIK", &HandleOf<FootIK> },
        { "Brain", &HandleOf<Brain> },
    };
    return t;
}

const Entry* FindEntry(const std::string& comp)
{
    for (const Entry& e : Table()) if (comp == e.name) return &e;
    return nullptr;
}

entt::meta_type MetaTypeOf(const std::string& comp)
{
    RegisterCoreComponentMeta();
    return entt::resolve(entt::hashed_string::value(comp.c_str(), comp.size()));
}

// meta_any → json。表せない型は ok=false。
json ToJson(entt::meta_any v, bool& ok)
{
    ok = true;
    const entt::meta_type t = v.type();
    if (t == entt::resolve<float>()) return v.cast<float>();
    if (t == entt::resolve<double>()) return v.cast<double>();
    if (t == entt::resolve<std::int32_t>()) return v.cast<std::int32_t>();
    if (t == entt::resolve<std::uint32_t>()) return v.cast<std::uint32_t>();
    if (t == entt::resolve<bool>()) return v.cast<bool>();
    if (t == entt::resolve<std::string>()) return v.cast<std::string>();
    if (t == entt::resolve<XMFLOAT2>()) { const auto& a = v.cast<const XMFLOAT2&>(); return json::array({ a.x, a.y }); }
    if (t == entt::resolve<XMFLOAT3>()) { const auto& a = v.cast<const XMFLOAT3&>(); return json::array({ a.x, a.y, a.z }); }
    if (t == entt::resolve<XMFLOAT4>()) { const auto& a = v.cast<const XMFLOAT4&>(); return json::array({ a.x, a.y, a.z, a.w }); }
    if (t.is_enum())
    {
        // ★allow_cast<int> は uint8_t 土台の enum（MotionType など）で落ちる（V2 の dryRun 差分が RigidBody を読んで発覚）。
        //   実体の大きさで読む（enum は負にならない前提で 1 / 2 バイトは符号なし、4 バイトは符号あり）。
        if (const void* p = v.base().data())
        {
            switch (t.size_of())
            {
            case 1: return static_cast<int>(*static_cast<const std::uint8_t*>(p));
            case 2: return static_cast<int>(*static_cast<const std::uint16_t*>(p));
            case 4: return *static_cast<const std::int32_t*>(p);
            default: break;
            }
        }
    }
    ok = false;
    return json();
}

bool FromJson(const entt::meta_data& d, entt::meta_any& handle, const json& j)
{
    const entt::meta_type t = d.type();
    if (t == entt::resolve<float>()) { if (!j.is_number()) return false; return d.set(handle, j.get<float>()); }
    if (t == entt::resolve<double>()) { if (!j.is_number()) return false; return d.set(handle, j.get<double>()); }
    if (t == entt::resolve<std::int32_t>()) { if (!j.is_number()) return false; return d.set(handle, static_cast<std::int32_t>(j.get<double>())); }
    if (t == entt::resolve<std::uint32_t>()) { if (!j.is_number()) return false; return d.set(handle, static_cast<std::uint32_t>(j.get<double>())); }
    if (t == entt::resolve<bool>()) { if (!j.is_boolean()) return false; return d.set(handle, j.get<bool>()); }
    if (t == entt::resolve<std::string>()) { if (!j.is_string()) return false; return d.set(handle, j.get<std::string>()); }
    if (t == entt::resolve<XMFLOAT2>()) { if (!j.is_array() || j.size() < 2) return false; return d.set(handle, XMFLOAT2{ j[0].get<float>(), j[1].get<float>() }); }
    if (t == entt::resolve<XMFLOAT3>()) { if (!j.is_array() || j.size() < 3) return false; return d.set(handle, XMFLOAT3{ j[0].get<float>(), j[1].get<float>(), j[2].get<float>() }); }
    if (t == entt::resolve<XMFLOAT4>()) { if (!j.is_array() || j.size() < 4) return false; return d.set(handle, XMFLOAT4{ j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() }); }
    if (t.is_enum())
    {
        if (!j.is_number()) return false;
        entt::meta_any a{ static_cast<int>(j.get<double>()) };
        if (!a.allow_cast(t)) return false;
        return d.set(handle, a);
    }
    return false;
}

// ---- 疑似部品 MeshRenderer ----
const char* const kMrFields[] = { "metallic", "roughness", "opacity", "emissiveIntensity" };

float* MrField(MeshRenderer& mr, const std::string& f)
{
    if (f == "metallic") return &mr.overrideMetallic;
    if (f == "roughness") return &mr.overrideRoughness;
    if (f == "opacity") return &mr.opacity;
    if (f == "emissiveIntensity") return &mr.overrideEmissiveIntensity;
    return nullptr;
}

// ---- 疑似部品 LuaScript ----
ScriptProp* FindProp(LuaScript& ls, const std::string& name)
{
    for (ScriptProp& p : ls.props) if (p.name == name) return &p;
    return nullptr;
}

json PropToJson(const ScriptProp& p)
{
    switch (p.type)
    {
    case ScriptPropType::Float:
    case ScriptPropType::Int: return p.num;
    case ScriptPropType::Bool: return p.b;
    case ScriptPropType::String:
    case ScriptPropType::Entity: return p.str;
    case ScriptPropType::Vec3:
    case ScriptPropType::Color: return json::array({ p.vec.x, p.vec.y, p.vec.z });
    }
    return json();
}

bool PropFromJson(ScriptProp& p, const json& j)
{
    switch (p.type)
    {
    case ScriptPropType::Float:
    case ScriptPropType::Int: if (!j.is_number()) return false; p.num = j.get<double>(); return true;
    case ScriptPropType::Bool: if (!j.is_boolean()) return false; p.b = j.get<bool>(); return true;
    case ScriptPropType::String:
    case ScriptPropType::Entity: if (!j.is_string()) return false; p.str = j.get<std::string>(); return true;
    case ScriptPropType::Vec3:
    case ScriptPropType::Color:
        if (!j.is_array() || j.size() < 3) return false;
        p.vec = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>() };
        return true;
    }
    return false;
}

std::string Norm(const std::string& s)
{
    std::string r;
    for (unsigned char c : s) if (c < 128 && std::isalnum(c)) r.push_back(static_cast<char>(std::tolower(c)));
    return r;
}

} // namespace

const char* NameFromMetaId(entt::id_type id)
{
    if (id == 0) return nullptr;
    for (const Entry& e : Table())
        if (entt::hashed_string::value(e.name, std::strlen(e.name)) == id) return e.name;
    return nullptr;
}

std::vector<std::string> ComponentNames()
{
    std::vector<std::string> out;
    for (const Entry& e : Table()) out.emplace_back(e.name);
    out.emplace_back("MeshRenderer");
    out.emplace_back("LuaScript");
    return out;
}

bool Has(entt::registry& reg, entt::entity e, const std::string& comp)
{
    if (e == entt::null || !reg.valid(e)) return false;
    if (comp == "MeshRenderer") return reg.all_of<MeshRenderer>(e);
    if (comp == "LuaScript") return reg.all_of<LuaScript>(e);
    const Entry* en = FindEntry(comp);
    return en && static_cast<bool>(en->fn(reg, e));
}

std::vector<std::string> Fields(entt::registry& reg, entt::entity e, const std::string& comp)
{
    std::vector<std::string> out;
    if (comp == "MeshRenderer") { for (const char* f : kMrFields) out.emplace_back(f); return out; }
    if (comp == "LuaScript")
    {
        if (const LuaScript* ls = (e != entt::null && reg.valid(e)) ? reg.try_get<LuaScript>(e) : nullptr)
            for (const ScriptProp& p : ls->props) out.push_back(p.name);
        return out;
    }
    const entt::meta_type mt = MetaTypeOf(comp);
    const Entry* en = FindEntry(comp);
    if (!mt || !en) return out;
    entt::meta_any h = en->fn(reg, e);
    for (auto&& [id, d] : mt.data())
    {
        (void)id;
        const char* n = d.name();
        if (!n) continue;
        bool ok = true;
        if (h) ToJson(d.get(h), ok);
        else
        {
            const entt::meta_type t = d.type();
            ok = t == entt::resolve<float>() || t == entt::resolve<double>() || t == entt::resolve<std::int32_t>()
              || t == entt::resolve<std::uint32_t>() || t == entt::resolve<bool>() || t == entt::resolve<std::string>()
              || t == entt::resolve<XMFLOAT2>() || t == entt::resolve<XMFLOAT3>() || t == entt::resolve<XMFLOAT4>() || t.is_enum();
        }
        if (ok) out.emplace_back(n);
    }
    return out;
}

bool Read(entt::registry& reg, entt::entity e, const std::string& comp, const std::string& field, json& out)
{
    if (e == entt::null || !reg.valid(e)) return false;
    if (comp == "MeshRenderer")
    {
        MeshRenderer* mr = reg.try_get<MeshRenderer>(e);
        float* f = mr ? MrField(*mr, field) : nullptr;
        if (!f) return false;
        out = *f;
        return true;
    }
    if (comp == "LuaScript")
    {
        LuaScript* ls = reg.try_get<LuaScript>(e);
        ScriptProp* p = ls ? FindProp(*ls, field) : nullptr;
        if (!p) return false;
        out = PropToJson(*p);
        return true;
    }
    const entt::meta_type mt = MetaTypeOf(comp);
    const Entry* en = FindEntry(comp);
    if (!mt || !en) return false;
    entt::meta_any h = en->fn(reg, e);
    if (!h) return false;
    const entt::meta_data d = mt.data(entt::hashed_string::value(field.c_str(), field.size()));
    if (!d) return false;
    bool ok = false;
    json v = ToJson(d.get(h), ok);
    if (!ok) return false;
    out = std::move(v);
    return true;
}

bool Write(entt::registry& reg, entt::entity e, const std::string& comp, const std::string& field, const json& v)
{
    if (e == entt::null || !reg.valid(e)) return false;
    if (comp == "MeshRenderer")
    {
        MeshRenderer* mr = reg.try_get<MeshRenderer>(e);
        float* f = mr ? MrField(*mr, field) : nullptr;
        if (!f || !v.is_number()) return false;
        *f = v.get<float>();
        return true;
    }
    if (comp == "LuaScript")
    {
        LuaScript* ls = reg.try_get<LuaScript>(e);
        ScriptProp* p = ls ? FindProp(*ls, field) : nullptr;
        return p && PropFromJson(*p, v);
    }
    const entt::meta_type mt = MetaTypeOf(comp);
    const Entry* en = FindEntry(comp);
    if (!mt || !en) return false;
    entt::meta_any h = en->fn(reg, e);
    if (!h) return false;
    const entt::meta_data d = mt.data(entt::hashed_string::value(field.c_str(), field.size()));
    if (!d) return false;
    return FromJson(d, h, v);
}

std::vector<FieldDiff> DiffMeta(const entt::meta_any& beforeIn, const entt::meta_any& afterIn)
{
    std::vector<FieldDiff> out;
    entt::meta_any before = beforeIn, after = afterIn;   // get は非 const の meta_any を取る
    if (!before || !after || before.type() != after.type()) return out;
    const char* comp = NameFromMetaId(before.type().id());
    if (!comp) return out;
    RegisterCoreComponentMeta();
    for (auto&& [id, d] : before.type().data())
    {
        (void)id;
        const char* n = d.name();
        if (!n) continue;
        bool okB = false, okA = false;
        json b = ToJson(d.get(before), okB);
        json a = ToJson(d.get(after), okA);
        if (!okB || !okA || b == a) continue;
        out.push_back({ comp, n, std::move(b), std::move(a) });
    }
    return out;
}

std::string MatchFieldByLabel(const std::string& comp, const std::string& label)
{
    const std::string L = Norm(label);
    if (L.empty()) return {};
    std::vector<std::string> names;
    if (comp == "MeshRenderer") { for (const char* f : kMrFields) names.emplace_back(f); }
    else
    {
        const entt::meta_type mt = MetaTypeOf(comp);
        if (!mt) return {};
        for (auto&& [id, d] : mt.data()) { (void)id; if (d.name()) names.emplace_back(d.name()); }
    }
    std::string exact, partial;
    int partialCount = 0;
    for (const std::string& n : names)
    {
        const std::string N = Norm(n);
        if (N == L) { exact = n; break; }
        if (L.size() >= 3 && (L.find(N) != std::string::npos || N.find(L) != std::string::npos) && N.size() >= 3)
        {
            partial = n; ++partialCount;
        }
    }
    if (!exact.empty()) return exact;
    return partialCount == 1 ? partial : std::string();
}

} // namespace dx12e::metafield
