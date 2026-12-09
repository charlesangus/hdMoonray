/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef Engine_Nodes_Scene_HydraDeepBuffer_h
#define Engine_Nodes_Scene_HydraDeepBuffer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Free of USD and of any delegate, so that every delegate returns the same handle from HdRenderBuffer::GetResource()
// in a VtValue and the host converts it without knowing which renderer made it.

// The aovSettings key of the "deep" AOV that says which channels the delegate gives, and its value for the opacity-only
// set: Z, ZBack and A, with no colour and no per-sample AOV. Without the key the delegate gives the full set. A delegate
// that does not know the key gives the full set, and the host drops what it did not ask for.
#define kHydraDeepAovSettingContent "deepContent"
#define kHydraDeepAovContentOpacity "opacity"
// The aovSettings key of the "deep" AOV that, set to true, says the host reads no pixel of the flat AOVs bound beside
// it: they are bound only to name the per-sample AOVs. A delegate that draws its flat AOVs in a pass of their own may
// skip that pass; one that does not know the key draws them all the same.
#define kHydraDeepAovSettingFlatUnread "deepFlatUnread"

NATRON_NAMESPACE_ENTER

/**
 * @brief The samples of a deep frame, front to back within each pixel.
 *
 * Pixels run row by row from the bottom row, x increasing, as the flat render buffers lay out theirs. Pixel i has
 * sampleCounts[i] samples, whose values in each channel are channels[c][offsets[i] + s] for s from 0, nearest first.
 **/
struct HydraDeepSamples {
    std::vector<std::uint32_t> sampleCounts;
    std::vector<std::uint64_t> offsets;
    // One array of the frame's total sample count per channel, in the order of HydraDeepBuffer::channelNames.
    std::vector<std::vector<float>> channels;
};

/**
 * @brief What a render buffer holding a deep frame hands out as its resource. Copies share the samples.
 *
 * Channels, by name: "Z" and "ZBack", the view-space distance of a sample's front and back along the view axis,
 * equal for a surface; "A", "R", "G" and "B", the sample's coverage and its premultiplied colour; then the
 * per-sample AOVs of the frame, named as the flat AOVs' layers are, "<layer>.<channel>", such as "N.X" or
 * "primId.id". Every channel but an id channel (its last component "id") is premultiplied by A, so that the same
 * rule composites them all; an id is the value of the contributor that covered most of the sample.
 **/
struct HydraDeepBuffer {
    // Changes when the layout above does. A delegate carries its own copy of this header, so the host and the
    // delegate can disagree.
    static const std::uint32_t kLayoutVersion = 1;

    // Stays the first member in every version, so that a host can read it from a buffer of any layout and must
    // read nothing else of one whose version differs.
    std::uint32_t layoutVersion = kLayoutVersion;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::string> channelNames;
    std::shared_ptr<const HydraDeepSamples> samples;

    // Why the buffer cannot be read, or "" when every pixel's samples lie inside every channel; checked before any
    // accessor is used, as the arrays come from a delegate.
    std::string invalidReason() const
    {
        if (layoutVersion != kLayoutVersion) {
            return "its layout version is " + std::to_string(layoutVersion) + ", not " + std::to_string(kLayoutVersion);
        }
        if (!samples) {
            return "it holds no samples";
        }

        const std::uint64_t pixels = std::uint64_t(width) * height;

        if (samples->sampleCounts.size() != pixels) {
            return "it has " + std::to_string(samples->sampleCounts.size()) + " sample counts for " + std::to_string(pixels) + " pixels";
        }
        if (samples->offsets.size() != pixels) {
            return "it has " + std::to_string(samples->offsets.size()) + " offsets for " + std::to_string(pixels) + " pixels";
        }
        if (samples->channels.size() != channelNames.size()) {
            return "it has " + std::to_string(samples->channels.size()) + " channel arrays for " + std::to_string(channelNames.size()) + " channel names";
        }

        std::uint64_t end = 0;

        for (std::uint64_t i = 0; i < pixels; ++i) {
            const std::uint64_t offset = samples->offsets[i];
            const std::uint64_t count = samples->sampleCounts[i];

            if (offset > UINT64_MAX - count) {
                return "the samples of pixel " + std::to_string(i) + " overflow their offset";
            }
            end = std::max(end, offset + count);
        }
        for (std::size_t c = 0; c < samples->channels.size(); ++c) {
            if (samples->channels[c].size() < end) {
                return "channel " + channelNames[c] + " holds " + std::to_string(samples->channels[c].size()) + " samples, fewer than the " + std::to_string(end) + " its pixels reach";
            }
        }

        return std::string();
    }

    bool valid() const
    {
        return invalidReason().empty();
    }

    // The index of the channel named name in channelNames, or -1.
    int channelIndex(const std::string& name) const
    {
        for (std::size_t i = 0; i < channelNames.size(); ++i) {
            if (channelNames[i] == name) {
                return static_cast<int>(i);
            }
        }

        return -1;
    }

    std::uint32_t sampleCount(std::uint32_t x,
                              std::uint32_t y) const
    {
        return samples->sampleCounts[std::size_t(y) * width + x];
    }

    std::uint64_t offset(std::uint32_t x,
                         std::uint32_t y) const
    {
        return samples->offsets[std::size_t(y) * width + x];
    }

    const float* channel(int index,
                         std::uint32_t x,
                         std::uint32_t y) const
    {
        return samples->channels[static_cast<std::size_t>(index)].data() + offset(x, y);
    }

    // The channels of the opacity-only set, in channelNames' order.
    static std::vector<std::string> opacityChannelNames()
    {
        return { "Z", "ZBack", "A" };
    }

    // Whether the buffer holds exactly the opacity-only set.
    bool opacityOnly() const
    {
        return channelNames == opacityChannelNames();
    }

    bool operator==(const HydraDeepBuffer& other) const
    {
        return (layoutVersion == other.layoutVersion) && (width == other.width) && (height == other.height) && (channelNames == other.channelNames)
            && (samples == other.samples);
    }

    bool operator!=(const HydraDeepBuffer& other) const
    {
        return !(*this == other);
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_HydraDeepBuffer_h
