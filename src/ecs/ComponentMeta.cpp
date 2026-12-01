// コア部品のフィールド反映（entt::meta）の実体。
//
// entt::meta_factory<T>{}.type("T").data<&T::field>("field") で登録する。
// 文字列名は entt 3.16 がそのまま保持し、meta_data::name() で読み戻せる。
// ここに登録した「恒久コア部品」は、Inspector 自動 UI とシリアライズの単一ソースになる。
//
// 注: ジャンル固有部品（Gimmick / Trigger 等）はここに登録しない。
//     それらは Phase 3 でエンジンから撤去され、ゲーム側のデータ駆動部品へ移る。

#include "ecs/ComponentMeta.h"
#include "ecs/Components.h"

#include <entt/entt.hpp>

namespace dx12e
{

void RegisterCoreComponentMeta()
{
    static bool done = false;
    if (done) return;
    done = true;

    // 値型 Vec3 (XMFLOAT3) を x/y/z で登録（Transform/Light 等の Vec3 フィールド用）。
    entt::meta_factory<DirectX::XMFLOAT3>{}
        .type("Vec3")
        .data<&DirectX::XMFLOAT3::x>("x")
        .data<&DirectX::XMFLOAT3::y>("y")
        .data<&DirectX::XMFLOAT3::z>("z");

    entt::meta_factory<NameTag>{}
        .type("NameTag")
        .data<&NameTag::name>("name");

    entt::meta_factory<Transform>{}
        .type("Transform")
        .data<&Transform::position>("position")
        .data<&Transform::rotation>("rotation")
        .data<&Transform::scale>("scale");

    entt::meta_factory<PointLight>{}
        .type("PointLight")
        .data<&PointLight::color>("color")
        .data<&PointLight::intensity>("intensity")
        .data<&PointLight::range>("range")
        .data<&PointLight::castShadows>("castShadows")
        .data<&PointLight::sourceRadius>("sourceRadius");

    entt::meta_factory<DirectionalLight>{}
        .type("DirectionalLight")
        .data<&DirectionalLight::direction>("direction")
        .data<&DirectionalLight::color>("color")
        .data<&DirectionalLight::intensity>("intensity")
        .data<&DirectionalLight::ambient>("ambient");

    entt::meta_factory<SpotLight>{}
        .type("SpotLight")
        .data<&SpotLight::color>("color")
        .data<&SpotLight::intensity>("intensity")
        .data<&SpotLight::range>("range")
        .data<&SpotLight::direction>("direction")
        .data<&SpotLight::innerConeDeg>("innerConeDeg")
        .data<&SpotLight::outerConeDeg>("outerConeDeg")
        .data<&SpotLight::castShadows>("castShadows")
        .data<&SpotLight::sourceRadius>("sourceRadius")
        .data<&SpotLight::cookiePath>("cookiePath")
        .data<&SpotLight::iesPath>("iesPath")
        .data<&SpotLight::cookieStrength>("cookieStrength")
        .data<&SpotLight::cookieRotationDeg>("cookieRotationDeg");

    entt::meta_factory<CameraComponent>{}
        .type("CameraComponent")
        .data<&CameraComponent::fovDegrees>("fovDegrees")
        .data<&CameraComponent::nearClip>("nearClip")
        .data<&CameraComponent::farClip>("farClip")
        .data<&CameraComponent::isActive>("isActive")
        .data<&CameraComponent::projection>("projection")
        .data<&CameraComponent::orthoSize>("orthoSize")
        .data<&CameraComponent::screenShaderPath>("screenShaderPath")
        .data<&CameraComponent::screenShaderEnabled>("screenShaderEnabled")
        .data<&CameraComponent::screenShaderParams>("screenShaderParams");

    entt::meta_factory<CameraRenderTarget>{}
        .type("CameraRenderTarget")
        .data<&CameraRenderTarget::name>("name")
        .data<&CameraRenderTarget::width>("width")
        .data<&CameraRenderTarget::height>("height")
        .data<&CameraRenderTarget::enabled>("enabled")
        .data<&CameraRenderTarget::everyNFrames>("everyNFrames");

    entt::meta_factory<RigidBody>{}
        .type("RigidBody")
        .data<&RigidBody::motionType>("motionType")
        .data<&RigidBody::mass>("mass")
        .data<&RigidBody::restitution>("restitution")
        .data<&RigidBody::friction>("friction")
        .data<&RigidBody::linearDamping>("linearDamping")
        .data<&RigidBody::angularDamping>("angularDamping")
        .data<&RigidBody::useGravity>("useGravity")
        .data<&RigidBody::continuousCollision>("continuousCollision");

    entt::meta_factory<BoxCollider>{}
        .type("BoxCollider")
        .data<&BoxCollider::halfExtents>("halfExtents")
        .data<&BoxCollider::offset>("offset");

    entt::meta_factory<SphereCollider>{}
        .type("SphereCollider")
        .data<&SphereCollider::radius>("radius")
        .data<&SphereCollider::offset>("offset");

    entt::meta_factory<CapsuleCollider>{}
        .type("CapsuleCollider")
        .data<&CapsuleCollider::radius>("radius")
        .data<&CapsuleCollider::halfHeight>("halfHeight")
        .data<&CapsuleCollider::offset>("offset");

    entt::meta_factory<MeshCollider>{}
        .type("MeshCollider")
        .data<&MeshCollider::offset>("offset");

    entt::meta_factory<CharacterController>{}
        .type("CharacterController")
        .data<&CharacterController::radius>("radius")
        .data<&CharacterController::halfHeight>("halfHeight")
        .data<&CharacterController::offset>("offset")
        .data<&CharacterController::mass>("mass")
        .data<&CharacterController::maxSlopeDeg>("maxSlopeDeg")
        .data<&CharacterController::stepHeight>("stepHeight")
        .data<&CharacterController::jumpSpeed>("jumpSpeed")
        .data<&CharacterController::gravityScale>("gravityScale");

    // 地形。高さ配列（_hf）は .hf バイナリ側が正なので登録しない＝JSON には出ない。
    entt::meta_factory<Terrain>{}
        .type("Terrain")
        .data<&Terrain::resolution>("resolution")
        .data<&Terrain::worldSize>("worldSize")
        .data<&Terrain::maxHeight>("maxHeight")
        .data<&Terrain::heightmapPath>("heightmapPath")
        .data<&Terrain::uvScale>("uvScale")
        .data<&Terrain::color>("color")
        // テクスチャスプラット。layerSetPath が空なら従来経路（完全後方互換）。
        // スプラット重みの実体（_splat）は .splat バイナリ側が正なので登録しない。
        .data<&Terrain::layerSetPath>("layerSetPath")
        .data<&Terrain::splatPath>("splatPath")
        .data<&Terrain::heightBlendDepth>("heightBlendDepth")
        .data<&Terrain::triplanarSharpness>("triplanarSharpness")
        .data<&Terrain::terrainMatFlags>("terrainMatFlags")
        .data<&Terrain::macroScale>("macroScale")
        .data<&Terrain::macroStrength>("macroStrength")
        .data<&Terrain::distTilingStart>("distTilingStart")
        .data<&Terrain::distTilingFarScale>("distTilingFarScale")
        .data<&Terrain::normalStrength>("normalStrength")
        .data<&Terrain::pomHeightScale>("pomHeightScale")
        .data<&Terrain::pomFadeStart>("pomFadeStart")
        .data<&Terrain::pomFadeEnd>("pomFadeEnd")
        .data<&Terrain::pomMaxSteps>("pomMaxSteps")
        .data<&Terrain::splatResolution>("splatResolution");

    // スカルプトメッシュ。頂点配列（_data）は .smsh バイナリ側が正なので登録しない＝JSON には出ない。
    entt::meta_factory<SculptMesh>{}
        .type("SculptMesh")
        .data<&SculptMesh::meshPath>("meshPath")
        .data<&SculptMesh::uvScale>("uvScale")
        .data<&SculptMesh::collision>("collision")
        .data<&SculptMesh::color>("color");

    entt::meta_factory<AudioReverbZone>{}
        .type("AudioReverbZone")
        .data<&AudioReverbZone::preset>("preset")
        .data<&AudioReverbZone::shape>("shape")
        .data<&AudioReverbZone::halfExtents>("halfExtents")
        .data<&AudioReverbZone::radius>("radius")
        .data<&AudioReverbZone::fadeDistance>("fadeDistance")
        .data<&AudioReverbZone::wet>("wet")
        .data<&AudioReverbZone::priority>("priority")
        .data<&AudioReverbZone::enabled>("enabled");

    entt::meta_factory<VirtualGeometry>{}
        .type("VirtualGeometry")
        .data<&VirtualGeometry::vgeoPath>("vgeoPath")
        .data<&VirtualGeometry::enabled>("enabled");

    // 植生（F1）。インスタンスの実体（_set）は .dxfoliage 側が正なので登録しない＝JSON にはパラメータだけが出る。
    entt::meta_factory<FoliageLayer>{}
        .type("FoliageLayer")
        .data<&FoliageLayer::instancePath>("instancePath")
        .data<&FoliageLayer::variant0>("variant0")
        .data<&FoliageLayer::variant1>("variant1")
        .data<&FoliageLayer::variant2>("variant2")
        .data<&FoliageLayer::variant3>("variant3")
        .data<&FoliageLayer::lodDist0>("lodDist0")
        .data<&FoliageLayer::lodDist1>("lodDist1")
        .data<&FoliageLayer::lodDist2>("lodDist2")
        .data<&FoliageLayer::cullDistance>("cullDistance")
        .data<&FoliageLayer::thinStart>("thinStart")
        .data<&FoliageLayer::lodFade>("lodFade")
        .data<&FoliageLayer::castShadow>("castShadow")
        .data<&FoliageLayer::shadowDistance>("shadowDistance")
        .data<&FoliageLayer::shadowMaxLod>("shadowMaxLod")
        .data<&FoliageLayer::tint>("tint")
        .data<&FoliageLayer::aoStrength>("aoStrength")
        .data<&FoliageLayer::windEnabled>("windEnabled")
        .data<&FoliageLayer::windBend>("windBend")
        .data<&FoliageLayer::windFlutter>("windFlutter")
        .data<&FoliageLayer::windBendExp>("windBendExp")
        .data<&FoliageLayer::hzbCulling>("hzbCulling")
        .data<&FoliageLayer::maxVisible>("maxVisible")
        .data<&FoliageLayer::enabled>("enabled");

    // 水面（W1）。全フィールドがスカラー / ベクトル / 文字列（多角形）なので反射でそのまま直列化できる。
    entt::meta_factory<WaterBody>{}
        .type("WaterBody")
        .data<&WaterBody::shape>("shape")
        .data<&WaterBody::size>("size")
        .data<&WaterBody::polygon>("polygon")
        .data<&WaterBody::heightOffset>("heightOffset")
        .data<&WaterBody::waveCount>("waveCount")
        .data<&WaterBody::waveAmplitude>("waveAmplitude")
        .data<&WaterBody::wavelength>("wavelength")
        .data<&WaterBody::windDirection>("windDirection")
        .data<&WaterBody::directionSpread>("directionSpread")
        .data<&WaterBody::choppiness>("choppiness")
        .data<&WaterBody::waveSpeed>("waveSpeed")
        .data<&WaterBody::waveSeed>("waveSeed")
        .data<&WaterBody::timeScale>("timeScale")
        .data<&WaterBody::timeOffset>("timeOffset")
        .data<&WaterBody::detailStrength>("detailStrength")
        .data<&WaterBody::detailTile>("detailTile")
        .data<&WaterBody::detailSpeed>("detailSpeed")
        .data<&WaterBody::absorption>("absorption")
        .data<&WaterBody::scatterColor>("scatterColor")
        .data<&WaterBody::turbidity>("turbidity")
        .data<&WaterBody::ior>("ior")
        .data<&WaterBody::roughness>("roughness")
        .data<&WaterBody::refractionStrength>("refractionStrength")
        .data<&WaterBody::ssr>("ssr")
        .data<&WaterBody::foamCrest>("foamCrest")
        .data<&WaterBody::foamShore>("foamShore")
        .data<&WaterBody::foamWidth>("foamWidth")
        .data<&WaterBody::shoreFade>("shoreFade")
        .data<&WaterBody::causticIntensity>("causticIntensity")
        .data<&WaterBody::flow>("flow")
        .data<&WaterBody::enabled>("enabled");

    entt::meta_factory<AudioSource>{}
        .type("AudioSource")
        .data<&AudioSource::clipPath>("clipPath")
        .data<&AudioSource::volume>("volume")
        .data<&AudioSource::loop>("loop")
        .data<&AudioSource::spatial>("spatial")
        .data<&AudioSource::playOnStart>("playOnStart")
        .data<&AudioSource::minDistance>("minDistance")
        .data<&AudioSource::maxDistance>("maxDistance")
        .data<&AudioSource::bus>("bus")
        .data<&AudioSource::priority>("priority");

    entt::meta_factory<Tag>{}
        .type("Tag")
        .data<&Tag::tags>("tags");

    entt::meta_factory<Sprite2D>{}
        .type("Sprite2D")
        .data<&Sprite2D::texturePath>("texturePath")
        .data<&Sprite2D::layer>("layer")
        .data<&Sprite2D::size>("size")
        .data<&Sprite2D::uvMin>("uvMin")
        .data<&Sprite2D::uvMax>("uvMax")
        .data<&Sprite2D::color>("color")
        .data<&Sprite2D::worldSpace>("worldSpace")
        .data<&Sprite2D::billboard>("billboard")
        .data<&Sprite2D::shaderPath>("shaderPath")
        .data<&Sprite2D::shaderAlphaBlend>("shaderAlphaBlend")
        .data<&Sprite2D::effectValue>("effectValue")
        .data<&Sprite2D::shaderParams>("shaderParams")
        .data<&Sprite2D::animFrames>("animFrames")
        .data<&Sprite2D::animFps>("animFps")
        .data<&Sprite2D::animCols>("animCols")
        .data<&Sprite2D::animRow>("animRow")
        .data<&Sprite2D::animRows>("animRows")
        .data<&Sprite2D::animMode>("animMode")
        .data<&Sprite2D::scrollU>("scrollU")
        .data<&Sprite2D::scrollV>("scrollV");

    entt::meta_factory<TrailRenderer>{}
        .type("TrailRenderer")
        .data<&TrailRenderer::emitting>("emitting")
        .data<&TrailRenderer::width>("width")
        .data<&TrailRenderer::life>("life")
        .data<&TrailRenderer::color>("color")
        .data<&TrailRenderer::colorEnd>("colorEnd")
        .data<&TrailRenderer::intensity>("intensity")
        .data<&TrailRenderer::blend>("blend")
        .data<&TrailRenderer::minDist>("minDist");

    entt::meta_factory<DecalComponent>{}
        .type("DecalComponent")
        .data<&DecalComponent::atlasUV>("atlasUV")
        .data<&DecalComponent::atlasUVNormal>("atlasUVNormal")
        .data<&DecalComponent::tint>("tint")
        .data<&DecalComponent::opacity>("opacity")
        .data<&DecalComponent::emissive>("emissive")
        .data<&DecalComponent::normalStrength>("normalStrength")
        .data<&DecalComponent::roughness>("roughness")
        .data<&DecalComponent::metallic>("metallic")
        .data<&DecalComponent::angleFadeDeg>("angleFadeDeg")
        .data<&DecalComponent::fadeEdge>("fadeEdge")
        .data<&DecalComponent::sortOrder>("sortOrder");

    entt::meta_factory<ReflectionProbe>{}
        .type("ReflectionProbe")
        .data<&ReflectionProbe::halfExtents>("halfExtents")
        .data<&ReflectionProbe::blendDistance>("blendDistance")
        .data<&ReflectionProbe::boxProjection>("boxProjection")
        .data<&ReflectionProbe::intensity>("intensity")
        .data<&ReflectionProbe::priority>("priority");

    entt::meta_factory<NetworkIdentity>{}
        .type("NetworkIdentity")
        .data<&NetworkIdentity::interestRadius>("interestRadius")
        .data<&NetworkIdentity::serverAuthority>("serverAuthority");

    entt::meta_factory<NetworkTransform>{}
        .type("NetworkTransform")
        .data<&NetworkTransform::syncMode>("syncMode")
        .data<&NetworkTransform::syncPosition>("syncPosition")
        .data<&NetworkTransform::syncRotation>("syncRotation")
        .data<&NetworkTransform::syncScale>("syncScale")
        .data<&NetworkTransform::interpDelayMs>("interpDelayMs")
        .data<&NetworkTransform::snapDistance>("snapDistance");

    // --- ゲーム内UI（retained-mode）---
    entt::meta_factory<UICanvas>{}
        .type("UICanvas")
        .data<&UICanvas::refWidth>("refWidth")
        .data<&UICanvas::refHeight>("refHeight")
        .data<&UICanvas::scaleMode>("scaleMode")
        .data<&UICanvas::sortOrder>("sortOrder")
        .data<&UICanvas::visible>("visible");

    entt::meta_factory<UIRect>{}
        .type("UIRect")
        .data<&UIRect::anchorMin>("anchorMin")
        .data<&UIRect::anchorMax>("anchorMax")
        .data<&UIRect::pivot>("pivot")
        .data<&UIRect::offsetMin>("offsetMin")
        .data<&UIRect::offsetMax>("offsetMax")
        .data<&UIRect::visible>("visible")
        .data<&UIRect::order>("order")
        .data<&UIRect::rotation>("rotation")
        .data<&UIRect::skewX>("skewX")
        .data<&UIRect::clipChildren>("clipChildren")
        .data<&UIRect::scaleX>("scaleX")
        .data<&UIRect::scaleY>("scaleY")
        .data<&UIRect::alpha>("alpha");

    entt::meta_factory<UIImage>{}
        .type("UIImage")
        .data<&UIImage::texturePath>("texturePath")
        .data<&UIImage::color>("color")
        .data<&UIImage::uvMin>("uvMin")
        .data<&UIImage::uvMax>("uvMax")
        .data<&UIImage::sliceBorder>("sliceBorder")
        .data<&UIImage::cornerRadius>("cornerRadius")
        .data<&UIImage::raycastBlock>("raycastBlock")
        .data<&UIImage::fillAmount>("fillAmount")
        .data<&UIImage::fillDir>("fillDir")
        .data<&UIImage::fillOrigin>("fillOrigin")
        .data<&UIImage::shape>("shape")
        .data<&UIImage::ringThickness>("ringThickness")
        .data<&UIImage::uvScroll>("uvScroll")
        .data<&UIImage::animFrames>("animFrames")
        .data<&UIImage::animFps>("animFps")
        .data<&UIImage::animCols>("animCols")
        .data<&UIImage::animRow>("animRow")
        .data<&UIImage::animRows>("animRows")
        .data<&UIImage::animMode>("animMode")
        .data<&UIImage::gradientDir>("gradientDir")
        .data<&UIImage::gradientColor2>("gradientColor2")
        .data<&UIImage::gradientScrollSpeed>("gradientScrollSpeed")
        .data<&UIImage::outlineWidth>("outlineWidth")
        .data<&UIImage::outlineColor>("outlineColor")
        .data<&UIImage::outlineStyle>("outlineStyle")
        .data<&UIImage::outlineDash>("outlineDash")
        .data<&UIImage::segments>("segments")
        .data<&UIImage::segmentGap>("segmentGap")
        .data<&UIImage::segmentColor>("segmentColor")
        .data<&UIImage::shadowColor>("shadowColor")
        .data<&UIImage::shadowOffset>("shadowOffset")
        .data<&UIImage::shadowSoftness>("shadowSoftness");

    entt::meta_factory<UIText>{}
        .type("UIText")
        .data<&UIText::text>("text")
        .data<&UIText::fontSize>("fontSize")
        .data<&UIText::color>("color")
        .data<&UIText::alignH>("alignH")
        .data<&UIText::alignV>("alignV")
        .data<&UIText::wrap>("wrap")
        .data<&UIText::outlineWidth>("outlineWidth")
        .data<&UIText::outlineColor>("outlineColor")
        .data<&UIText::shadowColor>("shadowColor")
        .data<&UIText::shadowOffset>("shadowOffset")
        .data<&UIText::fontPath>("fontPath")
        .data<&UIText::typewriterSpeed>("typewriterSpeed")
        .data<&UIText::letterSpacing>("letterSpacing")
        .data<&UIText::charAnim>("charAnim")
        .data<&UIText::charAnimAmount>("charAnimAmount")
        .data<&UIText::charAnimSpeed>("charAnimSpeed")
        .data<&UIText::gradientDir>("gradientDir")
        .data<&UIText::gradientColor2>("gradientColor2")
        .data<&UIText::rich>("rich");

    entt::meta_factory<UIButton>{}
        .type("UIButton")
        .data<&UIButton::onClickEvent>("onClickEvent")
        .data<&UIButton::normalColor>("normalColor")
        .data<&UIButton::hoverColor>("hoverColor")
        .data<&UIButton::pressedColor>("pressedColor")
        .data<&UIButton::interactable>("interactable")
        .data<&UIButton::hoverSound>("hoverSound")
        .data<&UIButton::clickSound>("clickSound");

    entt::meta_factory<UISlider>{}
        .type("UISlider")
        .data<&UISlider::value>("value")
        .data<&UISlider::minValue>("minValue")
        .data<&UISlider::maxValue>("maxValue")
        .data<&UISlider::step>("step")
        .data<&UISlider::onChangeEvent>("onChangeEvent")
        .data<&UISlider::trackColor>("trackColor")
        .data<&UISlider::fillColor>("fillColor")
        .data<&UISlider::knobColor>("knobColor")
        .data<&UISlider::interactable>("interactable");

    entt::meta_factory<UIScrollView>{}
        .type("UIScrollView")
        .data<&UIScrollView::vertical>("vertical")
        .data<&UIScrollView::horizontal>("horizontal")
        .data<&UIScrollView::scrollX>("scrollX")
        .data<&UIScrollView::scrollY>("scrollY")
        .data<&UIScrollView::wheelSpeed>("wheelSpeed")
        .data<&UIScrollView::showBar>("showBar")
        .data<&UIScrollView::barColor>("barColor")
        .data<&UIScrollView::dragScroll>("dragScroll")
        .data<&UIScrollView::flickDecay>("flickDecay");

    entt::meta_factory<UILayout>{}
        .type("UILayout")
        .data<&UILayout::mode>("mode")
        .data<&UILayout::cellW>("cellW")
        .data<&UILayout::cellH>("cellH")
        .data<&UILayout::spacing>("spacing")
        .data<&UILayout::padding>("padding")
        .data<&UILayout::gridCols>("gridCols");

    entt::meta_factory<UIToggle>{}
        .type("UIToggle")
        .data<&UIToggle::isOn>("isOn")
        .data<&UIToggle::onChangeEvent>("onChangeEvent")
        .data<&UIToggle::boxColor>("boxColor")
        .data<&UIToggle::checkColor>("checkColor")
        .data<&UIToggle::interactable>("interactable");

    // UIAnimator: _ 付きランタイム状態（_t/_mode/_cur* 等）は登録しない = 保存されない
    entt::meta_factory<UIAnimator>{}
        .type("UIAnimator")
        .data<&UIAnimator::showAnim>("showAnim")
        .data<&UIAnimator::showDuration>("showDuration")
        .data<&UIAnimator::showDelay>("showDelay")
        .data<&UIAnimator::showEasing>("showEasing")
        .data<&UIAnimator::slideOffset>("slideOffset")
        .data<&UIAnimator::hoverScale>("hoverScale")
        .data<&UIAnimator::pressScale>("pressScale")
        .data<&UIAnimator::hoverSpeed>("hoverSpeed")
        .data<&UIAnimator::loopAnim>("loopAnim")
        .data<&UIAnimator::loopSpeed>("loopSpeed")
        .data<&UIAnimator::loopAmount>("loopAmount");

    // UIAnimPlayer / SpriteAnimator: 再生位置や _cur* は毎フレーム作り直す状態なので登録しない
    entt::meta_factory<UIAnimPlayer>{}
        .type("UIAnimPlayer")
        .data<&UIAnimPlayer::clipPath>("clipPath")
        .data<&UIAnimPlayer::playOnStart>("playOnStart")
        .data<&UIAnimPlayer::loop>("loop")
        .data<&UIAnimPlayer::speed>("speed")
        .data<&UIAnimPlayer::finishEvent>("finishEvent");

    entt::meta_factory<SpriteAnimator>{}
        .type("SpriteAnimator")
        .data<&SpriteAnimator::sheetPath>("sheetPath")
        .data<&SpriteAnimator::currentSeq>("currentSeq")
        .data<&SpriteAnimator::playOnStart>("playOnStart")
        .data<&SpriteAnimator::speed>("speed")
        .data<&SpriteAnimator::applyTexture>("applyTexture");

    // AnimatorController: _state / _loaded はランタイム状態なので登録しない
    entt::meta_factory<AnimatorController>{}
        .type("AnimatorController")
        .data<&AnimatorController::graphPath>("graphPath")
        .data<&AnimatorController::playOnStart>("playOnStart")
        .data<&AnimatorController::speed>("speed")
        .data<&AnimatorController::applyRootMotion>("applyRootMotion")
        .data<&AnimatorController::eventChannel>("eventChannel");

    // FootIK: _ 付きのランタイム状態（解決済みボーン index / 平滑値）は登録しない
    entt::meta_factory<FootIK>{}
        .type("FootIK")
        .data<&FootIK::enabled>("enabled")
        .data<&FootIK::weight>("weight")
        .data<&FootIK::leftHipBone>("leftHipBone")
        .data<&FootIK::leftKneeBone>("leftKneeBone")
        .data<&FootIK::leftFootBone>("leftFootBone")
        .data<&FootIK::leftToeBone>("leftToeBone")
        .data<&FootIK::rightHipBone>("rightHipBone")
        .data<&FootIK::rightKneeBone>("rightKneeBone")
        .data<&FootIK::rightFootBone>("rightFootBone")
        .data<&FootIK::rightToeBone>("rightToeBone")
        .data<&FootIK::pelvisBone>("pelvisBone")
        .data<&FootIK::rayUpOffset>("rayUpOffset")
        .data<&FootIK::rayLength>("rayLength")
        .data<&FootIK::footHeight>("footHeight")
        .data<&FootIK::maxPelvisDrop>("maxPelvisDrop")
        .data<&FootIK::maxFootPitchDeg>("maxFootPitchDeg")
        .data<&FootIK::smoothTime>("smoothTime")
        .data<&FootIK::fadeOutTime>("fadeOutTime")
        .data<&FootIK::alignToNormal>("alignToNormal")
        .data<&FootIK::kneeForward>("kneeForward");

    // Brain: 設定だけ（実行時の状態は ai::AiSystem が持つので、ここに漏れるものは無い）
    entt::meta_factory<Brain>{}
        .type("Brain")
        .data<&Brain::enabled>("enabled")
        .data<&Brain::targets>("targets")
        .data<&Brain::seed>("seed")
        .data<&Brain::thinkInterval>("thinkInterval")
        .data<&Brain::hysteresis>("hysteresis")
        .data<&Brain::minCommitTime>("minCommitTime")
        .data<&Brain::sightRange>("sightRange")
        .data<&Brain::sightFov>("sightFov")
        .data<&Brain::nearSense>("nearSense")
        .data<&Brain::eyeHeight>("eyeHeight")
        .data<&Brain::targetHeight>("targetHeight")
        .data<&Brain::confirmTime>("confirmTime")
        .data<&Brain::sightInterval>("sightInterval")
        .data<&Brain::hearingScale>("hearingScale")
        .data<&Brain::occlusion>("occlusion")
        .data<&Brain::memoryTime>("memoryTime")
        .data<&Brain::useCrowd>("useCrowd")
        .data<&Brain::agentRadius>("agentRadius")
        .data<&Brain::maxSpeed>("maxSpeed")
        .data<&Brain::maxAccel>("maxAccel")
        .data<&Brain::separation>("separation")
        .data<&Brain::wallMargin>("wallMargin")
        .data<&Brain::turnRate>("turnRate")
        .data<&Brain::debugDraw>("debugDraw");

    entt::meta_factory<PrefabLink>{}
        .type("PrefabLink")
        .data<&PrefabLink::sourcePath>("sourcePath");
}

} // namespace dx12e
