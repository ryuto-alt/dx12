// sc1_shadow_check.mjs の「シーンを書き換えない」ための部品（DF-W1-R1B-02）。
// set_quality_preset は AI の編集として扱われ、MCP の自動保存（最後の書き込みから 2 秒で保存）がシーン JSON をディスクへ書く。
// そのため (1) --exe のときは使い捨てのコピーを開く、(2) --port のときは終わりに元のプリセットへ戻して保存内容を元と同じにする。
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

/** プロジェクトのフォルダを一時フォルダへコピーする。返り値 { dir, cleanup }。 */
export function copyProjectToTemp(src) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "sc1-shadow-"));
  fs.cpSync(src, dir, { recursive: true, filter: (p) => !p.endsWith(".mjs") && !p.endsWith(".md") });
  return { dir, cleanup: () => { try { fs.rmSync(dir, { recursive: true, force: true }); } catch { /* 無視 */ } } };
}

/**
 * set_quality_preset を呼ぶたびに数える包み。Undo 1 回分ずつ積まれるので、終わりに同じ回数だけ undo すれば
 * シーンは測る前と同じ状態へ戻る（プリセットを選び直すだけでは、シーンの設定がプリセットと食い違うシーンを戻せない）。
 */
export function trackPresetCalls(c) {
  const st = { n: 0, call: null };
  st.call = async (method, params, timeout) => {
    const r = await c.call(method, params, timeout);
    if (method === "set_quality_preset") st.n++;
    return r;
  };
  return st;
}

/** 積んだ回数だけ undo する。undo は次のフレーム境界で適用されるので、1 回ずつ undone を確かめる。 */
export async function undoPresetCalls(c, st, sleep = (ms) => new Promise((r) => setTimeout(r, ms))) {
  let done = 0;
  while (st.n > 0) {
    const r = await c.call("undo");
    await sleep(300);
    if (r?.undone === false) return { restored: false, reason: `undo できなかった（${done}/${done + st.n} 回で止まった）。シーンを保存せずに開き直すこと` };
    st.n--; done++;
  }
  return { restored: true, undone: done };
}
