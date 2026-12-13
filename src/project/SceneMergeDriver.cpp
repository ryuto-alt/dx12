#include "project/SceneMergeDriver.h"

#include "core/AtomicFile.h"
#include "project/SceneMerge.h"
#include "scene/SceneFormatV2.h"
#include "scene/ScenePartition.h"

#include <exception>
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
        out.erase(0, 3);   // UTF-8 の BOM
    return true;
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

// 分割保存の目次（parts）の count を、作業ツリーのセルファイルから数え直す。読めないセルの count は古い値を残さず消す。
// （マージ中の作業ツリーのセルは、まだマージされていなければ ours の版。次の保存でエンジンが正しい値に書き直す。）
void FixPartsCounts(json& merged, const std::string& sceneAbsUtf8)
{
    if (!merged.is_object()) return;
    const auto it = merged.find("parts");
    if (it == merged.end() || !it->is_array()) return;
    const fs::path dir = atomicfile::PathFromUtf8(scenepart::PartsDirFor(sceneAbsUtf8));
    for (auto& p : *it)
    {
        if (!p.is_object()) continue;
        const auto f = p.find("file");
        if (f == p.end() || !f->is_string() || !scenepart::IsSafePartName(f->get<std::string>())) { p.erase("count"); continue; }
        std::string text;
        json doc;
        if (ReadAll(dir / atomicfile::PathFromUtf8(f->get<std::string>()), text))
            doc = json::parse(text, nullptr, /*allow_exceptions=*/false);
        if (doc.is_object() && doc.contains("entities") && doc["entities"].is_array())
            p["count"] = doc["entities"].size();
        else
            p.erase("count");
    }
}

int RunMergeDriverImpl(const std::string& basePath, const std::string& oursPath, const std::string& theirsPath,
                       const std::string& repoRelPath, std::string* message)
{
    std::string baseText, oursText, theirsText;
    if (!ReadAll(atomicfile::PathFromUtf8(oursPath), oursText)) return Fail(message, "ours を開けません: " + oursPath);
    if (!ReadAll(atomicfile::PathFromUtf8(theirsPath), theirsText)) return Fail(message, "theirs を開けません: " + theirsPath);
    if (!ReadAll(atomicfile::PathFromUtf8(basePath), baseText)) baseText.clear();   // 無い = 祖先が無い

    json base = json::object();   // 祖先が無い（両側が追加した）ときは空。entities も足さない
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

    std::error_code ec;
    const fs::path abs = fs::absolute(atomicfile::PathFromUtf8(repoRelPath), ec);
    FixPartsCounts(mr.merged, atomicfile::Utf8FromPath(abs));

    // 保存の形: ours が v2 なら v2。version の無いファイルは theirs に合わせる。
    bool asV2 = scenefmt::IsV2(ours);
    if (!ours.contains("version") && scenefmt::IsV2(theirs)) asV2 = true;
    const std::string out = SerializeMerged(mr.merged, asV2);

    // 競合の一覧の置き場所
    std::string root = FindProjectRoot(atomicfile::Utf8FromPath(abs));
    if (root.empty()) root = atomicfile::Utf8FromPath(fs::current_path(ec));
    const fs::path rootP = atomicfile::PathFromUtf8(root);
    std::string rel = atomicfile::Utf8FromPath(abs.lexically_normal().lexically_relative(rootP.lexically_normal()));
    if (rel.empty() || rel.rfind("..", 0) == 0) rel = repoRelPath;
    for (char& c : rel) if (c == '\\') c = '/';
    const fs::path listPath = atomicfile::PathFromUtf8(ConflictFilePath(root, rel));

    // 先に競合の一覧を書く（失敗したら %A には触らない）。次に %A を同じフォルダの一時ファイル経由で置き換える。
    const bool conflicts = !mr.conflicts.empty();
    if (conflicts)
    {
        json list = json::object();
        list["format"] = 1;
        list["scene"] = rel;
        list["resolution"] = "ours";
        list["conflicts"] = ConflictsToJson(mr.conflicts);
        fs::create_directories(listPath.parent_path(), ec);
        const atomicfile::Result lr = atomicfile::WriteFile(listPath, list.dump(2) + "\n");
        if (!lr.ok) return Fail(message, "競合の一覧を書けません: " + atomicfile::Utf8FromPath(listPath) + " (" + lr.error + ")");
    }
    const atomicfile::Result wr = atomicfile::WriteFile(atomicfile::PathFromUtf8(oursPath), out);
    if (!wr.ok)
    {
        if (conflicts) fs::remove(listPath, ec);   // 結果を書けなかったので、一覧だけ残さない
        return Fail(message, "結果を書けません: " + oursPath + " (" + wr.error + ")");
    }

    if (!conflicts)
    {
        fs::remove(listPath, ec);   // 前回の古い一覧
        if (message) *message = "競合なし: " + rel;
        return 0;
    }
    if (message) *message = std::to_string(mr.conflicts.size()) + " 件の競合: " + rel;
    return 1;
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
    // 区切りを "%2F"（"%" 自身は "%25"）にして、別のパスが同じ名前にならないようにする
    std::string name;
    for (char c : relPathFromProject)
    {
        if (c == '/' || c == '\\') name += "%2F";
        else if (c == '%')         name += "%25";
        else                       name += c;
    }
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
    // どんな例外も外へ出さない（git へは終了コード 2 を返し、%A には触らない）
    try
    {
        return RunMergeDriverImpl(basePath, oursPath, theirsPath, repoRelPath, message);
    }
    catch (const std::exception& e)
    {
        return Fail(message, std::string("例外: ") + e.what());
    }
    catch (...)
    {
        return Fail(message, "不明な例外");
    }
}

} // namespace dx12e::scenemerge
