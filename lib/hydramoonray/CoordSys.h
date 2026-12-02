// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <pxr/imaging/hd/coordSys.h>

#include <mutex>

namespace scene_rdl2 {namespace rdl2 { class SceneObject; } }

namespace hdMoonray {

class RenderDelegate;

/// Coordinate system attached to an rprim. In Moonray the coordinate system is a shader node
/// so currently the if several objects with different Coordinate systems use the same shader,
/// it will use one of those coordinate systems for all of them
class CoordSys: public pxr::HdCoordSys
{
public:
    explicit CoordSys(pxr::SdfPath const& id);

    /// Dirty bits to pass to first call to Sync()
    pxr::HdDirtyBits GetInitialDirtyBitsMask() const override { return DirtyBits::AllDirty; }

    /// Update the data identified by dirtyBits. Must not query other data.
    void Sync(pxr::HdSceneDelegate* sceneDelegate,
              pxr::HdRenderParam*   renderParam,
              pxr::HdDirtyBits*     dirtyBits) override;

    /// The object a shader's object attribute takes for the coordinate system named name that is
    /// bound to the geometry: the camera the system's prim is, or else a camera that carries the
    /// prim's transform. Null if no system of that name is bound to it.
    static scene_rdl2::rdl2::SceneObject* getBinding(
        pxr::HdSceneDelegate*, RenderDelegate&,
        const pxr::SdfPath& geomPath, pxr::TfToken name);

private:
    scene_rdl2::rdl2::SceneObject* sceneObject(pxr::HdSceneDelegate*, RenderDelegate&);

    std::mutex mCreateMutex;
    // The camera made to carry the transform, when the prim is not a camera.
    scene_rdl2::rdl2::SceneObject* mObject = nullptr;
};

}
