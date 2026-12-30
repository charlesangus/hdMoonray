// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#include "Material.h"
#include "RenderDelegate.h"
#include "ValueConverter.h"
#include "CoordSys.h"
#include "GeometryMixin.h"
#include "HdmLog.h"

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/imaging/hd/rprim.h>

// nb, must use full name scene_rdl2::rdl2::Material...
#include <scene_rdl2/scene/rdl2/Layer.h>
#include <scene_rdl2/scene/rdl2/Map.h>
#include <scene_rdl2/scene/rdl2/Material.h>
#include <scene_rdl2/scene/rdl2/Displacement.h>
#include <scene_rdl2/scene/rdl2/Geometry.h>
#include <scene_rdl2/scene/rdl2/VolumeShader.h>

#include <scene_rdl2/render/logging/logging.h>
#include <scene_rdl2/common/except/exceptions.h>

#include <algorithm>
#include <iostream>

using namespace scene_rdl2::rdl2;
using namespace scene_rdl2::math;

#ifdef __GNUC__
#define UNUSED __attribute__ ((unused))
#else
#define UNUSED
#endif


using scene_rdl2::logging::Logger;

const pxr::TfToken projectorToken("projector");
const pxr::TfToken proj_camToken("proj_cam");

UNUSED
void
dumpMaterialNetworkMap(const pxr::HdMaterialNetworkMap& networkmap)
{
    // struct HdMaterialNetworkMap {
    //    std::map<TfToken, HdMaterialNetwork> map;
    //    std::vector<SdfPath> terminals;
    std::cout << "=== Material Networks ===" << std::endl;
    for (auto const& iter : networkmap.map) {
        const pxr::TfToken & terminalName = iter.first;
        const pxr::HdMaterialNetwork & network = iter.second;

        std::cout << "Terminal '" << terminalName << "':" << std::endl;

        // struct HdMaterialNetwork {
        //    std::vector<HdMaterialRelationship> relationships;
        //    std::vector<HdMaterialNode> nodes;
        //    TfTokenVector primvars;

        std::cout << "  primvars:";
        for (const pxr::TfToken& primvarName : network.primvars) {
            std::cout << " " << primvarName;
        }
        std::cout << std::endl;

        unsigned i = 0;
        for (const pxr::HdMaterialNode & node : network.nodes) {
            // struct HdMaterialNode {
            //    SdfPath path;
            //    TfToken identifier;
            //    std::map<TfToken, VtValue> parameters;
            std::cout << "  node " << i++ << ": " << node.identifier << " " << node.path << std::endl;
            for (auto const& jter : node.parameters) {
                std::cout << "    " << jter.first << " = " << jter.second
                          << " [" << jter.second.GetTypeName() << "] " << std::endl;
            }
        }

        for (const pxr::HdMaterialRelationship& rel : network.relationships) {
            // struct HdMaterialRelationship {
            //    SdfPath inputId;
            //    TfToken inputName;
            //    SdfPath outputId;
            //    TfToken outputName;
            std::cout << "  " << rel.outputId << "." << rel.outputName
                      << " bound to "<< rel.inputId << "." << rel.inputName
                      <<  std::endl;
        }
        std::cout << "---" << std::endl;
    }
    // This is redundant, it is always the last node in each network. I have no idea why they
    // store this redundant information
    // std::cout << "terminals: " << std::endl;
    // for (const pxr::SdfPath& terminal : networkmap.terminals) {
    //     std::cout << "    " << terminal << std::endl;
    // }

    std::cout << "=========================" << std::endl;
}

namespace {

// Records what a material could not take, or logs it as an error when nothing records it.
void
reject(std::vector<std::string>* rejections, const std::string& what)
{
    if (not rejections) {
        Logger::error(what);
        return;
    }
    // Reported to the application with the material instead.
    Logger::info(what);
    if (std::find(rejections->begin(), rejections->end(), what) == rejections->end()) {
        rejections->push_back(what);
    }
}

// A coordinate-system binding name is never an absolute path, so a parameter holding one names
// an rprim instead. Returns the empty path when the parameter is not such a path.
pxr::SdfPath
getRprimPathParameter(const pxr::HdMaterialNode& node, const pxr::TfToken& key)
{
    auto valIt = node.parameters.find(key);
    if (valIt == node.parameters.end()) {
        return pxr::SdfPath();
    }
    const pxr::VtValue& val = valIt->second;
    pxr::SdfPath path;
    if (val.IsHolding<pxr::SdfPath>()) {
        path = val.UncheckedGet<pxr::SdfPath>();
    } else if (val.IsHolding<pxr::TfToken>() || val.IsHolding<std::string>()) {
        const std::string text = val.IsHolding<pxr::TfToken>() ?
            val.UncheckedGet<pxr::TfToken>().GetString() : val.UncheckedGet<std::string>();
        if (text.empty() || text[0] != '/' || not pxr::SdfPath::IsValidPathString(text)) {
            return pxr::SdfPath();
        }
        path = pxr::SdfPath(text);
    }
    if (not path.IsAbsolutePath() || not path.IsPrimPath()) {
        return pxr::SdfPath();
    }
    return path;
}

// Looked up through the render index rather than by scene object name, because the RenderDelegate
// renames an rdl object whose name is already taken by another class.
SceneObject*
getRprimGeometry(
    pxr::HdSceneDelegate *sceneDelegate,
    const pxr::HdMaterialNode& node, const pxr::TfToken& key,
    const pxr::SdfPath& path,
    std::vector<std::string>* rejections
) {
    const pxr::SdfPath id = path.ReplacePrefix(pxr::SdfPath::AbsoluteRootPath(), sceneDelegate->GetDelegateID());
    const auto* mixin = dynamic_cast<const hdMoonray::GeometryMixin*>(sceneDelegate->GetRenderIndex().GetRprim(id));
    if (not mixin) {
        reject(rejections, node.path.GetName() + "." + key.GetString() + ": " + path.GetString() +
               " is not a geometry prim");
        return nullptr;
    }
    Geometry* geometry = mixin->geometry();
    if (not geometry) {
        reject(rejections, node.path.GetName() + "." + key.GetString() + ": " + path.GetString() +
               " has no MoonRay geometry");
    }
    return geometry;
}

}

SceneObject*
getCoordSysBinding(
    hdMoonray::RenderDelegate& renderDelegate,
    pxr::HdSceneDelegate *sceneDelegate,
    const pxr::HdMaterialNode& node, pxr::TfToken key,
    const pxr::HdRprim* geom,
    std::vector<std::string>* rejections
) {
    auto valIt = node.parameters.find(key);
    if (valIt != node.parameters.end()) {
        const pxr::VtValue& val = valIt->second;
        if (val.IsHolding<pxr::TfToken>() || val.IsHolding<std::string>()) {
            const pxr::TfToken coordSysName = val.IsHolding<pxr::TfToken>() ?
                val.UncheckedGet<pxr::TfToken>() : pxr::TfToken(val.UncheckedGet<std::string>());
            // empty token is used to specify a nullptr SceneObject*
            if (coordSysName.IsEmpty()) return nullptr;
            scene_rdl2::rdl2::SceneObject* sceneObject =
                hdMoonray::CoordSys::getBinding(sceneDelegate, renderDelegate, geom->GetId(), coordSysName);
            if (not sceneObject) {
                reject(rejections, node.path.GetName() + "." + key.GetString() + ": no coordinate system named " +
                       coordSysName.GetString() + " is bound to " + geom->GetId().GetString());
            }
            return sceneObject;
        } else {
            reject(rejections, node.path.GetName() + "." + key.GetString() + ": a coordinate system is named by a token, not a " +
                   val.GetTypeName());
        }
    } else if (key == projectorToken) {
        // fix sq9010 s2 and other shots where Mpaint assets are missing the coordSys binding
        scene_rdl2::rdl2::SceneObject* sceneObject =
            hdMoonray::CoordSys::getBinding(sceneDelegate, renderDelegate, geom->GetId(), proj_camToken);
        // no error if not found, as this would be triggered if bindings to shaders are used
        return sceneObject;
    } 
    return nullptr;
}

SceneObject*
makeMoonrayShader(
    hdMoonray::RenderDelegate& renderDelegate,
    pxr::HdSceneDelegate *sceneDelegate,
    const pxr::HdMaterialNode& node,
    const std::string& nodeName,
    const pxr::HdRprim* geom,
    std::vector<std::string>* rejections
) {
    std::string failure;
    SceneObject* shaderObj = renderDelegate.createSceneObject(
        node.identifier.GetString(), nodeName, rejections ? &failure : nullptr);
    if (not shaderObj) {
        if (rejections) {
            reject(rejections, node.path.GetName() + ": MoonRay has no shader " + node.identifier.GetString() +
                   (failure.empty() ? std::string() : " (" + failure + ")"));
        }
        return nullptr;
    }
    try {
        SceneObject::UpdateGuard guard(shaderObj);
        const SceneClass& sceneClass = shaderObj->getSceneClass();
        for (auto it = sceneClass.beginAttributes(); it != sceneClass.endAttributes(); ++it) {
            const Attribute* attribute = *it;
            const std::string& attrName = attribute->getName();
            const pxr::SdfPath rprimPath = attribute->getType() == scene_rdl2::rdl2::TYPE_SCENE_OBJECT ?
                getRprimPathParameter(node, pxr::TfToken(attrName)) : pxr::SdfPath();
            if (not rprimPath.IsEmpty()) {
                SceneObject* geometry = getRprimGeometry(
                    sceneDelegate, node, pxr::TfToken(attrName), rprimPath, rejections);
                shaderObj->set(AttributeKey<SceneObject*>(*attribute), geometry);
            } else if (geom!=nullptr && attribute->getType() == scene_rdl2::rdl2::TYPE_SCENE_OBJECT) {
                SceneObject* binding = getCoordSysBinding(
                    renderDelegate, sceneDelegate, node, pxr::TfToken(attrName), geom, rejections);
                shaderObj->set(AttributeKey<SceneObject*>(*attribute), binding);
            } else {
                auto valIt = node.parameters.find(pxr::TfToken(attrName));
                if (valIt != node.parameters.end()) {
                    std::string why;
                    if (not hdMoonray::ValueConverter::setAttribute(shaderObj, attribute, valIt->second, &why)) {
                        reject(rejections, node.path.GetName() + "." + attrName + ": " + why);
                    }
                } else {
                    hdMoonray::ValueConverter::setDefault(shaderObj, attribute);
                }
            }
        }
        // A parameter the shader has no attribute for would otherwise be dropped without a word.
        // Namespaced ones, such as a texture's colorSpace:file, are Hydra's metadata, not inputs.
        for (const auto& parameter : node.parameters) {
            const std::string& name = parameter.first.GetString();
            if (name.find(':') != std::string::npos) {
                continue;
            }
            try {
                sceneClass.getAttribute(name);
            } catch (const scene_rdl2::except::KeyError&) {
                reject(rejections, node.path.GetName() + "." + name + ": " + node.identifier.GetString() + " has no such attribute");
            }
        }
    } catch (const std::exception& e) {
        reject(rejections, node.path.GetName() + ": " + e.what());
        return nullptr;
    }
    return shaderObj;
}


std::string
getNodeWithChannelName(const std::string& nodePath,
                       const std::string& channelName)
{
    return nodePath + std::string(".") + channelName;
}

//} // namespace {

namespace hdMoonray {

pxr::HdDirtyBits
Material::GetInitialDirtyBitsMask() const
{
    return AllDirty; // as of 20.5 this is DirtyParams | DirtyResource
}

void
Material::Sync(pxr::HdSceneDelegate *sceneDelegate,
               pxr::HdRenderParam   *renderParam,
               pxr::HdDirtyBits     *dirtyBits)
{
    auto& renderDelegate(RenderDelegate::get(renderParam));

    const pxr::SdfPath& id = GetId();
    hdmLogSyncStart("Material", id, dirtyBits);
    
    if (*dirtyBits & AllDirty) {
        mResource = sceneDelegate->GetMaterialResource(id);
        mMaterialDirty = mDisplacementDirty = mVolumeShaderDirty = true;
        // update any material that has been created
        if (mMaterial) getMaterial(renderDelegate, sceneDelegate, mGeom);
        if (mDisplacement) getDisplacement(renderDelegate, sceneDelegate, mGeom);
        if (mVolumeShader) getVolumeShader(renderDelegate, sceneDelegate, mGeom);
        renderDelegate.markMeshLightsOfMaterialDirty(id);
    }
    *dirtyBits &= ~AllDirty;
    hdmLogSyncEnd(id);
}

bool Material::isEnabled() const
{
    return mResource.IsHolding<pxr::HdMaterialNetworkMap>();
}

namespace {

const scene_rdl2::rdl2::Attribute*
findAttribute(const scene_rdl2::rdl2::SceneClass& sceneClass, const std::string& name,
              scene_rdl2::rdl2::AttributeType type)
{
    try {
        const scene_rdl2::rdl2::Attribute* attribute = sceneClass.getAttribute(name);
        return attribute->getType() == type ? attribute : nullptr;
    } catch (const scene_rdl2::except::KeyError&) {
        return nullptr;
    }
}

}

std::optional<Material::SurfaceEmission>
Material::surfaceEmission(const scene_rdl2::rdl2::Material& material)
{
    const scene_rdl2::rdl2::SceneClass& sceneClass = material.getSceneClass();
    // UsdPreviewSurface names it emissiveColor; the Dwa materials gate theirs with show_emission.
    const scene_rdl2::rdl2::Attribute* color =
        findAttribute(sceneClass, "emissiveColor", scene_rdl2::rdl2::TYPE_RGB);
    if (!color) {
        const scene_rdl2::rdl2::Attribute* show =
            findAttribute(sceneClass, "show_emission", scene_rdl2::rdl2::TYPE_BOOL);
        color = show ? findAttribute(sceneClass, "emission", scene_rdl2::rdl2::TYPE_RGB) : nullptr;
        if (!color) return std::nullopt;
        if (!material.get(scene_rdl2::rdl2::AttributeKey<scene_rdl2::rdl2::Bool>(*show))) {
            return SurfaceEmission{};
        }
    }

    SurfaceEmission emission;
    emission.color = material.get(scene_rdl2::rdl2::AttributeKey<scene_rdl2::rdl2::Rgb>(*color));
    // MoonRay multiplies a bound map by the value, and samples no map under a black value.
    if (scene_rdl2::math::isBlack(emission.color)) return SurfaceEmission{};
    if (scene_rdl2::rdl2::SceneObject* bound = material.getBinding(*color)) {
        emission.map = bound->asA<scene_rdl2::rdl2::Map>();
        if (!emission.map) return std::nullopt;
    }
    return emission;
}

// Build the tree of shaders, return the final output
// Returns null if the terninal does not exist, returns error shader on other errors
// The geom is for finding coordSys bindings
scene_rdl2::rdl2::SceneObject*
Material::updateTerminal(pxr::TfToken terminalName,
                         RenderDelegate& renderDelegate,
                         pxr::HdSceneDelegate *sceneDelegate,
                         const pxr::HdRprim* geom)
{
    std::vector<std::string> rejections;
    scene_rdl2::rdl2::SceneObject* terminal =
        buildTerminal(terminalName, renderDelegate, sceneDelegate, geom, &rejections);
    mRejections[terminalName] = rejections;
    std::vector<std::string> all;
    for (const auto& lost : mRejections) {
        all.insert(all.end(), lost.second.begin(), lost.second.end());
    }
    renderDelegate.setMaterialRejections(GetId(), all);
    return terminal;
}

scene_rdl2::rdl2::SceneObject*
Material::buildTerminal(pxr::TfToken terminalName,
                        RenderDelegate& renderDelegate,
                        pxr::HdSceneDelegate *sceneDelegate,
                        const pxr::HdRprim* geom,
                        std::vector<std::string>* rejections)
{
    if (not isEnabled()) {
        return nullptr;
    }

    const pxr::HdMaterialNetworkMap& networkmap = mResource.UncheckedGet<pxr::HdMaterialNetworkMap>();
    auto i = networkmap.map.find(terminalName);
    if (i == networkmap.map.end()) {
        return nullptr;
    }

    // dumpMaterialNetworkMap(networkmap);

    const pxr::HdMaterialNetwork& network = i->second;
    if (network.nodes.empty()) {
        return nullptr;
    }

    // Get a mapping of nodes to their output channels.
    // When creating the nodes below, create one node
    // per channel.   The map only stores nodes with output
    // connections so won't contain the material at the end
    // which has no output connections.
    std::unordered_map< std::string, std::set<std::string> > nodeChannelMap;
    for (const pxr::HdMaterialRelationship& rel : network.relationships) {
        const std::string inputChannel = rel.inputName.GetString();

        // Find the input node
        for (const pxr::HdMaterialNode& node : network.nodes) {
            if (node.path == rel.inputId) {
                nodeChannelMap[node.path.GetString()].insert(inputChannel);
            }
        }
    }

    // Create the nodes. Hydra lists the terminal's node last, after everything upstream of it.
    scene_rdl2::rdl2::SceneObject* last = nullptr;
    for (const pxr::HdMaterialNode& node : network.nodes) {
        scene_rdl2::rdl2::SceneObject* next = nullptr;
        // Don't create UsdUVTexture nodes if their file name parameter is empty
        if (node.identifier == "UsdUVTexture") {
            auto valIt = node.parameters.find(pxr::TfToken("file"));
            if (valIt != node.parameters.end() && valIt->second.IsHolding<pxr::SdfAssetPath>()) {
                if (valIt->second.UncheckedGet<pxr::SdfAssetPath>().GetResolvedPath().empty()) {
                    continue;
                }
            }
        }

        // Create a node for each channel entry
        // Moonray name must be absolute so that it is unique in the scene.
        // (HDM-401 : USD 0.25.5 returns relative node paths)
        std::string moonrayNodeName = node.path.MakeAbsolutePath(GetId()).GetString();

        auto it = nodeChannelMap.find(node.path.GetString());
        if (it != nodeChannelMap.end()) {
            std::set<std::string>& channelSet = it->second;
            for (const std::string& channel : channelSet) {

                const std::string nodeName =
                    getNodeWithChannelName(moonrayNodeName,
                                           channel);

                next = makeMoonrayShader(renderDelegate,
                                         sceneDelegate,
                                         node,
                                         nodeName,
                                         geom,
                                         rejections);
            }
        } else {
            // If the node isn't in the nodeChannelMap (i.e. materials)
            // then only one node is created using the USD path as the name.
            next = makeMoonrayShader(renderDelegate,
                                     sceneDelegate,
                                     node,
                                     moonrayNodeName,
                                     geom,
                                     rejections);
        }

        // An upstream node standing in for a terminal that failed would be of the wrong kind.
        last = (&node == &network.nodes.back()) ? next : nullptr;
    }

    // set bindings (fixme: only works for Moonray shaders)
    for (const pxr::HdMaterialRelationship& rel : network.relationships) {
        // Input connection
        SceneObject* input = nullptr;

        // Moonray name is absolute path (HDM-401)
        std::string moonrayInputName = rel.inputId.MakeAbsolutePath(GetId()).GetString();
        bool foundNodeWithChannel = false;
        for (const pxr::HdMaterialNode& node : network.nodes) {
            if (node.path == rel.inputId) {

                const std::string nodeWithChannel =
                    getNodeWithChannelName(moonrayInputName,
                                           rel.inputName.GetString());

                input = renderDelegate.getSceneObject(nodeWithChannel);

                if (input) {
                    foundNodeWithChannel = true;
                }
            }
        }

        // If we didn't find the node with the channel name
        // extension then it must be a node with no outputs
        // (i.e. material) so just use the node name without
        // a channel extension to get it from the render delegate.
        if (!foundNodeWithChannel) {
            input = renderDelegate.getSceneObject(moonrayInputName);
        }

        // A node that could not be made is already recorded.
        if (!input) {
            continue;
        }

        // UsdUVTexture map special handling
        if (input->getSceneClass().getName() == "UsdUVTexture") {
            try {
                UpdateGuard guard(input);

                // Decode normal maps
                if (renderDelegate.getDecodeNormals() &&
                    rel.outputName.GetString().find("normal") != std::string::npos) {

                    input->set(input->getSceneClass().getAttributeKey<Rgb>("scale"), Rgb(2.0f));
                    input->set(input->getSceneClass().getAttributeKey<Rgb>("bias"), Rgb(-1.0f));
                    input->set(input->getSceneClass().getAttributeKey<Int>("sourceColorSpace"), 0);
                }

                // Channel binding
                const std::string channel = rel.inputName.GetString();
                const auto outputModeKey = input->getSceneClass().getAttributeKey<Int>("output_mode");
                int enumValue = input->getSceneClass().getEnumValue(outputModeKey, channel);
                input->set(outputModeKey, enumValue);
            } catch (const std::exception& e) {
                reject(rejections, rel.inputId.GetName() + "." + rel.inputName.GetString() + ": " + e.what());
            }
        }

        // Output: one object per channel of a node with outputs, or the node's one object.
        // Moonray name is absolute path (HDM-401)
        std::string moonrayOutputName = rel.outputId.MakeAbsolutePath(GetId()).GetString();
        std::vector<SceneObject*> outputs;
        auto it = nodeChannelMap.find(rel.outputId.GetString());
        if (it != nodeChannelMap.end()) {
            for (const std::string& channel : it->second) {
                SceneObject* output = renderDelegate.getSceneObject(getNodeWithChannelName(moonrayOutputName, channel));
                if (output) outputs.push_back(output);
            }
        } else {
            SceneObject* output = renderDelegate.getSceneObject(moonrayOutputName);
            if (output) outputs.push_back(output);
        }

        const std::string connection = rel.outputId.GetName() + "." + rel.outputName.GetString();
        for (SceneObject* output : outputs) {
            try {
                UpdateGuard guard(output);

                const scene_rdl2::rdl2::SceneClass& sceneClass = output->getSceneClass();
                const scene_rdl2::rdl2::Attribute* attribute = nullptr;
                try {
                    attribute = sceneClass.getAttribute(rel.outputName.GetString());
                } catch (const scene_rdl2::except::KeyError&) {
                    reject(rejections, connection + ": " + sceneClass.getName() + " has no such attribute to connect");
                    continue;
                }

                if (attribute->getType() == scene_rdl2::rdl2::TYPE_SCENE_OBJECT) {
                    output->set(AttributeKey<SceneObject*>(*attribute), input);
                } else if (not ValueConverter::setBinding(output, attribute, input)) {
                    reject(rejections, connection + ": cannot take a connection, only a value");
                }
            } catch (const std::exception& e) {
                reject(rejections, connection + ": " + e.what());
            }
        }
    }

    if (not last && terminalName == pxr::HdMaterialTerminalTokens->surface) last = renderDelegate.errorMaterial();
    return last;
}

scene_rdl2::rdl2::Material*
Material::getMaterial(
    RenderDelegate& renderDelegate,
    pxr::HdSceneDelegate *sceneDelegate,
    const pxr::HdRprim* geom)
{
    if (mMaterialDirty || renderDelegate.getDecodeNormalsChanged()) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        mGeom = geom;
        scene_rdl2::rdl2::SceneObject* s = updateTerminal(
            pxr::HdMaterialTerminalTokens->surface, renderDelegate, sceneDelegate, geom);
        mMaterial = s ? s->asA<scene_rdl2::rdl2::Material>() : nullptr;
        mMaterialDirty = false;
    }
    return mMaterial;
}

scene_rdl2::rdl2::Displacement*
Material::getDisplacement(
    RenderDelegate& renderDelegate,
    pxr::HdSceneDelegate *sceneDelegate,
    const pxr::HdRprim* geom)
{
    if (mDisplacementDirty) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (mDisplacementDirty) {
            mGeom = geom;
            scene_rdl2::rdl2::SceneObject* s = updateTerminal(
                pxr::HdMaterialTerminalTokens->displacement, renderDelegate, sceneDelegate, geom);
            mDisplacement = s ? s->asA<scene_rdl2::rdl2::Displacement>() : nullptr;
            mDisplacementDirty = false;
        }
    }
    return mDisplacement;
}


scene_rdl2::rdl2::VolumeShader*
Material::getVolumeShader(
    RenderDelegate& renderDelegate,
    pxr::HdSceneDelegate *sceneDelegate,
    const pxr::HdRprim* geom)
{
    if (mVolumeShaderDirty) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (mVolumeShaderDirty) {
            mGeom = geom;
            scene_rdl2::rdl2::SceneObject* s = updateTerminal(
                pxr::HdMaterialTerminalTokens->volume, renderDelegate, sceneDelegate, geom);
            mVolumeShader = s ? s->asA<scene_rdl2::rdl2::VolumeShader>() : nullptr;
            mVolumeShaderDirty = false;
        }
    }
    return mVolumeShader;
}

void
Material::get(
    scene_rdl2::rdl2::LayerAssignment& layerAssignment,
    const pxr::SdfPath& materialId,
    RenderDelegate& renderDelegate,
    pxr::HdSceneDelegate* sceneDelegate,
    const pxr::HdRprim* geom,
    bool volume)
{
    if (not materialId.IsEmpty()) {
        Material* mtlPrim = static_cast<Material*>(
            sceneDelegate->GetRenderIndex().GetSprim(pxr::HdPrimTypeTokens->material, materialId));
        if (not mtlPrim) {
            Logger::error(geom->GetId(), ".material: ", materialId, " has no moonray or fallback shaders");
            layerAssignment.mMaterial = volume ? nullptr : renderDelegate.errorMaterial();
            layerAssignment.mDisplacement = nullptr;
            layerAssignment.mVolumeShader = volume ? renderDelegate.defaultVolumeShader() : nullptr;
            return;
        }
        if (mtlPrim->isEnabled()) {
            if (volume) {
                // A surface material on a volume prim shades its bounding box as an opaque surface.
                layerAssignment.mMaterial = nullptr;
                layerAssignment.mDisplacement = nullptr;
            } else {
                layerAssignment.mMaterial = mtlPrim->getMaterial(renderDelegate, sceneDelegate, geom);
                layerAssignment.mDisplacement = mtlPrim->getDisplacement(renderDelegate, sceneDelegate, geom);
            }
            layerAssignment.mVolumeShader = mtlPrim->getVolumeShader(renderDelegate, sceneDelegate, geom);
            // mcrt dereferences a volume prim's volume shader unchecked, and a material may have
            // no volume terminal or one whose shader failed to build.
            if (volume and not layerAssignment.mVolumeShader) {
                layerAssignment.mVolumeShader = renderDelegate.defaultVolumeShader();
            }
            return;
        }
    }
    // return default material
    layerAssignment.mMaterial = volume ? nullptr : renderDelegate.defaultMaterial();
    layerAssignment.mDisplacement = nullptr;
    layerAssignment.mVolumeShader = volume ? renderDelegate.defaultVolumeShader() : nullptr;
}

}

