// モジュールの関数を `mod.f(...)` / `mod:f(...)` のどちらでも呼べるようにする包み（ScriptCallStyle.h）。
// 束縛の登録（と prelude の読み込み）が済んだあとに 1 度だけ呼ぶ。
#include "scripting/ScriptCallStyle.h"

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4996)
#define SOL_ALL_SAFETIES_ON 1
#include <sol/sol.hpp>
#pragma warning(pop)
static_assert(SOL_IS_ON(SOL_SAFE_FUNCTION_CALLS), "sol2 の安全チェックが ON であること（他の TU と揃える）");

namespace dx12e
{

void ApplyDualCallStyle(sol::state& lua)
{
    // ★対象と「本来の流儀」の表。'.' が本来 = 先頭の自分を読み飛ばす / ':' が本来 = 先頭に自分を足す。
    //   ここに無いテーブルは触らない（新しいテーブルを足したらこの表にも足す。tests/lua_game_test.cpp の ModulesAcceptBothCallStyles が見張る）。
    lua.safe_script(R"WRAP(
do
  local select, type, pairs = select, type, pairs
  -- 先頭引数が mod 自身なら捨てる（'.' が本来の関数を mod:f(...) で呼んだとき）
  local function dotf(mod, f)
    return function(...)
      if (...) == mod then return f(select(2, ...)) end
      return f(...)
    end
  end
  -- 先頭引数が mod 自身でなければ mod を足す（':' が本来の関数を mod.f(...) で呼んだとき）
  local function colf(mod, f)
    return function(...)
      if (...) ~= mod then return f(mod, ...) end
      return f(...)
    end
  end
  local function wrap(mod, make, seen)
    for k, v in pairs(mod) do
      if type(k) == 'string' and k:sub(1, 1) ~= '_' then
        if type(v) == 'function' then
          mod[k] = make(mod, v)               -- 既存のキーへの代入だけ（走査中でも安全）
        elseif type(v) == 'table' and not seen[v] then
          seen[v] = true
          wrap(v, make, seen)
        end
      end
    end
  end
  local dotMods   = { 'hw', 'actions', 'time', 'Sequence', 'shader', 'nav', 'ai', 'fs', 'save', 'post', 'ssao', 'taa',
                      'task', 'Lighting', 'FX', 'vfx', 'uifx', 'Anim', 'Flick' }
  local colonMods = { 'display', 'ui', 'fx', 'events', 'net' }
  local seen = {}
  for _, n in ipairs(dotMods) do
    local m = _G[n]
    if type(m) == 'table' and not seen[m] then seen[m] = true; wrap(m, dotf, seen) end
  end
  for _, n in ipairs(colonMods) do
    local m = _G[n]
    if type(m) == 'table' and not seen[m] then seen[m] = true; wrap(m, colf, seen) end
  end

  -- entity:destroy(delay) の遅延側（ScriptEngineEntityApi.cpp から呼ぶ）。time.after は Play 停止で止まる global タイマー。
  -- 呼ぶ時点で相手がもう居なければ何もしない。
  local timeAfter = time.after
  function __destroy_later(e, delay)
    timeAfter(delay, function()
      if e:isValid() then scene:remove(e) end
    end, { global = true })
  end
end
)WRAP", sol::script_pass_on_error);
}

} // namespace dx12e
