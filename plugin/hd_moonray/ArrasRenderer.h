// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "ArrasSettings.h"

#include <hydramoonray/Renderer.h>

#include <mcrt_dataio/client/receiver/ClientReceiverFb.h>
#include <mcrt_messages/DeepFrame.h>
#include <sdk/sdk.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace scene_rdl2 {namespace rdl2 { class RenderOutput; } }

namespace hdMoonray {

class RenderSettings;

class ArrasRenderer : public Renderer
{
public:
    ArrasRenderer();
    ~ArrasRenderer();

    void addDescriptors(pxr::HdRenderSettingDescriptorList& descriptorList) const override
        { mSettings.addDescriptors(descriptorList); }

    void beginUpdate() override;
    void endUpdate() override;
    bool isUpdateActive() const override { return mUpdateActive; }
    // force the next endUpdate to send a delta, even if it is empty
    void forceUpdate() { mUpdateActive = true; mSendEmptyUpdate = true; }

    void pause() override;
    void resume() override;
    bool isPaused() const override { return mPaused; }

    float getProgress() const override;
    unsigned getImageCount() const override;
    float getElapsedSeconds() const override;
    std::string getStatusString() const override;
    bool isFrameComplete() const override;

    bool allocate(scene_rdl2::rdl2::RenderOutput*, PixelData&, const PixelSize&) override;
    bool resolve(scene_rdl2::rdl2::RenderOutput*, PixelData&) override;
    void deallocate(scene_rdl2::rdl2::RenderOutput*, PixelData&) override;
    bool resolveDeep(scene_rdl2::rdl2::RenderOutput*, Natron::HydraDeepBuffer&, unsigned& activity) override;

    void applySettings(const RenderSettings&) override;

    void invalidateAllTextureResources() override;
    void restartRenderer() override;
private:

    void initArras();
    bool connect(bool resetFailCount);

     // Called when messages are received from the renderer
    void messageHandler(const arras4::api::Message& msg);
    static void logComputationErrors(const std::string& comment);
    // Called with mMutex held.
    void receiveDeepFrame(const mcrt::DeepFrame& band);
    void assembleDeepFrame();
    // Drops the deep frame being received and its later bands; the frame completes without deep.
    void rejectDeepFrame();
    void publishDeepFrame(std::shared_ptr<const Natron::HydraDeepBuffer> deep);

    // Called whenever an exception is thrown.
    void exceptionHandler(const std::exception& e);

    // Called when statuses are received from other components in Arras.
    void statusHandler(const std::string& msg);

    void updateStatusString(mcrt_dataio::ClientReceiverFb::BackendStat stat, float renderPrepProgress);
    void setStatusString(const std::string& status);
    
    std::unique_ptr<arras4::sdk::SDK> mSDK;
    std::shared_ptr<mcrt_dataio::ClientReceiverFb> mFbReceiver;

    // true indicates that the SceneContext may have changed,
    // so we should generate a delta on the next endUpdate() and
    // send it if it isn't empty
    std::atomic<bool> mUpdateActive{true};
    // under the conditions above, send the update even if is empty
    // (i.e. force a re-render even if the scene hasn't changed :
    //  used to rerender on texture reload, for example)
    // cleared by endUpdate
    std::atomic<bool> mSendEmptyUpdate{false};

    bool mPaused = false;

    std::atomic<bool> mConnected{false};

    std::mutex mMutex;

    // guards mStatusString alone: the arras threads set it, some under mMutex, while
    // RenderDelegate reads it; connect() can hold mMutex for a whole connect timeout
    mutable std::mutex mStatusMutex;

    // render progress value from the last received image.
    // -1 if no images have been received at all
    float mProgress{-1};

    // number of image-carrying frames received; stats-only frames do not count
    std::atomic<unsigned> mImageCount{0};

    // Held across a frame's decode and the count of it, and across resolve(), so that resolve()
    // copies exactly the image of the count it records: the receiver's own counter moves inside
    // the decode, before mImageCount does, and a resolve() reading it there would take an image the
    // imageCount stat does not count yet, then hold that image as unchanged once the stat counts
    // it. Apart from mMutex, which connect() can hold for a whole connect timeout.
    std::mutex mFbMutex;

    // elapsed render time
    float mElapsedSeconds{0};

    // have we sent the first message to the current session?
    bool mFirstMessageSent{false};

    // counter value sent with an RDL update. This will be returned
    // with images generated as a result of that update.
    // Therefore, despite latency, when we
    // receive an incoming image we know if the update was applied prior
    // to generation of the image
    uint32_t mLatestUpdateFrameId{0};

    // have we received a complete render of the last sent update?
    bool mFrameComplete{false};

    // number of successive connection failures
    int mFailedConnects{0};

    // Whether the scene has a deep output the computation sends, which completes a frame only once it is in.
    std::atomic<bool> mDeepExpected{false};
    // Whether the deep frame of the latest update is in.
    std::atomic<bool> mDeepReceived{false};

    // The deep frame being received, guarded by mMutex.
    struct DeepBand {
        uint32_t mRowBegin = 0;
        uint32_t mRowEnd = 0;
        std::vector<uint32_t> mCounts;
        std::vector<float> mSamples;
    };
    uint32_t mDeepFrameId{0};
    uint32_t mDeepWidth{0};
    uint32_t mDeepHeight{0};
    std::vector<std::string> mDeepChannelNames;
    std::vector<DeepBand> mDeepBands;
    std::vector<bool> mDeepBandReceived;
    uint32_t mDeepBandsReceived{0};
    bool mDeepFrameRejected{false};
    uint32_t mDeepRejectedFrameId{0};

    // The latest complete deep frame, or none, and a number that changes with it. Kept apart from mMutex,
    // which connect() can hold for a whole connect timeout.
    std::mutex mDeepMutex;
    std::shared_ptr<const Natron::HydraDeepBuffer> mDeep;
    unsigned mDeepActivity{0};

    ArrasSettings mSettings;
    mcrt_dataio::ClientReceiverFb::DenoiseMode mCurrentDenoiseMode{mcrt_dataio::ClientReceiverFb::DenoiseMode::DISABLE};
    mcrt_dataio::ClientReceiverFb::DenoiseEngine mCurrentDenoiseEngine{
        mcrt_dataio::ClientReceiverFb::DenoiseEngine::OPEN_IMAGE_DENOISE};

};

}
