// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/hir/hir-module.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::hir::detail {

inline void append(zc::Vector<char>& output, zc::StringPtr text) { output.addAll(text); }

inline void appendDigest(zc::Vector<char>& output, const identity::Sha256Digest& digest) {
  append(output, zc::encodeHex(digest.bytes()));
}

inline void appendInterfaceRevision(
    zc::Vector<char>& output,
    const checker::module_interface::ImportedInterfaceRevision& revision) {
  append(output, "user:"_zc);
  appendDigest(output, revision.variant().value.digest());
}

zc::Maybe<zc::String> dumpHirNodes(const VerifiedHirModule& hir,
                                   const checker::CheckerIdentityAuthority& identities,
                                   const type::SemanticTypeStore& types, zc::Vector<char>&& output);

bool dumpHirMatchAndArrays(const VerifiedHirModule& hir,
                           const checker::CheckerIdentityAuthority& identities,
                           const type::SemanticTypeStore& types, zc::Vector<char>& output);

}  // namespace zomlang::compiler::hir::detail
