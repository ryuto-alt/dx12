#include "project/CommitSuggest.h"
#include "project/GitIntegration.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace dx12e::commitsuggest
{

namespace
{
std::string Lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Slash(std::string s)
{
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string BaseName(const std::string& path)
{
    const std::string p = Slash(path);
    const size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string ExtOf(const std::string& path)
{
    const std::string b = BaseName(path);
    const size_t d = b.find_last_of('.');
    return d == std::string::npos || d == 0 ? std::string() : Lower(b.substr(d));
}

bool Contains(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// 先頭の maxShown 件を「・」でつなぎ、残りは「ほか N 件」
std::string JoinNames(const std::vector<std::string>& names, size_t maxShown = 3)
{
    std::string out;
    for (size_t i = 0; i < names.size() && i < maxShown; ++i)
    {
        if (i) out += "・";
        out += names[i];
    }
    if (names.size() > maxShown) out += " ほか " + std::to_string(names.size() - maxShown) + " 件";
    return out;
}

// 「A・B ほか N 件を追加」「A を追加」の形にする
std::string Phrase(const std::vector<std::string>& names, const char* verb)
{
    const std::string joined = JoinNames(names);
    const bool more = names.size() > 3;
    return joined + (more ? "" : " ") + "を" + verb;
}

void PushUnique(std::vector<std::string>& v, const std::string& s)
{
    if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
}
} // namespace

FileKind ClassifyPath(const std::string& pathIn)
{
    const std::string path = Lower(Slash(pathIn));
    const std::string ext = ExtOf(path);
    const std::string base = BaseName(path);
    if (Contains(path, ".parts/")) return FileKind::Scene;
    if (ext == ".json" && (path.rfind("scenes/", 0) == 0 || Contains(path, "/scenes/"))) return FileKind::Scene;
    if (ext == ".lua") return FileKind::Script;
    if (base == ".gitattributes" || base == ".gitignore" || base == "settings.json" || base == "project.json"
        || base == "build.json" || base == "input.json" || ext == ".ini" || ext == ".cfg" || ext == ".toml"
        || ext == ".yaml" || ext == ".yml" || path.rfind("settings/", 0) == 0 || path.rfind("config/", 0) == 0)
        return FileKind::Settings;
    static const char* kAsset[] = { ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".dds", ".hdr", ".exr", ".gltf", ".glb", ".fbx",
        ".obj", ".wav", ".ogg", ".mp3", ".flac", ".prefab", ".dxmat", ".mat", ".dxmg", ".hf", ".smsh", ".splat",
        ".terrainlayers", ".ttf", ".otf", ".uianim", ".spranim", ".animfsm", ".blend", ".psd", ".bin", ".hlsl" };
    for (const char* a : kAsset) if (ext == a) return FileKind::Asset;
    return FileKind::Other;
}

std::string SceneNameOf(const std::string& pathIn)
{
    const std::string path = Slash(pathIn);
    const size_t parts = path.find(".parts/");
    if (parts != std::string::npos)
    {
        const std::string head = path.substr(0, parts);
        return BaseName(head);
    }
    std::string b = BaseName(path);
    const size_t d = b.find_last_of('.');
    return d == std::string::npos || d == 0 ? b : b.substr(0, d);
}

std::string FieldLabel(const std::string& component, const std::string& field)
{
    static const std::map<std::string, std::string> kMap = {
        { "position", "位置" },   { "rotation", "回転" },     { "scale", "大きさ" },   { "intensity", "強さ" },
        { "color", "色" },        { "range", "範囲" },        { "enabled", "有効" },   { "modelPath", "モデル" },
        { "texture", "テクスチャ" }, { "mass", "質量" },      { "volume", "音量" },    { "fov", "視野角" },
        { "script", "スクリプト" }, { "scriptPath", "スクリプト" }, { "castShadow", "影" }, { "material", "マテリアル" },
        { "size", "サイズ" },     { "speed", "速さ" },        { "visible", "表示" },
    };
    if (!field.empty())
    {
        auto it = kMap.find(field);
        if (it != kMap.end()) return it->second;
        return field;
    }
    return component;
}

SceneSummary SummarizeScene(const std::string& sceneName, const scenediff::DiffResult& diff)
{
    SceneSummary s;
    s.sceneName = sceneName;
    for (const scenediff::EntityChange& e : diff.entities)
    {
        if (e.kind == scenediff::EntityChangeKind::Added) { s.added.push_back(e.name); continue; }
        if (e.kind == scenediff::EntityChangeKind::Removed) { s.removed.push_back(e.name); continue; }
        EntityEdit ed;
        ed.name = e.name;
        if (e.renamed) PushUnique(ed.fields, "名前");
        if (e.parentChanged || !e.addedComponents.empty() || !e.removedComponents.empty()) ed.structural = true;
        for (const scenediff::FieldChange& f : e.fields) PushUnique(ed.fields, FieldLabel(f.component, f.field));
        s.modified.push_back(std::move(ed));
    }
    s.settingsChanged = !diff.settings.empty();
    s.orderOnly = diff.entities.empty() && diff.settings.empty() && diff.orderChanged;
    return s;
}

namespace
{
std::string SceneSentence(const SceneSummary& s)
{
    std::vector<std::string> parts;
    if (!s.added.empty())   parts.push_back(Phrase(s.added, "追加"));
    if (!s.removed.empty()) parts.push_back(Phrase(s.removed, "削除"));
    size_t shown = 0;
    for (const EntityEdit& e : s.modified)
    {
        if (shown >= 3) break;
        ++shown;
        if (!e.structural && !e.fields.empty() && e.fields.size() <= 2)
        {
            std::string f;
            for (size_t i = 0; i < e.fields.size(); ++i) { if (i) f += "・"; f += e.fields[i]; }
            parts.push_back(e.name + " の" + f + "を変更");
        }
        else
            parts.push_back(e.name + " を変更");
    }
    if (s.modified.size() > shown) parts.push_back("ほか " + std::to_string(s.modified.size() - shown) + " 件を変更");
    if (s.settingsChanged) parts.push_back("シーン設定を変更");
    if (parts.empty()) return "シーン " + s.sceneName + " を更新";
    std::string out = "シーン " + s.sceneName + ": ";
    for (size_t i = 0; i < parts.size(); ++i) { if (i) out += "、"; out += parts[i]; }
    return out;
}
} // namespace

std::string Compose(const Input& in)
{
    std::vector<std::string> groups;

    // シーン: 中身を読めたものは文にし、読めなかったものはファイル名の文にまとめる
    std::set<std::string> summarized;
    for (const SceneSummary& s : in.scenes) { groups.push_back(SceneSentence(s)); summarized.insert(s.sceneName); }

    struct Bucket { std::vector<std::string> added, changed, removed; };
    auto add = [](Bucket& b, char st, const std::string& name) {
        auto& v = st == 'A' ? b.added : st == 'D' ? b.removed : b.changed;
        PushUnique(v, name);
    };
    std::map<FileKind, Bucket> buckets;
    for (const FileChangeIn& f : in.files)
    {
        const FileKind k = ClassifyPath(f.path);
        if (k == FileKind::Scene)
        {
            const std::string name = SceneNameOf(f.path);
            if (summarized.count(name)) continue;
            add(buckets[k], f.status, name);
        }
        else
            add(buckets[k], f.status, BaseName(f.path));
    }
    auto label = [](FileKind k) {
        switch (k)
        {
        case FileKind::Scene:    return "シーン";
        case FileKind::Script:   return "スクリプト";
        case FileKind::Asset:    return "素材";
        case FileKind::Settings: return "設定";
        default:                 return "ファイル";
        }
    };
    for (FileKind k : { FileKind::Scene, FileKind::Script, FileKind::Asset, FileKind::Settings, FileKind::Other })
    {
        auto it = buckets.find(k);
        if (it == buckets.end()) continue;
        const Bucket& b = it->second;
        std::vector<std::string> segs;
        if (!b.added.empty())   segs.push_back(Phrase(b.added, "追加"));
        if (!b.changed.empty()) segs.push_back(Phrase(b.changed, "変更"));
        if (!b.removed.empty()) segs.push_back(Phrase(b.removed, "削除"));
        std::string g = label(k);
        g += " ";
        for (size_t i = 0; i < segs.size(); ++i) { if (i) g += "、"; g += segs[i]; }
        groups.push_back(std::move(g));
    }
    std::string out;
    for (size_t i = 0; i < groups.size(); ++i) { if (i) out += "／"; out += groups[i]; }
    return out;
}

namespace
{
bool ReadFileText(const fs::path& p, std::string& out, std::uintmax_t limit)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    if (fs::file_size(p, ec) > limit) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}
} // namespace

std::string Suggest(const std::string& workDir, const std::atomic<bool>* cancel)
{
    GitStatusResult st = GitIntegration::QueryStatus(workDir, /*optionalLocks=*/false, cancel);
    if (!st.ok) return {};
    Input in;
    constexpr std::uintmax_t kSceneLimit = 32ull * 1024 * 1024;
    for (const auto& e : st.snap.entries)
    {
        if (e.kind == gitparse::StatusKind::Unmerged) continue;
        FileChangeIn f;
        f.path = e.path;
        f.status = e.uiStatus;
        in.files.push_back(f);
        if (cancel && cancel->load()) return {};
    }

    // 中身を読めるシーン（分割保存のセルファイルは対象外）
    std::set<std::string> done;
    for (const FileChangeIn& f : in.files)
    {
        if (ClassifyPath(f.path) != FileKind::Scene || f.path.find(".parts/") != std::string::npos) continue;
        if (ExtOf(f.path) != ".json" || !done.insert(f.path).second) continue;
        scenediff::json before = scenediff::json::object(), after = scenediff::json::object();
        before["entities"] = scenediff::json::array();
        after["entities"]  = scenediff::json::array();
        if (f.status != 'A')
        {
            GitRunOptions o; o.timeoutMs = 60000; o.cancel = cancel; o.optionalLocks = false;
            GitResult r = GitIntegration::RunGitArgs(workDir, { "show", "HEAD:" + f.path }, o);
            if (!r.ok()) continue;
            scenediff::json j = scenediff::json::parse(r.out, nullptr, false);
            if (j.is_discarded() || !j.is_object()) continue;
            before = std::move(j);
        }
        if (f.status != 'D')
        {
            std::string text;
            if (!ReadFileText(fs::path(std::u8string(workDir.begin(), workDir.end())) / fs::path(std::u8string(f.path.begin(), f.path.end())), text, kSceneLimit)) continue;
            scenediff::json j = scenediff::json::parse(text, nullptr, false);
            if (j.is_discarded() || !j.is_object()) continue;
            after = std::move(j);
        }
        in.scenes.push_back(SummarizeScene(SceneNameOf(f.path), scenediff::Diff(before, after)));
    }
    return Compose(in);
}

} // namespace dx12e::commitsuggest
