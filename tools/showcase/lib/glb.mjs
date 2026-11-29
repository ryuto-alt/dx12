// 手続きの GLB(glTF 2.0 バイナリ)を書く最小の道具。外部の素材は使わない(自作・CC0)。
// NB-C4 の「地形・植生・VG の 3 経路」シーン用: 木(幹 + 円錐の葉、LOD 2 段)と、VG の自動 cook の対象になる高密度の岩。
// 決定的: 同じ引数なら同じバイト列(乱数は自前の mulberry32)。
import { Buffer } from "node:buffer";

export function mulberry32(seed) {
  let a = seed >>> 0;
  return () => {
    a = (a + 0x6d2b79f5) >>> 0;
    let t = a;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

/** mesh = { positions: Float32Array(3n), normals: Float32Array(3n), uvs: Float32Array(2n), indices: Uint32Array }。1 メッシュ・1 材質。 */
export function writeGlb(mesh, { baseColor = [0.8, 0.8, 0.8, 1], roughness = 0.8, metallic = 0, name = "mesh" } = {}) {
  const pos = Buffer.from(mesh.positions.buffer, mesh.positions.byteOffset, mesh.positions.byteLength);
  const nor = Buffer.from(mesh.normals.buffer, mesh.normals.byteOffset, mesh.normals.byteLength);
  const uv = Buffer.from(mesh.uvs.buffer, mesh.uvs.byteOffset, mesh.uvs.byteLength);
  const idx = Buffer.from(mesh.indices.buffer, mesh.indices.byteOffset, mesh.indices.byteLength);
  const parts = [pos, nor, uv, idx];
  const offsets = [];
  let off = 0;
  for (const p of parts) { offsets.push(off); off += p.length; }   // どれも 4 の倍数(float32 / uint32)
  const n = mesh.positions.length / 3;
  let min = [Infinity, Infinity, Infinity], max = [-Infinity, -Infinity, -Infinity];
  for (let i = 0; i < n; i++) for (let k = 0; k < 3; k++) {
    const v = mesh.positions[i * 3 + k];
    if (v < min[k]) min[k] = v;
    if (v > max[k]) max[k] = v;
  }
  const json = {
    asset: { version: "2.0", generator: "uno-engine tools/showcase/lib/glb.mjs" },
    scene: 0, scenes: [{ nodes: [0] }], nodes: [{ mesh: 0, name }],
    meshes: [{ name, primitives: [{ attributes: { POSITION: 0, NORMAL: 1, TEXCOORD_0: 2 }, indices: 3, material: 0 }] }],
    materials: [{ name: `${name}_mat`, pbrMetallicRoughness: { baseColorFactor: baseColor, metallicFactor: metallic, roughnessFactor: roughness } }],
    accessors: [
      { bufferView: 0, componentType: 5126, count: n, type: "VEC3", min, max },
      { bufferView: 1, componentType: 5126, count: n, type: "VEC3" },
      { bufferView: 2, componentType: 5126, count: n, type: "VEC2" },
      { bufferView: 3, componentType: 5125, count: mesh.indices.length, type: "SCALAR" },
    ],
    bufferViews: parts.map((p, i) => ({ buffer: 0, byteOffset: offsets[i], byteLength: p.length, target: i === 3 ? 34963 : 34962 })),
    buffers: [{ byteLength: off }],
  };
  let js = Buffer.from(JSON.stringify(json), "utf8");
  const jsPad = (4 - (js.length % 4)) % 4;
  js = Buffer.concat([js, Buffer.alloc(jsPad, 0x20)]);
  const bin = Buffer.concat(parts);
  const total = 12 + 8 + js.length + 8 + bin.length;
  const head = Buffer.alloc(12);
  head.writeUInt32LE(0x46546c67, 0); head.writeUInt32LE(2, 4); head.writeUInt32LE(total, 8);
  const jh = Buffer.alloc(8); jh.writeUInt32LE(js.length, 0); jh.writeUInt32LE(0x4e4f534a, 4);
  const bh = Buffer.alloc(8); bh.writeUInt32LE(bin.length, 0); bh.writeUInt32LE(0x004e4942, 4);
  return Buffer.concat([head, jh, js, bh, bin]);
}

/** 追記用の簡単なメッシュビルダ。 */
function builder() {
  const P = [], N = [], T = [], I = [];
  return {
    P, N, T, I,
    vertex(p, n, uv) { P.push(...p); N.push(...n); T.push(...uv); return P.length / 3 - 1; },
    tri(a, b, c) { I.push(a, b, c); },
    build() {
      // glTF は CCW が表: 頂点の法線と合わない巻き順は入れ替える
      for (let t = 0; t < I.length; t += 3) {
        const [a, b, c] = [I[t], I[t + 1], I[t + 2]];
        const u = [P[b * 3] - P[a * 3], P[b * 3 + 1] - P[a * 3 + 1], P[b * 3 + 2] - P[a * 3 + 2]];
        const v = [P[c * 3] - P[a * 3], P[c * 3 + 1] - P[a * 3 + 1], P[c * 3 + 2] - P[a * 3 + 2]];
        const g = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
        if (g[0] * N[a * 3] + g[1] * N[a * 3 + 1] + g[2] * N[a * 3 + 2] < 0) { I[t + 1] = c; I[t + 2] = b; }
      }
      return { positions: new Float32Array(P), normals: new Float32Array(N), uvs: new Float32Array(T), indices: new Uint32Array(I) };
    },
  };
}

const norm = (v) => { const l = Math.hypot(...v) || 1; return [v[0] / l, v[1] / l, v[2] / l]; };

/** 円錐(側面 + 底)。底が y0、頂点が y1。 */
function addCone(b, { y0, y1, r, seg }) {
  const slope = r / (y1 - y0);
  for (let i = 0; i <= seg; i++) {
    const a = (i / seg) * Math.PI * 2, c = Math.cos(a), s = Math.sin(a);
    const n = norm([c, slope, s]);
    b.vertex([c * r, y0, s * r], n, [i / seg, 0]);
    b.vertex([0, y1, 0], n, [i / seg, 1]);
  }
  const base = b.P.length / 3 - 2 * (seg + 1);
  for (let i = 0; i < seg; i++) b.tri(base + 2 * i, base + 2 * i + 1, base + 2 * i + 2);
}

function addCylinder(b, { y0, y1, r, seg }) {
  const start = b.P.length / 3;
  for (let i = 0; i <= seg; i++) {
    const a = (i / seg) * Math.PI * 2, c = Math.cos(a), s = Math.sin(a);
    b.vertex([c * r, y0, s * r], [c, 0, s], [i / seg, 0]);
    b.vertex([c * r, y1, s * r], [c, 0, s], [i / seg, 1]);
  }
  for (let i = 0; i < seg; i++) {
    const a = start + 2 * i;
    b.tri(a, a + 1, a + 2); b.tri(a + 1, a + 3, a + 2);
  }
}

/** 木。lod 0 = 細かい円錐 3 段 + 幹、lod 1 = 円錐 1 段 + 幹(粗い)。高さ約 4m。 */
export function treeMesh(lod) {
  const b = builder();
  const seg = lod === 0 ? 24 : 8;
  addCylinder(b, { y0: 0, y1: 1.2, r: 0.14, seg: lod === 0 ? 12 : 6 });
  if (lod === 0) {
    addCone(b, { y0: 0.9, y1: 2.6, r: 1.1, seg });
    addCone(b, { y0: 1.7, y1: 3.4, r: 0.85, seg });
    addCone(b, { y0: 2.5, y1: 4.2, r: 0.6, seg });
  } else {
    addCone(b, { y0: 0.9, y1: 4.2, r: 1.0, seg });
  }
  return b.build();
}

/**
 * 岩: 球にバリュー風の凹凸を足した高密度メッシュ。三角形数 = 2 * lat * lon(lat=330, lon=340 で約 22.4 万 > VG の自動 cook のしきい値 20 万)。
 * 凹凸は低周波の正弦の和(決定的)。法線は有限差分ではなく、中心差分の位置から面積重みで求める。
 */
export function rockMesh({ lat = 330, lon = 340, radius = 1.0, seed = 7 } = {}) {
  const rnd = mulberry32(seed);
  const ph = Array.from({ length: 6 }, () => rnd() * Math.PI * 2);
  const radial = (th, az) =>
    radius * (1 + 0.10 * Math.sin(3 * az + ph[0]) * Math.sin(2 * th + ph[1]) + 0.05 * Math.sin(7 * az + ph[2] + 2 * th) * Math.sin(5 * th + ph[3])
      + 0.02 * Math.sin(17 * az + ph[4]) * Math.sin(13 * th + ph[5]));
  const P = new Float32Array((lat + 1) * (lon + 1) * 3), T = new Float32Array((lat + 1) * (lon + 1) * 2);
  const at = (i, j) => {
    const th = (i / lat) * Math.PI, az = (j / lon) * Math.PI * 2, r = radial(th, az);
    return [r * Math.sin(th) * Math.cos(az), r * Math.cos(th), r * Math.sin(th) * Math.sin(az)];
  };
  for (let i = 0; i <= lat; i++) for (let j = 0; j <= lon; j++) {
    const k = i * (lon + 1) + j, p = at(i, j);
    P.set(p, k * 3); T.set([j / lon, i / lat], k * 2);
  }
  const I = new Uint32Array(lat * lon * 6);
  const Nrm = new Float32Array(P.length);
  let w = 0;
  for (let i = 0; i < lat; i++) for (let j = 0; j < lon; j++) {
    const a = i * (lon + 1) + j, bb = a + 1, c = a + lon + 1, d = c + 1;
    I.set([a, c, bb, bb, c, d], w); w += 6;
  }
  for (let t = 0; t < I.length; t += 3) {
    const [a, bb, c] = [I[t], I[t + 1], I[t + 2]];
    const ax = P[a * 3], ay = P[a * 3 + 1], az = P[a * 3 + 2];
    const ux = P[bb * 3] - ax, uy = P[bb * 3 + 1] - ay, uz = P[bb * 3 + 2] - az;
    const vx = P[c * 3] - ax, vy = P[c * 3 + 1] - ay, vz = P[c * 3 + 2] - az;
    let nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
    // 面の向きを外向き(中心から見て外)に揃える
    if (nx * ax + ny * ay + nz * az < 0) { nx = -nx; ny = -ny; nz = -nz; }
    for (const v of [a, bb, c]) { Nrm[v * 3] += nx; Nrm[v * 3 + 1] += ny; Nrm[v * 3 + 2] += nz; }
  }
  for (let v = 0; v < Nrm.length; v += 3) {
    const l = Math.hypot(Nrm[v], Nrm[v + 1], Nrm[v + 2]) || 1;
    Nrm[v] /= l; Nrm[v + 1] /= l; Nrm[v + 2] /= l;
  }
  // 外向きに揃えた法線に合わせて、巻き順(表)も合わせる
  for (let t = 0; t < I.length; t += 3) {
    const [a, bb, c] = [I[t], I[t + 1], I[t + 2]];
    const ux = P[bb * 3] - P[a * 3], uy = P[bb * 3 + 1] - P[a * 3 + 1], uz = P[bb * 3 + 2] - P[a * 3 + 2];
    const vx = P[c * 3] - P[a * 3], vy = P[c * 3 + 1] - P[a * 3 + 1], vz = P[c * 3 + 2] - P[a * 3 + 2];
    const gx = uy * vz - uz * vy, gy = uz * vx - ux * vz, gz = ux * vy - uy * vx;
    if (gx * Nrm[a * 3] + gy * Nrm[a * 3 + 1] + gz * Nrm[a * 3 + 2] < 0) { I[t + 1] = c; I[t + 2] = bb; }
  }
  return { positions: P, normals: Nrm, uvs: T, indices: I };
}

export const triangleCount = (m) => m.indices.length / 3;
