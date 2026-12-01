// rt_tv.json（カメラのレンダーターゲットの実機テスト用シーン）を生成する。
//   node tests/golden/projects/rt_tv/gen_scene.mjs
// 本画面のカメラは TV（rt:tv）を正面から見る。TV の絵は「別の場所のセット」(x=100) を映す 4 台のカメラ。
// セットには回る箱（Spinner）と、自分自身（rt:tv）を貼った鏡（Mirror = 自己参照）がある。
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const tf = (p, r = [0, 0, 0], s = [1, 1, 1]) => ({ position: p, rotation: r, scale: s });
const box = (name, color, p, s, extra = {}) => ({ name, primitive: "box", color, material: { metallic: 0, roughness: 0.6 }, transform: tf(p, [0, 0, 0], s), ...extra });
const monitor = (name, rt, p) => box(name, [0.06, 0.06, 0.06], p, [1.0, 0.75, 0.1], {
  material: { metallic: 0, roughness: 0.5, emissiveColor: [1, 1, 1], emissiveIntensity: 1 },
  materialTextureOverrides: [{ albedo: `rt:${rt}`, emissive: `rt:${rt}` }],
});
const cam = (name, rt, p, r, active = false) => ({
  name, transform: tf(p, r),
  camera: { fovDegrees: 55, nearClip: 0.1, farClip: 200, isActive: active },
  ...(rt ? { cameraRenderTarget: { name: rt, width: 512, height: 384, enabled: true, everyNFrames: 1 } } : {}),
});

const entities = [
  { name: "Sun", directionalLight: { direction: [-0.4, -0.8, -0.3], color: [1, 0.97, 0.9], intensity: 2, ambient: 0.1 }, transform: tf([0, 12, 0], [55, -30, 0]) },
  cam("MainCamera", null, [0, 1.6, -4.2], [0, 0, 0], true),
  { name: "Floor", primitive: "plane", primitiveSize: 20, color: [0.4, 0.4, 0.42], material: { metallic: 0, roughness: 0.9 }, transform: tf([0, 0, 0]) },
  // 本画面の TV（albedo / emissive の両方に rt:tv）
  { ...monitor("TV", "tv", [0, 1.6, 0]), transform: tf([0, 1.6, 0], [0, 0, 0], [3.2, 2.4, 0.15]) },
  monitor("Mon2", "tv2", [-3.6, 0.6, 0]),
  monitor("Mon3", "tv3", [-3.6, 1.6, 0]),
  // ブラウン管（カスタムシェーダー Crt.hlsl。albedo の rt:tv4 を t0 として読む。_Power=effectValue / _Scan,_Curve,_Bright=shaderParamsB.xyz。cbuffer の自由枠は effectValue → shaderParamsB.xyz → shaderParams.xyzw の順）
  { ...monitor("Mon4", "tv4", [2.7, 0.6, 0]), shader: "Crt.hlsl", shaderEffectValue: 1, shaderParamsB: [0.5, 0.12, 1], materialTextureOverrides: [{ albedo: "rt:tv4" }] },
  // 別の場所のセット
  { name: "SetFloor", primitive: "plane", primitiveSize: 30, color: [0.75, 0.7, 0.6], material: { metallic: 0, roughness: 0.8 }, transform: tf([100, 0, 0]) },
  box("Spinner", [0.9, 0.15, 0.1], [100, 1, 6], [1.4, 1.4, 1.4]),
  box("Backdrop", [0.1, 0.25, 0.9], [100, 2, 12], [9, 4, 0.3]),
  box("Pillar", [0.1, 0.8, 0.2], [103, 1.5, 7], [0.6, 3, 0.6]),
  { name: "SetLight", pointLight: { color: [1, 0.95, 0.85], intensity: 12, range: 30, castShadows: false }, transform: tf([100, 5, 2]) },
  // 自己参照: セットの中の鏡が rt:tv（= TVCam が今描いている RT）を貼っている
  { ...monitor("Mirror", "tv", [97, 1.2, 8]), transform: tf([97, 1.2, 8], [0, 0, 0], [1.6, 1.2, 0.1]) },
  cam("TVCam", "tv", [100, 1.6, -2], [0, 0, 0]),
  cam("TVCam2", "tv2", [106, 2, 6], [0, -90, 0]),
  cam("TVCam3", "tv3", [94, 2, 6], [0, 90, 0]),
  cam("TVCam4", "tv4", [100, 9, 6], [70, 0, 0]),
];
fs.mkdirSync(path.join(here, "assets", "scenes"), { recursive: true });
fs.writeFileSync(path.join(here, "assets", "scenes", "rt_tv.json"),
  JSON.stringify({ skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true }, entities }, null, 2) + "\n");
console.log(`rt_tv.json: ${entities.length} entities`);

// 配布ビルド（GameRuntime）の自己検査用: 同じシーン + 120 フレーム目に RT の状態をログへ出して終了する Lua コンポーネント。
const selftest = [...entities, { name: "SelfTest", transform: tf([0, 0, 0]), luaScript: { scriptPath: "components/RtSelfTest.lua", enabled: true } }];
fs.writeFileSync(path.join(here, "assets", "scenes", "rt_tv_selftest.json"),
  JSON.stringify({ skybox: { iblIntensity: 1, skyboxIntensity: 1, drawSkybox: true }, entities: selftest }, null, 2) + "\n");
