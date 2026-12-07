// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/base/gf/vec4f.h>

#include <memory>

#include "PixelData.h"

namespace scene_rdl2 {namespace rdl2 { class RenderOutput; } }
namespace Natron { struct HydraDeepBuffer; }

namespace hdMoonray {

class RenderDelegate;
class Camera;

class RenderBuffer: public pxr::HdRenderBuffer
{
public:
    explicit RenderBuffer(const pxr::SdfPath& id): pxr::HdRenderBuffer(id) {}
    ~RenderBuffer() {}

    /// Get allocation information from the scene delegate.
    void Sync(pxr::HdSceneDelegate*, pxr::HdRenderParam*, pxr::HdDirtyBits*) override;

    /// Deallocate before deletion.
    void Finalize(pxr::HdRenderParam*) override;

    /// Allocate a new buffer with the given dimensions and format.
    bool Allocate(const pxr::GfVec3i& dimensions, pxr::HdFormat, bool multiSampled) override;

    /// Accessors
    unsigned GetWidth() const override { return mPixelData.mWidth; }
    unsigned GetHeight() const override { return mPixelData.mHeight; }
    unsigned GetDepth() const override { return 1; }
    pxr::HdFormat GetFormat() const override { return mFormat; }
    // aovResolveTask does not call Resolve() unless this is true:
    bool IsMultiSampled() const override { return true; }

    /// It looks like this is intended to stop Resolve() from being called, but it does not work
    bool IsConverged() const override;

    /// Get the buffer data correct. This is what calls snapshot.
    void Resolve() override;

    /// Map the buffer for reading/writing. This is for locking, but not used by
    /// Moonray, where Resolve() is the only thing that changes the buffer
    void* Map() override { mMappers++; return mPixelData.mData; }
    void Unmap() override { mMappers--; }
    bool IsMapped() const override { return mMappers.load() != 0; }

    /// The Natron::HydraDeepBuffer of the latest complete render for the "deep" AOV, once there is one.
    pxr::VtValue GetResource(bool multiSampled) const override;

    // hdMoonray api:
    static pxr::HdAovDescriptor getAovDescriptor(pxr::TfToken const& name);
    void bind(const pxr::HdRenderPassAovBinding&, const Camera*);
    // Whether the deep output among bindings asks for opacity only and the host reads no pixel of
    // the flat outputs bound beside it, so that no output needs light.
    static bool onlyOpacityRead(const pxr::HdRenderPassAovBindingVector& bindings);

private:
    void _Deallocate() override;

    PixelData mPixelData;
    pxr::HdFormat mFormat = pxr::HdFormatInvalid;

    RenderDelegate* mRenderDelegate = nullptr;
    scene_rdl2::rdl2::RenderOutput* mRenderOutput = nullptr;
    static constexpr unsigned INSTANCE_NESTING = 1; // can do n+1 nested instancers
    scene_rdl2::rdl2::RenderOutput* mMoreOutputs[INSTANCE_NESTING] = {0};

    bool isDepth() const { return mDepth; }
    bool isDeep() const { return mDeep; }
    bool isBeauty() const { return not mRenderOutput; }

    // true after bind() is called
    bool mBound = false;
    bool bound() const { return mBound; }

    // data for Resolve() post-processing:
    pxr::TfToken mAovName;
    bool mDepth = false;
    bool mDeep = false;
    std::shared_ptr<Natron::HydraDeepBuffer> mDeepBuffer;
    unsigned mDeepActivity = ~0u;
    float mNear = 1;
    float mFar = 2;
    alignas(16) pxr::GfVec4f clearValue{0};

    std::atomic<int> mMappers{0};

    std::vector<int32_t> intBuffer;
};

}

