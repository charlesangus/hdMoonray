// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#include "Volume.h"
#include "Light.h"
#include "RenderDelegate.h"
#include "HdmLog.h"
#include "pxr/usd/sdf/types.h" // for SdfAssetPath
#include <pxr/imaging/hd/tokens.h>
#include <scene_rdl2/scene/rdl2/Geometry.h>
#include <scene_rdl2/scene/rdl2/Layer.h>
#include <scene_rdl2/scene/rdl2/VolumeShader.h>
#include <cmath>
#include <algorithm>
#include <iostream>

using namespace pxr;

namespace {
    
const std::string rdlClassVdb("VdbGeometry");
const std::string rdlAttrModel("model");
const std::string rdlAttrEmissionIntensity("emission_intensity");
const std::string rdlAttrEmissionColor("emission_color");
const TfToken materialGlowTintsLightToken("materialGlowTintsLight");
const TfToken noMaterialResponseToken("noMaterialResponse");

}

namespace hdMoonray {

using scene_rdl2::logging::Logger;

Volume::Volume(SdfPath const& id) :
    HdVolume(id), 
    GeometryMixin(this) 
{}

void
Volume::Finalize(HdRenderParam* renderParam)
{
    // causes geometry to be hidden
    resetGeometryObject(RenderDelegate::get(renderParam));
}

HdDirtyBits
Volume::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::AllDirty;
}

void 
Volume::syncAttributes(HdSceneDelegate* sceneDelegate, 
                            RenderDelegate& renderDelegate,
                            HdDirtyBits* dirtyBits,
                            const TfToken& reprToken)
{
    static const TfToken densityToken("density");
    static const TfToken emissionToken("emission");
    static const TfToken velocityToken("velocity");
    
    auto fields(sceneDelegate->GetVolumeFieldDescriptors(GetId()));
    const std::string* filePath = nullptr;
    for (auto& desc: fields) {
        const OpenVdbAsset* const field =
            dynamic_cast<OpenVdbAsset*>(sceneDelegate->GetRenderIndex().GetBprim(
                                            desc.fieldPrimType, desc.fieldId));
        if (!field) continue;
           
        if (desc.fieldName == densityToken ||
            desc.fieldName == emissionToken ||
            desc.fieldName == velocityToken) {
                
            const std::string attributeName = desc.fieldName.GetString() + "_grid";
            std::string grid(field->name().GetString());
            if (field->index() > 0) {
                grid += "[" + std::to_string(field->index()) + "]";
            }
            geometry()->set(attributeName, grid);
                    
            const std::string& fp = field->filePath();
            if (not fp.empty()) {
                if (filePath && *filePath != fp) {
                    Logger::error(GetId(), " all fields must use same vdb file");
                    break;
                }
                filePath = &fp;
            }
            if (filePath) {
                geometry()->set(rdlAttrModel, *filePath);
            }
        }
    }

    // base class handles transform and double-sided
    GeometryMixin::syncAttributes(sceneDelegate, renderDelegate, dirtyBits, reprToken);
   
}

void
Volume::adjustAssignment(HdSceneDelegate* sceneDelegate,
                         RenderDelegate& renderDelegate,
                         scene_rdl2::rdl2::LayerAssignment& assignment)
{
    using scene_rdl2::rdl2::AttributeKey;
    using scene_rdl2::rdl2::Float;
    using scene_rdl2::rdl2::Rgb;

    if (!mIsLight || !assignment.mVolumeShader) return;
    const SdfPath& id = GetId();
    const TfToken syncMode = sceneDelegate->GetLightParamValue(id, HdTokens->materialSyncMode)
        .GetWithDefault<TfToken>(materialGlowTintsLightToken);
    const bool lightOnly = syncMode == noMaterialResponseToken;
    if (!lightOnly && syncMode != materialGlowTintsLightToken) return;
    if (!lightOnly && renderDelegate.getDisableLighting()) return;

    const scene_rdl2::rdl2::VolumeShader& shader = *assignment.mVolumeShader;
    const scene_rdl2::rdl2::SceneClass& sceneClass = shader.getSceneClass();
    const scene_rdl2::rdl2::Attribute* intensityAttr = nullptr;
    const scene_rdl2::rdl2::Attribute* colorAttr = nullptr;
    for (auto it = sceneClass.beginAttributes(); it != sceneClass.endAttributes(); ++it) {
        if ((*it)->getName() == rdlAttrEmissionIntensity) intensityAttr = *it;
        if ((*it)->getName() == rdlAttrEmissionColor) colorAttr = *it;
    }
    if (!intensityAttr || !colorAttr ||
        intensityAttr->getType() != scene_rdl2::rdl2::TYPE_FLOAT ||
        colorAttr->getType() != scene_rdl2::rdl2::TYPE_RGB) {
        if (!mWarnedLightShader) {
            Logger::warn(id, ": volume shader ", shader.getName(),
                         " has no emission_intensity and emission_color; its light inputs are ignored");
            mWarnedLightShader = true;
        }
        return;
    }

    scene_rdl2::rdl2::SceneObject* object =
        renderDelegate.createSceneObject(sceneClass.getName(), id.GetString() + "_lightEmission");
    scene_rdl2::rdl2::VolumeShader* lightShader =
        object ? object->asA<scene_rdl2::rdl2::VolumeShader>() : nullptr;
    if (!lightShader) return;

    float intensity = 0.0f;
    if (!renderDelegate.getDisableLighting()) {
        VtValue val = sceneDelegate->GetLightParamValue(id, HdLightTokens->intensity);
        intensity = val.IsHolding<float>() ? val.UncheckedGet<float>() : 1.0f;
        val = sceneDelegate->GetLightParamValue(id, HdLightTokens->exposure);
        if (val.IsHolding<float>()) intensity *= std::exp2(val.UncheckedGet<float>());
    }
    const GfVec3f color = luxLightColor(id, sceneDelegate, renderDelegate);

    UpdateGuard guard(renderDelegate, lightShader);
    if (&lightShader->getSceneClass() == &sceneClass) {
        lightShader->copyAll(shader);
    }
    const AttributeKey<Float> intensityKey(*intensityAttr);
    const AttributeKey<Rgb> colorKey(*colorAttr);
    if (lightOnly) {
        lightShader->setBinding(*intensityAttr, nullptr);
        lightShader->setBinding(*colorAttr, nullptr);
        lightShader->set(intensityKey, intensity);
        lightShader->set(colorKey, Rgb(color[0], color[1], color[2]));
    } else {
        // a bound emission map scales the constant value, so it keeps its texture
        const Rgb glow = shader.get(colorKey);
        lightShader->set(intensityKey, shader.get(intensityKey) * intensity);
        lightShader->set(colorKey, Rgb(glow.r * color[0], glow.g * color[1], glow.b * color[2]));
    }
    assignment.mVolumeShader = lightShader;
}

void
Volume::Sync(HdSceneDelegate* sceneDelegate,
             HdRenderParam*   renderParam,
             HdDirtyBits*     dirtyBits,
             const TfToken&   reprToken)
{
    hdmLogSyncStart("Volume", GetId(), dirtyBits);   
    RenderDelegate& renderDelegate(RenderDelegate::get(renderParam));
    
    _UpdateVisibility(sceneDelegate, dirtyBits);
    _UpdateInstancer(sceneDelegate, dirtyBits);

    if (*dirtyBits & HdChangeTracker::DirtyPrimvar) {
        const bool isLight =
            sceneDelegate->GetLightParamValue(GetId(), HdTokens->isLight).GetWithDefault<bool>(false);
        // light inputs are applied with the material assignment
        if (isLight || mIsLight) *dirtyBits |= HdChangeTracker::DirtyMaterialId;
        mIsLight = isLight;
    }

    syncAll(rdlClassVdb, sceneDelegate, renderDelegate, dirtyBits, reprToken);
    
    hdmLogSyncEnd(GetId());
}

void
OpenVdbAsset::Sync(HdSceneDelegate *sceneDelegate,
                   HdRenderParam   *renderParam,
                   HdDirtyBits     *dirtyBits)
{
    const TfToken fieldNameToken("fieldName");
    const TfToken fieldIndexToken("fieldIndex");

    const SdfPath& id = GetId();
    hdmLogSyncStart("OpenVdbAsset", id, dirtyBits);

    if (*dirtyBits & DirtyParams) {
        // An unauthored attribute still yields a typed (default) value, so an empty or
        // mistyped VtValue means the delegate has no data for the key; checked Gets on
        // it raise coding errors, so the previous value is kept instead. fieldIndex is
        // an attribute of the field like the others, not a light parameter.
        VtValue v;
        v = sceneDelegate->Get(id, HdFieldTokens->filePath);
        if (v.IsHolding<SdfAssetPath>()) {
            mFilePath = v.UncheckedGet<SdfAssetPath>().GetResolvedPath();
        }
        v = sceneDelegate->Get(id, fieldNameToken);
        if (v.IsHolding<TfToken>()) {
            mName = v.UncheckedGet<TfToken>();
        } else if (v.IsHolding<std::string>()) {
            mName = TfToken(v.UncheckedGet<std::string>());
        }
        v = sceneDelegate->Get(id, fieldIndexToken);
        mIndex = v.IsHolding<int>() ? v.UncheckedGet<int>() : -1;
    }
    *dirtyBits = Clean;
    hdmLogSyncEnd(id);
}

}
