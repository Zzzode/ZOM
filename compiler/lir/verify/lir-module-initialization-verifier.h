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
// See the License for the specific language governing permissions and limitations
// under the License.

#pragma once

#include "compiler/lir/verify/lir-verifier.h"
#include "zc/core/map.h"
#include "zc/core/string.h"

namespace zomlang::compiler::lir::detail {

bool isModuleInitializerSymbolName(zc::StringPtr name) noexcept;

zc::Maybe<LirVerificationFinding> verifyModuleInitialization(const Module& module) noexcept;

zc::Maybe<LirVerificationFinding> verifyModuleInitializerExternalSymbol(
    const ExternalSymbol& declaration, zc::HashSet<zc::StringPtr>& symbols) noexcept;

zc::Maybe<LirVerificationFinding> verifyGlobalStoreStatement(
    const Function& function, const Statement& statement, zc::ArrayPtr<const GlobalData> globals,
    uint32_t functionIndex, uint32_t blockOrdinal, uint32_t statementIndex) noexcept;

bool validGlobalGeometry(uint32_t sizeBytes, uint32_t alignmentBytes) noexcept;

bool isSourceGlobalSymbol(zc::StringPtr name) noexcept;

}  // namespace zomlang::compiler::lir::detail
