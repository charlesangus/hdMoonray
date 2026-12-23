// SPDX-License-Identifier: Apache-2.0

#include "MoonrayLightFilterParamsAdapter.h"

#include "pxr/usdImaging/usdImaging/dataSourceAttribute.h"
#include "pxr/usdImaging/usdImaging/dataSourceStageGlobals.h"
#include "pxr/usdImaging/usdImaging/primAdapter.h"

#include "pxr/usd/usd/attribute.h"
#include "pxr/usd/usd/prim.h"
#include "pxr/usd/usd/property.h"
#include "pxr/usd/usd/relationship.h"
#include "pxr/usd/usdLux/lightFilter.h"

#include "pxr/imaging/hd/dataSource.h"
#include "pxr/imaging/hd/lightSchema.h"
#include "pxr/imaging/hd/retainedDataSource.h"

#include "pxr/base/tf/stringUtils.h"
#include "pxr/base/tf/type.h"

PXR_NAMESPACE_OPEN_SCOPE

namespace {

const TfToken projectorToken("moonray:projector");
const TfToken combineFiltersToken("moonray:light_filters");

bool
isParamProperty(const std::string& name)
{
    return TfStringStartsWith(name, "moonray:") || TfStringStartsWith(name, "inputs:");
}

class LightFilterParamsDataSource final : public HdContainerDataSource
{
public:
    HD_DECLARE_DATASOURCE(LightFilterParamsDataSource);

    TfTokenVector
    GetNames() override
    {
        TfTokenVector names;
        for (const UsdProperty& property : mPrim.GetProperties()) {
            if (isParamProperty(property.GetName().GetString())) {
                names.push_back(property.GetName());
            }
        }
        return names;
    }

    HdDataSourceBaseHandle
    Get(const TfToken& name) override
    {
        if (name == projectorToken || name == combineFiltersToken) {
            if (UsdRelationship rel = mPrim.GetRelationship(name)) {
                SdfPathVector targets;
                if (!rel.GetForwardedTargets(&targets) || targets.empty()) {
                    return nullptr;
                }
                if (name == projectorToken) {
                    return HdRetainedTypedSampledDataSource<SdfPath>::New(targets.front());
                }
                return HdRetainedTypedSampledDataSource<SdfPathVector>::New(targets);
            }
        }

        if (UsdAttribute attr = UsdImagingPrimAdapter::LookupLightParamAttribute(mPrim, name)) {
            return UsdImagingDataSourceAttributeNew(
                attr,
                mStageGlobals,
                mPrim.GetPath(),
                HdLightSchema::GetDefaultLocator().Append(name));
        }

        return nullptr;
    }

private:
    LightFilterParamsDataSource(const UsdPrim& prim,
                                const UsdImagingDataSourceStageGlobals& stageGlobals)
        : mPrim(prim)
        , mStageGlobals(stageGlobals)
    {
    }

    UsdPrim mPrim;
    const UsdImagingDataSourceStageGlobals& mStageGlobals;
};

bool
servesPrim(UsdPrim const& prim, TfToken const& subprim, TfToken const& appliedInstanceName)
{
    return subprim.IsEmpty() && appliedInstanceName.IsEmpty() && prim && prim.IsA<UsdLuxLightFilter>();
}

}

TF_REGISTRY_FUNCTION(TfType)
{
    using Adapter = MoonrayLightFilterParamsAdapter;
    TfType t = TfType::Define<Adapter, TfType::Bases<Adapter::BaseAdapter> >();
    t.SetFactory< UsdImagingAPISchemaAdapterFactory<Adapter> >();
}

MoonrayLightFilterParamsAdapter::~MoonrayLightFilterParamsAdapter()
{
}

HdContainerDataSourceHandle
MoonrayLightFilterParamsAdapter::GetImagingSubprimData(
        UsdPrim const& prim,
        TfToken const& subprim,
        TfToken const& appliedInstanceName,
        const UsdImagingDataSourceStageGlobals &stageGlobals)
{
    if (!servesPrim(prim, subprim, appliedInstanceName)) {
        return nullptr;
    }

    return HdRetainedContainerDataSource::New(
        HdLightSchemaTokens->light,
        LightFilterParamsDataSource::New(prim, stageGlobals));
}

HdDataSourceLocatorSet
MoonrayLightFilterParamsAdapter::InvalidateImagingSubprim(
        UsdPrim const& prim,
        TfToken const& subprim,
        TfToken const& appliedInstanceName,
        TfTokenVector const& properties,
        UsdImagingPropertyInvalidationType)
{
    HdDataSourceLocatorSet result;
    if (!servesPrim(prim, subprim, appliedInstanceName)) {
        return result;
    }

    for (const TfToken& propertyName : properties) {
        if (isParamProperty(propertyName.GetString())) {
            result.insert(HdLightSchema::GetDefaultLocator());
            break;
        }
    }

    return result;
}

PXR_NAMESPACE_CLOSE_SCOPE
