// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <set>
#include "GeometryMixin.h"
#include <pxr/imaging/hd/mesh.h>

namespace scene_rdl2 {namespace rdl2 {
    class Light;
} }

namespace hdMoonray {

/// A representation of a subdivision surface or poly-mesh object.

class Mesh final : public pxr::HdMesh, public GeometryMixin
{
public:
    explicit Mesh(pxr::SdfPath const& id);

    /// Dirty bits to pass to first call to Sync()
    pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;

    /// Update the data identified by dirtyBits. Must not query other data.
    void Sync(pxr::HdSceneDelegate* sceneDelegate,
              pxr::HdRenderParam*   renderParam,
              pxr::HdDirtyBits*     dirtyBits,
              const pxr::TfToken&   reprToken) override;

    void Finalize(pxr::HdRenderParam* renderParam) override;

    // used to get the geometry associated with a MeshLight
    // not threadsafe, use with caution
    scene_rdl2::rdl2::Geometry* geometryForMeshLight(RenderDelegate& renderDelegate);

    // Whether the topology last synced has a subdivision scheme, so that the
    // subdivision render settings apply to it. Read only outside rprim sync.
    bool hasSubdivisionScheme() const { return mHasSubdivisionScheme; }

    // Whether the mesh has LightAPI applied and makes a MoonRay MeshLight. Read only outside
    // rprim sync.
    bool isMeshLight() const { return mMeshLight != nullptr; }

protected:
    // Hydra overrides
    void _InitRepr(pxr::TfToken const &reprToken, pxr::HdDirtyBits *dirtyBits) override;
    pxr::HdDirtyBits _PropagateDirtyBits(pxr::HdDirtyBits bits) const override;

    // GeometryMixin overrides
    void syncAttributes(pxr::HdSceneDelegate* sceneDelegate, RenderDelegate& renderDelegate,
                        pxr::HdDirtyBits* dirtyBits, const pxr::TfToken& reprToken) override;
    void primvarChanged(pxr::HdSceneDelegate *sceneDelegate, RenderDelegate& renderDelegate,
                        const pxr::TfToken& name,  const pxr::VtValue& value,
                        const pxr::HdInterpolation& interp, const pxr::TfToken& role) override;
private:
    Mesh(const Mesh&)             = delete;
    Mesh &operator =(const Mesh&) = delete;

    void syncTopology(const pxr::HdMeshTopology& topology);
    void syncSubdivScheme(const pxr::HdMeshTopology& topology,
                        pxr::HdSceneDelegate *sceneDelegate,
                        RenderDelegate& renderDelegate,
                        const pxr::TfToken& reprToken);
    void syncSubdivTags(const pxr::PxOsdSubdivTags& tags);
    void syncCryptomatteUserData(RenderDelegate& renderDelegate);
    static bool drawnAsSubdivision(const pxr::HdMeshTopology& topology,
                                   RenderDelegate& renderDelegate,
                                   const pxr::TfToken& reprToken);
    // Returns true when the set of dropped faces changed.
    bool updateHoles(const pxr::HdMeshTopology& topology, bool asSubdivision);
    // Returns true when out replaces value: the primvar without its hole
    // entries, or empty when it cannot be remapped.
    bool dropHoleEntries(const pxr::TfToken& name, const pxr::VtValue& value,
                         const pxr::HdInterpolation& interp, pxr::VtValue& out);

    void syncMeshLight(pxr::HdSceneDelegate* sceneDelegate, RenderDelegate& renderDelegate,
                       pxr::HdDirtyBits dirtyBits);
    void syncMeshLightGeometry(RenderDelegate& renderDelegate);
    void releaseMeshLight(pxr::HdSceneDelegate* sceneDelegate, RenderDelegate& renderDelegate);

    // The hole faces of a subdivision surface shape the surface around them, so MoonRay is given
    // the whole mesh and the indices of its holes. On a mesh drawn as polygons they shape nothing,
    // and are removed from the topology and from every per-face and per-face-vertex primvar.
    bool mDropsHoles = false;
    bool mHasSubdivisionScheme = false;
    std::vector<int> mHoleIndices;    // the valid ones, whether dropped or not
    std::vector<int> mFaceRemap;      // old face -> new face, -1 for a hole
    std::vector<int> mKeptFaces;      // old index of each surviving face
    std::vector<int> mKeptCorners;    // old face-vertex index of each surviving corner
    std::set<pxr::TfToken> mHoleRemapWarned;

    // MoonRay will not light from geometry in the render layer, so the MeshLight references
    // a polygon copy of mGeometry that is in no layer.
    bool mIsLight = false;
    bool mWarnedInstancedLight = false;
    bool mWarnedUnknownEmission = false;
    bool mWarnedDefaultMaterial = false;
    scene_rdl2::rdl2::Light* mMeshLight = nullptr;
    scene_rdl2::rdl2::Geometry* mMeshLightGeometry = nullptr;
};

}
