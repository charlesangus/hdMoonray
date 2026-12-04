// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

// Stands in for Natron's Global/Macros.h, which the vendored HydraDeepBuffer.h includes: the struct must be
// declared in Natron's namespace for Natron to recognise the VtValue that GetResource() returns.
#pragma once

#define NATRON_NAMESPACE Natron
#define NATRON_NAMESPACE_ENTER namespace NATRON_NAMESPACE {
#define NATRON_NAMESPACE_EXIT }
