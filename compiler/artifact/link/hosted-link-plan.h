// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#pragma once

#include <cstdint>

#include "compiler/artifact/link/link-plan-codec.h"
#include "compiler/target/target-registry.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/filesystem.h"
#include "zc/core/string.h"

namespace zomlang::compiler::artifact {

/// \brief One verified module object input for a hosted executable link.
///
/// `name` is a canonical, filesystem-safe ASCII module stem without path
/// separators. Multiple module objects must have distinct names; a single
/// module object retains the historical `module.o` staging name.
struct HostedModuleObject final {
  zc::String name;
  zc::ArrayPtr<const uint8_t> bytes;
};

/// \brief Builds the unverified hosted executable link request from runtime assets.
///
/// Stages `entryObject`, every module object, and `runtimeArchive` under
/// `outputRoot` in `outputDirectory`, projects `requiredRuntimeSymbols` from
/// their target-independent LIR spelling into the target symbol-table spelling,
/// ensures `__zom_runtime_exit` is required, sorts the required symbol set in
/// ASCII order, and constructs the inspection profile and link request used by
/// the hosted `zomc run` publication path. A single module object is staged as
/// `module.o`; multiple module objects are staged as `module.<name>.o` in the
/// given order.
///
/// \param closure The discovered host toolchain closure.
/// \param target The verified target specification.
/// \param outputRoot The normalized absolute transaction output root.
/// \param entryObject The hosted runtime entry object bytes (`entry.o`).
/// \param moduleObjects The emitted module object bytes in canonical order.
/// \param runtimeArchive The runtime archive bytes (`libruntime.a`).
/// \param requiredRuntimeSymbols Runtime symbols referenced by the modules, in
///        target-independent spelling.
/// \param outputDirectory The writable directory bound to `outputRoot`.
/// \return The unverified link request, or none when the execution profile is
///         unavailable, an input is invalid, or staging fails.
ZC_NODISCARD zc::Maybe<ExecutableLinkRequest> makeHostedExecutableLinkRequest(
    ToolchainClosureRecord&& closure, const target::CanonicalTargetSpec& target,
    zc::StringPtr outputRoot, zc::ArrayPtr<const uint8_t> entryObject,
    zc::ArrayPtr<const HostedModuleObject> moduleObjects,
    zc::ArrayPtr<const uint8_t> runtimeArchive,
    zc::ArrayPtr<const zc::String> requiredRuntimeSymbols, const zc::Directory& outputDirectory);

}  // namespace zomlang::compiler::artifact
