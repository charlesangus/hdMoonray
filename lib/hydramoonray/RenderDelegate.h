// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "RenderSettings.h"

#include <pxr/base/gf/vec2f.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/usdImaging/usdImaging/delegate.h>

#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace scene_rdl2 {namespace rdl2 {
class Camera;
class Geometry;
class GeometrySet;
class Layer;
class LayerAssignment;
class Light;
class LightSet;
class Material;
class RenderOutput;
class SceneObject;
class LayerAssignment;
class VolumeShader;
} }

namespace hdMoonray {

class Mesh;
class Renderer;

/// This is the object created by RendererPlugin that implements all
/// the actual API. Hydra will create one or more of these as it needs renders.
class RenderDelegate final: public pxr::HdRenderDelegate
{
public:
    /// Render delegate constructor. Creates scene_rdl2::rndr::RenderContext
    /// and links moonray error handling to hydra error handling.
    /// renderer is owned by this class and deleted in destructor.
    RenderDelegate(Renderer* renderer);
    RenderDelegate(Renderer* renderer, pxr::HdRenderSettingsMap const& settings);

    /// Destroys the scene_rdl2::rndr::RenderContext
    ~RenderDelegate();

    /// Return this delegate's render param.
    pxr::HdRenderParam *GetRenderParam() const override { return const_cast<RenderParam*>(&renderParam); }
    /// Turn RenderParam back into RenderDelegate
    static RenderDelegate& get(pxr::HdRenderParam* p) { return *(((RenderParam*)p)->This); }

    const pxr::TfTokenVector &GetSupportedRprimTypes() const override;
    const pxr::TfTokenVector &GetSupportedSprimTypes() const override;
    const pxr::TfTokenVector &GetSupportedBprimTypes() const override;

    /// Returns the HdResourceRegistry instance used by this render delegate.
    pxr::HdResourceRegistrySharedPtr GetResourceRegistry() const override;

    /// Returns a list of user-configurable render settings.
    /// This is a reflection API for the render settings dictionary; it need
    /// not be exhaustive, but can be used for populating application settings
    /// UI.
    pxr::HdRenderSettingDescriptorList GetRenderSettingDescriptors() const override
    { return mRenderSettingDescriptors; }

#if PXR_VERSION >= 2108
    /// Commands supported by this render delegate.
    pxr::HdCommandDescriptors GetCommandDescriptors() const override;

    /// Invoke a command
    bool InvokeCommand(const pxr::TfToken& command, const pxr::HdCommandArgs& args = pxr::HdCommandArgs()) override;
#endif

    /// Return true to indicate that pausing and resuming are supported.
    bool IsPauseSupported() const override;

    /// Pause background rendering threads.
    bool Pause() override;

    /// Resume background rendering threads.
    bool Resume() override;

    /// Create a renderpass. Hydra renderpasses are responsible for drawing
    /// a subset of the scene (specified by the "collection" parameter) to the
    /// current framebuffer. This class creates objects of type
    /// RenderPass, which draw using moonray's raycasting API.
    ///   \param index The render index this renderpass will be bound to.
    ///   \param collection A specifier for which parts of the scene should
    ///                     be drawn.
    ///   \return An moonray renderpass object.
    pxr::HdRenderPassSharedPtr CreateRenderPass(
        pxr::HdRenderIndex *index,
        pxr::HdRprimCollection const& collection) override;

    /// Create an instancer. Hydra instancers store data needed for an
    /// instanced object to draw itself multiple times.
    /// \param id The unique identifier of this instancer.
    /// \return A pointer to the new instancer or nullptr on error.
    pxr::HdInstancer *CreateInstancer(pxr::HdSceneDelegate *delegate,
                                      pxr::SdfPath const& id
#if PXR_VERSION < 2102
                                      , pxr::SdfPath const& instancerId
#endif
    ) override;

    /// Destroy an instancer created with CreateInstancer.
    ///   \param instancer The instancer to be destroyed.
    void DestroyInstancer(pxr::HdInstancer *instancer) override;

    /// Create a hydra Rprim, representing scene geometry. This class creates
    /// moonray-specialized geometry containers like Mesh which map
    /// scene data to moonray scene graph objects.
    /// \param typeId the type identifier of the prim to allocate
    /// \param rprimId a unique identifier for the prim
    /// \return A pointer to the new prim or nullptr on error.
    pxr::HdRprim *CreateRprim(pxr::TfToken const& typeId,
                              pxr::SdfPath const& rprimId
#if PXR_VERSION < 2102
                              , pxr::SdfPath const& instancerId
#endif
    ) override;

    /// Destroy an Rprim created with CreateRprim.
    ///   \param rPrim The rprim to be destroyed.
    void DestroyRprim(pxr::HdRprim *rPrim) override;

    /// Create a hydra Sprim, representing scene or viewport state like cameras
    /// or lights.
    ///   \param typeId The sprim type to create. This must be one of the types
    ///                 from GetSupportedSprimTypes().
    ///   \param sprimId The scene graph ID of this sprim, used when pulling
    ///                  data from a scene delegate.
    ///   \return An moonray sprim object.
    pxr::HdSprim *CreateSprim(pxr::TfToken const& typeId,
                              pxr::SdfPath const& sprimId) override;

    /// Create a hydra Sprim using default values, and with no scene graph
    /// binding.
    ///   \param typeId The sprim type to create. This must be one of the types
    ///                 from GetSupportedSprimTypes().
    ///   \return An moonray fallback sprim object.
    pxr::HdSprim *CreateFallbackSprim(pxr::TfToken const& typeId) override;

    /// Destroy an Sprim created with CreateSprim or CreateFallbackSprim.
    ///   \param sPrim The sprim to be destroyed.
    void DestroySprim(pxr::HdSprim *sPrim) override;

    /// Create a hydra Bprim, representing data buffers such as textures.
    ///   \param typeId The bprim type to create. This must be one of the types
    ///                 from GetSupportedBprimTypes().
    ///   \param bprimId The scene graph ID of this bprim, used when pulling
    ///                  data from a scene delegate.
    ///   \return An moonray bprim object.
    pxr::HdBprim *CreateBprim(pxr::TfToken const& typeId,
                              pxr::SdfPath const& bprimId) override;

    /// Create a hydra Bprim using default values, and with no scene graph
    /// binding.
    ///   \param typeId The bprim type to create. This must be one of the types
    ///                 from GetSupportedBprimTypes().
    ///   \return An moonray fallback bprim object.
    pxr::HdBprim *CreateFallbackBprim(pxr::TfToken const& typeId) override;

    /// Destroy a Bprim created with CreateBprim or CreateFallbackBprim.
    ///   \param bPrim The bprim to be destroyed.
    void DestroyBprim(pxr::HdBprim *bPrim) override;

    /// This function is called after new scene data is pulled during prim
    /// Sync(), but before any tasks (such as draw tasks) are run, and gives the
    /// render delegate a chance to transfer any invalidated resources to the
    /// rendering kernel.
    ///   \param tracker The change tracker passed to prim Sync().
    void CommitResources(pxr::HdChangeTracker *tracker) override;

    /// This function tells the scene which material variant to reference.
    /// Moonray doesn't currently use materials but raytraced backends generally
    /// specify "full".
    pxr::TfToken GetMaterialBindingPurpose() const override { return pxr::HdTokens->full; }

    /// This functions tell the scene delegate the namespace selector we want to use to
    /// define our material networks.
    /// For example, this function returns "moonray", so the material surface output attribute we see
    /// will be the one called "outputs:moonray:surface.connect"
    pxr::TfToken GetMaterialNetworkSelector() const override
        { static pxr::TfToken tt("moonray"); return tt; }

    /// Scene indices pick a material's terminals by render context rather than by the network
    /// selector, so "moonray" is named here too; UsdImaging falls back to the universal outputs
    /// when a material has no outputs:moonray:* terminal.
    pxr::TfTokenVector GetMaterialRenderContexts() const override;

    /// This function returns the default AOV descriptor for a given named AOV.
    /// This mechanism lets the renderer decide things like what format
    /// a given AOV will be written as.
    ///   \param name The name of the AOV whose descriptor we want.
    ///   \return A descriptor specifying things like what format the AOV
    ///           output buffer should be.
    pxr::HdAovDescriptor
        GetDefaultAovDescriptor(pxr::TfToken const& name) const override;

    /// This function allows the renderer to report back some useful statistics
    /// that the application can display to the user.
    pxr::VtDictionary GetRenderStats() const override;

/// Moonray-specific api /////////////////////////////////////////////////

    /// The Renderer hides the different backends, such as renderfarm vs local
    Renderer& renderer() const { return *mRenderer; }

    /// Create or update the renderer to match current settings. This is fast
    /// if no settings have changed. You must call this before renderer().
    Renderer& getRendererApplySettings();

    /// Match the hidden denoiser guide outputs to the denoise settings. Call after the AOVs are
    /// bound, so a bound output already flagged as a guide replaces the hidden one.
    void syncDenoiseGuides();

    // Fix for Pixar bug https://github.com/PixarAnimationStudios/USD/issues/801
    bool setRenderTags(pxr::HdRenderIndex* index, const pxr::TfTokenVector&);

    const scene_rdl2::rdl2::SceneContext& sceneContext() { return mRenderer->getSceneContext(); }

    void beginUpdate() { if (mRenderer) mRenderer->beginUpdate(); }

    /// Stop the render (if running) and return reference to writable scene context
    scene_rdl2::rdl2::SceneContext& acquireSceneContext() { beginUpdate(); return mRenderer->getSceneContext(); }

    scene_rdl2::rdl2::SceneObject* createSceneObject(const std::string& className, const pxr::SdfPath& id);
    // With failure, why the object could not be made goes there instead of to the log.
    scene_rdl2::rdl2::SceneObject* createSceneObject(const std::string& className, const std::string& id,
                                                     std::string* failure = nullptr);

    scene_rdl2::rdl2::SceneObject* getSceneObject(const pxr::SdfPath& id);
    scene_rdl2::rdl2::SceneObject* getSceneObject(const std::string& id);

    // Default material showing displayColor + displayOpacity
    scene_rdl2::rdl2::Material* defaultMaterial();
    // Bright magenta for showing materials with errors
    scene_rdl2::rdl2::Material* errorMaterial();
    // Default volume shader
    scene_rdl2::rdl2::VolumeShader* defaultVolumeShader();

    // What the material's network asked for that could not be made: a shader class, a parameter, a
    // value, a connection or a coordinate system, each with the reason. GetRenderStats() publishes
    // them as natron:materialRejections, a dictionary from each material's path to its list. An
    // empty list forgets the material.
    void setMaterialRejections(const pxr::SdfPath& material, const std::vector<std::string>& rejections);

    // Add geometry to layer, assigns material/lights.
    int assign(scene_rdl2::rdl2::Geometry* geometry,
               const scene_rdl2::rdl2::LayerAssignment& assignment);
    int assign(scene_rdl2::rdl2::Geometry* geometry,
               const std::string& partName,
               const scene_rdl2::rdl2::LayerAssignment& assignment);

    // Adds geometry with no assignment (used for mesh lights)
    void addUnassigned(scene_rdl2::rdl2::Geometry* geometry);
    void removeUnassigned(scene_rdl2::rdl2::Geometry* geometry);

    // a "category" is a USD collection used to assign geometry to
    // lights, light shadows or light filters. A light may have two
    // category collections (LightLink and ShadowLink); a LightFilter
    // has one.
    enum CategoryType { LightLink, ShadowLink, FilterLink, COUNT };

    // associate the given category id with the given object (which
    // must be a light or light filter). If a light(filter) has no
    // collection for a CategoryType, an empty id is passed.
    void setCategory(scene_rdl2::rdl2::SceneObject* obj,
                     CategoryType type,
                     const pxr::TfToken& id);

    // categories should be released before the object that they
    // are associated with it destroyed
    void releaseCategory(scene_rdl2::rdl2::SceneObject* obj,
                         CategoryType type,
                         const pxr::TfToken& id);

    // Update the layer assignment to contain the correct
    // light set, shadow set and light filter set for the categories object is in.
    // scene_rdl2::rdl2::Set objects are created as necessary.
    void updateAssignmentFromCategories(scene_rdl2::rdl2::LayerAssignment&,
                                        const pxr::VtArray<pxr::TfToken>& categories);

    // Reusable camera
    scene_rdl2::rdl2::Camera* primaryCamera() const { return mPrimaryCamera; }

    const std::string& rdlOutput() const { return mRdlOutput; }
    void setRdlOutput(const std::string& v) { mRdlOutput = v; }

    // keep track of how many lights there are and turn on default light if zero
    void addLight();
    void removeLight();

    // The registration of a MeshLight made for a mesh with LightAPI applied
    struct MeshLightState {
        bool on = false;
        pxr::TfToken lightLink;
        pxr::TfToken shadowLink;
    };

    // Registers light with the light count and categories, or removes it when state is empty.
    // Rprims sync in parallel and read the categories unlocked, so this only queues it, and
    // sendPendingDirty() applies it.
    void setMeshLight(scene_rdl2::rdl2::Light* light, const std::optional<MeshLightState>& state);

    bool isHoudini() const { return mIsHoudini; }
    bool getDisableLighting() const { return mDisableLighting; }
    void setDisableLighting(bool v);

    // While on, normalized lights are as bright as UsdLux says, rather than MoonRay's own levels.
    bool getMatchLightLevels() const { return mMatchLightLevels; }
    void setMatchLightLevels(bool v);

    // While on, only camera rays are traced, with presence continuation and volume transmittance:
    // no light, BSDF, indirect, volume scattering or subsurface samples. That gives the alpha and
    // depths of every render output but no light. Turning it off puts back the scene variables it
    // changed, as they were when it was turned on.
    void setCameraRaysOnly(bool on);
    bool getCameraRaysOnly() const { return mCameraRaysOnlySaved.has_value(); }
    bool getCullBackfaces() const { return mCullBackfaces; }
    void setCullBackfaces(bool v);
    bool getDecodeNormals() const { return mDecodeNormals; }
    bool getDecodeNormalsChanged() const { return mDecodeNormalsChanged; }
    void setDecodeNormals(bool v);
    bool getEnableMotionBlur() const { return mEnableMotionBlur; }
    void setEnableMotionBlur(bool v) { mEnableMotionBlur = v; }
    bool getForcePolygon() const {return mForcePolygon;}
    float getMeshResolution() const { return mMeshResolution; }
    float getAdaptiveError() const { return mAdaptiveError; }
    void setSubdivisionDicing(float meshResolution, float adaptiveError);
    // Empty for the render camera.
    const pxr::SdfPath& getDicingCamera() const { return mDicingCamera; }
    void setDicingCamera(const pxr::SdfPath& path) { mDicingCamera = path; }

    bool getPruneProcedural(const std::string& rdlName) const
        { return mPrunedProcedurals.count(rdlName) > 0; }
    void setPruneProcedural(const std::string& rdlName, bool prune);
    bool getPruneVolume() const {return mPruneVolume;}
    void setPruneVolume(bool v);
    void setForcePolygon(bool v);
    void setIsHoudini(bool v) { mIsHoudini = v; }
    void setDisableRender(bool v) {mDisableRender = v;}
    bool getDisableRender() {return mDisableRender;}
    void setDeepIdAttrName(std::string attrName) {mDeepIdAttrName = attrName;}
    std::string  getDeepIdAttrName() {return mDeepIdAttrName;}

    const RenderSettings& renderSettings() const { return mRenderSettings; }

    // Under a scene index the change tracker does not let a render delegate
    // dirty prims, and a scene index may not send notices during SyncAll, when
    // most of these changes are found. So these only queue the prims, and
    // sendPendingDirty() dirties them from the render pass's execute.
    // markAllRprimsDirty() takes only bits whose locators are the same for
    // every prim type.
    void markAllRprimsDirty(pxr::HdDirtyBits bits);
    void markRprimVisibilityDirty(const pxr::SdfPath& id);
    void markLightsDirty();
    // A mesh light reads its tint and map from its mesh's material, whose edits dirty only the
    // material sprim.
    void markMeshLightsOfMaterialDirty(const pxr::SdfPath& materialId);

    // Sends the queued prims' dirtying to the render index, outside SyncAll, and
    // returns true when there was some, so that they sync on the next execute.
    bool sendPendingDirty(pxr::HdRenderIndex& index);

    void setSceneDelegate(pxr::HdSceneDelegate*);
    pxr::UsdImagingDelegate* usdImagingDelegate() const { return mUsdImagingDelegate; }

    // Frame-relative [open, close] interval that rprims sample transforms and
    // primvars over; [0, 0] for a closed shutter. Empty with a
    // UsdImagingDelegate, whose own sampling interval applies. Only the render
    // pass changes it, never while rprims sync, so rprims read it unlocked.
    std::optional<pxr::GfVec2f> motionSampleWindow() const;

    // Called by the render pass's sync, after sprims and before rprims: takes
    // the window from the scene's primary camera, or from the camera last
    // rendered through when there is none, and marks the sampled rprim data
    // dirty when it changed, so rprims resync over the new window on the next
    // execute.
    void syncMotionWindow();

    // Called by the render pass with the interval its camera renders over. Returns
    // true, after marking the sampled rprim data dirty, when rprims were sampled
    // over a different interval and must resync on the next execute.
    bool resampleMotionIfWindowChanged(const pxr::SdfPath& cameraId, const pxr::GfVec2f& window);

    // Frames per second from the stage's time codes per second, used to scale
    // per-second velocities; empty when the scene does not publish it.
    std::optional<double> sceneTimeCodesPerSecond() const;

private:
    RenderDelegate(const RenderDelegate &)             = delete;
    RenderDelegate &operator =(const RenderDelegate &) = delete;

    class RenderParam final: public pxr::HdRenderParam {
    public:
        RenderDelegate* This; // possibly this should be const
    } renderParam;

    void _constructor();

    Renderer* mRenderer = nullptr;
    RenderSettings mRenderSettings;
    unsigned mPreviousRenderSettings = 0;
    pxr::HdRenderSettingDescriptorList mRenderSettingDescriptors;

    bool mDisableLighting = false;
    bool mMatchLightLevels = true;
    // The scene variables setCameraRaysOnly() changed, as they were before; empty while it is off.
    struct CameraRaysOnlySaved {
        int lightSamples = 0;
        int bsdfSamples = 0;
        int maxDepth = 0;
        int maxVolumeDepth = 0;
        bool enableSubsurface = false;
    };
    std::optional<CameraRaysOnlySaved> mCameraRaysOnlySaved;
    scene_rdl2::rdl2::RenderOutput* mDenoiseAlbedoGuide = nullptr;
    scene_rdl2::rdl2::RenderOutput* mDenoiseNormalGuide = nullptr;
    bool mCullBackfaces = false;
    bool mDecodeNormals = false;
    bool mDecodeNormalsChanged = false;
    bool mEnableMotionBlur = false;
    bool mForcePolygon = false;
    float mMeshResolution = 2.0f;
    float mAdaptiveError = 0.0f;
    pxr::SdfPath mDicingCamera;
    std::set<std::string> mPrunedProcedurals; // stores RDL2 name
    bool mPruneVolume = false;
    bool mDisableRender = false;
    std::string mDeepIdAttrName;
    // true when settings contains "houdini:interactive"
    bool mIsHoudini = false;

    void initializeSceneContext(); // part of constructor
    scene_rdl2::rdl2::Camera* mPrimaryCamera = nullptr;
    scene_rdl2::rdl2::GeometrySet* mAllGeometry = nullptr;
    scene_rdl2::rdl2::Layer* mDefaultLayer = nullptr;
    scene_rdl2::rdl2::Material* mDefaultMaterial = nullptr;
    scene_rdl2::rdl2::Material* mErrorMaterial = nullptr;
    scene_rdl2::rdl2::VolumeShader* mDefaultVolumeShader = nullptr;
    scene_rdl2::rdl2::Light* mDefaultLight = nullptr;
    scene_rdl2::rdl2::LightSet* mEmptyLightSet = nullptr;

    unsigned mNumLights = 0;
    std::mutex layerMutex; // protects defaultLayer

    // stores the mapping from category type+ids to the associated set of lights
    std::map<pxr::TfToken, std::set<scene_rdl2::rdl2::SceneObject*>> mCategoryObjects[CategoryType::COUNT];

    // Keep track of all the category assignments made
    std::map<size_t, scene_rdl2::rdl2::LightSet*> mLightSets;
    std::map<size_t, scene_rdl2::rdl2::ShadowSet*> mShadowSets;
    std::map<size_t, scene_rdl2::rdl2::LightFilterSet*> mLightFilterSets;

    std::mutex mCategoriesMutex;
    std::mutex mCreateMutex;

    std::string mRdlOutput;
    pxr::TfTokenVector mRenderTags;
    pxr::HdRenderIndex *mRenderIndex = nullptr; // stored by CreateRenderPass

    std::set<pxr::HdSprim*> mLights;
    std::set<pxr::HdRprim*> mProcedurals;
    std::set<pxr::HdRprim*> mVolumes;
    std::set<Mesh*> mMeshes;
    std::set<pxr::HdRprim*> mCurvesAndPoints;
    void setDefaultLight(bool);

    // Subdivision settings resync only meshes with a subdivision scheme, and
    // double-sidedness every prim but volumes, which have no surface.
    void markSubdivisionMeshesDirty();
    void markDoubleSidedDirty();

    std::mutex mPendingDirtyMutex;
    pxr::HdDirtyBits mPendingAllRprimsDirty = 0;
    std::set<pxr::SdfPath> mPendingVisibilityDirty;
    std::set<pxr::SdfPath> mPendingMeshLightMaterials;
    bool mPendingSubdivisionDirty = false;
    bool mPendingDoubleSidedDirty = false;
    bool mPendingLightsDirty = false;
    std::map<scene_rdl2::rdl2::Light*, std::optional<MeshLightState>> mPendingMeshLights;
    // registered mesh lights, used only by sendPendingDirty()
    std::map<scene_rdl2::rdl2::Light*, MeshLightState> mMeshLights;
    // Applies the queued mesh light registrations; returns true when any changed
    bool applyMeshLights();
    bool mCommittedResources = false;

    pxr::UsdImagingDelegate* mUsdImagingDelegate = nullptr;

    pxr::GfVec2f shutterWindow(const pxr::SdfPath& cameraId) const;
    bool setMotionWindow(const pxr::GfVec2f& window);

    pxr::SdfPath mMotionCameraId;
    pxr::SdfPath mPrimaryCameraId;
    bool mFollowPrimaryCamera = true;
    pxr::GfVec2f mMotionWindow{0.0f, 0.0f};
    mutable std::mutex mRejectionsMutex;
    std::map<pxr::SdfPath, std::vector<std::string>> mMaterialRejections;
};

// Same as scene_rdl2::rdl2:::SceneObject::UpdateGuard but also stops the renderer
class UpdateGuard {
public:
    // this constructor stops the renderer
    UpdateGuard(RenderDelegate& r, scene_rdl2::rdl2::SceneObject* obj):
        mSceneObject(obj) { r.beginUpdate(); obj->beginUpdate(); }
    // only use this constructor if you know rendering is stopped already
    UpdateGuard(scene_rdl2::rdl2::SceneObject* obj):
        mSceneObject(obj) { obj->beginUpdate(); }
    UpdateGuard(scene_rdl2::rdl2::SceneObject& obj):
        mSceneObject(&obj) { obj.beginUpdate(); }
    ~UpdateGuard() { mSceneObject->endUpdate(); }
    UpdateGuard(const UpdateGuard&) = delete;
    UpdateGuard& operator=(const UpdateGuard&) = delete;
private:
    scene_rdl2::rdl2::SceneObject* mSceneObject;
};

}
