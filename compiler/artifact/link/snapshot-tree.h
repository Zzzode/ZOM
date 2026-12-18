// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#pragma once

#include "compiler/artifact/link/invoke-linker.h"

namespace zomlang::compiler::artifact {

/// \brief The outcome of an attempt to remove a transaction-private snapshot
///        tree. On a non-removed result the caller records a cleanup obligation
///        with the mapped kind.
struct TreeCleanupOutcome final {
  bool removed;
  CleanupFailureKind failureKind;  // Valid only when !removed.
};

/// \brief Removes the transaction-private snapshot tree through an atomic
///        claim. The top-level entry is first moved without replacement to a
///        token-derived quarantine name in the held parent directory. Only an
///        entry whose identity matches the directory capability is cleaned; a
///        competitor captured at the source path is restored with another
///        no-replace rename, or retained in quarantine when restoration loses a
///        race. Once the exact directory is claimed, its contents are removed
///        through the held capability and the private quarantine name is
///        removed.
TreeCleanupOutcome removeSnapshotTree(
    const zc::Directory& parentDir, const zc::Directory& snapshotDir, zc::StringPtr leafName,
    const zc::Maybe<StableDirectoryIdentity>& capturedIdentity) noexcept;

}  // namespace zomlang::compiler::artifact
