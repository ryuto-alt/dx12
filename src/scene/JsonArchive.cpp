#include "scene/JsonArchive.h"

#include <cmath>

#pragma warning(push)
#pragma warning(disable: 4189 4456 4458 4267 4996)
#include <nlohmann/json.hpp>
#pragma warning(pop)

namespace dx12e
{

using json = nlohmann::json;

JsonArchive::JsonArchive(json& root) : m_reading(false)
{
    if (!root.is_object()) root = json::object();
    m_stack.push_back(&root);
}

JsonArchive::JsonArchive(const json& root) : m_reading(true)
{
    m_stack.push_back(const_cast<json*>(&root));   // 読む側は書き換えない
}

json* JsonArchive::Slot(const char* key)
{
    json& cur = *m_stack.back();
    if (key)
    {
        if (!cur.is_object()) cur = json::object();
        return &cur[key];
    }
    if (!cur.is_array()) cur = json::array();
    cur.push_back(json());
    return &cur.back();
}

const json* JsonArchive::Find(const char* key) const
{
    const json& cur = *m_stack.back();
    if (!key || !cur.is_object()) return nullptr;
    const auto it = cur.find(key);
    return it == cur.end() ? nullptr : &*it;
}

bool JsonArchive::BeginObject(const char* key)
{
    if (m_reading)
    {
        const json* n = Find(key);
        if (!n || !n->is_object()) return false;
        m_stack.push_back(const_cast<json*>(n));
        return true;
    }
    json* s = Slot(key);
    *s = json::object();
    m_stack.push_back(s);
    return true;
}

bool JsonArchive::BeginObjectAt(size_t index)
{
    const json& cur = *m_stack.back();
    if (!cur.is_array() || index >= cur.size() || !cur[index].is_object()) return false;
    m_stack.push_back(const_cast<json*>(&cur[index]));
    return true;
}

void JsonArchive::EndObject() { if (m_stack.size() > 1) m_stack.pop_back(); }

bool JsonArchive::BeginArray(const char* key, size_t& count)
{
    if (m_reading)
    {
        const json* n = Find(key);
        if (!n || !n->is_array()) return false;
        count = n->size();
        m_stack.push_back(const_cast<json*>(n));
        return true;
    }
    json* s = Slot(key);
    *s = json::array();
    if (count) s->get_ref<json::array_t&>().reserve(count);
    m_stack.push_back(s);
    return true;
}

void JsonArchive::EndArray() { if (m_stack.size() > 1) m_stack.pop_back(); }

bool JsonArchive::Has(const char* key) { return Find(key) != nullptr; }

void JsonArchive::Keys(std::vector<std::string>& out)
{
    out.clear();
    const json& cur = *m_stack.back();
    if (cur.is_object()) for (auto it = cur.begin(); it != cur.end(); ++it) out.push_back(it.key());
}

void JsonArchive::PutBool(const char* key, bool v)               { *Slot(key) = v; }
void JsonArchive::PutI32(const char* key, int32_t v)             { *Slot(key) = v; }
void JsonArchive::PutU32(const char* key, uint32_t v)            { *Slot(key) = v; }
void JsonArchive::PutI64(const char* key, int64_t v)             { *Slot(key) = v; }
void JsonArchive::PutU64(const char* key, uint64_t v)            { *Slot(key) = v; }
void JsonArchive::PutF32(const char* key, float v)               { *Slot(key) = v; }
void JsonArchive::PutF64(const char* key, double v)              { *Slot(key) = v; }
void JsonArchive::PutStr(const char* key, const std::string& v)  { *Slot(key) = v; }
void JsonArchive::PutTree(const char* key, const json& v)        { *Slot(key) = v; }

void JsonArchive::PutF32s(const char* key, const float* v, size_t n)
{
    json a = json::array();
    for (size_t i = 0; i < n; ++i) a.push_back(v[i]);
    *Slot(key) = std::move(a);
}

bool JsonArchive::GetBool(const char* key, bool& out)
{
    const json* n = Find(key);
    if (!n || !n->is_boolean()) return false;
    out = n->get<bool>();
    return true;
}
bool JsonArchive::GetI32(const char* key, int32_t& out)
{
    const json* n = Find(key);
    if (!n || !n->is_number()) return false;
    out = n->get<int32_t>();
    return true;
}
bool JsonArchive::GetU32(const char* key, uint32_t& out)
{
    const json* n = Find(key);
    if (!n || !n->is_number()) return false;
    out = n->get<uint32_t>();
    return true;
}
bool JsonArchive::GetI64(const char* key, int64_t& out)
{
    const json* n = Find(key);
    if (!n || !n->is_number()) return false;
    out = n->get<int64_t>();
    return true;
}
bool JsonArchive::GetU64(const char* key, uint64_t& out)
{
    const json* n = Find(key);
    if (!n || !n->is_number()) return false;
    out = n->get<uint64_t>();
    return true;
}
bool JsonArchive::GetF32(const char* key, float& out)
{
    const json* n = Find(key);
    if (!n || !n->is_number()) return false;
    out = n->get<float>();
    return true;
}
bool JsonArchive::GetF64(const char* key, double& out)
{
    const json* n = Find(key);
    if (!n || !n->is_number()) return false;
    out = n->get<double>();
    return true;
}
bool JsonArchive::GetStr(const char* key, std::string& out)
{
    const json* n = Find(key);
    if (!n || !n->is_string()) return false;
    out = n->get_ref<const std::string&>();
    return true;
}
bool JsonArchive::GetF32s(const char* key, float* out, size_t n)
{
    const json* a = Find(key);
    if (!a || !a->is_array() || a->size() < n) return false;
    for (size_t i = 0; i < n; ++i) if (!(*a)[i].is_number()) return false;
    for (size_t i = 0; i < n; ++i) out[i] = (*a)[i].get<float>();
    return true;
}
bool JsonArchive::GetStrAt(size_t index, std::string& out)
{
    const json& cur = *m_stack.back();
    if (!cur.is_array() || index >= cur.size() || !cur[index].is_string()) return false;
    out = cur[index].get_ref<const std::string&>();
    return true;
}
bool JsonArchive::GetTree(const char* key, json& out)
{
    const json* n = Find(key);
    if (!n) return false;
    out = *n;
    return true;
}

} // namespace dx12e
