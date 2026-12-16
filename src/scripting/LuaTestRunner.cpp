#include "scripting/LuaTestRunner.h"

#include "scripting/ScriptEngine.h"
#include "renderer/Mesh.h"   // Scene のメンバ unique_ptr<Mesh> の破棄に完全型が要る
#include "scene/Scene.h"
#include "scene/Entity.h"
#include "ecs/components/LuaScript.h"
#include "ecs/components/NameTag.h"
#include "ecs/components/Transform.h"
#include <entt/entt.hpp>
#include "engine/core/EventBus.h"
#include "core/PathResolver.h"
#include "core/SafeRemove.h"
#include "core/save/SaveService.h"
#include "core/vfs/Vfs.h"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace dx12e::luatest
{

namespace
{

// ---------------------------------------------------------------------------
// テストの DSL（Lua）。Play 後のグローバルへ定義する。
//   test / it / describe / expect(...).toBe...  と  step / seconds / spawn / emit / entity / destroy
// step / spawn はコルーチンの yield で C++ に頼む（C++ が EvalLua で再開する）。
// ---------------------------------------------------------------------------
const char* const kDsl = R"LUADSL(
__T = { mode = "discover", target = 0, idx = 0, cases = {}, prefix = {}, fn = nil, name = nil, co = nil, props = nil }

local function fullName(name)
  local p = __T.prefix
  if #p == 0 then return name end
  return table.concat(p, " > ") .. " > " .. name
end

function describe(name, fn)
  table.insert(__T.prefix, tostring(name))
  local ok, err = pcall(fn)
  table.remove(__T.prefix)
  if not ok then error(err, 0) end
end

function test(name, fn)
  __T.idx = __T.idx + 1
  local full = fullName(tostring(name)):gsub("[\r\n]", " ")
  if __T.mode == "discover" then
    __T.cases[#__T.cases + 1] = full
  elseif __T.idx == __T.target then
    __T.fn = fn
    __T.name = full
  end
end
it = test

local function vecParts(v)
  local ok, x, y, z = pcall(function() return v.x, v.y, v.z end)
  if ok and type(x) == "number" and type(y) == "number" and type(z) == "number" then return x, y, z end
  return nil
end

local function show(v, depth)
  depth = depth or 0
  local t = type(v)
  if t == "string" then return string.format("%q", v) end
  if t == "table" then
    if depth > 2 then return "{...}" end
    local parts, n = {}, 0
    for k, x in pairs(v) do
      n = n + 1
      if n > 8 then parts[#parts + 1] = "..."; break end
      parts[#parts + 1] = tostring(k) .. "=" .. show(x, depth + 1)
    end
    return "{" .. table.concat(parts, ", ") .. "}"
  end
  if t == "userdata" then
    local x, y, z = vecParts(v)
    if x then return string.format("(%g, %g, %g)", x, y, z) end
  end
  return tostring(v)
end

local function deepEq(a, b, depth)
  if a == b then return true end
  local ta, tb = type(a), type(b)
  if ta ~= tb then return false end
  if ta == "table" then
    if (depth or 0) > 16 then return false end
    for k, v in pairs(a) do if not deepEq(v, b[k], (depth or 0) + 1) then return false end end
    for k in pairs(b) do if a[k] == nil then return false end end
    return true
  end
  if ta == "userdata" then
    local ax, ay, az = vecParts(a)
    local bx, by, bz = vecParts(b)
    if ax and bx then return ax == bx and ay == by and az == bz end
  end
  return false
end

local function make(actual, neg)
  local m = {}
  -- expect(x).toBe(y) と expect(x):toBe(y) のどちらでも書ける
  local function arg(self, a) if self == m then return a end return self end
  local function arg2(self, a, b) if self == m then return a, b end return self, a end
  -- check の level: check(1) → 照合関数(2) → テストの本体(3)。失敗の位置がテストの書いた行になる
  local function check(pass, msgPos, msgNeg)
    if neg then pass = not pass end
    if not pass then error(neg and msgNeg or msgPos, 3) end
  end
  function m.toBe(self, a)
    local e = arg(self, a)
    check(actual == e, "期待 " .. show(e) .. " / 実際 " .. show(actual), "等しくないはずが " .. show(actual))
  end
  function m.toEqual(self, a)
    local e = arg(self, a)
    check(deepEq(actual, e), "期待 " .. show(e) .. " / 実際 " .. show(actual), "等しくないはずが " .. show(actual))
  end
  function m.toBeNear(self, a, b)
    local e, eps = arg2(self, a, b)
    eps = eps or 1e-4
    local ax, ay, az = vecParts(actual)
    local ex, ey, ez = vecParts(e)
    local ok
    if type(actual) == "number" and type(e) == "number" then
      ok = math.abs(actual - e) <= eps
    elseif ax and ex then
      ok = math.abs(ax - ex) <= eps and math.abs(ay - ey) <= eps and math.abs(az - ez) <= eps
    else
      error("toBeNear は数値か Vec3 に使う（実際 " .. show(actual) .. "）", 2)
    end
    check(ok, "期待 " .. show(e) .. " ± " .. tostring(eps) .. " / 実際 " .. show(actual), "近くないはずが " .. show(actual))
  end
  function m.toBeTruthy() check(actual and true or false, "真のはずが " .. show(actual), "偽のはずが " .. show(actual)) end
  function m.toBeFalsy()  check(not actual, "偽のはずが " .. show(actual), "真のはずが " .. show(actual)) end
  function m.toBeNil()    check(actual == nil, "nil のはずが " .. show(actual), "nil でないはずが nil") end
  function m.toBeGreaterThan(self, a)
    local e = arg(self, a)
    check(type(actual) == "number" and actual > e, show(actual) .. " > " .. show(e) .. " のはず", show(actual) .. " > " .. show(e) .. " でないはず")
  end
  function m.toBeLessThan(self, a)
    local e = arg(self, a)
    check(type(actual) == "number" and actual < e, show(actual) .. " < " .. show(e) .. " のはず", show(actual) .. " < " .. show(e) .. " でないはず")
  end
  function m.toContain(self, a)
    local e = arg(self, a)
    local found = false
    if type(actual) == "string" then found = string.find(actual, tostring(e), 1, true) ~= nil
    elseif type(actual) == "table" then for _, v in pairs(actual) do if deepEq(v, e) then found = true; break end end end
    check(found, show(actual) .. " に " .. show(e) .. " が入っているはず", show(actual) .. " に " .. show(e) .. " が入っていないはず")
  end
  function m.toThrow(self, a)
    local pat = arg(self, a)
    if type(actual) ~= "function" then error("toThrow は関数に使う", 2) end
    local ok, err = pcall(actual)
    local matched = (not ok) and (pat == nil or string.find(tostring(err), tostring(pat), 1, true) ~= nil)
    check(matched, "エラーになるはずが " .. (ok and "成功した" or ("別のエラー: " .. tostring(err))), "エラーにならないはずが: " .. tostring(err))
  end
  return m
end

function expect(actual)
  local m = make(actual, false)
  m.never = make(actual, true)
  return m
end

function fail(msg) error(tostring(msg or "fail"), 2) end

-- 時間を進める（C++ が CallOnUpdate / UpdateAttachedScripts / UpdateTriggers / EventBus.Flush を n 回回す）
function step(n)
  n = math.floor(tonumber(n) or 1)
  if n < 1 then n = 1 end
  coroutine.yield("step:" .. tostring(n))
end
function seconds(s)
  step(math.floor((tonumber(s) or 0) * 60 + 0.5))
end

-- 空のエンティティ（Transform だけ。描画なし）を作ってスクリプト（assets 相対。省略可）を付ける。
-- props は { 名前 = 値 }。次の step で OnStart が走る。作ったエンティティを返す。
function spawn(name, scriptPath, props)
  __T.props = props
  coroutine.yield("attach\t" .. tostring(name) .. "\t" .. tostring(scriptPath or ""))
  __T.props = nil
  return scene:findEntity(name)
end

function emit(name, ...) events:emit(name, ...) end
function entity(name) return scene:findEntity(name) end
function destroy(e) scene:remove(e) end

function __t_props()
  local out = {}
  for k, v in pairs(__T.props or {}) do
    local t = type(v)
    if t == "number" then out[#out + 1] = k .. "\tn\t" .. string.format("%.17g", v)
    elseif t == "boolean" then out[#out + 1] = k .. "\tb\t" .. tostring(v)
    elseif t == "string" then out[#out + 1] = k .. "\ts\t" .. (v:gsub("[\t\r\n]", " "))
    elseif t == "table" or t == "userdata" then
      local x, y, z
      if t == "table" then x, y, z = v.x or v[1], v.y or v[2], v.z or v[3] else x, y, z = vecParts(v) end
      out[#out + 1] = k .. "\tv\t" .. string.format("%.9g %.9g %.9g", x or 0, y or 0, z or 0)
    end
  end
  return table.concat(out, "\n")
end

function __t_resume()
  local ok, a = coroutine.resume(__T.co)
  if not ok then return "fail\t" .. tostring(a) end
  if coroutine.status(__T.co) == "dead" then return "done" end
  return tostring(a)
end
return "ok"
)LUADSL";

// ---------------------------------------------------------------------------
// 補助
// ---------------------------------------------------------------------------
std::string Lower(std::string s)
{
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> Split(const std::string& s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s)
    {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}

std::string ReadFileUtf8(const fs::path& p)
{
    std::ifstream ifs(p, std::ios::binary);
    std::stringstream ss;
    ss << ifs.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF && static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF)
        s.erase(0, 3);
    return s;
}

// 長い括弧 [==[ ... ]==] で包む（中身に出てこない = のレベルを選ぶ）
std::string LongBracket(const std::string& src)
{
    for (int n = 0; n < 32; ++n)
    {
        const std::string eq(static_cast<size_t>(n), '=');
        if (src.find("]" + eq + "]") == std::string::npos)
            return "[" + eq + "[\n" + src + "]" + eq + "]";
    }
    return "[[\n" + src + "]]";
}

// 1 件のテスト用の実行環境。Play 開始（ApplicationScene.cpp EnterPlayMode）と同じ順序を写す。
// tests/lua_game_fixture.h の LuaGameHost と同じ手順（変えるときは両方を直す）。
class Session
{
public:
    Session()
    {
        m_scene  = std::make_unique<Scene>();
        m_engine = std::make_unique<ScriptEngine>();
        m_engine->SetEventBus(&m_bus);
        m_engine->Initialize(m_scene.get(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
    }
    ~Session()
    {
        m_engine.reset();   // Application と同じ順（ScriptEngine を先に壊す）
        m_scene.reset();
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void Play()
    {
        m_engine->Shutdown();
        m_bus.Clear();
        m_engine->Initialize(m_scene.get(), nullptr, nullptr, nullptr, nullptr, PathResolver::AssetsDir());
        m_engine->SetEventBus(&m_bus);
        m_engine->BeginPlay();
        const std::string game = PathResolver::GameLuaPath();
        if (vfs::ExistsAbs(game))
        {
            m_engine->LoadScript(game);
            m_engine->CallOnStart();
        }
        m_engine->OnPlayStart();
    }

    void Step(int frames)
    {
        constexpr float dt = 1.0f / 60.0f;
        for (int i = 0; i < frames; ++i)
        {
            m_engine->CallOnUpdate(dt);
            m_engine->UpdateAttachedScripts(dt);
            m_engine->CallLateUpdate(dt);
            m_engine->UpdateTriggers(dt);
            m_bus.Flush();
        }
    }

    bool Eval(const std::string& code, std::string& res, std::string& err) { return m_engine->EvalLua(code, res, err); }

    ScriptEngine& Engine() { return *m_engine; }
    Scene&        GetScene() { return *m_scene; }

private:
    EventBus                      m_bus;
    std::unique_ptr<Scene>        m_scene;
    std::unique_ptr<ScriptEngine> m_engine;
};

// DSL を読み、テストファイルを load して実行する（トップレベルのエラーは "loaderr\t..." で返る）。
bool LoadDslAndFile(Session& s, const std::string& relFile, const std::string& src, int mode /*0=discover 1=run*/,
                    int target, std::string& error)
{
    std::string res, err;
    if (!s.Eval(kDsl, res, err)) { error = "テストの土台を読み込めない: " + err; return false; }
    s.Eval(std::string("__T.mode = '") + (mode == 0 ? "discover" : "run") + "'; __T.target = " + std::to_string(target), res, err);
    const std::string code =
        "local f, e = load(" + LongBracket(src) + ", '@tests/" + relFile + "')\n"
        "if not f then return 'loaderr\\t' .. tostring(e) end\n"
        "local ok, err = pcall(f)\n"
        "if not ok then return 'loaderr\\t' .. tostring(err) end\n"
        "return 'ok'\n";
    if (!s.Eval(code, res, err)) { error = err; return false; }
    if (res.rfind("loaderr\t", 0) == 0) { error = res.substr(8); return false; }
    return true;
}

// spawn(...) の props を LuaScript.props へ反映する。失敗したら理由を返す（空 = 成功）。
std::string ApplyProps(Session& s, const std::string& entityName, const std::string& scriptPath, const std::string& propsText)
{
    auto& reg = s.GetScene().GetRegistry();
    // GPU が無いので Scene::Spawn* は使えない（メッシュを作る）。registry に直接 Transform だけのエンティティを作る
    const entt::entity target = reg.create();
    reg.emplace<NameTag>(target, NameTag{entityName});
    reg.emplace<Transform>(target);
    if (scriptPath.empty()) return {};
    s.Engine().AttachScriptToEntity(target, scriptPath);
    if (propsText.empty()) return {};
    auto* ls = reg.try_get<LuaScript>(target);
    if (!ls) return "spawn: スクリプトを付けられなかった: " + scriptPath;
    const auto& schema = s.Engine().GetPropertySchema(scriptPath);
    for (const std::string& line : Split(propsText, '\n'))
    {
        const auto f = Split(line, '\t');
        if (f.size() < 3) continue;
        const ScriptPropDef* def = nullptr;
        for (const auto& d : schema) if (d.name == f[0]) { def = &d; break; }
        if (!def) return "spawn: " + scriptPath + " の properties に「" + f[0] + "」が宣言されていない";
        ScriptProp* p = nullptr;
        for (auto& ex : ls->props) if (ex.name == f[0]) { p = &ex; break; }
        if (!p) { ls->props.push_back(def->def); p = &ls->props.back(); }
        p->type = def->type;
        const std::string& kind = f[1];
        const std::string& val  = f[2];
        switch (def->type)
        {
        case ScriptPropType::Float:
        case ScriptPropType::Int:
            if (kind != "n") return "spawn: 「" + f[0] + "」は数値で渡す";
            p->num = std::strtod(val.c_str(), nullptr);
            break;
        case ScriptPropType::Bool:
            if (kind != "b") return "spawn: 「" + f[0] + "」は true / false で渡す";
            p->b = (val == "true");
            break;
        case ScriptPropType::String:
        case ScriptPropType::Entity:
            if (kind != "s") return "spawn: 「" + f[0] + "」は文字列で渡す";
            p->str = val;
            p->guid = 0;
            break;
        case ScriptPropType::Vec3:
        case ScriptPropType::Color:
        {
            if (kind != "v") return "spawn: 「" + f[0] + "」は { x, y, z } か Vec3 で渡す";
            float x = 0, y = 0, z = 0;
            std::istringstream is(val);
            is >> x >> y >> z;
            p->vec = DirectX::XMFLOAT3(x, y, z);
            break;
        }
        }
    }
    return {};
}

constexpr int kMaxFramesPerTest = 60 * 600;   // 1 件で進められる上限（10 分ぶん）。無限に step し続けるのを止める

CaseResult RunCase(const std::string& relFile, const std::string& src, int caseIndex, const std::string& caseName,
                   std::chrono::steady_clock::time_point deadline, double perTestSec)
{
    CaseResult cr;
    cr.file = relFile;
    cr.name = caseName;
    const auto t0 = std::chrono::steady_clock::now();
    auto finish = [&](bool passed, std::string msg) {
        cr.passed  = passed;
        cr.message = std::move(msg);
        cr.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return cr;
    };
    try
    {
        Session s;
        s.Play();
        if (!s.Engine().GlobalError().empty())
            return finish(false, "game.lua のエラー: " + s.Engine().GlobalError());

        std::string err;
        if (!LoadDslAndFile(s, relFile, src, 1, caseIndex, err)) return finish(false, err);

        std::string res;
        if (!s.Eval("if not __T.fn then return 'nofn' end __T.co = coroutine.create(__T.fn) return 'ok'", res, err))
            return finish(false, err);
        if (res != "ok") return finish(false, "テストが見つからない（実行のたびに登録数が変わっている？）");

        int frames = 0;
        for (;;)
        {
            // 実時間の締め切り（Lua 1 回の呼び出しの無限ループは ScriptBudget が止める。ここは step の積み重ねで遅いテストを止める）
            if (std::chrono::steady_clock::now() >= deadline)
                return finish(false, "時間切れ（1 件 " + std::to_string(static_cast<int>(perTestSec)) +
                                     " 秒の締め切りか、全体の締め切りを超えた）。step が重すぎないか確認する");
            if (!s.Eval("return __t_resume()", res, err)) return finish(false, err);
            if (res == "done") break;
            if (res.rfind("fail\t", 0) == 0) return finish(false, res.substr(5));
            if (res.rfind("step:", 0) == 0)
            {
                const int n = std::max(1, std::atoi(res.c_str() + 5));
                frames += n;
                if (frames > kMaxFramesPerTest) return finish(false, "step の合計が上限（" + std::to_string(kMaxFramesPerTest) + " フレーム）を超えた");
                s.Step(n);
                continue;
            }
            if (res.rfind("attach\t", 0) == 0)
            {
                const auto f = Split(res, '\t');
                if (f.size() < 3) return finish(false, "spawn の依頼が壊れている");
                std::string propsText;
                if (!s.Eval("return __t_props()", propsText, err)) return finish(false, err);
                const std::string perr = ApplyProps(s, f[1], f[2], propsText);
                if (!perr.empty()) return finish(false, perr);
                continue;
            }
            return finish(false, "想定外の依頼: " + res);
        }

        // 期待は全部通っても、Lua のエラー（コンポーネント / task / timer / イベント / game.lua）が出ていたら失敗にする
        std::string msg;
        for (const auto& e : s.Engine().CollectScriptErrors())
            msg += "スクリプトエラー（" + e.scriptPath + "）: " + e.message + "\n";
        for (const auto& e : s.Engine().AsyncErrors())
            msg += "スクリプトエラー（" + e.kind + " " + e.script + "）: " + e.message + "\n";
        if (s.Engine().IsGlobalUpdateStopped())
            msg += "game.lua の OnUpdate がエラーで止まった: " + s.Engine().GlobalError() + "\n";
        if (!msg.empty()) { while (!msg.empty() && msg.back() == '\n') msg.pop_back(); return finish(false, msg); }
        return finish(true, {});
    }
    catch (const std::exception& e)
    {
        return finish(false, std::string("例外: ") + e.what());
    }
}

void WriteStdout(const std::string& text)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == nullptr || h == INVALID_HANDLE_VALUE)
    {
        if (AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole()) h = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (h != nullptr && h != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile(h, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
    }
}

} // namespace

bool MatchPattern(const std::string& pattern, const std::string& text)
{
    if (pattern.empty()) return true;
    const std::string t = Lower(text);
    size_t pos = 0;
    for (const std::string& seg : Split(Lower(pattern), '*'))
    {
        if (seg.empty()) continue;
        const size_t at = t.find(seg, pos);
        if (at == std::string::npos) return false;
        pos = at + seg.size();
    }
    return true;
}

namespace
{
// --lua-test の間、fs.write の行き先（saves/）を一時フォルダへ向け、終わったら消す（実プロジェクトの .dx12/saves を変えない）。
struct SavesRedirect
{
    fs::path dir, base;
    SavesRedirect()
    {
        std::error_code ec;
        base = fs::temp_directory_path(ec);
        dir  = base / ("luatest_saves_" + std::to_string(GetCurrentProcessId()) + "_" +
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir, ec);
        save::SaveService::Get().SetDirOverride(dir);
    }
    ~SavesRedirect()
    {
        save::SaveService::Get().SetDirOverride({});
        std::error_code ec;
        saferm::RemoveAll(dir, ec, base);
    }
    SavesRedirect(const SavesRedirect&) = delete;
    SavesRedirect& operator=(const SavesRedirect&) = delete;
};

bool HasProjectFile(const fs::path& root)
{
    std::error_code ec;
    for (const auto& de : fs::directory_iterator(root, ec))
        if (de.is_regular_file(ec) && de.path().extension() == ".dx12proj") return true;
    return false;
}
} // namespace

Report RunProject(const std::string& projectArg, const std::string& pattern, const Options& opts)
{
    Report rep;
    rep.pattern = pattern;
    const auto t0 = std::chrono::steady_clock::now();
    const auto totalDeadline = t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(opts.totalSec));
    const auto perTest = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(opts.perTestSec));

    fs::path root(projectArg);
    std::error_code ec;
    if (fs::is_regular_file(root, ec)) root = root.parent_path();
    root = fs::absolute(root, ec);
    rep.project = root.generic_string();
    if (!fs::is_directory(root, ec))
    {
        rep.errors.push_back("プロジェクトのフォルダが無い: " + rep.project);
        return rep;
    }
    // 任意のフォルダのスクリプトを走らせない: .dx12proj があるフォルダに限る
    if (!HasProjectFile(root))
    {
        rep.errors.push_back("プロジェクトのフォルダではない（.dx12proj が無い）: " + rep.project);
        return rep;
    }

    SavesRedirect savesRedirect;   // この関数の間だけ saves/ を一時フォルダへ
    try
    {
        PathResolver::Initialize(false);
        PathResolver::SetProjectRoot(root.generic_string());

        std::vector<std::string> files;
        const fs::path testsDir = root / "tests";
        if (fs::is_directory(testsDir, ec))
        {
            for (const auto& it : fs::recursive_directory_iterator(testsDir, ec))
            {
                if (!it.is_regular_file()) continue;
                const std::string name = it.path().filename().string();
                if (name.size() > 9 && name.compare(name.size() - 9, 9, ".test.lua") == 0)
                    files.push_back(fs::relative(it.path(), testsDir).generic_string());
            }
        }
        std::sort(files.begin(), files.end());
        rep.files = files;
        if (files.empty())
        {
            rep.errors.push_back("テストファイルが無い: " + (testsDir / "*.test.lua").generic_string());
            return rep;
        }

        bool totalExceeded = false;
        for (const std::string& rel : files)
        {
            if (totalExceeded) break;
            const std::string src = ReadFileUtf8(testsDir / rel);
            // 1. 発見: テストの名前だけ集める（本体は走らせない）
            std::vector<std::string> names;
            {
                Session s;
                s.Play();
                std::string err;
                if (!s.Engine().GlobalError().empty())
                {
                    rep.errors.push_back(rel + ": game.lua のエラー: " + s.Engine().GlobalError());
                    continue;
                }
                if (!LoadDslAndFile(s, rel, src, 0, 0, err))
                {
                    rep.errors.push_back(rel + ": " + err);
                    continue;
                }
                std::string joined;
                if (s.Eval("return table.concat(__T.cases, '\\n')", joined, err) && !joined.empty())
                    names = Split(joined, '\n');
            }
            // 2. 実行: 1 件ごとに作り直す
            for (size_t i = 0; i < names.size(); ++i)
            {
                if (!MatchPattern(pattern, rel + " :: " + names[i])) continue;
                const auto now = std::chrono::steady_clock::now();
                if (now >= totalDeadline)
                {
                    totalExceeded = true;
                    rep.errors.push_back("全体の締め切り（" + std::to_string(static_cast<int>(opts.totalSec)) +
                                         " 秒）を超えたので、残りのテストは走らせていない（" + rel + " :: " + names[i] + " から）");
                    break;
                }
                // 1 件の締め切り = min(1 件の上限, 全体の残り)
                const auto deadline = std::min(now + perTest, totalDeadline);
                CaseResult cr = RunCase(rel, src, static_cast<int>(i) + 1, names[i], deadline, opts.perTestSec);
                (cr.passed ? rep.passed : rep.failed) += 1;
                rep.cases.push_back(std::move(cr));
            }
        }
        if (rep.cases.empty() && rep.errors.empty())
            rep.errors.push_back(pattern.empty() ? "テストが 1 件も無い" : "パターン「" + pattern + "」に合うテストが無い");
    }
    catch (const std::exception& e)
    {
        rep.errors.push_back(std::string("実行中に例外: ") + e.what());   // そこまでの結果は残して返す
    }
    catch (...)
    {
        rep.errors.push_back("実行中に不明な例外");
    }
    rep.totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return rep;
}

std::string ToJson(const Report& r)
{
    json j;
    j["ok"]         = r.Ok();
    j["project"]    = r.project;
    j["pattern"]    = r.pattern;
    j["total"]      = static_cast<int>(r.cases.size());
    j["passed"]     = r.passed;
    j["failed"]     = r.failed;
    j["durationMs"] = r.totalMs;
    j["files"]      = r.files;
    j["errors"]     = r.errors;
    json cases = json::array();
    for (const auto& c : r.cases)
        cases.push_back({{"file", c.file}, {"name", c.name}, {"passed", c.passed}, {"message", c.message}, {"ms", c.ms}});
    j["cases"] = std::move(cases);
    return j.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
}

int RunCli(const std::string& project, const std::string& pattern, const std::string& outFile, const Options& opts)
{
    Report rep = RunProject(project, pattern, opts);
    const std::string text = ToJson(rep);
    if (!outFile.empty())
    {
        std::ofstream ofs(fs::path(outFile), std::ios::binary | std::ios::trunc);
        ofs << text;
    }
    WriteStdout(text);
    if (!rep.errors.empty() || rep.cases.empty()) return 2;
    return rep.failed == 0 ? 0 : 1;
}

} // namespace dx12e::luatest
