// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#include "RenderDelegate.h"
#include "BasisCurves.h"
#include "Camera.h"
#include "CoordSys.h"
#include "Instancer.h"
#include "Light.h"
#include "LightFilter.h"
#include "Material.h"
#include "Mesh.h"
#include "Points.h"
#include "Procedural.h"
#include "RenderBuffer.h"
#include "Renderer.h"
#include "RenderPass.h"
#include "SceneIndices.h"
#include "Volume.h"

#include <pxr/imaging/hd/extComputation.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/imaging/hd/dirtyBitsTranslator.h>
#include <pxr/imaging/hd/sceneGlobalsSchema.h>
#include <pxr/usdImaging/usdImaging/delegate.h>

#include <scene_rdl2/common/except/exceptions.h>
#include <scene_rdl2/render/logging/logging.h>
#include <scene_rdl2/scene/rdl2/GeometrySet.h>
#include <scene_rdl2/scene/rdl2/Layer.h>
#include <scene_rdl2/scene/rdl2/Layer.h>
#include <scene_rdl2/scene/rdl2/Light.h>
#include <scene_rdl2/scene/rdl2/LightFilter.h>
#include <scene_rdl2/scene/rdl2/LightFilterSet.h>
#include <scene_rdl2/scene/rdl2/LightSet.h>
#include <scene_rdl2/scene/rdl2/Map.h>
#include <scene_rdl2/scene/rdl2/Material.h>
#include <scene_rdl2/scene/rdl2/RenderOutput.h>
#include <scene_rdl2/scene/rdl2/SceneVariables.h>
#include <scene_rdl2/scene/rdl2/ShadowSet.h>
#include <scene_rdl2/scene/rdl2/VolumeShader.h>

#include <scene_rdl2/render/logging/logging.h>

#include <iostream>
#include <cstdlib>

//#define DEBUG_MSG

namespace {

    // Testing is much easier if the names of code-generated objects are 
    // consistent from run to run. Given the nature of Hydra, 
    // we can't rely on objects to always be processed in the same order.
    // Therefore we have to name them using a content hash, rather than 
    // sequentially. The hash algorithm has to produces the same value
    // from run-to-run, with collisions very unlikely.
    constexpr size_t HASH_M = 2<<24 - 3; // prime, fits in 6 hex digits
    constexpr size_t HASH_P = 127; 

    size_t repeatableStringHash(const std::string& s)
    {
        // standard polynomial rolling algoritm
        size_t hash = 0;
        size_t p = 1;
        for (unsigned char c : s) {
            hash = (hash + c * p) % HASH_M;
            p = (p * HASH_P) % HASH_M;
        }
        return hash;
    }

    unsigned hashObjectSet(std::set<scene_rdl2::rdl2::SceneObject*> objSet)
    {
        unsigned hash = 0;
        for (auto& obj : objSet)
            hash += repeatableStringHash(obj->getName());
        return hash;
    }
}
namespace hdMoonray {

using scene_rdl2::logging::Logger;

RenderDelegate::RenderDelegate(Renderer* renderer)
    : HdRenderDelegate(),
      mRenderer(renderer),
      mRenderSettings(*this)
{
    _constructor();
}

RenderDelegate::RenderDelegate(Renderer* renderer, pxr::HdRenderSettingsMap const& settings)
    : HdRenderDelegate(settings),
      mRenderer(renderer),
      mRenderSettings(*this)
{
    _constructor();
}

void
RenderDelegate::_constructor()
{
    mRenderSettings.addDescriptors(mRenderSettingDescriptors);
    mRenderer->addDescriptors(mRenderSettingDescriptors);
    _PopulateDefaultSettings(mRenderSettingDescriptors);
    renderParam.This = this;
    initializeSceneContext();
}

RenderDelegate::~RenderDelegate()
{
    delete mRenderer;
}

void
RenderDelegate::CommitResources(pxr::HdChangeTracker *tracker)
{
    // every prim synced fresh in the first SyncAll, which this follows
    if (not mCommittedResources) {
        mCommittedResources = true;
        std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
        mPendingAllRprimsDirty = 0;
        mPendingVisibilityDirty.clear();
        mPendingMeshLightMaterials.clear();
        mPendingSubdivisionDirty = false;
        mPendingDoubleSidedDirty = false;
        mPendingLightsDirty = false;
    }
}

#if PXR_VERSION >= 2108
pxr::HdCommandDescriptors RenderDelegate::GetCommandDescriptors() const
{
    pxr::HdCommandDescriptors descriptors;
    descriptors.emplace_back(pxr::TfToken("reload_textures"), "Reload textures");
    descriptors.emplace_back(pxr::TfToken("restart_arras"), "Restart Arras");
    descriptors.emplace_back(pxr::TfToken("output_rdl"), "Output Rdl");
    return descriptors;
}

bool RenderDelegate::InvokeCommand(const pxr::TfToken& command, const pxr::HdCommandArgs& args)
{
    if (command == pxr::TfToken("reload_textures")) {
        mRenderer->invalidateAllTextureResources();
        return true;
    } else if (command == pxr::TfToken("restart_arras")) {
        mRenderer->restartRenderer();
        return true;
    } else if (command == pxr::TfToken("output_rdl")) {
        mRenderer->outputRdl(rdlOutput());
        return true;
    }
    return false;
}
#endif

static pxr::TfToken proceduralToken("procedural");
static pxr::TfToken geometryLightToken("geometryLight");
#if PXR_VERSION >= 2005
# define lightFilterToken (pxr::HdPrimTypeTokens->lightFilter)
#else
static pxr::TfToken lightFilterToken("lightFilter");
#endif
// This token is repeated from usdVolImaging which we cannot access from here.
static pxr::TfToken openvdbAssetToken("openvdbAsset");

pxr::TfTokenVector const&
RenderDelegate::GetSupportedRprimTypes() const
{
    static const pxr::TfTokenVector SUPPORTED_RPRIM_TYPES = {
        pxr::HdPrimTypeTokens->mesh,
        pxr::HdPrimTypeTokens->basisCurves,
        pxr::HdPrimTypeTokens->points,
        pxr::HdPrimTypeTokens->volume,
        proceduralToken
    };
    return SUPPORTED_RPRIM_TYPES;
}


pxr::TfTokenVector const&
RenderDelegate::GetSupportedSprimTypes() const
{
    static const pxr::TfTokenVector SUPPORTED_SPRIM_TYPES = {
        pxr::HdPrimTypeTokens->camera,
        //pxr::HdPrimTypeTokens->drawTarget, // used by hdSt to return OpenGL textures
        pxr::HdPrimTypeTokens->material,
        pxr::HdPrimTypeTokens->coordSys,
        //pxr::HdPrimTypeTokens->simpleLight,
        pxr::HdPrimTypeTokens->cylinderLight,
        pxr::HdPrimTypeTokens->diskLight,
        pxr::HdPrimTypeTokens->distantLight,
        pxr::HdPrimTypeTokens->domeLight,
        pxr::HdPrimTypeTokens->rectLight,
        pxr::HdPrimTypeTokens->sphereLight,
        geometryLightToken,
        lightFilterToken,
        pxr::HdPrimTypeTokens->extComputation,
    };
    return SUPPORTED_SPRIM_TYPES;
}

pxr::TfTokenVector const&
RenderDelegate::GetSupportedBprimTypes() const
{
    static const pxr::TfTokenVector SUPPORTED_BPRIM_TYPES = {
        pxr::HdPrimTypeTokens->renderBuffer,
        openvdbAssetToken,
    };
    return SUPPORTED_BPRIM_TYPES;
}

pxr::TfTokenVector
RenderDelegate::GetMaterialRenderContexts() const
{
    return {pxr::TfToken("moonray")};
}

pxr::HdResourceRegistrySharedPtr
RenderDelegate::GetResourceRegistry() const
{
    static pxr::HdResourceRegistrySharedPtr ptr;
    if (not ptr) ptr.reset(new pxr::HdResourceRegistry());
    return ptr;
}

// Result of this is passed to RenderBuffer::Allocate
pxr::HdAovDescriptor
RenderDelegate::GetDefaultAovDescriptor(pxr::TfToken const& name) const
{
    return RenderBuffer::getAovDescriptor(name);
}

pxr::VtDictionary
RenderDelegate::GetRenderStats() const
{
    pxr::VtDictionary stats;
    if (mRenderer && !mRenderer->isFrameComplete()) {
        auto progress = mRenderer->getProgress();
        // This is the only value usdview reads, you have to turn on "View/Heads-Up Display/GPU Stats" to see it
        stats[pxr::HdPerfTokens->numCompletedSamples] = int(progress * 100000);
        // Values used by Houdini:
        // See $HFS/toolkit/include/HUSD/XUSD_Tokens.h for full list
        static const pxr::TfToken percentDone("percentDone");
        stats[percentDone] = progress * 100;
        static const pxr::TfToken imageCount("imageCount");
        stats[imageCount] = int(mRenderer->getImageCount());
        static const pxr::TfToken totalClockTime("totalClockTime");
        stats[totalClockTime] = mRenderer->getElapsedSeconds();
        static const pxr::TfToken rpAnn("renderProgressAnnotation");
        const std::string status = mRenderer->getStatusString();
        if (!status.empty()) {
            stats[rpAnn] = status;
        }
    }
    // Published whether or not a frame is under way: what a material lost is known once it is synced.
    std::lock_guard<std::mutex> lock(mRejectionsMutex);
    if (!mMaterialRejections.empty()) {
        pxr::VtDictionary rejections;
        for (const auto& material : mMaterialRejections) {
            rejections[material.first.GetString()] = pxr::VtValue(material.second);
        }
        static const pxr::TfToken materialRejections("natron:materialRejections");
        stats[materialRejections] = pxr::VtValue(rejections);
    }
    return stats;
}

void
RenderDelegate::setMaterialRejections(const pxr::SdfPath& material, const std::vector<std::string>& rejections)
{
    std::lock_guard<std::mutex> lock(mRejectionsMutex);
    if (rejections.empty()) {
        mMaterialRejections.erase(material);
    } else {
        mMaterialRejections[material] = rejections;
    }
}

bool
RenderDelegate::IsPauseSupported() const
{
    return true;
}

bool
RenderDelegate::Pause()
{
    if (mRenderer) mRenderer->pause();
    return true;
}

bool
RenderDelegate::Resume()
{
    if (mRenderer) mRenderer->resume();
    return true;
}

pxr::HdRenderPassSharedPtr
RenderDelegate::CreateRenderPass(pxr::HdRenderIndex *renderIndex,
                                 pxr::HdRprimCollection const& collection)
{
    mRenderIndex = renderIndex;
    return pxr::HdRenderPassSharedPtr(new RenderPass(renderIndex, collection, this));
}

pxr::HdInstancer*
RenderDelegate::CreateInstancer(pxr::HdSceneDelegate *sceneDelegate,
                                pxr::SdfPath const& id)
{
    return new Instancer(sceneDelegate, id);
}

void
RenderDelegate::DestroyInstancer(pxr::HdInstancer *instancer)
{
    delete instancer;
}

pxr::HdRprim*
RenderDelegate::CreateRprim(pxr::TfToken const& typeId,
                            pxr::SdfPath const& rprimId)
{
    if (typeId == pxr::HdPrimTypeTokens->mesh) {
        auto p = new Mesh(rprimId);
        if (not rprimId.IsEmpty())
            mMeshes.insert(p);
        return p;
    } else if (typeId == pxr::HdPrimTypeTokens->basisCurves) {
        auto p = new BasisCurves(rprimId);
        if (not rprimId.IsEmpty())
            mCurvesAndPoints.insert(p);
        return p;
    } else  if (typeId == pxr::HdPrimTypeTokens->points) {
        auto p = new Points(rprimId);
        if (not rprimId.IsEmpty())
            mCurvesAndPoints.insert(p);
        return p;
    } else  if (typeId == pxr::HdPrimTypeTokens->volume) {
        auto p = new Volume(rprimId);
        if (not rprimId.IsEmpty())
            mVolumes.insert(p);
        return p;
    } else  if (typeId == proceduralToken) {
        auto p = new Procedural(rprimId);
        if (not rprimId.IsEmpty())
            mProcedurals.insert(p);
        return p;
    } else {
        Logger::warn(rprimId, ": unknown Rprim type ", typeId);
        return nullptr;
    }
}

void
RenderDelegate::DestroyRprim(pxr::HdRprim *rPrim)
{
    mProcedurals.erase(rPrim);
    mVolumes.erase(rPrim);
    mMeshes.erase(dynamic_cast<Mesh*>(rPrim));
    mCurvesAndPoints.erase(rPrim);

    delete rPrim;
}

pxr::HdSprim*
RenderDelegate::CreateSprim(pxr::TfToken const& typeId,
                            pxr::SdfPath const& sprimId)
{
    if (typeId == pxr::HdPrimTypeTokens->camera) {
        return new Camera(sprimId);
    } else  if (typeId == pxr::HdPrimTypeTokens->material) {
        return new Material(sprimId);
    } else  if (typeId == pxr::HdPrimTypeTokens->coordSys) {
        return new CoordSys(sprimId);
    } else if (typeId == pxr::HdPrimTypeTokens->extComputation) {
        return new pxr::HdExtComputation(sprimId); // no subclass needed
    } else if (typeId == lightFilterToken) {
        return new LightFilter(typeId,sprimId);
    } else if (Light::isSupportedType(typeId)) {
        auto p = new Light(typeId, sprimId);
        if (not sprimId.IsEmpty())
            mLights.insert(p);
        return p;
    }
    Logger::warn(sprimId, ": unknown Sprim type ", typeId);
    return nullptr;
}

pxr::HdSprim *
RenderDelegate::CreateFallbackSprim(pxr::TfToken const& typeId)
{
    // all other sprims set the default values in the constructor
    return CreateSprim(typeId, pxr::SdfPath::EmptyPath());
}

void
RenderDelegate::DestroySprim(pxr::HdSprim *sPrim)
{
    mLights.erase(sPrim);
    if (dynamic_cast<Material*>(sPrim)) {
        setMaterialRejections(sPrim->GetId(), {});
    }
    delete sPrim;
}

pxr::HdBprim *
RenderDelegate::CreateBprim(pxr::TfToken const& typeId,
                            pxr::SdfPath const& bprimId)
{
    if (typeId == pxr::HdPrimTypeTokens->renderBuffer) {
        return new RenderBuffer(bprimId);
    } else if (typeId == openvdbAssetToken) {
        return new OpenVdbAsset(bprimId);
    } else {
        Logger::warn(bprimId, ": unknown Bprim type ", typeId);
        return nullptr;
    }
}

pxr::HdBprim *
RenderDelegate::CreateFallbackBprim(pxr::TfToken const& typeId)
{
    // all bprims set the default values in the constructor
    return CreateBprim(typeId, pxr::SdfPath::EmptyPath());
}

void
RenderDelegate::DestroyBprim(pxr::HdBprim *bPrim)
{
    delete bPrim;
}

void
RenderDelegate::setSceneDelegate(pxr::HdSceneDelegate* sceneDelegate)
{
    if (not mUsdImagingDelegate) {
        mUsdImagingDelegate = dynamic_cast<pxr::UsdImagingDelegate*>(sceneDelegate);
    }
}

////////////////////////////////////////////////////////////////////////////////

Renderer&
RenderDelegate::getRendererApplySettings()
{
    unsigned v = GetRenderSettingsVersion();
    if (v != mPreviousRenderSettings) {
        mPreviousRenderSettings = v;
        // The settings apply over the user's scene variables, and what they set is what is put back
        // when camera rays only ends.
        const bool cameraRaysOnly = getCameraRaysOnly();
        setCameraRaysOnly(false);
        mRenderSettings.apply(); // cannot be called before renderer exists
        mRenderer->applySettings(mRenderSettings);
        mRenderer->setIsHoudini(isHoudini());
        setCameraRaysOnly(cameraRaysOnly);
    }
    return *mRenderer;
}

namespace {

using RO = scene_rdl2::rdl2::RenderOutput;

// The client denoiser reads its guides from active AOV outputs flagged as denoiser inputs. These
// outputs have no render buffer, so Hydra never lists them as AOVs.
void
syncDenoiseGuide(RenderDelegate& delegate, RO*& guide, const std::string& id, RO::DenoiserInput input,
                 bool wanted)
{
    if (wanted) {
        // MoonRay uses the first flagged output it meets and warns about the rest, so a user's
        // own flagged output makes this one redundant.
        for (const RO* ro : delegate.sceneContext().getAllRenderOutputs()) {
            if (ro != guide && ro->getActive() && ro->getDenoiserInput() == input) {
                wanted = false;
                break;
            }
        }
    }
    if (not guide) {
        if (not wanted) return;
        scene_rdl2::rdl2::SceneObject* object = delegate.createSceneObject("RenderOutput", id);
        if (not object) return;
        guide = object->asA<RO>();
        UpdateGuard guard(delegate, guide);
        guide->setActive(true);
        guide->setFileName("/tmp/scene.exr");
        // Outputs of one result type that share a channel name are dropped, and a user AOV of the
        // same quantity takes the default name.
        if (input == RO::DENOISER_INPUT_ALBEDO) {
            guide->setResult(RO::RESULT_MATERIAL_AOV);
            guide->setMaterialAov("albedo");
            guide->setChannelName("_denoiseAlbedo");
        } else {
            guide->setResult(RO::RESULT_STATE_VARIABLE);
            guide->setStateVariable(RO::STATE_VARIABLE_N);
            guide->setChannelName("_denoiseNormal");
        }
        guide->setDenoiserInput(input);
        return;
    }
    if (guide->getActive() != wanted) {
        UpdateGuard guard(delegate, guide);
        guide->setActive(wanted);
    }
}

}

void
RenderDelegate::syncDenoiseGuides()
{
    static const pxr::TfToken enableDenoise("enableDenoise");
    static const pxr::TfToken enableOIDN("enableOIDN");
    static const pxr::TfToken albedoGuiding("denoiseAlbedoGuiding");
    static const pxr::TfToken normalGuiding("denoiseNormalGuiding");
    // Only the Arras renderer declares these settings, so an unset one reads as off.
    auto setting = [this](const pxr::TfToken& key) {
        const pxr::VtValue v = GetRenderSetting(key).Cast<bool>();
        return v.IsHolding<bool>() && v.UncheckedGet<bool>();
    };
    const bool denoise = setting(enableDenoise) || setting(enableOIDN);
    syncDenoiseGuide(*this, mDenoiseAlbedoGuide, "/_denoise/albedo", RO::DENOISER_INPUT_ALBEDO,
                     denoise && setting(albedoGuiding));
    syncDenoiseGuide(*this, mDenoiseNormalGuide, "/_denoise/normal", RO::DENOISER_INPUT_NORMAL,
                     denoise && setting(normalGuiding));
}

void
RenderDelegate::setCameraRaysOnly(bool on)
{
    if (on == getCameraRaysOnly()) {
        return; // the scene is left untouched, so a render under way is not restarted
    }
    scene_rdl2::rdl2::SceneVariables& sv = acquireSceneContext().getSceneVariables();
    UpdateGuard guard(sv);
    if (on) {
        CameraRaysOnlySaved saved;
        saved.lightSamples = sv.get(sv.sLightSamplesSqrt);
        saved.bsdfSamples = sv.get(sv.sBsdfSamplesSqrt);
        saved.maxDepth = sv.get(sv.sMaxDepth);
        saved.maxVolumeDepth = sv.get(sv.sMaxVolumeDepth);
        saved.enableSubsurface = sv.get(sv.sEnableSSS);
        mCameraRaysOnlySaved = saved;
        // No direct light and no BSDF sample, so no shadow ray and no bounce. A hit's alpha comes
        // from its presence, whose continuation rays max_presence_depth still bounds, and a
        // volume's from the transmittance its ray march gives whatever max_volume_depth is: that
        // only bounds the scattering, which needs light.
        sv.set(sv.sLightSamplesSqrt, 0);
        sv.set(sv.sBsdfSamplesSqrt, 0);
        sv.set(sv.sMaxDepth, 0);
        sv.set(sv.sMaxVolumeDepth, 0);
        sv.set(sv.sEnableSSS, false);
    } else {
        const CameraRaysOnlySaved& saved = *mCameraRaysOnlySaved;
        sv.set(sv.sLightSamplesSqrt, saved.lightSamples);
        sv.set(sv.sBsdfSamplesSqrt, saved.bsdfSamples);
        sv.set(sv.sMaxDepth, saved.maxDepth);
        sv.set(sv.sMaxVolumeDepth, saved.maxVolumeDepth);
        sv.set(sv.sEnableSSS, saved.enableSubsurface);
        mCameraRaysOnlySaved.reset();
    }
}

static bool
contains(const pxr::TfTokenVector& tags, const pxr::TfToken& tag)
{
    return std::find(tags.begin(), tags.end(), tag) != tags.end();
}

bool
RenderDelegate::setRenderTags(pxr::HdRenderIndex* index, const pxr::TfTokenVector& tags)
{
    if (tags == mRenderTags) return false;
    // fix Pixar bug https://github.com/PixarAnimationStudios/USD/issues/801
    // by turning off any rprims with a removed purpose
    pxr::TfTokenVector removed;
    for (auto& t : mRenderTags)
        if (not contains(tags, t)) removed.push_back(t);
    mRenderTags = tags;
    if (not removed.empty()) {
        for (auto& id : index->GetRprimIds()) {
            if (contains(removed, index->GetRenderTag(id)))
                (const_cast<pxr::HdRprim*>(index->GetRprim(id)))->Finalize(&renderParam);
        }
    }
    return true;
}

scene_rdl2::rdl2::SceneObject*
RenderDelegate::createSceneObject(const std::string& className, const pxr::SdfPath& id)
{
    return createSceneObject(className, id.GetString());
}

scene_rdl2::rdl2::SceneObject*
RenderDelegate::createSceneObject(const std::string& className, const std::string& id, std::string* failure)
{
    // for now rely on sceneContext reusing existing object
    try {
        return acquireSceneContext().createSceneObject(className, id);
    } catch (const scene_rdl2::except::TypeError& e) {
        // assume this error is a className collision, try again with a different name
        Logger::info(e.what());
        return createSceneObject(className, id+className, failure);
    } catch (const std::exception& e) {
        if (failure) {
            *failure = e.what();
            Logger::info(id, ": ", e.what());
        } else {
            Logger::error(id, ": ", e.what());
        }
        return nullptr;
    }
}

scene_rdl2::rdl2::SceneObject*
RenderDelegate::getSceneObject(const pxr::SdfPath& id)
{
    return getSceneObject(id.GetString());
}

scene_rdl2::rdl2::SceneObject*
RenderDelegate::getSceneObject(const std::string& id)
{
    try {
        return acquireSceneContext().getSceneObject(id);
    } catch (const std::exception& e) {
        // caller can print a more informative error message
        return nullptr;
    }
}

void
RenderDelegate::initializeSceneContext()
{
    scene_rdl2::rdl2::SceneContext& wsc = acquireSceneContext();

    mAllGeometry = wsc.createSceneObject("GeometrySet", "allGeometry")->asA<scene_rdl2::rdl2::GeometrySet>();
    mDefaultLayer = wsc.createSceneObject("Layer", "defaultLayer")->asA<scene_rdl2::rdl2::Layer>();
    scene_rdl2::rdl2::SceneVariables& wsv = wsc.getSceneVariables();
    {   UpdateGuard guard(wsv);
        wsv.set(wsv.sLayer, mDefaultLayer);
    }

    // create cameras[0] that can be moved around to match the active camera as it changes
    mPrimaryCamera = wsc.createSceneObject("PerspectiveCamera", "primaryCamera")->asA<scene_rdl2::rdl2::Camera>();
}

scene_rdl2::rdl2::Material*
RenderDelegate::defaultMaterial()
{
    if (not mDefaultMaterial) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (not mDefaultMaterial) {
            scene_rdl2::rdl2::SceneContext& wsc = acquireSceneContext();
            scene_rdl2::rdl2::Map* displayColor = wsc.createSceneObject("AttributeMap", "displayColor")->asA<scene_rdl2::rdl2::Map>();
            {   UpdateGuard guard(displayColor);
                displayColor->set("primitive_attribute_name", std::string("displayColor"));
                // displayColor->set("primitive_attribute_type", 3); // color
                displayColor->set("default_value", scene_rdl2::rdl2::Rgb(0.5f,0.5f,0.5f)); // default from hdSt/shaders/mesh.glslfx
            }
            scene_rdl2::rdl2::Map* displayOpacity = wsc.createSceneObject("AttributeMap", "displayOpacity")->asA<scene_rdl2::rdl2::Map>();
            {   UpdateGuard guard(displayOpacity);
                displayOpacity->set("primitive_attribute_name", std::string("displayOpacity"));
                displayOpacity->set("primitive_attribute_type", 0); // FLOAT
            }
            mDefaultMaterial = wsc.createSceneObject("UsdPreviewSurface", "defaultMaterial")->asA<scene_rdl2::rdl2::Material>();
            UpdateGuard guard(mDefaultMaterial);
            mDefaultMaterial->set("diffuseColor", scene_rdl2::rdl2::Rgb(1.0f,1.0f,1.0f));
            mDefaultMaterial->setBinding("diffuseColor", displayColor);
            mDefaultMaterial->setBinding("opacity", displayOpacity);
            mDefaultMaterial->set("roughness", 0.3f);
        }
    }
    return mDefaultMaterial;
}

scene_rdl2::rdl2::Material*
RenderDelegate::errorMaterial()
{
    if (not mErrorMaterial) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (not mErrorMaterial) {
            scene_rdl2::rdl2::SceneContext& wsc = acquireSceneContext();
            mErrorMaterial = wsc.createSceneObject("UsdPreviewSurface", "errorMaterial")->asA<scene_rdl2::rdl2::Material>();
            UpdateGuard guard(mErrorMaterial);
            mErrorMaterial->set("diffuseColor", scene_rdl2::rdl2::Rgb(1.0f, 0.0f, 1.0f));
        }
    }
    return mErrorMaterial;
}

scene_rdl2::rdl2::VolumeShader*
RenderDelegate::defaultVolumeShader()
{
    if (not mDefaultVolumeShader) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (not mDefaultVolumeShader) {
            scene_rdl2::rdl2::SceneContext& wsc = acquireSceneContext();
            mDefaultVolumeShader = wsc.createSceneObject("BaseVolume", "defaultVolumeShader")->asA<scene_rdl2::rdl2::VolumeShader>();
        }
    }
    return mDefaultVolumeShader;
}

// synchronous layer modifications
int
RenderDelegate::assign(scene_rdl2::rdl2::Geometry* geometry,
                       const scene_rdl2::rdl2::LayerAssignment& assignment)
{
    static const std::string nopart;
    return assign(geometry, nopart, assignment);
}

int
RenderDelegate::assign(scene_rdl2::rdl2::Geometry* geometry, const std::string& partName,
                       const scene_rdl2::rdl2::LayerAssignment& assignment)
{
    std::lock_guard<std::mutex> guard(layerMutex);
    if (partName.empty()) {
        UpdateGuard guard2(mAllGeometry);
        mAllGeometry->add(geometry);
    }
    UpdateGuard guard2(mDefaultLayer);
    return mDefaultLayer->assign(geometry, partName, assignment);
}

void
RenderDelegate::addUnassigned(scene_rdl2::rdl2::Geometry* geometry)
{
    std::lock_guard<std::mutex> guard(layerMutex);
    UpdateGuard guard2(mAllGeometry);
    mAllGeometry->add(geometry);
}

void
RenderDelegate::removeUnassigned(scene_rdl2::rdl2::Geometry* geometry)
{
    std::lock_guard<std::mutex> guard(layerMutex);
    UpdateGuard guard2(mAllGeometry);
    mAllGeometry->remove(geometry);
}

void
RenderDelegate::setCategory(scene_rdl2::rdl2::SceneObject* obj,
                            CategoryType type,
                            const pxr::TfToken& id)
{
    std::lock_guard<std::mutex> lock(mCategoriesMutex);
    mCategoryObjects[type][id].emplace(obj);
}

void
RenderDelegate::releaseCategory(scene_rdl2::rdl2::SceneObject* obj,
                                CategoryType type,
                                const pxr::TfToken& id)
{
    std::lock_guard<std::mutex> lock(mCategoriesMutex);
    mCategoryObjects[type][id].erase(obj);
}

void
RenderDelegate::updateAssignmentFromCategories(
    scene_rdl2::rdl2::LayerAssignment& assignment,
    const pxr::VtArray<pxr::TfToken>& categories)
{

    // Lock is not needed here as it appears Hydra has already called Sync() on all lights and filters
    const auto& mCategoryObjects = this->mCategoryObjects; // prevent non-const set operations

    // create the default light if there are no lights
    if (not mNumLights && not mDefaultLight) {        
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (not mDefaultLight) {
            scene_rdl2::rdl2::SceneContext& wsc = acquireSceneContext();
            scene_rdl2::rdl2::Light* defaultLight = wsc.createSceneObject("EnvLight", "defaultLight")->asA<scene_rdl2::rdl2::Light>();
            setCategory(defaultLight, CategoryType::LightLink, pxr::TfToken());
            setCategory(defaultLight, CategoryType::ShadowLink, pxr::TfToken());
            UpdateGuard guard(*this, defaultLight);
            defaultLight->set("max_shadow_distance", 100.0f);
            //defaultLight->set("sample_upper_hemisphere_only", true);
            mDefaultLight = defaultLight;
        }
    } 

    std::set<scene_rdl2::rdl2::SceneObject*> sets[CategoryType::COUNT];

    for (int type = 0; type < CategoryType::COUNT; ++type) {
        const auto& typeCategoryObjects = mCategoryObjects[type];
        auto i = typeCategoryObjects.find(pxr::TfToken()); // all uncategorized objects
        if (i != typeCategoryObjects.end()) sets[type] = i->second;
        for (auto& id : categories) {
            i = typeCategoryObjects.find(id);
            if (i != typeCategoryObjects.end()) {
                for (scene_rdl2::rdl2::SceneObject* item : i->second)
                    sets[type].insert(item);
            }
        }
    }

    // the set for shadows is inverted
    {std::set<scene_rdl2::rdl2::SceneObject*> noShadowSet;
    for (auto& i : sets[CategoryType::LightLink]) {
        if (not sets[CategoryType::ShadowLink].count(i))
            noShadowSet.insert(i);
    }
    std::swap(sets[CategoryType::ShadowLink], noShadowSet);}

    // compute a hash for each set
    unsigned hash[CategoryType::COUNT];
    for (size_t i = 0; i < CategoryType::COUNT; ++i) {
        hash[i] = hashObjectSet(sets[i]);
    }

    // Lock is needed so each set is only created once
    std::lock_guard<std::mutex> lock(mCategoriesMutex);

    if (sets[CategoryType::LightLink].empty()) {
        // must be set to a valid LightSet object, even if empty (MOONRAY-4854)
        if (not mEmptyLightSet) {
            scene_rdl2::rdl2::SceneContext& wsc = acquireSceneContext();
            mEmptyLightSet = wsc.createSceneObject("LightSet", "emptyLightSet")->asA<scene_rdl2::rdl2::LightSet>();
        }
        assignment.mLightSet = mEmptyLightSet;
    } else {
        unsigned h = hash[CategoryType::LightLink];
        scene_rdl2::rdl2::LightSet*& set = mLightSets[h];
        if (not set) {
            char name[20]; snprintf(name, 20, "LightSet%06X", h);
            set = createSceneObject("LightSet", name)->asA<scene_rdl2::rdl2::LightSet>();
            UpdateGuard guard(set);
            for (auto& i : sets[CategoryType::LightLink])
                set->add(i->asA<scene_rdl2::rdl2::Light>());
        }
        assignment.mLightSet = set;
    }
    if (sets[CategoryType::ShadowLink].empty()) {
        assignment.mShadowSet = nullptr;
    } else {
        unsigned h = hash[CategoryType::ShadowLink];
        scene_rdl2::rdl2::ShadowSet*& set = mShadowSets[h];
        if (not set) {
            char name[20]; snprintf(name, 20, "ShadowSet%06X", h);
            set = createSceneObject("ShadowSet", name)->asA<scene_rdl2::rdl2::ShadowSet>();
            UpdateGuard guard(set);
            for (auto& i : sets[CategoryType::ShadowLink])
                set->add(i->asA<scene_rdl2::rdl2::Light>());
        }
        assignment.mShadowSet = set;
    }
    // MoonRay applies every filter of a light to geometry whose assignment has no LightFilterSet,
    // so geometry that no filter links to must get an empty set, not none.
    {
        unsigned h = hash[CategoryType::FilterLink];
        scene_rdl2::rdl2::LightFilterSet*& set = mLightFilterSets[h];
        if (not set) {
            char name[20]; snprintf(name, 20, "LightFilterSet%06X", h);
            set = createSceneObject("LightFilterSet", name)->asA<scene_rdl2::rdl2::LightFilterSet>();
            UpdateGuard guard(set);
            for (auto& i : sets[CategoryType::FilterLink])
                set->add(i->asA<scene_rdl2::rdl2::LightFilter>());
        }
        assignment.mLightFilterSet = set;
    }
}

void RenderDelegate::addLight()
{
    std::lock_guard<std::mutex> lock(mCategoriesMutex); // reuse this lock to protect this
    if (++mNumLights == 1) {
        setDefaultLight(false);
    }
}

void RenderDelegate::removeLight()
{
    std::lock_guard<std::mutex> lock(mCategoriesMutex); // reuse this lock to protect this
    if (mNumLights == 0) {
        Logger::error("removeLight() called more often than addLight()");
    } else if (--mNumLights == 0) {
        setDefaultLight(true);
    }
}

void RenderDelegate::setMeshLight(scene_rdl2::rdl2::Light* light,
                                  const std::optional<MeshLightState>& state)
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingMeshLights[light] = state;
}

bool RenderDelegate::applyMeshLights()
{
    std::map<scene_rdl2::rdl2::Light*, std::optional<MeshLightState>> pending;
    {
        std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
        pending.swap(mPendingMeshLights);
    }

    // addLight() and removeLight() may dirty every rprim, so no lock is held here
    bool categoriesChanged = false;
    for (const auto& entry : pending) {
        scene_rdl2::rdl2::Light* light = entry.first;
        const std::optional<MeshLightState>& state = entry.second;
        auto registered = mMeshLights.find(light);

        if (registered != mMeshLights.end()) {
            const MeshLightState& old = registered->second;
            if (state && state->lightLink == old.lightLink && state->shadowLink == old.shadowLink) {
                if (state->on != old.on) {
                    if (state->on) addLight();
                    else removeLight();
                    registered->second.on = state->on;
                }
                continue;
            }
            if (old.on) removeLight();
            releaseCategory(light, CategoryType::LightLink, old.lightLink);
            releaseCategory(light, CategoryType::ShadowLink, old.shadowLink);
            mMeshLights.erase(registered);
            categoriesChanged = true;
        }

        if (state) {
            setCategory(light, CategoryType::LightLink, state->lightLink);
            setCategory(light, CategoryType::ShadowLink, state->shadowLink);
            if (state->on) addLight();
            mMeshLights[light] = *state;
            categoriesChanged = true;
        }
    }

    if (categoriesChanged) {
        // as for a light sprim's categories, DirtyMaterialId is what makes the rprims assign again
        markAllRprimsDirty(
            pxr::HdChangeTracker::DirtyCategories | pxr::HdChangeTracker::DirtyMaterialId);
    }
    return categoriesChanged;
}

void RenderDelegate::setDefaultLight(bool v)
{
    if (mDefaultLight) {
        UpdateGuard guard(*this, mDefaultLight);
        mDefaultLight->set(scene_rdl2::rdl2::Light::sOnKey, v);
    } else if (v) {
        // this will cause updateAssignmentFromCategories to create mDefaultLight:
        markAllRprimsDirty(pxr::HdChangeTracker::DirtyCategories);
    }
}

void RenderDelegate::setDisableLighting(bool v)
{
    if (v != mDisableLighting) {
        mDisableLighting = v;
        // dirty all the lights, which will cause them to call add/removeLight and
        // that will turn the default light on/off
        markLightsDirty();
    }
}

void RenderDelegate::setMatchLightLevels(bool v)
{
    if (v != mMatchLightLevels) {
        mMatchLightLevels = v;
        markLightsDirty();
    }
}

void RenderDelegate::setPruneProcedural(const std::string& name, bool prune)
{
    if (prune != getPruneProcedural(name)) {
        if (prune) mPrunedProcedurals.insert(name);
        else mPrunedProcedurals.erase(name);
        for (auto& p : mProcedurals)
            markRprimVisibilityDirty(p->GetId());
    }
}

void RenderDelegate::setPruneVolume(bool v)
{
    if (v != mPruneVolume) {
        mPruneVolume = v;
        for (auto& p : mVolumes)
            markRprimVisibilityDirty(p->GetId());
    }
}

void RenderDelegate::setDecodeNormals(bool v)
{
    mDecodeNormalsChanged = false;
    if (v != mDecodeNormals) {
        mDecodeNormals = v;
        markAllRprimsDirty(pxr::HdChangeTracker::DirtyMaterialId);
        mDecodeNormalsChanged = true;
    }
}

void RenderDelegate::setCullBackfaces(bool v)
{
    if (v != mCullBackfaces) {
        mCullBackfaces = v;
        markDoubleSidedDirty();
    }
}

void RenderDelegate::setForcePolygon(bool v)
{
    if (v != mForcePolygon) {
        mForcePolygon = v;
        markSubdivisionMeshesDirty();
    }
}

void RenderDelegate::setSubdivisionDicing(float meshResolution, float adaptiveError)
{
    if (meshResolution != mMeshResolution || adaptiveError != mAdaptiveError) {
        mMeshResolution = meshResolution;
        mAdaptiveError = adaptiveError;
        markSubdivisionMeshesDirty();
    }
}

void RenderDelegate::markAllRprimsDirty(pxr::HdDirtyBits bits)
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingAllRprimsDirty |= bits;
}

void RenderDelegate::markRprimVisibilityDirty(const pxr::SdfPath& id)
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingVisibilityDirty.insert(id);
}

void RenderDelegate::markMeshLightsOfMaterialDirty(const pxr::SdfPath& materialId)
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingMeshLightMaterials.insert(materialId);
}

void RenderDelegate::markLightsDirty()
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingLightsDirty = true;
}

void RenderDelegate::markSubdivisionMeshesDirty()
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingSubdivisionDirty = true;
}

void RenderDelegate::markDoubleSidedDirty()
{
    std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
    mPendingDoubleSidedDirty = true;
}

namespace {

pxr::HdDataSourceLocatorSet
rprimLocators(const pxr::TfToken& primType, pxr::HdDirtyBits bits)
{
    pxr::HdDataSourceLocatorSet locators;
    pxr::HdDirtyBitsTranslator::RprimDirtyBitsToLocatorSet(primType, bits, &locators);
    return locators;
}

}

// Hydra inserts and removes prims only outside the render pass's execute, so
// the prim sets are read here unlocked.
bool RenderDelegate::sendPendingDirty(pxr::HdRenderIndex& index)
{
    {
        using namespace pxr;
        if (not TF_VERIFY(not index.IsSyncAllInProgress())) return false;
    }

    applyMeshLights();

    pxr::HdDirtyBits allRprims;
    std::set<pxr::SdfPath> visibility;
    std::set<pxr::SdfPath> meshLightMaterials;
    bool subdivision, doubleSided, lights;
    {
        std::lock_guard<std::mutex> lock(mPendingDirtyMutex);
        allRprims = mPendingAllRprimsDirty;
        visibility.swap(mPendingVisibilityDirty);
        meshLightMaterials.swap(mPendingMeshLightMaterials);
        subdivision = mPendingSubdivisionDirty;
        doubleSided = mPendingDoubleSidedDirty;
        lights = mPendingLightsDirty;
        mPendingAllRprimsDirty = 0;
        mPendingSubdivisionDirty = mPendingDoubleSidedDirty = mPendingLightsDirty = false;
    }

    static const pxr::HdDataSourceLocatorSet wholePrim(pxr::HdDataSourceLocator::EmptyLocator());
    static const pxr::HdDataSourceLocatorSet visibilityLocators =
        rprimLocators(pxr::TfToken(), pxr::HdChangeTracker::DirtyVisibility);
    static const pxr::HdDataSourceLocatorSet subdivisionLocators =
        rprimLocators(pxr::HdPrimTypeTokens->mesh, pxr::HdChangeTracker::DirtySubdivTags);
    static const pxr::HdDataSourceLocatorSet meshDoubleSidedLocators =
        rprimLocators(pxr::HdPrimTypeTokens->mesh, pxr::HdChangeTracker::DirtyDoubleSided);
    static const pxr::HdDataSourceLocatorSet meshPrimvarLocators =
        rprimLocators(pxr::HdPrimTypeTokens->mesh, pxr::HdChangeTracker::DirtyPrimvar);
    static const pxr::HdDataSourceLocatorSet meshMaterialLocators =
        rprimLocators(pxr::HdPrimTypeTokens->mesh, pxr::HdChangeTracker::DirtyMaterialId);

    pxr::HdSceneIndexObserver::DirtiedPrimEntries entries;
    if (allRprims) {
        const pxr::HdDataSourceLocatorSet locators = rprimLocators(pxr::TfToken(), allRprims);
        for (const pxr::SdfPath& id : index.GetRprimIds())
            entries.emplace_back(id, locators);
    }
    for (const pxr::SdfPath& id : visibility) {
        if (index.HasRprim(id)) entries.emplace_back(id, visibilityLocators);
    }
    if (not meshLightMaterials.empty()) {
        for (const Mesh* p : mMeshes) {
            if (p->isMeshLight() && meshLightMaterials.count(p->GetMaterialId()))
                entries.emplace_back(p->GetId(), meshMaterialLocators);
        }
    }
    if (subdivision) {
        for (const Mesh* p : mMeshes) {
            if (p->hasSubdivisionScheme()) entries.emplace_back(p->GetId(), subdivisionLocators);
        }
    }
    // only meshes have a locator for double-sidedness
    if (doubleSided) {
        for (const Mesh* p : mMeshes)
            entries.emplace_back(p->GetId(), meshDoubleSidedLocators);
        for (const pxr::HdRprim* p : mCurvesAndPoints)
            entries.emplace_back(p->GetId(), wholePrim);
        for (const pxr::HdRprim* p : mProcedurals)
            entries.emplace_back(p->GetId(), wholePrim);
    }
    // lights only ever sync again whole
    if (lights) {
        for (const pxr::HdSprim* p : mLights)
            entries.emplace_back(p->GetId(), wholePrim);
        // a mesh reads its light inputs when its primvars are dirty
        for (const Mesh* p : mMeshes) {
            if (p->isMeshLight()) entries.emplace_back(p->GetId(), meshPrimvarLocators);
        }
    }
    if (entries.empty()) return false;
    hdMoonray::dirtyPrims(index, entries);
    return true;
}

std::optional<pxr::GfVec2f>
RenderDelegate::motionSampleWindow() const
{
    if (mUsdImagingDelegate) return std::nullopt;
    return mMotionWindow;
}

pxr::GfVec2f
RenderDelegate::shutterWindow(const pxr::SdfPath& cameraId) const
{
    // The interval does not depend on whether motion blur is on: with it off the
    // renderer reads only the first sample, and toggling it needs no resync.
    if (mRenderIndex && not cameraId.IsEmpty()) {
        const pxr::HdCamera* camera = dynamic_cast<const pxr::HdCamera*>(
            mRenderIndex->GetSprim(pxr::HdPrimTypeTokens->camera, cameraId));
        if (camera && camera->GetShutterOpen() < camera->GetShutterClose()) {
            return pxr::GfVec2f(float(camera->GetShutterOpen()), float(camera->GetShutterClose()));
        }
    }
    return pxr::GfVec2f(0.0f, 0.0f);
}

bool
RenderDelegate::setMotionWindow(const pxr::GfVec2f& window)
{
    if (window == mMotionWindow) return false;
    mMotionWindow = window;
    markAllRprimsDirty(pxr::HdChangeTracker::DirtyTransform |
                       pxr::HdChangeTracker::DirtyPoints |
                       pxr::HdChangeTracker::DirtyNormals |
                       pxr::HdChangeTracker::DirtyWidths |
                       pxr::HdChangeTracker::DirtyPrimvar);
    return true;
}

void
RenderDelegate::syncMotionWindow()
{
    if (mUsdImagingDelegate || not mRenderIndex) return;

    pxr::SdfPath primaryCameraId;
    pxr::HdSceneGlobalsSchema globals =
        pxr::HdSceneGlobalsSchema::GetFromSceneIndex(mRenderIndex->GetTerminalSceneIndex());
    if (pxr::HdPathDataSourceHandle ds = globals.GetPrimaryCameraPrim()) {
        primaryCameraId = ds->GetTypedValue(0.0f);
    }
    // A client that renders through a camera other than the one it publishes
    // would make the two windows alternate and resync every frame, so after a
    // mismatch the camera last rendered through is followed until the published
    // camera changes.
    if (primaryCameraId != mPrimaryCameraId) {
        mPrimaryCameraId = primaryCameraId;
        mFollowPrimaryCamera = true;
    }
    const pxr::SdfPath& cameraId =
        mFollowPrimaryCamera && not primaryCameraId.IsEmpty() ? primaryCameraId : mMotionCameraId;
    setMotionWindow(shutterWindow(cameraId));
}

bool
RenderDelegate::resampleMotionIfWindowChanged(const pxr::SdfPath& cameraId, const pxr::GfVec2f& window)
{
    if (mUsdImagingDelegate) return false;
    mMotionCameraId = cameraId;
    if (cameraId != mPrimaryCameraId) mFollowPrimaryCamera = false;
    return setMotionWindow(window);
}

std::optional<double>
RenderDelegate::sceneTimeCodesPerSecond() const
{
    if (not mRenderIndex) return std::nullopt;
    pxr::HdSceneGlobalsSchema globals =
        pxr::HdSceneGlobalsSchema::GetFromSceneIndex(mRenderIndex->GetTerminalSceneIndex());
    if (pxr::HdDoubleDataSourceHandle ds = globals.GetTimeCodesPerSecond()) {
        const double tcps = ds->GetTypedValue(0.0f);
        if (tcps > 0.0) return tcps;
    }
    return std::nullopt;
}

}
