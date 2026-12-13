#include "project/SceneMergeDriver.h"

#include "core/AtomicFile.h"
#include "project/SceneMerge.h"
#include "scene/SceneFormatV2.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace dx12e::scenemerge
{

namespace fs = std::filesystem;

namespace
{

bool ReadAll(const fs::path& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF)
        out.erase(0, 3);
    return true;
}

bool WriteAll(const fs::path& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    f.flush();
    return static_cast<bool>(f);
}

bool IsBlank(const std::string& s)
{
    return s.find_first_not_of(" \t\r\n") == std::string::npos;
}

int Fail(std::string* message, const std::string& text)
{
    if (message) *message = text;
    return 2;
}

} // namespace

std::string FindProjectRoot(const std::string& anyPathInProject)
{
    std::error_code ec;
    fs::path p = fs::absolute(atomicfile::PathFromUtf8(anyPathInProject), ec);
    if (ec) return {};
    p = p.lexically_normal();
    fs::path dir = fs::is_directory(p, ec) ? p : p.parent_path();
    while (!dir.empty())
    {
        std::error_code e2;
        for (fs::directory_iterator it(dir, e2), end; !e2 && it != end; it.increment(e2))
        {
            std::error_code e3;
            if (it->is_regular_file(e3) && it->path().extension() == ".dx12proj")
                return atomicfile::Utf8FromPath(dir);
        }
        const fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return {};
}

std::string ConflictFileName(const std::string& relPathFromProject)
{
    std::string name;
    for (char c : relPathFromProject)
        name += (c == '/' || c == '\\') ? '_' : c;
    return name + ".json";
}

std::string ConflictFilePath(const std::string& projectRoot, const std::string& relPathFromProject)
{
    const fs::path p = atomicfile::PathFromUtf8(projectRoot) / ".dx12" / "merge-conflicts" /
                       atomicfile::PathFromUtf8(ConflictFileName(relPathFromProject));
    return atomicfile::Utf8FromPath(p);
}

int RunMergeDriver(const std::string& basePath, const std::string& oursPath, const std::string& theirsPath,
                   const std::string& repoRelPath, std::string* message)
{
    std::string baseText, oursText, theirsText;
    if (!ReadAll(atomicfile::PathFromUtf8(oursPath), oursText)) return Fail(message, "ours を開けません: " + oursPath);
    if (!ReadAll(atomicfile::PathFromUtf8(theirsPath), theirsText)) return Fail(message, "theirs を開けません: " + theirsPath);
    if (!ReadAll(atomicfile::PathFromUtf8(basePath), baseText)) baseText.clear();   // 無い = 祖先が無い

    json base = json::object();
    base["entities"] = json::array();
    if (!IsBlank(baseText))
    {
        base = json::parse(baseText, nullptr, /*allow_exceptions=*/false);
        if (base.is_discarded() || !base.is_object()) return Fail(message, "base を JSON として読めません");
    }
    json ours = json::parse(oursText, nullptr, false);
    if (ours.is_discarded() || !ours.is_object()) return Fail(message, "ours を JSON として読めません");
    json theirs = json::parse(theirsText, nullptr, false);
    if (theirs.is_discarded() || !theirs.is_object()) return Fail(message, "theirs を JSON として読めません");

    MergeResult mr = Merge(base, ours, theirs);

    // 保存の形: ours が v2 なら v2。version の無いファイルは theirs に合わせる。
    bool asV2 = scenefmt::IsV2(ours);
    if (!ours.contains("version") && scenefmt::IsV2(theirs)) asV2 = true;
    std::string out;
    try
    {
        out = SerializeMerged(mr.merged, asV2);
    }
    catch (const std::exception& e)
    {
        return Fail(message, std::string("結果を文字列にできません: ") + e.what());
    }
    if (!WriteAll(atomicfile::PathFromUtf8(oursPath), out)) return Fail(message, "結果を書けません: " + oursPath);

    // 競合の一覧
    std::error_code ec;
    fs::path abs = fs::absolute(atomicfile::PathFromUtf8(repoRelPath), ec);
    std::string root = FindProjectRoot(atomicfile::Utf8FromPath(abs));
    if (root.empty()) root = atomicfile::Utf8FromPath(fs::current_path(ec));
    const fs::path rootP = atomicfile::PathFromUtf8(root);
    std::string rel = atomicfile::Utf8FromPath(abs.lexically_normal().lexically_relative(rootP.lexically_normal()));
    if (rel.empty() || rel.rfind("..", 0) == 0) rel = repoRelPath;
    for (char& c : rel) if (c == '\\') c = '/';

    const std::string listPath = ConflictFilePath(root, rel);
    if (mr.conflicts.empty())
    {
        fs::remove(atomicfile::PathFromUtf8(listPath), ec);
        if (message) *message = "競合なし: " + rel;
        return 0;
    }

    json list = json::object();
    list["format"] = 1;
    list["scene"] = rel;
    list["resolution"] = "ours";
    list["conflicts"] = ConflictsToJson(mr.conflicts);
    const fs::path lp = atomicfile::PathFromUtf8(listPath);
    fs::create_directories(lp.parent_path(), ec);
    if (!WriteAll(lp, list.dump(2) + "\n")) return Fail(message, "競合の一覧を書けません: " + listPath);
    if (message) *message = std::to_string(mr.conflicts.size()) + " 件の競合: " + rel;
    return 1;
}

} // namespace dx12e::scenemerge
