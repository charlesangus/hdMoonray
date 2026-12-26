// SPDX-License-Identifier: Apache-2.0

#include "SceneIndices.h"

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/staticTokens.h>
#include <pxr/imaging/hd/dependenciesSchema.h>
#include <pxr/imaging/hd/dependencyForwardingSceneIndex.h>
#include <pxr/imaging/hd/dependencySchema.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/mapContainerDataSource.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>

#include <algorithm>
#include <vector>

using namespace pxr;

namespace {

TF_DEFINE_PRIVATE_TOKENS(_tokens,
    (hdMoonray_volumeFieldBindingToDependency)
    (hdMoonray_lightToPrimvars)
    (hdMoonray_materialBindingsToDependency)
);

HdDataSourceBaseHandle
fieldDependency(const HdDataSourceBaseHandle& pathDs)
{
    static const HdLocatorDataSourceHandle dependedOn =
        HdRetainedTypedSampledDataSource<HdDataSourceLocator>::New(
            HdVolumeFieldSchema::GetDefaultLocator());
    static const HdLocatorDataSourceHandle affected =
        HdRetainedTypedSampledDataSource<HdDataSourceLocator>::New(
            HdVolumeFieldBindingSchema::GetDefaultLocator());

    return HdDependencySchema::Builder()
        .SetDependedOnPrimPath(HdPathDataSource::Cast(pathDs))
        .SetDependedOnDataSourceLocator(dependedOn)
        .SetAffectedDataSourceLocator(affected)
        .Build();
}

// The forwarding scene index only recomputes a prim's dependencies when its
// __dependencies are dirtied, so rebinding a volume to other fields has to
// dirty them.
HdContainerDataSourceHandle
bindingDependency()
{
    static const HdLocatorDataSourceHandle dependedOn =
        HdRetainedTypedSampledDataSource<HdDataSourceLocator>::New(
            HdVolumeFieldBindingSchema::GetDefaultLocator());
    static const HdLocatorDataSourceHandle affected =
        HdRetainedTypedSampledDataSource<HdDataSourceLocator>::New(
            HdDependenciesSchema::GetDefaultLocator());
    static const HdContainerDataSourceHandle dependency =
        HdRetainedContainerDataSource::New(
            _tokens->hdMoonray_volumeFieldBindingToDependency,
            HdDependencySchema::Builder()
                .SetDependedOnDataSourceLocator(dependedOn)
                .SetAffectedDataSourceLocator(affected)
                .Build());
    return dependency;
}

HdLocatorDataSourceHandle
locatorDataSource(const HdDataSourceLocator& locator)
{
    return HdRetainedTypedSampledDataSource<HdDataSourceLocator>::New(locator);
}

// A mesh or volume with LightAPI reads its light inputs, and the emission of its material, when
// its primvars are dirty: no rprim dirty bit stands for its light or its material's network.
class GeometryLightPrimDataSource final : public HdContainerDataSource
{
public:
    HD_DECLARE_DATASOURCE(GeometryLightPrimDataSource);

    TfTokenVector GetNames() override
    {
        TfTokenVector names = mInput->GetNames();
        if (std::find(names.begin(), names.end(), HdDependenciesSchema::GetSchemaToken()) ==
            names.end()) {
            names.push_back(HdDependenciesSchema::GetSchemaToken());
        }
        return names;
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        if (name != HdDependenciesSchema::GetSchemaToken()) {
            return mInput->Get(name);
        }

        static const HdLocatorDataSourceHandle primvars =
            locatorDataSource(HdPrimvarsSchema::GetDefaultLocator());
        static const HdLocatorDataSourceHandle light =
            locatorDataSource(HdLightSchema::GetDefaultLocator());
        static const HdLocatorDataSourceHandle material =
            locatorDataSource(HdMaterialSchema::GetDefaultLocator());
        static const HdLocatorDataSourceHandle bindings =
            locatorDataSource(HdMaterialBindingsSchema::GetDefaultLocator());
        static const HdLocatorDataSourceHandle dependencies =
            locatorDataSource(HdDependenciesSchema::GetDefaultLocator());

        TfTokenVector names = {
            _tokens->hdMoonray_lightToPrimvars,
            _tokens->hdMoonray_materialBindingsToDependency };
        std::vector<HdDataSourceBaseHandle> values = {
            HdDependencySchema::Builder()
                .SetDependedOnDataSourceLocator(light)
                .SetAffectedDataSourceLocator(primvars)
                .Build(),
            // the forwarding scene index only recomputes a prim's dependencies when its
            // __dependencies are dirtied
            HdDependencySchema::Builder()
                .SetDependedOnDataSourceLocator(bindings)
                .SetAffectedDataSourceLocator(dependencies)
                .Build() };

        if (HdContainerDataSourceHandle purposes =
                HdMaterialBindingsSchema::GetFromParent(mInput).GetContainer()) {
            for (const TfToken& purpose : purposes->GetNames()) {
                HdMaterialBindingSchema binding(HdContainerDataSource::Cast(purposes->Get(purpose)));
                HdPathDataSourceHandle path = binding.GetPath();
                if (not path) continue;
                names.push_back(TfToken("hdMoonray_lightMaterial_" + purpose.GetString()));
                values.push_back(HdDependencySchema::Builder()
                    .SetDependedOnPrimPath(path)
                    .SetDependedOnDataSourceLocator(material)
                    .SetAffectedDataSourceLocator(primvars)
                    .Build());
            }
        }

        return HdOverlayContainerDataSource::New(
            HdDependenciesSchema::GetFromParent(mInput).GetContainer(),
            HdRetainedContainerDataSource::New(names.size(), names.data(), values.data()));
    }

private:
    GeometryLightPrimDataSource(const HdContainerDataSourceHandle& input) : mInput(input) {}

    const HdContainerDataSourceHandle mInput;
};

class VolumePrimDataSource final : public HdContainerDataSource
{
public:
    HD_DECLARE_DATASOURCE(VolumePrimDataSource);

    TfTokenVector GetNames() override
    {
        TfTokenVector names = mInput->GetNames();
        if (std::find(names.begin(), names.end(), HdDependenciesSchema::GetSchemaToken()) ==
            names.end()) {
            names.push_back(HdDependenciesSchema::GetSchemaToken());
        }
        return names;
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        if (name != HdDependenciesSchema::GetSchemaToken()) {
            return mInput->Get(name);
        }
        const HdContainerDataSourceHandle fields = HdMapContainerDataSource::New(
            fieldDependency, HdVolumeFieldBindingSchema::GetFromParent(mInput).GetContainer());
        return HdOverlayContainerDataSource::New(
            HdDependenciesSchema::GetFromParent(mInput).GetContainer(), fields, bindingDependency());
    }

private:
    VolumePrimDataSource(const HdContainerDataSourceHandle& input) : mInput(input) {}

    const HdContainerDataSourceHandle mInput;
};

// Passes its input through and sends no notices of its own.
class PassThroughSceneIndex : public HdSingleInputFilteringSceneIndexBase
{
public:
    HdSceneIndexPrim GetPrim(const SdfPath& primPath) const override
    {
        return _GetInputSceneIndex()->GetPrim(primPath);
    }

    SdfPathVector GetChildPrimPaths(const SdfPath& primPath) const override
    {
        return _GetInputSceneIndex()->GetChildPrimPaths(primPath);
    }

protected:
    PassThroughSceneIndex(const HdSceneIndexBaseRefPtr& input)
        : HdSingleInputFilteringSceneIndexBase(input) {}

    void _PrimsAdded(const HdSceneIndexBase&,
                     const HdSceneIndexObserver::AddedPrimEntries& entries) override
    {
        _SendPrimsAdded(entries);
    }

    void _PrimsRemoved(const HdSceneIndexBase&,
                       const HdSceneIndexObserver::RemovedPrimEntries& entries) override
    {
        _SendPrimsRemoved(entries);
    }

    void _PrimsDirtied(const HdSceneIndexBase&,
                       const HdSceneIndexObserver::DirtiedPrimEntries& entries) override
    {
        _SendPrimsDirtied(entries);
    }
};

TF_DECLARE_REF_PTRS(DependencySceneIndex);

// Declares, on each volume, a dependency on every field bound to it, and on each mesh or volume
// with LightAPI, the dependencies of GeometryLightPrimDataSource.
class DependencySceneIndex final : public PassThroughSceneIndex
{
public:
    static DependencySceneIndexRefPtr New(const HdSceneIndexBaseRefPtr& input)
    {
        return TfCreateRefPtr(new DependencySceneIndex(input));
    }

    HdSceneIndexPrim GetPrim(const SdfPath& primPath) const override
    {
        HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(primPath);
        if (not prim.dataSource) return prim;
        if ((prim.primType == HdPrimTypeTokens->mesh || prim.primType == HdPrimTypeTokens->volume) &&
            HdLightSchema::GetFromParent(prim.dataSource)) {
            prim.dataSource = GeometryLightPrimDataSource::New(prim.dataSource);
        }
        if (prim.primType == HdPrimTypeTokens->volume) {
            prim.dataSource = VolumePrimDataSource::New(prim.dataSource);
        }
        return prim;
    }

private:
    DependencySceneIndex(const HdSceneIndexBaseRefPtr& input) : PassThroughSceneIndex(input)
    {
        SetDisplayName("hdMoonray: declare volume field and geometry light dependencies");
    }
};

TF_DECLARE_REF_PTRS(ResyncSceneIndex);

class ResyncSceneIndex final : public PassThroughSceneIndex
{
public:
    static ResyncSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr& input)
    {
        return TfCreateRefPtr(new ResyncSceneIndex(input));
    }

    void dirtyPrims(const HdSceneIndexObserver::DirtiedPrimEntries& entries)
    {
        _SendPrimsDirtied(entries);
    }

private:
    ResyncSceneIndex(const HdSceneIndexBaseRefPtr& input) : PassThroughSceneIndex(input)
    {
        SetDisplayName("hdMoonray: resync prims on render setting changes");
    }
};

// Searches sceneIndex and every filter feeding it.
ResyncSceneIndex*
findResyncSceneIndex(const HdSceneIndexBaseRefPtr& sceneIndex)
{
    std::vector<HdSceneIndexBaseRefPtr> pending = {sceneIndex};
    while (not pending.empty()) {
        const HdSceneIndexBaseRefPtr current = pending.back();
        pending.pop_back();
        if (auto* resync = dynamic_cast<ResyncSceneIndex*>(get_pointer(current))) {
            return resync;
        }
        if (auto* filtering = dynamic_cast<HdFilteringSceneIndexBase*>(get_pointer(current))) {
            for (const HdSceneIndexBaseRefPtr& input : filtering->GetInputScenes()) {
                pending.push_back(input);
            }
        }
    }
    return nullptr;
}

}

namespace hdMoonray {

void
registerSceneIndices(const std::string& rendererDisplayName)
{
    HdSceneIndexPluginRegistry& registry = HdSceneIndexPluginRegistry::GetInstance();

    registry.RegisterSceneIndexForRenderer(
        rendererDisplayName,
        [](const std::string&, const HdSceneIndexBaseRefPtr& inputScene,
           const HdContainerDataSourceHandle&) -> HdSceneIndexBaseRefPtr {
            return DependencySceneIndex::New(inputScene);
        },
        nullptr,
        900,
        HdSceneIndexPluginRegistry::InsertionOrderAtStart);

    // downstream of the scene index declaring the dependencies
    registry.RegisterSceneIndexForRenderer(
        rendererDisplayName,
        [](const std::string&, const HdSceneIndexBaseRefPtr& inputScene,
           const HdContainerDataSourceHandle&) -> HdSceneIndexBaseRefPtr {
            return HdDependencyForwardingSceneIndex::New(inputScene);
        },
        nullptr,
        1000,
        HdSceneIndexPluginRegistry::InsertionOrderAtEnd);

    registry.RegisterSceneIndexForRenderer(
        rendererDisplayName,
        [](const std::string&, const HdSceneIndexBaseRefPtr& inputScene,
           const HdContainerDataSourceHandle&) -> HdSceneIndexBaseRefPtr {
            return ResyncSceneIndex::New(inputScene);
        },
        nullptr,
        1000,
        HdSceneIndexPluginRegistry::InsertionOrderAtEnd);
}

void
dirtyPrims(HdRenderIndex& index, const HdSceneIndexObserver::DirtiedPrimEntries& entries)
{
    if (entries.empty()) return;
    const HdSceneIndexBaseRefPtr terminal = index.GetTerminalSceneIndex();
    if (not terminal) return;
    ResyncSceneIndex* resync = findResyncSceneIndex(terminal);
    if (not TF_VERIFY(resync, "No hdMoonray resync scene index feeds the render index")) return;
    if (not TF_VERIFY(not index.IsSyncAllInProgress())) return;
    resync->dirtyPrims(entries);
}

}
