// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#include "CoordSys.h"
#include "Camera.h"
#include "RenderDelegate.h"
#include "HdmLog.h"

#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <scene_rdl2/scene/rdl2/Camera.h>
#include <scene_rdl2/scene/rdl2/Node.h>

namespace hdMoonray {

CoordSys::CoordSys(pxr::SdfPath const& id): pxr::HdCoordSys(id) {}

void
CoordSys::Sync(pxr::HdSceneDelegate* sceneDelegate,
               pxr::HdRenderParam*   renderParam,
               pxr::HdDirtyBits*     dirtyBits)
{
    const pxr::SdfPath &id = GetId();
    hdmLogSyncStart("Coordsys", id, dirtyBits);
    const pxr::HdDirtyBits bits = *dirtyBits;
    // Reads the name the system is bound by, and cleans the bits.
    pxr::HdCoordSys::Sync(sceneDelegate, renderParam, dirtyBits);
    if (bits & DirtyTransform) {
        std::lock_guard<std::mutex> lock(mCreateMutex);
        if (mObject) {
            RenderDelegate& renderDelegate(RenderDelegate::get(renderParam));
            const pxr::GfMatrix4d xform = sceneDelegate->GetTransform(id);
            UpdateGuard guard(renderDelegate, mObject);
            mObject->set(scene_rdl2::rdl2::Node::sNodeXformKey, reinterpret_cast<const scene_rdl2::rdl2::Mat4d&>(xform));
        }
    }
    *dirtyBits = Clean;
    hdmLogSyncEnd(id);
}

scene_rdl2::rdl2::SceneObject*
CoordSys::sceneObject(pxr::HdSceneDelegate* sceneDelegate, RenderDelegate& renderDelegate)
{
    // The system of a binding to prim Q is the property Q.__coordSys:name, or Q.coordSys:name.
    const pxr::SdfPath target = GetId().GetPrimPath();
    if (sceneDelegate->GetRenderIndex().GetSprim(pxr::HdPrimTypeTokens->camera, target)) {
        return Camera::createCamera(sceneDelegate, renderDelegate, target);
    }
    std::lock_guard<std::mutex> lock(mCreateMutex);
    if (not mObject) {
        // Only the cameras the render settings name are rendered from.
        mObject = renderDelegate.createSceneObject("PerspectiveCamera", GetId());
        if (mObject) {
            const pxr::GfMatrix4d xform = sceneDelegate->GetTransform(GetId());
            UpdateGuard guard(mObject);
            mObject->set(scene_rdl2::rdl2::Node::sNodeXformKey, reinterpret_cast<const scene_rdl2::rdl2::Mat4d&>(xform));
        }
    }
    return mObject;
}

scene_rdl2::rdl2::SceneObject*
CoordSys::getBinding(
    pxr::HdSceneDelegate* sceneDelegate, RenderDelegate& renderDelegate,
    const pxr::SdfPath& geomPath, pxr::TfToken name)
{
    const pxr::HdIdVectorSharedPtr bindings = sceneDelegate->GetCoordSysBindings(geomPath);
    if (not bindings) {
        return nullptr;
    }
    for (const pxr::SdfPath& id : *bindings) {
        CoordSys* coordSys = dynamic_cast<CoordSys*>(
            sceneDelegate->GetRenderIndex().GetSprim(pxr::HdPrimTypeTokens->coordSys, id));
        if (coordSys && coordSys->GetName() == name) {
            return coordSys->sceneObject(sceneDelegate, renderDelegate);
        }
    }
    return nullptr;
}

}
