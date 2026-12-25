// インスペクターの節の表（W2-A1）。InspectorSectionRegistry.h を読むこと。
// 書式: X("節の id", 並びの番号, 出す条件の関数名, 描画の関数名)
//   ・関数は dx12e 名前空間に置く:  bool 条件(const entt::registry&, const EditorContext&);  void 描画(InspectorSectionCtx&);
//   ・宣言はこの表から自動で作られる（InspectorPanel.cpp）。本体は節ごとの .cpp に書く。
//   ・新しい節の番号は 1000 以降（1000 未満は A8a で移した既存の節の予約）。
// 各レーンは自分のブロックの中にだけ足す（ブロックの外は書き換えない）。
// ==== lane-A begin ====
// 既存の節（W2-A8a。InspectorPanel.cpp のラムダだったもの。番号は移す前の並び。900 未満は並べ替え可、LuaScript は対象外）。
X("Transform", 10, InspAlways, DrawTransform)
X("MeshRenderer", 20, InspAlways, DrawMeshRenderer)
X("Sprite2D", 30, InspAlways, DrawSprite2D)
X("UICanvas", 40, InspAlways, DrawUICanvas)
X("UIRect", 50, InspAlways, DrawUIRect)
X("UIImage", 60, InspAlways, DrawUIImage)
X("UIText", 70, InspAlways, DrawUIText)
X("UIButton", 80, InspAlways, DrawUIButton)
X("UISlider", 90, InspAlways, DrawUISlider)
X("UIScrollView", 100, InspAlways, DrawUIScrollView)
X("UILayout", 110, InspAlways, DrawUILayout)
X("UIToggle", 120, InspAlways, DrawUIToggle)
X("UIAnimator", 130, InspAlways, DrawUIAnimator)
X("UIAnimPlayer", 140, InspAlways, DrawUIAnimPlayer)
X("SpriteAnimator", 150, InspAlways, DrawSpriteAnimator)
X("SkeletalAnimation", 160, InspAlways, DrawSkeletalAnimation)
X("AnimatorController", 170, InspAlways, DrawAnimatorController)
X("FootIK", 180, InspAlways, DrawFootIK)
X("Brain", 190, InspAlways, DrawBrain)
X("AudioReverbZone", 200, InspAlways, DrawAudioReverbZone)
X("VirtualGeometry", 210, InspAlways, DrawVirtualGeometry)
X("FoliageLayer", 220, InspAlways, DrawFoliageLayer)
X("InstanceGroup", 230, InspAlways, DrawInstanceGroup)
X("NodeAnimationComp", 240, InspAlways, DrawNodeAnimationComp)
X("GridPlane", 250, InspAlways, DrawGridPlane)
X("Gimmick", 260, InspAlways, DrawGimmick)
X("ParticleEmitter", 270, InspAlways, DrawParticleEmitter)
X("TrailRenderer", 280, InspAlways, DrawTrailRenderer)
X("DecalComponent", 290, InspAlways, DrawDecalComponent)
X("ReflectionProbe", 300, InspAlways, DrawReflectionProbe)
X("NetworkIdentity", 310, InspAlways, DrawNetworkIdentity)
X("NetworkTransform", 320, InspAlways, DrawNetworkTransform)
X("Trigger", 330, InspAlways, DrawTrigger)
X("CameraComponent", 340, InspAlways, DrawCameraComponent)
X("RigidBody", 350, InspAlways, DrawRigidBody)
X("BoxCollider", 360, InspAlways, DrawBoxCollider)
X("SphereCollider", 370, InspAlways, DrawSphereCollider)
X("CapsuleCollider", 380, InspAlways, DrawCapsuleCollider)
X("CharacterController", 390, InspAlways, DrawCharacterController)
X("MeshCollider", 400, InspAlways, DrawMeshCollider)
X("ConvexHullCollider", 410, InspAlways, DrawConvexHullCollider)
X("Material", 420, InspAlways, DrawMaterial)
X("LuaScript", 900, InspLuaScriptApplies, DrawLuaScript)
// ==== lane-A end ====
// ==== lane-B begin ====
X("PhysicalCamera", 1000, InspPhysicalCameraApplies, DrawPhysicalCamera)   // W3-B6 / PI-04: 物理カメラ
X("Vfx", 1010, InspVfxApplies, DrawVfx)   // UnoFX の VfxComponent（光の有無・再生速度）
// ==== lane-B end ====
// ==== lane-C begin ====
X("SunDisk", 1100, InspSunDiskApplies, DrawSunDisk)   // W2-C9 / RQ-C5: 太陽の円盤
// ==== lane-C end ====
// ==== lane-D begin ====
// ==== lane-D end ====

// ==== lane-A:av begin ====
// ==== lane-A:av end ====
