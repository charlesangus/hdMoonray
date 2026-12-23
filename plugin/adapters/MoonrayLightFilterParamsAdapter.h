// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "pxr/pxr.h"

#include "pxr/usdImaging/usdImaging/apiSchemaAdapter.h"

PXR_NAMESPACE_OPEN_SCOPE

// Scene-index support for light filter parameters. The stock light filter
// adapter provides no "light" container, so render delegates reading
// GetLightParamValue on a light filter get nothing. This adapter is keyless
// (it applies to every prim) rather than a prim adapter for LightFilter,
// because usdImaging has no precedence between two prim adapters registered
// for the same prim type: whichever is discovered last wins.
class MoonrayLightFilterParamsAdapter : public UsdImagingAPISchemaAdapter {
public:
    using BaseAdapter = UsdImagingAPISchemaAdapter;

    ~MoonrayLightFilterParamsAdapter() override;

    HdContainerDataSourceHandle GetImagingSubprimData(
            UsdPrim const& prim,
            TfToken const& subprim,
            TfToken const& appliedInstanceName,
            const UsdImagingDataSourceStageGlobals &stageGlobals) override;

    HdDataSourceLocatorSet InvalidateImagingSubprim(
            UsdPrim const& prim,
            TfToken const& subprim,
            TfToken const& appliedInstanceName,
            TfTokenVector const& properties,
            UsdImagingPropertyInvalidationType invalidationType) override;
};

PXR_NAMESPACE_CLOSE_SCOPE
