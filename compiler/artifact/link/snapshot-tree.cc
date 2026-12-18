// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include "compiler/artifact/link/snapshot-tree.h"

#include "compiler/artifact/link/link-publication-internal.h"
#include "zc/core/debug.h"
#include "zc/core/exception.h"
#include "zc/core/filesystem.h"

#if defined(__linux__) || defined(__APPLE__)
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zomlang::compiler::artifact {

namespace {

TreeCleanupOutcome treeRemoved() {
  return TreeCleanupOutcome{true, CleanupFailureKind::ContentRemovalFailed};
}
TreeCleanupOutcome cleanupFailed(CleanupFailureKind kind) {
  return TreeCleanupOutcome{false, kind};
}

}  // namespace

TreeCleanupOutcome removeSnapshotTree(
    const zc::Directory& parentDir, const zc::Directory& snapshotDir, zc::StringPtr leafName,
    const zc::Maybe<StableDirectoryIdentity>& capturedIdentity) noexcept {
#if defined(__linux__) || defined(__APPLE__)
  TreeCleanupOutcome outcome = cleanupFailed(CleanupFailureKind::ContentRemovalFailed);
  bool topLevelRemovalAttempted = false;
  auto exception = zc::runCatchingExceptions([&]() {
    // Never sweep a fixed publication-recovery claim slot: a concurrent recovery
    // of the same token may have renamed a competitor into it under this same
    // root inode and not yet proved ownership. Skipping it retains that in-flight
    // evidence; the caller then reports a retriable debt because the root is not
    // empty. This follows the existing unified-root trust boundary (a private
    // root plus a trusted same-UID principal), not a claim of protection against
    // a hostile same-UID owner.
    bool retainedFixedSlot = false;
    auto removeContents = [&]() -> bool {
      for (const zc::String& name : snapshotDir.listNames()) {
        zc::StringPtr text(name);
        if (text == detail::kExecutableQuarantineSlot || text == detail::kManifestQuarantineSlot) {
          retainedFixedSlot = true;
          continue;
        }
        if (!snapshotDir.tryRemove(zc::Path(name))) { return false; }
      }
      return true;
    };

    if (capturedIdentity == zc::none) {
      if (removeContents()) { outcome = cleanupFailed(CleanupFailureKind::IdentityUnavailable); }
      return;
    }
    zc::Maybe<int> parentFdMaybe = parentDir.getFd();
    if (parentFdMaybe == zc::none) {
      if (removeContents()) { outcome = cleanupFailed(CleanupFailureKind::IdentityUnavailable); }
      return;
    }

    const int parentFd = ZC_REQUIRE_NONNULL(parentFdMaybe);
    const StableDirectoryIdentity& expected = ZC_REQUIRE_NONNULL(capturedIdentity);
    zc::String source = zc::heapString(leafName);
    zc::String quarantine = zc::str(leafName, ".cleanup");

    const int renameError = detail::renameExclusive(parentFd, source, parentFd, quarantine);
    if (renameError != 0) {
      if (renameError == ENOENT) {
        // Another worker (a concurrent recovery of the same token) renamed the
        // root away. Sweep this inode's contents through the held capability, but
        // if a fixed claim slot remains the tree is not empty: retain it as a
        // retriable debt so that recovery can finish rather than reporting the
        // tree removed.
        if (!removeContents()) {
          outcome = cleanupFailed(CleanupFailureKind::ContentRemovalFailed);
        } else if (retainedFixedSlot) {
          outcome = cleanupFailed(CleanupFailureKind::TopLevelRemovalFailed);
        } else {
          outcome = treeRemoved();
        }
        return;
      }
      outcome = cleanupFailed(CleanupFailureKind::TopLevelRemovalFailed);
      return;
    }

    struct stat claimed;
    const bool identityMatches =
        ::fstatat(parentFd, quarantine.cStr(), &claimed, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISDIR(claimed.st_mode) &&
        expected.matches(static_cast<uint64_t>(claimed.st_dev),
                         static_cast<uint64_t>(claimed.st_ino));
    if (!identityMatches) {
      // The claimed entry is not our exact root. Restore it and retain: this
      // branch performs no content removal at all, so a competitor's directory is
      // never emptied on an identity mismatch.
      (void)detail::renameExclusive(parentFd, quarantine, parentFd, source);
      outcome = cleanupFailed(CleanupFailureKind::IdentityMismatch);
      return;
    }

    if (!removeContents()) {
      outcome = cleanupFailed(CleanupFailureKind::ContentRemovalFailed);
      return;
    }
    topLevelRemovalAttempted = true;
    // A retained fixed claim slot leaves the root non-empty: report a retriable
    // debt without attempting removal (a recursive tryRemove would delete the
    // recovery's in-flight slot). Otherwise remove the now-empty root through the
    // held capability, which keeps this on the fault-injectable path.
    if (retainedFixedSlot) {
      outcome = cleanupFailed(CleanupFailureKind::TopLevelRemovalFailed);
      return;
    }
    if (!parentDir.tryRemove(zc::Path(quarantine))) {
      outcome = cleanupFailed(CleanupFailureKind::TopLevelRemovalFailed);
      return;
    }
    outcome = treeRemoved();
  });
  if (exception != zc::none) {
    return cleanupFailed(topLevelRemovalAttempted ? CleanupFailureKind::TopLevelRemovalFailed
                                                  : CleanupFailureKind::ContentRemovalFailed);
  }
  return outcome;
#else
  (void)parentDir;
  (void)snapshotDir;
  (void)leafName;
  (void)capturedIdentity;
  return cleanupFailed(CleanupFailureKind::ContentRemovalFailed);
#endif
}

}  // namespace zomlang::compiler::artifact
