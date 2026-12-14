# リファクタリングの移動対応表(REFACTOR_MAP)

ビルド高速化リファクタリング(計画: dx12-scorecard/program/REFACTOR_BUILD_SPEED_PLAN.md)で、巨大ヘッダの中身を別ファイルへ**逐語で**移した対応表。
元のコミットは `release/v3.3.0` の 139cc10c。並行レーンが元のファイルに追加した分は、この表の「移動先」へ寄せる(統合はメインが行う)。
どの移動も、元のヘッダは **傘ヘッダ**として残してあり、従来どおり `#include "ecs/Components.h"` などと書いても動く(中身は全部を include するだけ)。

## R2: src/ecs/Components.h(1,936 行)→ src/ecs/components/<名前>.h

- 前置き(1〜31 行: include と前方宣言)は `ecs/components/ComponentCommon.h` へ。各部品ヘッダがこれを include する。
  `entt` を使う部品(Transform / EntityRefs)は `<entt/entt.hpp>`、`ShadingExt` を使う部品(MeshRenderer)は `renderer/ShadingExt.h` を直接 include する。
- 傘ヘッダ `Components.h` は、元の include(<DirectXMath.h> / entt / core/Types.h / renderer/ShadingExt.h ほか)を保ったまま、下の全部品を include する。
- 部品ヘッダの内容は元の行を逐語で移したもの(分割時に、元の 33〜1935 行の非空行の連結と全部品の本体の非空行の連結が一致することを機械で確かめた)。
- 部品同士の依存は無かった(どの部品も他の部品の型を使っていない)ので、部品ヘッダ同士の include は無い。
- 新しい部品は `ecs/components/<名前>.h` に足し、傘ヘッダへ 1 行足す。使う側は傘でなくその部品だけを include する。

| 元の行範囲(Components.h) | 移動先 | 中身 |
|---|---|---|
| 1〜31 | ecs/components/ComponentCommon.h | include / 前方宣言 |
| 33〜36 | ecs/components/NameTag.h | NameTag |
| 38〜55 | ecs/components/EntityGuid.h | EntityGuid |
| 57〜62 | ecs/components/Tag.h | Tag |
| 64〜82 | ecs/components/EditorMarkers.h | EditorHidden / EditorLocked / PartitionRoot / EditorFolder / kFolder* / EntityDisabled |
| 84〜100 | ecs/components/DataComponent.h | DataValue / DataComponent |
| 102〜131 | ecs/components/Transform.h | Transform / QuaternionToEulerDegrees / ComputeWorldMatrix |
| 133〜176 | ecs/components/EntityRefs.h | RewriteEntityNameRefs / ParseEntityGuidHex / FormatEntityGuidHex / FindEntityByGuid / ResolveEntityRef / PromoteEntityRefsToGuid / ClearInternalEntityRefGuids |
| 178〜380 | ecs/components/MeshRenderer.h | MeshRenderer(+ static_assert) |
| 382〜393 | ecs/components/SkeletalAnimation.h | SkeletalAnimation |
| 395〜433 | ecs/components/AnimatorController.h | AnimatorController |
| 435〜477 | ecs/components/FootIK.h | FootIK |
| 479〜527 | ecs/components/Brain.h | Brain |
| 529〜539 | ecs/components/NodeAnimationComp.h | NodeAnimationComp |
| 541〜552 | ecs/components/GridPlane.h | GridPlane / kEditorGridSize |
| 554〜635 | ecs/components/Terrain.h | kTerrainMeshMarker / Terrain |
| 637〜670 | ecs/components/SculptMesh.h | kSculptMeshMarker / SculptMesh |
| 672〜721 | ecs/components/Lights.h | PointLight / DirectionalLight / SpotLight |
| 723〜752 | ecs/components/CameraComponent.h | CameraProjection / CameraComponent |
| 754〜774 | ecs/components/CameraRenderTarget.h | CameraRenderTarget |
| 776〜823 | ecs/components/Sprite2D.h | Sprite2D |
| 825〜840 | ecs/components/UICanvas.h | UICanvas |
| 842〜879 | ecs/components/UIRect.h | UIRect |
| 881〜938 | ecs/components/UIImage.h | UIImage |
| 940〜982 | ecs/components/UIText.h | UIText |
| 984〜1000 | ecs/components/UIButton.h | UIButton |
| 1002〜1020 | ecs/components/UISlider.h | UISlider |
| 1022〜1036 | ecs/components/UIToggle.h | UIToggle |
| 1038〜1070 | ecs/components/UIScrollView.h | UIScrollView |
| 1072〜1086 | ecs/components/UILayout.h | UILayout |
| 1088〜1128 | ecs/components/UIAnimator.h | UIAnimator |
| 1130〜1184 | ecs/components/UiTween.h | UiTween / UITweenState |
| 1186〜1213 | ecs/components/UIAnimPlayer.h | UIAnimPlayer |
| 1215〜1233 | ecs/components/SpriteAnimator.h | SpriteAnimator |
| 1235〜1244 | ecs/components/PrefabLink.h | PrefabLink |
| 1246〜1266 | ecs/components/AudioSource.h | AudioSource |
| 1268〜1284 | ecs/components/AudioReverbZone.h | AudioReverbZone |
| 1286〜1294 | ecs/components/VirtualGeometry.h | VirtualGeometry |
| 1296〜1356 | ecs/components/FoliageLayer.h | FoliageLayer |
| 1358〜1375 | ecs/components/InstanceGroupComp.h | InstanceGroup(ecs/InstanceGroup.h と区別するため Comp を付けた) |
| 1377〜1437 | ecs/components/WaterBody.h | WaterBody |
| 1439〜1459 | ecs/components/Gimmick.h | GimmickKind / Gimmick |
| 1461〜1505 | ecs/components/RigidBody.h | kInvalidBodyId / MotionType / RigidBody / NewRigidBody |
| 1507〜1541 | ecs/components/Colliders.h | BoxCollider / SphereCollider / CapsuleCollider / ConvexHullCollider / MeshCollider |
| 1543〜1572 | ecs/components/CharacterController.h | CharacterController |
| 1574〜1621 | ecs/components/LuaScript.h | ScriptPropType / ScriptProp / LuaScript |
| 1623〜1752 | ecs/components/ParticleEmitter.h | ParticleLayer / ParticleEmitter |
| 1754〜1766 | ecs/components/TrailRenderer.h | TrailRenderer |
| 1768〜1794 | ecs/components/DecalComponent.h | DecalComponent |
| 1796〜1809 | ecs/components/ReflectionProbe.h | ReflectionProbe |
| 1811〜1893 | ecs/components/Trigger.h | TriggerShape / TriggerWhen / TriggerActionType / TriggerAction / Trigger |
| 1895〜1912 | ecs/components/NetworkIdentity.h | NetworkIdentity |
| 1914〜1934 | ecs/components/NetworkTransform.h | NetworkTransform |

### R2: include の置き換え
- `#include "ecs/Components.h"` を直接書いていた 105 ファイル(.cpp 73 / .h 32)のうち 97 ファイルを、**そのファイルのコード(コメント・文字列を除く)が使う部品のヘッダだけ**へ置き換えた。
  使う部品が 25 種以上ある 8 ファイル(ApplicationInternal.h / ComponentMeta.cpp / HierarchyLogic.h / IconTable.h / InspectorPanel.h / SceneSerializer.cpp / scene_resave_tool.cpp / serialize_roundtrip_test.cpp)は傘ヘッダのまま。
- ヘッダ側(Application.h / Scene.h など)が部品を include しなくなったので、それを経由して部品を使っていた 98 ファイルには、使う部品の include を直接足した。
- `entt::` を使うファイルには `<entt/entt.hpp>` を、`tests/` の置き換えには `ComponentCommon.h`(標準ヘッダ + DirectXMath + Types.h。従来 Components.h が運んでいたもの)を足した。
- 並行レーンへ: 新しいコードは部品ヘッダを直接 include する。従来の `ecs/Components.h` も動く。部品の中身を足す先は、上の表の移動先。

## R3: Scene.h が重いヘッダから取っていた小さな型の分離(逐語)

`scene/Scene.h`(147 TU)は、シーンの設定を値で持つために重いヘッダを丸ごと include していた。設定の型だけを小さなヘッダへ移し、Scene.h はそれだけを include する。
元のヘッダは移した先を include するので、従来の include はそのまま動く。

| 元(139cc10c) | 移動先 | 中身 |
|---|---|---|
| renderer/DdgiVolume.h 38〜80 行 | renderer/DdgiSettings.h | `DdgiSettings` / `GiMode` / `GiSettings`(シーン JSON に保存する設定。GPU クラス `DdgiVolume` は残る) |
| terrain/SculptMesh.h 32〜52 行 | terrain/SculptTypes.h | `SculptBrushType` / `SculptPrimitive`(列挙のみ。`SculptMeshData` / `SculptBrushParams` は残る) |
| renderer/foliage/SceneWind.h 17〜34 行 | renderer/foliage/SceneWindSettings.h | `foliage::SceneWind`(設定の struct のみ。`MakeWindFrame` は SceneWind.h に残る = FoliageMath.h / FoliageTypes.h / HiZMath.h を引くのはこちらだけ) |

- Scene.h の include を `DdgiVolume.h` → `DdgiSettings.h`、`SceneWind.h` → `SceneWindSettings.h`、`SculptMesh.h` → `SculptTypes.h` に変えた。
  これらの重い型(`DdgiVolume` / `SculptMeshData` / `WindFrame` / `foliage::` の型 / HiZMath)を Scene.h 経由で使っていた 11 ファイルには、直接 include を足した。
- 並行レーンへ: `DdgiSettings` / `SculptPrimitive` / `SceneWind` に足す項目は、移動先のファイルへ。
- 見送り: `EditorContext.h` の先頭の型(38〜171 行)・`GraphicsDevice.h`・`ApplicationInternal.h` は、分けても include する側を絞れる材料が無く(`ctx` を丸ごと使う TU がほとんど)、効果が測れないので触っていない。
  `ApplicationInternal.h` は全 Application TU が使う 200 本の include のハブで、R4(docs/REFACTOR_R4_DESIGN.md)で状態をサブシステムへ移さないと縮まない。
