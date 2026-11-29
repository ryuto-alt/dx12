// C9 の受け入れ (e)(f) の計測の純関数(画像は線形 HDR の PFM。エンジン不要でテストできる)。
//   (e) 球光のハイライトの直径(理論値の ±10%)と縦横比(0.9〜1.1)
//   (f) 法線マップ付きの金属球の「地平線の漏れ」の画素数(V2 が V1 比 -50% 以下)
// カメラは tools/parity の規約と同じ: 左手系・Y 上、right = cross(up, forward)、縦 FOV。
import fs from "node:fs";
import { Buffer } from "node:buffer";

// ── PFM ────────────────────────────────────────────────────────────────────
/** PFM(PF = RGB / Pf = 灰色)を読む。戻り値 { width, height, rgb: Float32Array(3wh)。上の行から }。 */
export function parsePfm(buf) {
  let p = 0;
  const token = () => {
    while (p < buf.length && (buf[p] === 0x20 || buf[p] === 0x0a || buf[p] === 0x0d || buf[p] === 0x09)) p++;
    const s = p;
    while (p < buf.length && !(buf[p] === 0x20 || buf[p] === 0x0a || buf[p] === 0x0d || buf[p] === 0x09)) p++;
    return buf.toString("latin1", s, p);
  };
  const magic = token();
  if (magic !== "PF" && magic !== "Pf") throw new Error(`PFM ではない: ${magic}`);
  const ch = magic === "PF" ? 3 : 1;
  const width = Number(token()), height = Number(token()), scale = Number(token());
  p++;   // 改行 1 文字
  const little = scale < 0;
  const rgb = new Float32Array(width * height * 3);
  for (let y = 0; y < height; y++) {
    const row = height - 1 - y;   // PFM は下の行から
    for (let x = 0; x < width; x++) for (let c = 0; c < 3; c++) {
      const o = p + ((y * width + x) * ch + (ch === 1 ? 0 : c)) * 4;
      rgb[(row * width + x) * 3 + c] = little ? buf.readFloatLE(o) : buf.readFloatBE(o);
    }
  }
  return { width, height, rgb };
}
export const readPfm = (file) => parsePfm(fs.readFileSync(file));

export function writePfm(file, { width, height, rgb }) {
  const head = Buffer.from(`PF\n${width} ${height}\n-1.0\n`, "latin1");
  const body = Buffer.alloc(width * height * 12);
  for (let y = 0; y < height; y++) {
    const row = height - 1 - y;
    for (let i = 0; i < width * 3; i++) body.writeFloatLE(rgb[row * width * 3 + i], (y * width * 3 + i) * 4);
  }
  fs.writeFileSync(file, Buffer.concat([head, body]));
}

export const luminance = (img) => {
  const n = img.width * img.height, y = new Float64Array(n);
  for (let i = 0; i < n; i++) y[i] = 0.2126 * img.rgb[i * 3] + 0.7152 * img.rgb[i * 3 + 1] + 0.0722 * img.rgb[i * 3 + 2];
  return y;
};

// ── カメラ ──────────────────────────────────────────────────────────────────
const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
const unit = (a) => { const l = Math.hypot(...a); return [a[0] / l, a[1] / l, a[2] / l]; };

/** 画素中心を通る光線の生成器。ray(x, y) → 単位方向。 */
export function makeCamera(cam, width, height, fovVDeg = 45) {
  const f = unit(sub(cam.target, cam.position));
  const r = unit(cross([0, 1, 0], f));
  const u = cross(f, r);
  const th = Math.tan((fovVDeg * Math.PI) / 360), aspect = width / height;
  return {
    origin: cam.position,
    ray(x, y) {
      const sx = (2 * (x + 0.5) / width - 1) * th * aspect, sy = (1 - 2 * (y + 0.5) / height) * th;
      return unit([f[0] + sx * r[0] + sy * u[0], f[1] + sx * r[1] + sy * u[1], f[2] + sx * r[2] + sy * u[2]]);
    },
  };
}

/** 球との交点(手前)。無ければ null。 */
export function hitSphere(o, d, c, rad) {
  const oc = sub(o, c), b = dot(oc, d), cc = dot(oc, oc) - rad * rad, disc = b * b - cc;
  if (disc < 0) return null;
  const t = -b - Math.sqrt(disc);
  if (t <= 0) return null;
  const p = [o[0] + d[0] * t, o[1] + d[1] * t, o[2] + d[2] * t];
  return { t, point: p, normal: unit(sub(p, c)) };
}

// ── (e) ハイライト ──────────────────────────────────────────────────────────
/**
 * 理論のハイライトの領域(画素のマスク)。床 y=floorY の鏡に映る球光の像 = 鏡像の位置の球(半径 r)。
 * 床の点 P が光って見える ⇔ カメラ → P の直線(P の先、床の下へ延長)が鏡像の球と交わる。
 * 粗さの広がりは含めない(roughness 0.05 の GGX の半値幅は α = 0.0025 rad ほどで、光源の見込み 5〜6 度より 2 桁小さい)。
 */
export function highlightTheory(cam, light, floorY, width, height, fovVDeg = 45) {
  const camera = makeCamera(cam, width, height, fovVDeg);
  const mirror = [light.position[0], 2 * floorY - light.position[1], light.position[2]];
  const mask = new Uint8Array(width * height);
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
    const d = camera.ray(x, y);
    if (d[1] >= 0) continue;                            // 床に当たらない
    const t = (floorY - cam.position[1]) / d[1];
    const p = [cam.position[0] + d[0] * t, floorY, cam.position[2] + d[2] * t];
    if (Math.hypot(p[0], p[2]) > 12) continue;          // 床の外
    // 延長した光線(カメラ → P → 下)と鏡像の球の最短距離
    const oc = sub(mirror, cam.position), s = dot(oc, d);
    if (s <= 0) continue;
    const dist = Math.hypot(oc[0] - d[0] * s, oc[1] - d[1] * s, oc[2] - d[2] * s);
    if (dist <= light.radius) mask[y * width + x] = 1;
  }
  return mask;
}

/** 最大の連結成分(4 近傍)のうち seed を含むもの。mask は Uint8Array。 */
export function component(mask, width, height, seedIdx) {
  const out = new Uint8Array(mask.length);
  if (!mask[seedIdx]) return out;
  const stack = [seedIdx];
  out[seedIdx] = 1;
  while (stack.length) {
    const i = stack.pop(), x = i % width, y = (i / width) | 0;
    for (const [nx, ny] of [[x - 1, y], [x + 1, y], [x, y - 1], [x, y + 1]]) {
      if (nx < 0 || ny < 0 || nx >= width || ny >= height) continue;
      const j = ny * width + nx;
      if (mask[j] && !out[j]) { out[j] = 1; stack.push(j); }
    }
  }
  return out;
}

/** マスクの形状: 面積・等価直径・バウンディングボックスの幅 / 高さ・縦横比(幅 / 高さ)・主軸比(短 / 長)。 */
export function shapeOf(mask, width, height) {
  let n = 0, x0 = Infinity, x1 = -Infinity, y0 = Infinity, y1 = -Infinity, sx = 0, sy = 0;
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) if (mask[y * width + x]) {
    n++; sx += x; sy += y;
    if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
  }
  if (!n) return { pixels: 0 };
  const mx = sx / n, my = sy / n;
  let cxx = 0, cyy = 0, cxy = 0;
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) if (mask[y * width + x]) {
    cxx += (x - mx) ** 2; cyy += (y - my) ** 2; cxy += (x - mx) * (y - my);
  }
  cxx /= n; cyy /= n; cxy /= n;
  const tr = cxx + cyy, det = cxx * cyy - cxy * cxy, disc = Math.sqrt(Math.max(0, tr * tr / 4 - det));
  const l1 = tr / 2 + disc, l2 = Math.max(0, tr / 2 - disc);
  const bw = x1 - x0 + 1, bh = y1 - y0 + 1;
  return { pixels: n, equivDiameterPx: 2 * Math.sqrt(n / Math.PI), bboxW: bw, bboxH: bh, aspect: bw / bh,
    axisRatio: l1 > 0 ? Math.sqrt(l2 / l1) : 1, centroid: [mx, my] };
}

/**
 * 計測したハイライト(輝度画像)の領域。背景 = 床の拡散(ハイライトの外側の環の中央値)、しきい値 = 背景 + frac * (ピーク - 背景)。
 * ピークは理論の領域の周り(拡大した枠)の最大値から探す(床の他の場所の明るい画素に引かれない)。
 */
export function measureHighlight(lum, width, height, theoryMask, { frac = 0.5 } = {}) {
  const th = shapeOf(theoryMask, width, height);
  if (!th.pixels) return { error: "理論のハイライトが画面に入っていない(カメラ・光の位置を確かめる)" };
  const R = Math.ceil(th.equivDiameterPx * 0.5 * 1.8);
  const [cx, cy] = th.centroid;
  let peak = -Infinity, peakIdx = -1;
  const ring = [];
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
    const d = Math.hypot(x - cx, y - cy), i = y * width + x;
    if (d <= R && lum[i] > peak) { peak = lum[i]; peakIdx = i; }
    if (d > R * 1.6 && d <= R * 2.4) ring.push(lum[i]);
  }
  if (!ring.length) return { error: "背景の環が画面の外" };
  ring.sort((a, b) => a - b);
  const bg = ring[ring.length >> 1];
  if (!(peak > bg * 2)) return { error: `ハイライトが背景から立っていない(ピーク ${peak.toExponential(2)} / 背景 ${bg.toExponential(2)})` };
  const thr = bg + frac * (peak - bg);
  const bin = new Uint8Array(width * height);
  for (let i = 0; i < bin.length; i++) bin[i] = lum[i] >= thr ? 1 : 0;
  const comp = component(bin, width, height, peakIdx);
  return { peak, background: bg, threshold: thr, shape: shapeOf(comp, width, height), theory: th, mask: comp };
}

/** (e) の判定。直径は理論の等価直径との比(±tolDiameter)、縦横比は計測の bbox の幅 / 高さ(aspectRange)。 */
export function judgeHighlight(m, { tolDiameter = 0.10, aspectRange = [0.9, 1.1] } = {}) {
  if (m.error) return { status: "unjudgeable", reason: m.error };
  const ratio = m.shape.equivDiameterPx / m.theory.equivDiameterPx;
  const okD = Math.abs(ratio - 1) <= tolDiameter;
  const okA = m.shape.aspect >= aspectRange[0] && m.shape.aspect <= aspectRange[1];
  // 床を 80 度で見るので、理論の領域自体の縦横比が 1 から少しずれる。そのずれも併記する(合否の基準は仕様の 0.9〜1.1)
  return {
    status: okD && okA ? "pass" : "fail", diameterRatio: ratio, aspect: m.shape.aspect, theoryAspect: m.theory.aspect,
    reason: `直径 理論比 ${ratio.toFixed(3)}(許容 ±${tolDiameter})/ 縦横比 ${m.shape.aspect.toFixed(3)}(許容 ${aspectRange[0]}〜${aspectRange[1]}、理論 ${m.theory.aspect.toFixed(3)})`,
  };
}

// ── (f) 地平線の漏れ ────────────────────────────────────────────────────────
/**
 * 幾何の法線が光に背を向けた球の画素(N_geo·L < -margin)のうち、輝度がしきい値を超えた画素の数。
 * 光は太陽だけ(IBL・環境光 0)なので、そこが光っていれば法線マップで曲げた法線が漏らした光。
 * しきい値 = 受光側(N·L > 0.2)の輝度の 95 パーセンタイル × leakFrac。
 */
export function countHorizonLeaks(lum, width, height, cam, spheres, lightDir, { fovVDeg = 45, margin = 0.05, leakFrac = 0.02 } = {}) {
  const camera = makeCamera(cam, width, height, fovVDeg);
  const L = unit([-lightDir[0], -lightDir[1], -lightDir[2]]);
  const lit = [], away = [];
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
    const d = camera.ray(x, y);
    let best = null;
    for (const s of spheres) {
      const h = hitSphere(camera.origin, d, s.center, s.radius);
      if (h && (!best || h.t < best.t)) best = h;
    }
    if (!best) continue;
    const nl = dot(best.normal, L), v = lum[y * width + x];
    if (nl > 0.2) lit.push(v); else if (nl < -margin) away.push({ v, i: y * width + x });
  }
  if (lit.length < 100) return { error: "受光側の画素が少なすぎる(球が画面に入っていない / 太陽の向き)" };
  lit.sort((a, b) => a - b);
  const p95 = lit[Math.floor(lit.length * 0.95)];
  const thr = p95 * leakFrac;
  let leaks = 0;
  for (const a of away) if (a.v > thr) leaks++;
  return { awayPixels: away.length, litPixels: lit.length, litP95: p95, threshold: thr, leakPixels: leaks };
}

/** (f) の判定。V2 の漏れ画素が V1 の (1 - reduction) 倍以下。V1 に漏れが無いなら判定できない(シーンの前提が崩れている)。 */
export function judgeLeaks(v1, v2, { reduction = 0.5, minV1 = 50 } = {}) {
  if (v1.error || v2.error) return { status: "unjudgeable", reason: v1.error || v2.error };
  if (v1.leakPixels < minV1) return { status: "unjudgeable", v1: v1.leakPixels, v2: v2.leakPixels, reason: `V1 の漏れが ${v1.leakPixels} 画素しかない(< ${minV1})。シーンの前提が崩れている` };
  const ratio = v2.leakPixels / v1.leakPixels;
  return { status: ratio <= 1 - reduction ? "pass" : "fail", v1: v1.leakPixels, v2: v2.leakPixels, ratio,
    reason: `漏れ画素 V1 ${v1.leakPixels} → V2 ${v2.leakPixels}(比 ${ratio.toFixed(3)}、許容 ≤ ${1 - reduction})` };
}
