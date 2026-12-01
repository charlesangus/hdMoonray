// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <pxr/imaging/hd/sceneIndexObserver.h>

#include <string>

PXR_NAMESPACE_OPEN_SCOPE
class HdRenderIndex;
PXR_NAMESPACE_CLOSE_SCOPE

namespace hdMoonray {

// Registers the scene indices hdMoonray needs for the renderer of this display
// name. Hydra leaves it to each renderer to declare and forward the
// dependencies between its prims: volumes copy their fields' files and grids
// when they sync, so each volume declares a dependency on the fields bound to
// it, and an HdDependencyForwardingSceneIndex downstream carries a field's
// change to them. The last one lets the render delegate dirty prims whose
// sync reads its own settings, which no scene change dirties, since under a
// scene index the change tracker rejects dirtying prims directly.
void registerSceneIndices(const std::string& rendererDisplayName);

// Sends entries from the scene index registerSceneIndices() appended for the
// renderer of index, to the render index it feeds. Never during SyncAll,
// which Hydra does not let a scene index notice interrupt.
void dirtyPrims(pxr::HdRenderIndex& index,
                const pxr::HdSceneIndexObserver::DirtiedPrimEntries& entries);

}
