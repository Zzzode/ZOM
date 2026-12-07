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

#include "compiler/artifact/link/invoke-linker.h"
//
#include "compiler/artifact/link/invoke-linker-internal.h"
#include "compiler/artifact/link/link-publication-internal.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/identity/diagnostics/identity-invariant.h"
#include "compiler/identity/semantic/context-fingerprint.h"
#include "zc/core/debug.h"
#include "zc/core/exception.h"
#include "zc/core/io.h"
#include "zc/core/subprocess.h"
#include "zc/core/vector.h"

#if defined(__linux__) || defined(__APPLE__)
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#else
#include <stdlib.h>
#endif
#define ZOM_LINK_SNAPSHOT_SUPPORTED 1
#else
#define ZOM_LINK_SNAPSHOT_SUPPORTED 0
#endif

namespace zomlang::compiler::artifact {

namespace {

// The fixed name prefix of a transaction-private snapshot directory. The
// unpredictable part is the hex transaction id that follows; the prefix only
// aids human inspection. The obligation record derives the same path from this
// prefix plus the typed token, so there is a single path formula.
constexpr zc::StringPtr kSnapshotDirPrefix = ".zomlink-"_zc;

// The fixed leaf name of the linker output inside the transaction root. RFC 0043
// D4: the driver's `-o` names `<root>/output-candidate`, never a public final
// path; the D1 publication step renames this into the plan's final output.
constexpr zc::StringPtr kOutputCandidateName = "output-candidate"_zc;

// The session context bound to a linker-invocation rejection. Like the other
// RFC 0043 link phases, LinkerInvocation is session-owned, so the fact carries
// the session fingerprint and never needs module/definition identity expansion.
identity::ContextFingerprint linkerInvocationSessionContext() {
  auto digest = identity::sha256("zom.linker-invocation"_zc.asBytes());
  ZC_IREQUIRE(digest != zc::none, "linker-invocation session digest must compute");
  return identity::ContextFingerprint::fromCanonicalDigest(ZC_REQUIRE_NONNULL(digest));
}

// A resolver that expands nothing: a session-owned fact is admitted without any
// module/definition/instance expansion, so this is never invoked.
class UnusedIdentityResolver final : public ir::IrFailureIdentityResolver {
public:
  ir::ExpandedIrIdentityResult expand(identity::ModuleId) const override {
    return rejected(identity::IdentityAllocationPhase::Module);
  }
  ir::ExpandedIrIdentityResult expand(identity::DefId) const override {
    return rejected(identity::IdentityAllocationPhase::Definition);
  }
  ir::ExpandedIrIdentityResult expand(ir::InstanceId) const override {
    return rejected(identity::IdentityAllocationPhase::Definition);
  }

private:
  static ir::ExpandedIrIdentityResult rejected(identity::IdentityAllocationPhase phase) {
    zc::Maybe<zc::Array<uint8_t>> noKey;
    zc::Maybe<identity::UnbrandedSourceRange> noRange;
    auto invariant = identity::IdentityInvariant::from(
        identity::IdentityInvariantKind::InvalidHandle, phase, zc::mv(noKey), zc::mv(noRange),
        identity::IdentityApiSite::HandleLookup, 0);
    ZC_IF_SOME(value, invariant) { return ir::RejectedIrIdentityValue{zc::mv(value)}; }
    ZC_UNREACHABLE
  }
};

// Builds a single session-owned LinkerInvocation rejection with `kind`, carrying
// a `Backend { operation: InvokeLinker }` site as RFC 0043 requires for every
// linker-process failure. Per the RFC failure table, `OutputCreationFailed` is a
// CapabilityRejected row (a spawn failure, nonzero exit, or missing/empty
// output - the requested link output could not be produced) and the invariant
// kinds (InputRevisionMismatch / InvalidFact / CanonicalCodecMismatch) are
// IrInvariantRejected rows. The failure fact is independent of the verified
// value type, so the rejection is produced for any `ir::IrOperationResult<T>`.
template <typename T>
ir::IrOperationResult<T> rejectLinkerInvocation(ir::IrFailureKind kind, uint32_t ordinal) {
  UnusedIdentityResolver resolver;
  auto fallback = ir::IrFailureFallbackContext::from(
      ir::IrFailurePhase::LinkerInvocation,
      ir::IrFailureOwner::session(linkerInvocationSessionContext().clone()));
  ZC_IREQUIRE(fallback != zc::none, "Linker invocation failure fallback must be legal");
  const bool capability = kind == ir::IrFailureKind::OutputCreationFailed;
  const auto branch = capability ? ir::IrRejectedBranch::CapabilityRejected
                                 : ir::IrRejectedBranch::IrInvariantRejected;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> noPath;
  // Every linker-process failure carries a Backend { InvokeLinker } site.
  zc::Maybe<ir::IrFailureSite> site =
      ir::IrFailureSite::backend(zc::none, ir::BackendOperation::InvokeLinker);
  auto descriptor = ir::IrFailureDescriptor::decoded(
      branch, ir::IrFailurePhase::LinkerInvocation, kind,
      ir::IrFailureOwner::session(linkerInvocationSessionContext().clone()), zc::mv(site),
      ir::IrFailureDetail::none(), zc::mv(noSpan), zc::mv(noPath), ordinal);
  ZC_IF_SOME(context, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), context, resolver);
    ZC_IREQUIRE(admitted.is<ir::AcceptedIrFailureDescriptor>(),
                "Session-owned linker invocation rejection must admit without expansion");
    if (capability) {
      zc::Vector<ir::IrFailureFact> facts;
      facts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
      auto sorted = ir::SortedCapabilityFailureFacts::from(zc::mv(facts));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<T>::capabilityRejected(zc::mv(values));
      }
      ZC_UNREACHABLE
    }
    zc::Vector<ir::IrFailureFact> facts;
    facts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto sorted = ir::SortedIrInvariantFailureFacts::from(zc::mv(facts));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<T>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

// Re-maps a PreparedLinkInputs rejection into a LinkedOutputCandidate-typed
// result, preserving the branch (the fact family is identical for both value
// types). Consumes `preparedResult`, which must be a rejection.
ir::IrOperationResult<LinkedOutputCandidate> remapPreparedRejection(
    ir::IrOperationResult<PreparedLinkInputs>&& preparedResult) {
  if (preparedResult.isCapabilityRejected()) {
    return ir::IrOperationResult<LinkedOutputCandidate>::capabilityRejected(
        zc::mv(preparedResult).takeCapabilityFailures());
  }
  return ir::IrOperationResult<LinkedOutputCandidate>::irInvariantRejected(
      zc::mv(preparedResult).takeInvariantFailures());
}

#if ZOM_LINK_SNAPSHOT_SUPPORTED

// Opens an absolute path under `root`, returning its bytes, or none if absent.
// A read fault (for example from a fault-injecting wrapper) propagates as an
// exception, which the caller's catcher turns into a rejection.
zc::Maybe<zc::Array<zc::byte>> tryReadAbsolute(const zc::ReadableDirectory& root,
                                               zc::StringPtr absolutePath) {
  if (absolutePath.size() < 2 || absolutePath[0] != '/') { return zc::none; }
  ZC_IF_SOME(file, root.tryOpenFile(zc::Path::parse(absolutePath.slice(1)))) {
    return file->readAllBytes();
  }
  return zc::none;
}

// Interprets a byte sequence as one argv token, or none when empty or carrying
// an interior NUL (which cannot survive a C-string argv token).
zc::Maybe<zc::String> bytesToArgument(zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() == 0) { return zc::none; }
  for (uint8_t b : bytes) {
    if (b == 0) { return zc::none; }
  }
  return zc::heapString(reinterpret_cast<const char*>(bytes.begin()), bytes.size());
}

// Returns the parent directory of a normalized absolute file path, or none when
// the path is not a normalized absolute path. "/name" yields "/". The path is
// treated as an opaque POSIX string, matching the link-plan path contract.
zc::Maybe<zc::String> parentDirectory(zc::StringPtr path) {
  if (path.size() == 0 || path[0] != '/') { return zc::none; }
  size_t lastSlash = 0;
  bool found = false;
  for (size_t index = 1; index < path.size(); ++index) {
    if (path[index] == '/') {
      lastSlash = index;
      found = true;
    }
  }
  if (!found) { return zc::str("/"); }
  return zc::heapString(path.cStr(), lastSlash);
}

// Joins an absolute directory path with a child name, collapsing the root case
// so "/" + "x" is "/x" rather than "//x".
zc::String joinPath(zc::StringPtr directory, zc::StringPtr child) {
  if (directory == "/"_zc) { return zc::str("/", child); }
  return zc::str(directory, "/", child);
}

// The transaction directory's leaf name: the shared single formula for the
// private directory that `prepare` creates and the obligation record derives.
zc::String snapshotDirName(const SnapshotTransactionId& token) {
  return zc::str(kSnapshotDirPrefix, token.toHex());
}

// The absolute snapshot-directory path for a transaction.
zc::String snapshotTreePath(zc::StringPtr outputParent, const SnapshotTransactionId& token) {
  return joinPath(outputParent, snapshotDirName(token));
}

// Verifies `bytes` against a recorded digest and byte count.
bool bytesMatch(zc::ArrayPtr<const zc::byte> bytes, const identity::Sha256Digest& digest,
                uint64_t byteCount) {
  if (bytes.size() != byteCount) { return false; }
  zc::Maybe<identity::Sha256Digest> computed = identity::sha256(bytes.asBytes());
  ZC_IF_SOME(value, computed) { return value == digest; }
  return false;
}

// One input to snapshot: its source absolute path, the plan's recorded digest
// and byte count, the snapshot file name, and whether it must be executable.
struct SnapshotPlan {
  zc::String sourcePath;
  identity::Sha256Digest digest;
  uint64_t byteCount;
  zc::String snapshotName;
  bool executable;
};

// The outcome of an attempt to remove a transaction-private snapshot tree. On a
// non-Removed result the caller records a cleanup obligation with the mapped
// kind.
struct TreeCleanupOutcome {
  bool removed;
  CleanupFailureKind failureKind;  // Valid only when !removed.
};

TreeCleanupOutcome treeRemoved() {
  return TreeCleanupOutcome{true, CleanupFailureKind::ContentRemovalFailed};
}
TreeCleanupOutcome cleanupFailed(CleanupFailureKind kind) {
  return TreeCleanupOutcome{false, kind};
}

// The production CSPRNG token source supplies 16 bytes from the OS.
class CsprngTokenSource final : public SnapshotTokenSource {
public:
  bool nextToken(uint8_t (&out)[16]) override {
#if defined(__APPLE__)
    ::arc4random_buf(out, sizeof(out));
#else
    size_t filled = 0;
    while (filled < sizeof(out)) {
      ssize_t n = ::getrandom(out + filled, sizeof(out) - filled, 0);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) { continue; }
        return false;
      }
      filled += static_cast<size_t>(n);
    }
#endif
    return true;
  }
};

// Removes the transaction-private snapshot tree through an atomic claim. The
// top-level entry is first moved without replacement to a token-derived
// quarantine name in the held parent directory. Only an entry whose identity
// matches the directory capability is cleaned; a competitor captured at the
// source path is restored with another no-replace rename, or retained in
// quarantine when restoration loses a race. Once the exact directory is
// claimed, its contents are removed through the held capability and the private
// quarantine name is removed. This eliminates the former fstatat-then-unlinkat
// window for protocol-following concurrent publishers.
TreeCleanupOutcome removeSnapshotTree(
    const zc::Directory& parentDir, const zc::Directory& snapshotDir, zc::StringPtr leafName,
    const zc::Maybe<StableDirectoryIdentity>& capturedIdentity) noexcept {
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
}

}  // namespace

#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED

// =======================================================================================
// SnapshotTransactionId

zc::Maybe<SnapshotTransactionId> SnapshotTransactionId::fromBytes(
    zc::ArrayPtr<const uint8_t> bytes) {
  if (bytes.size() != 16) { return zc::none; }
  SnapshotTransactionId id;
  for (size_t index = 0; index < 16; ++index) { id.value[index] = bytes[index]; }
  return id;
}

zc::String SnapshotTransactionId::toHex() const {
  static constexpr char kHex[] = "0123456789abcdef";
  auto chars = zc::heapArray<char>(32);
  for (size_t index = 0; index < 16; ++index) {
    chars[index * 2] = kHex[(value[index] >> 4) & 0x0f];
    chars[index * 2 + 1] = kHex[value[index] & 0x0f];
  }
  return zc::heapString(chars.begin(), chars.size());
}

// =======================================================================================
// SnapshotCleanupObligation

zc::String SnapshotCleanupObligation::treePath() const {
  if (outputParentValue == "/"_zc) {
    return zc::str("/", kSnapshotDirPrefix, transactionIdValue.toHex());
  }
  return zc::str(outputParentValue, "/", kSnapshotDirPrefix, transactionIdValue.toHex());
}

// =======================================================================================
// PreparedLinkInputs directory-identity capture

#if ZOM_LINK_SNAPSHOT_SUPPORTED

zc::Maybe<StableDirectoryIdentity> PreparedLinkInputs::captureDirectoryIdentity(
    const zc::Directory& dir) noexcept {
  zc::Maybe<StableDirectoryIdentity> result;
  auto exception = zc::runCatchingExceptions([&]() {
    ZC_IF_SOME(fd, dir.getFd()) {
      struct stat st;
      if (::fstat(fd, &st) == 0) {
        result = detail::LinkSnapshotMinter::identity(static_cast<uint64_t>(st.st_dev),
                                                      static_cast<uint64_t>(st.st_ino));
      }
    }
  });
  if (exception != zc::none) { return zc::none; }
  return result;
}

#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED

// =======================================================================================
// Shared transaction-root ownership

#if ZOM_LINK_SNAPSHOT_SUPPORTED

namespace {

// The tree-owning state of one link transaction: the held parent and snapshot
// directory capabilities, the typed token and canonical parent the tree path is
// derived from, the exact captured directory identity, and the owning plan id.
// Both PreparedLinkInputs (before the driver runs) and LinkedOutputCandidate
// (after a successful link, holding the still-live root) hold exactly this state,
// so the removal and obligation logic lives in one place and is moved wholesale
// from the prepared capability into the output candidate on the success path.
struct SnapshotTreeOwnership {
  zc::Own<const zc::Directory> parentDir;
  zc::Own<const zc::Directory> snapshotDir;
  SnapshotTransactionId transactionId;
  zc::String outputParent;
  zc::String leafName;
  zc::Maybe<StableDirectoryIdentity> directoryIdentity;
  LinkPlanId planId;

  // Removes this transaction's tree. Never throws.
  TreeCleanupOutcome cleanup() noexcept {
    return removeSnapshotTree(*parentDir, *snapshotDir, leafName, directoryIdentity);
  }

  // Builds a cleanup obligation for this transaction at `stage` from a non-
  // removed cleanup outcome. Moves the owned parent string so no allocation
  // happens on the noexcept cleanup path. Consumes `outputParent`.
  SnapshotCleanupObligation obligation(const TreeCleanupOutcome& result,
                                       CleanupStage stage) noexcept {
    zc::Maybe<StableDirectoryIdentity> identityCopy;
    ZC_IF_SOME(value, directoryIdentity) {
      identityCopy = detail::LinkSnapshotMinter::identity(value.device(), value.inode());
    }
    return detail::LinkSnapshotMinter::obligation(transactionId, zc::mv(outputParent),
                                                  zc::mv(identityCopy), planId, result.failureKind,
                                                  stage);
  }

  // Removes the tree and reports the resource-cleanup disposition, at `stage`.
  CleanupDisposition discard(CleanupStage stage) noexcept {
    TreeCleanupOutcome outcome = cleanup();
    if (outcome.removed) { return CleanupDisposition::clean(); }
    return CleanupDisposition::obligated(obligation(outcome, stage));
  }
};

}  // namespace

#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED

// =======================================================================================
// PreparedLinkInputs

struct PreparedLinkInputs::Impl {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // The transaction-root ownership (held capabilities, token, identity, plan id).
  // Moved wholesale into the LinkedOutputCandidate on the success path.
  SnapshotTreeOwnership tree;
  // The driver snapshot: the very ReadableFile whose bytes pass-2 re-verified,
  // retained and exec'd directly - there is no second pathname reopen between
  // hash and exec. There is deliberately no writable alias.
  zc::Own<const zc::ReadableFile> driverSnapshot;
  zc::String program;
  zc::Array<zc::String> argvValues;
  zc::String workingDirectory;
  // The absolute path of the `<root>/output-candidate` the driver's `-o` names.
  // The file is opened relative to `tree.snapshotDir`, not resolved from this
  // string; it is recorded so the candidate can report it.
  zc::String outputCandidatePath;

  // Removes this transaction's tree. Never throws.
  TreeCleanupOutcome cleanup() noexcept { return tree.cleanup(); }
#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED
};

PreparedLinkInputs::PreparedLinkInputs(zc::Own<Impl> implParam) noexcept
    : impl(zc::mv(implParam)) {}

// Move operations are defined out of line because `Impl` is only complete here,
// so a consumer translation unit can move the capability without seeing `Impl`.
PreparedLinkInputs::PreparedLinkInputs(PreparedLinkInputs&&) noexcept = default;
PreparedLinkInputs& PreparedLinkInputs::operator=(PreparedLinkInputs&&) noexcept = default;

PreparedLinkInputs::~PreparedLinkInputs() noexcept {
  // A moved-from object (including one consumed by discardAndCleanup or
  // intoCandidate) owns no tree. Otherwise this is a last-resort leak guard:
  // neither explicit consumer was called, so best-effort remove the tree and
  // swallow any fault. It produces no structured record - the explicit
  // discardAndCleanup path is the one that does.
  if (impl.get() == nullptr) { return; }
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  (void)impl->cleanup();
#endif
}

CleanupDisposition PreparedLinkInputs::discardAndCleanup() && noexcept {
  // Consume the capability: move the impl out so the destructor becomes a no-op
  // and cannot re-remove the tree after this reports an obligation.
  zc::Own<Impl> owned = zc::mv(impl);
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // tree.discard moves already-owned fields on the obligation branch; no
  // allocation, so this noexcept function cannot terminate on a bad_alloc.
  return owned->tree.discard(CleanupStage::PostSpawnCleanup);
#else
  (void)owned;
  return CleanupDisposition::clean();
#endif
}

const zc::Directory& PreparedLinkInputs::snapshotDirectory() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return *impl->tree.snapshotDir;
#else
  ZC_IREQUIRE(false, "PreparedLinkInputs snapshot directory requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

zc::StringPtr PreparedLinkInputs::outputCandidatePath() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return impl->outputCandidatePath;
#else
  return zc::StringPtr();
#endif
}

// PreparedLinkInputs::intoCandidate is defined after the LinkOutputCandidateFactory
// (below), since it needs that attorney and the complete LinkedOutputCandidate::Impl.

int PreparedLinkInputs::driverDescriptor() const {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  ZC_IF_SOME(fd, impl->driverSnapshot->getFd()) { return fd; }
#endif
  ZC_IREQUIRE(false, "PreparedLinkInputs driver snapshot must expose a descriptor");
  ZC_UNREACHABLE
}

zc::StringPtr PreparedLinkInputs::program() const noexcept { return impl->program; }
zc::ArrayPtr<const zc::String> PreparedLinkInputs::argv() const noexcept {
  return impl->argvValues.asPtr();
}
zc::StringPtr PreparedLinkInputs::workingDirectory() const noexcept {
  return impl->workingDirectory;
}

#if ZOM_LINK_SNAPSHOT_SUPPORTED

namespace {

// A rejection produced by the snapshot worker: an RFC failure kind and ordinal.
struct PrepareRejection {
  ir::IrFailureKind kind;
  uint32_t ordinal;
};

}  // namespace

// The shared prepare body, parameterized by the transaction-token source. It is
// the member entry point (so it can mint transaction ids, capture directory
// identities, and construct the capability); `prepare` delegates to it with the
// production CSPRNG source. The filesystem is whatever the caller supplies; a
// test may pass a fault-injecting wrapper whose File::write / ReadableFile::read
// / Directory::tryRemove fail, and those faults propagate as ordinary rejections
// or cleanup obligations.
CleanupAwareOutcome<PreparedLinkInputs> PreparedLinkInputs::prepareWithTokenSource(
    const VerifiedLinkPlan& plan, const zc::Filesystem& filesystem,
    SnapshotTokenSource& tokenSource) {
  const zc::Directory& filesystemRoot = filesystem.getRoot();
  const ToolchainClosureRecord& closure = plan.toolchainClosure();

  using Outcome = CleanupAwareOutcome<PreparedLinkInputs>;
  auto rejectComplete = [](ir::IrFailureKind kind, uint32_t ordinal) -> Outcome {
    return Outcome::complete(rejectLinkerInvocation<PreparedLinkInputs>(kind, ordinal));
  };

  // The root must expose real descriptors: the exact-identity owner proof and
  // exec-by-descriptor both require them, so a descriptor-less (in-memory) root
  // fails closed before any tree is created.
  if (filesystemRoot.getFd() == zc::none) {
    return rejectComplete(ir::IrFailureKind::OutputCreationFailed, 0);
  }

  // The entry symbol and output parent are required to build the invocation.
  zc::Maybe<zc::String> entryArgument = bytesToArgument(plan.entrySymbol());
  if (entryArgument == zc::none) { return rejectComplete(ir::IrFailureKind::InvalidFact, 1); }
  zc::StringPtr outputPath = plan.outputPath();
  zc::Maybe<zc::String> outputParentMaybe = parentDirectory(outputPath);
  if (outputParentMaybe == zc::none) { return rejectComplete(ir::IrFailureKind::InvalidFact, 2); }
  zc::String outputParent = ZC_REQUIRE_NONNULL(zc::mv(outputParentMaybe));

  // Enumerate every input in RFC 0043 canonical order with a snapshot name
  // derived from its role and canonical index (never a source basename, which
  // could collide across distinct source paths). The driver is snapshotted too;
  // it alone is executable and is the exec target.
  auto entry = [&](zc::StringPtr sourcePath, const identity::Sha256Digest& digest,
                   uint64_t byteCount, zc::String&& name, bool executable) {
    return SnapshotPlan{zc::str(sourcePath), digest, byteCount, zc::mv(name), executable};
  };
  zc::Vector<SnapshotPlan> driverPlan;
  driverPlan.add(entry(closure.linkerPath(), closure.linkerDigest(), closure.linkerByteCount(),
                       zc::str("driver"), true));
  zc::Vector<SnapshotPlan> orderedInputs;
  {
    size_t index = 0;
    for (const LinkInputRecord& record : closure.crtObjects()) {
      orderedInputs.add(entry(record.path(), record.digest(), record.byteCount(),
                              zc::str("crt-", index++), false));
    }
    index = 0;
    for (const LinkInputRecord& record : plan.objectRecords()) {
      orderedInputs.add(entry(record.path(), record.digest(), record.byteCount(),
                              zc::str("obj-", index++), false));
    }
    index = 0;
    for (const LinkInputRecord& record : plan.runtimeRecords()) {
      orderedInputs.add(entry(record.path(), record.digest(), record.byteCount(),
                              zc::str("rt-", index++), false));
    }
    index = 0;
    for (const LinkInputRecord& record : closure.defaultLibraries()) {
      const bool textStub = closure.linkerKind() == LinkerDriverKind::MachODriver &&
                            record.path().endsWith(".tbd"_zc);
      orderedInputs.add(entry(record.path(), record.digest(), record.byteCount(),
                              zc::str("lib-", index++, textStub ? ".tbd" : ""), false));
    }
  }

  // Open the parent and create the transaction-private tree. Every filesystem
  // call here can throw (a fault-injecting wrapper, a real ENOSPC or EACCES,
  // ...); none may escape the CleanupAwareOutcome. These all run before this
  // transaction owns any committed tree - the loop stops the instant a directory
  // is exclusively created, and nothing after that point throws - so a fault here
  // maps to a Complete rejection with nothing to clean up.
  zc::Own<const zc::Directory> parentDir;
  SnapshotTransactionId token;
  zc::String leafName;
  zc::Own<const zc::Directory> snapshotDir;
  bool parentOpened = false;
  bool tokenSourceFailed = false;
  bool created = false;
  constexpr int kMaxTokenAttempts = 8;
  auto acquireException = zc::runCatchingExceptions([&]() {
    zc::String parentRelPath =
        outputParent == "/"_zc ? zc::str(".") : zc::heapString(outputParent.slice(1));
    zc::Maybe<zc::Own<const zc::Directory>> parentMaybe = filesystemRoot.tryOpenSubdir(
        zc::Path::parse(parentRelPath),
        zc::WriteMode::CREATE | zc::WriteMode::MODIFY | zc::WriteMode::CREATE_PARENT);
    ZC_IF_SOME(dir, parentMaybe) {
      parentDir = zc::mv(dir);
      parentOpened = true;
    } else {
      return;
    }

    // Create a fresh, transaction-private snapshot directory under an unpredictable,
    // exclusively-created name. Never pre-delete a path: on a name collision,
    // generate a fresh token and retry, and never unlink an existing tree that
    // another transaction may own.
    for (int attempt = 0; attempt < kMaxTokenAttempts && !created; ++attempt) {
      uint8_t raw[16];
      if (!tokenSource.nextToken(raw)) {
        // The token source is unavailable: fail closed, no tree was created.
        tokenSourceFailed = true;
        return;
      }
      token = ZC_REQUIRE_NONNULL(detail::LinkSnapshotMinter::transactionId(zc::arrayPtr(raw, 16)));
      leafName = snapshotDirName(token);
      // Exclusive create (no MODIFY) so an existing directory is never adopted;
      // PRIVATE so it is owner-only. Opened relative to the held parent capability.
      // On EEXIST tryOpenSubdir returns none and we retry with a fresh token;
      // the existing tree is never touched.
      zc::Maybe<zc::Own<const zc::Directory>> opened = parentDir->tryOpenSubdir(
          zc::Path(leafName), zc::WriteMode::CREATE | zc::WriteMode::PRIVATE);
      ZC_IF_SOME(dir, opened) {
        snapshotDir = zc::mv(dir);
        created = true;
      }
    }
  });
  // A pre-ownership filesystem fault is a Complete rejection: no committed tree
  // exists (the loop never leaves a created directory behind on a throwing path).
  if (acquireException != zc::none) {
    return rejectComplete(ir::IrFailureKind::OutputCreationFailed, 3);
  }
  if (!parentOpened) { return rejectComplete(ir::IrFailureKind::OutputCreationFailed, 3); }
  if (tokenSourceFailed) { return rejectComplete(ir::IrFailureKind::OutputCreationFailed, 4); }
  if (!created) { return rejectComplete(ir::IrFailureKind::OutputCreationFailed, 5); }

  // Capture the exact stable identity right after creation; it is re-checked
  // before any removal.
  zc::Maybe<StableDirectoryIdentity> directoryIdentity =
      PreparedLinkInputs::captureDirectoryIdentity(*snapshotDir);

  // A helper that rolls back the freshly created tree and reports the outcome for
  // a prepare-time rejection.
  auto rejectWithRollback = [&](ir::IrFailureKind kind, uint32_t ordinal) -> Outcome {
    TreeCleanupOutcome cleanup =
        removeSnapshotTree(*parentDir, *snapshotDir, leafName, directoryIdentity);
    auto primary = rejectLinkerInvocation<PreparedLinkInputs>(kind, ordinal);
    if (cleanup.removed) { return Outcome::complete(zc::mv(primary)); }
    zc::Maybe<StableDirectoryIdentity> identityCopy;
    ZC_IF_SOME(value, directoryIdentity) {
      identityCopy = detail::LinkSnapshotMinter::identity(value.device(), value.inode());
    }
    SnapshotCleanupObligation obligation = detail::LinkSnapshotMinter::obligation(
        token, zc::heapString(outputParent), zc::mv(identityCopy), plan.id(), cleanup.failureKind,
        CleanupStage::PrepareRollback);
    return Outcome::recoveryRequired(zc::mv(primary), zc::mv(obligation));
  };

  // Fail closed if no exact identity was captured: never proceed to snapshot,
  // build a Prepared capability, or spawn without an owner proof. Roll back the
  // content through the held capability, never auto-remove the top-level entry,
  // and report an IdentityUnavailable obligation.
  if (directoryIdentity == zc::none) {
    return rejectWithRollback(ir::IrFailureKind::OutputCreationFailed, 6);
  }

  // The snapshot work: read + verify each source, write it into the private tree,
  // re-verify each snapshot copy from its own read handle, retain the driver
  // snapshot handle for exec, and build the rewritten argv. Any filesystem fault
  // (including one injected by a wrapper's File::write / ReadableFile::read) is
  // caught and turned into a rejection rather than escaping.
  zc::Maybe<PrepareRejection> rejection;
  zc::Own<PreparedLinkInputs::Impl> preparedImpl;
  auto workException = zc::runCatchingExceptions([&]() {
    auto snapshotOne = [&](const SnapshotPlan& item) -> bool {
      zc::Maybe<zc::Array<zc::byte>> sourceBytes = tryReadAbsolute(filesystemRoot, item.sourcePath);
      if (sourceBytes == zc::none) { return false; }
      zc::Array<zc::byte> bytes = ZC_REQUIRE_NONNULL(zc::mv(sourceBytes));
      if (!bytesMatch(bytes.asPtr(), item.digest, item.byteCount)) { return false; }
      // Exclusive create (no MODIFY) so an existing file is never reused or
      // overwritten; PRIVATE so the snapshot is owner-only. Relative to the held
      // snapshot directory capability.
      zc::WriteMode mode = zc::WriteMode::CREATE | zc::WriteMode::PRIVATE;
      if (item.executable) { mode = mode | zc::WriteMode::EXECUTABLE; }
      zc::Maybe<zc::Own<const zc::File>> file =
          snapshotDir->tryOpenFile(zc::Path(item.snapshotName), mode);
      if (file == zc::none) { return false; }
      // The write itself may fault (a fault-injecting wrapper models a mid-write
      // failure here); the exception propagates to the outer catcher.
      ZC_REQUIRE_NONNULL(zc::mv(file))->writeAll(bytes.asPtr());
      return true;
    };
    for (const SnapshotPlan& item : driverPlan) {
      if (!snapshotOne(item)) {
        rejection = PrepareRejection{ir::IrFailureKind::InputRevisionMismatch, 7};
        return;
      }
    }
    for (const SnapshotPlan& item : orderedInputs) {
      if (!snapshotOne(item)) {
        rejection = PrepareRejection{ir::IrFailureKind::InputRevisionMismatch, 8};
        return;
      }
    }

    // Re-verify every snapshot copy from its own read handle. The write handles
    // above have been dropped, so these read-only opens hold no writable alias.
    // The driver's re-opened handle is RETAINED and becomes the exec target -
    // there is no later second pathname reopen of the driver.
    zc::Own<const zc::ReadableFile> driverSnapshot;
    bool driverVerified = false;
    auto reverifyOne = [&](const SnapshotPlan& item, bool isDriver) -> bool {
      zc::Maybe<zc::Own<const zc::ReadableFile>> file =
          snapshotDir->tryOpenFile(zc::Path(item.snapshotName));
      if (file == zc::none) { return false; }
      zc::Own<const zc::ReadableFile> handle = ZC_REQUIRE_NONNULL(zc::mv(file));
      // The read itself may fault (a fault-injecting wrapper models a pass-2 read
      // failure here); the exception propagates to the outer catcher.
      zc::Array<zc::byte> bytes = handle->readAllBytes();
      if (!bytesMatch(bytes.asPtr(), item.digest, item.byteCount)) { return false; }
      if (isDriver) {
        driverSnapshot = zc::mv(handle);
        driverVerified = true;
      }
      return true;
    };
    for (const SnapshotPlan& item : driverPlan) {
      if (!reverifyOne(item, /*isDriver=*/true)) {
        rejection = PrepareRejection{ir::IrFailureKind::InputRevisionMismatch, 9};
        return;
      }
    }
    for (const SnapshotPlan& item : orderedInputs) {
      if (!reverifyOne(item, /*isDriver=*/false)) {
        rejection = PrepareRejection{ir::IrFailureKind::InputRevisionMismatch, 10};
        return;
      }
    }

    // The exec target is exactly the driver handle whose bytes were re-verified.
    if (!driverVerified || driverSnapshot->getFd() == zc::none) {
      rejection = PrepareRejection{ir::IrFailureKind::OutputCreationFailed, 11};
      return;
    }

    // Build the rewritten argument vector once, now that every input verified.
    zc::String treePath = snapshotTreePath(outputParent, token);
    zc::String driverSnapshotPath = joinPath(treePath, driverPlan[0].snapshotName);
    // RFC 0043 D4: the driver writes into the transaction root, never the final
    // path. `-o` names `<root>/output-candidate`; the final output request stays
    // in the plan and is honored only by the later D1 publication step.
    zc::String outputCandidatePath = joinPath(treePath, kOutputCandidateName);
    zc::Vector<zc::String> argv;
    argv.add(zc::str(driverSnapshotPath));
    switch (closure.linkerKind()) {
      case LinkerDriverKind::ElfDriver:
        // The freestanding entry has no dynamic loader to apply relocations.
        argv.add(zc::str(closure.defaultLibraries().size() == 0 ? "-static" : "-pie"));
        break;
      case LinkerDriverKind::MachODriver:
        argv.add(zc::str("-pie"));
        argv.add(zc::str("-arch"));
        argv.add(zc::str(
            plan.inspectionProfile().machine() == ExecutableMachine::X86_64 ? "x86_64" : "arm64"));
        argv.add(zc::str("-platform_version"));
        argv.add(zc::str("macos"));
        argv.add(zc::str("11.0"));
        argv.add(zc::str("11.0"));
        // Only the snapshotted library paths participate in library search.
        argv.add(zc::str("-Z"));
        break;
    }
    argv.add(zc::str("-o"));
    argv.add(zc::str(outputCandidatePath));
    argv.add(zc::str("-e"));
    argv.add(closure.linkerKind() == LinkerDriverKind::MachODriver
                 ? zc::str("_", ZC_REQUIRE_NONNULL(entryArgument))
                 : zc::mv(ZC_REQUIRE_NONNULL(entryArgument)));
    for (const SnapshotPlan& item : orderedInputs) {
      argv.add(joinPath(treePath, item.snapshotName));
    }

    auto builtImpl = zc::heap<PreparedLinkInputs::Impl>();
    builtImpl->tree.parentDir = parentDir->clone();
    builtImpl->tree.snapshotDir = snapshotDir->clone();
    builtImpl->tree.transactionId = token;
    builtImpl->tree.outputParent = zc::heapString(outputParent);
    builtImpl->tree.leafName = zc::heapString(leafName);
    builtImpl->tree.directoryIdentity = zc::mv(directoryIdentity);
    builtImpl->tree.planId = plan.id();
    builtImpl->driverSnapshot = zc::mv(driverSnapshot);
    builtImpl->program = zc::mv(driverSnapshotPath);
    builtImpl->argvValues = argv.releaseAsArray();
    // RFC 0043 D4: the driver's working directory is the transaction root itself,
    // so the run is hermetic (no input resolves against an ambient cwd) and the
    // cwd matches the unified-root model. Every argv path is absolute regardless.
    builtImpl->workingDirectory = zc::heapString(treePath);
    builtImpl->outputCandidatePath = zc::mv(outputCandidatePath);
    preparedImpl = zc::mv(builtImpl);
  });

  // A filesystem fault during the work is an OutputCreationFailed rejection.
  if (workException != zc::none && rejection == zc::none) {
    rejection = PrepareRejection{ir::IrFailureKind::OutputCreationFailed, 12};
  }

  if (rejection == zc::none && preparedImpl.get() != nullptr) {
    // Success: the tree is live and owned by the returned capability.
    return Outcome::complete(ir::IrOperationResult<PreparedLinkInputs>::verified(
        PreparedLinkInputs(zc::mv(preparedImpl))));
  }

  PrepareRejection reject = ZC_REQUIRE_NONNULL(zc::mv(rejection));
  return rejectWithRollback(reject.kind, reject.ordinal);
}

CleanupAwareOutcome<PreparedLinkInputs> PreparedLinkInputs::prepare(
    const VerifiedLinkPlan& plan, const zc::Filesystem& filesystem) {
  CsprngTokenSource csprng;
  return prepareWithTokenSource(plan, filesystem, csprng);
}

#else  // !ZOM_LINK_SNAPSHOT_SUPPORTED

CleanupAwareOutcome<PreparedLinkInputs> PreparedLinkInputs::prepare(const VerifiedLinkPlan&,
                                                                    const zc::Filesystem&) {
  // Unsupported platforms reject before opening any filesystem input.
  return CleanupAwareOutcome<PreparedLinkInputs>::complete(
      rejectLinkerInvocation<PreparedLinkInputs>(ir::IrFailureKind::OutputCreationFailed, 0));
}

CleanupAwareOutcome<PreparedLinkInputs> PreparedLinkInputs::prepareWithTokenSource(
    const VerifiedLinkPlan&, const zc::Filesystem&, SnapshotTokenSource&) {
  return CleanupAwareOutcome<PreparedLinkInputs>::complete(
      rejectLinkerInvocation<PreparedLinkInputs>(ir::IrFailureKind::OutputCreationFailed, 0));
}

#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED

// =======================================================================================
// LinkedOutputCandidate

struct LinkedOutputCandidate::Impl {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // The still-live transaction root, transferred from the PreparedLinkInputs on
  // the success path. The candidate is its sole owner until discardAndCleanup.
  SnapshotTreeOwnership tree;
  // The moved-in verified plan: the single authority for the publication context.
  VerifiedLinkPlan plan;
  // The transaction-owned no-follow read-only handle to <root>/output-candidate,
  // and the exact identity, byte count, and digest captured from that same handle.
  zc::Own<const zc::ReadableFile> outputHandle;
  StableFileIdentity outputIdentity;
  uint64_t outputSize;
  identity::Sha256Digest outputDigest;
  zc::String outputCandidatePath;
#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED
};

namespace detail {
// The attorney that mints a LinkedOutputCandidate from the transferred
// transaction state. Defined here (not in the public header) so the public
// surface names a neutral factory while the snapshot internals stay private.
class LinkOutputCandidateFactory {
public:
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // Allocates the candidate storage with a DEFAULT (empty) transaction tree. This
  // heap allocation is the sole throwing step of the ownership transfer; the
  // caller moves the real tree in afterward (noexcept) only once this has
  // succeeded, so a bad_alloc never strands a live transaction tree.
  ZC_NODISCARD static zc::Own<LinkedOutputCandidate::Impl> allocate(
      VerifiedLinkPlan&& plan, zc::Own<const zc::ReadableFile>&& outputHandle,
      StableFileIdentity outputIdentity, uint64_t outputSize, identity::Sha256Digest outputDigest,
      zc::String&& outputCandidatePath) {
    return zc::heap<LinkedOutputCandidate::Impl>(LinkedOutputCandidate::Impl{
        SnapshotTreeOwnership{}, zc::mv(plan), zc::mv(outputHandle), zc::mv(outputIdentity),
        outputSize, zc::mv(outputDigest), zc::mv(outputCandidatePath)});
  }

  // Wraps an already-populated candidate impl. Non-throwing.
  ZC_NODISCARD static LinkedOutputCandidate wrap(
      zc::Own<LinkedOutputCandidate::Impl>&& impl) noexcept {
    return LinkedOutputCandidate(zc::mv(impl));
  }
#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED
};
}  // namespace detail

LinkedOutputCandidate PreparedLinkInputs::intoCandidate(
    VerifiedLinkPlan&& plan, zc::Own<const zc::ReadableFile>&& outputHandle,
    StableFileIdentity outputIdentity, uint64_t outputSize,
    identity::Sha256Digest outputDigest) && {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // Allocate the candidate storage first - the sole throwing step. `*this` still
  // owns the transaction tree at this point, so if the allocation throws, the
  // caller's catcher can `discardAndCleanup()` and no tree is stranded. The output
  // candidate path is copied (not moved) so `impl` stays fully valid until the
  // allocation succeeds.
  zc::Own<LinkedOutputCandidate::Impl> candidateImpl = detail::LinkOutputCandidateFactory::allocate(
      zc::mv(plan), zc::mv(outputHandle), zc::mv(outputIdentity), outputSize, zc::mv(outputDigest),
      zc::heapString(impl->outputCandidatePath));
  // Allocation succeeded: from here nothing throws. Move the real tree in and
  // consume this capability so its destructor becomes a no-op (the candidate owns
  // the tree now).
  candidateImpl->tree = zc::mv(impl->tree);
  impl = nullptr;
  return detail::LinkOutputCandidateFactory::wrap(zc::mv(candidateImpl));
#else
  (void)plan;
  (void)outputHandle;
  (void)outputIdentity;
  (void)outputSize;
  (void)outputDigest;
  ZC_IREQUIRE(false, "intoCandidate requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

LinkedOutputCandidate::LinkedOutputCandidate(zc::Own<Impl> implParam) noexcept
    : impl(zc::mv(implParam)) {}

LinkedOutputCandidate::LinkedOutputCandidate(LinkedOutputCandidate&&) noexcept = default;
LinkedOutputCandidate& LinkedOutputCandidate::operator=(LinkedOutputCandidate&&) noexcept = default;

LinkedOutputCandidate::~LinkedOutputCandidate() noexcept {
  // A moved-from candidate (including one consumed by discardAndCleanup) owns no
  // tree. Otherwise this is a last-resort leak guard: discardAndCleanup was never
  // called, so best-effort remove the tree and swallow any fault, producing no
  // structured record.
  if (impl.get() == nullptr) { return; }
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  (void)impl->tree.cleanup();
#endif
}

#if ZOM_LINK_SNAPSHOT_SUPPORTED

const SnapshotTransactionId& detail::LinkPublicationTransaction::transactionId(
    const LinkedOutputCandidate& candidate) noexcept {
  return candidate.impl->tree.transactionId;
}

StableFileIdentity detail::LinkPublicationTransaction::fileIdentity(uint64_t device, uint64_t inode,
                                                                    uint64_t linkCount) noexcept {
  return detail::LinkSnapshotMinter::fileIdentity(device, inode, linkCount);
}

zc::Maybe<SnapshotTransactionId> detail::LinkPublicationTransaction::transactionIdFromBytes(
    zc::ArrayPtr<const uint8_t> bytes) {
  return detail::LinkSnapshotMinter::transactionId(bytes);
}

StableDirectoryIdentity detail::LinkPublicationTransaction::directoryIdentity(
    uint64_t device, uint64_t inode) noexcept {
  return ZC_REQUIRE_NONNULL(detail::LinkSnapshotMinter::identity(device, inode));
}

SnapshotCleanupObligation detail::LinkPublicationTransaction::snapshotObligation(
    const SnapshotTransactionId& transactionId, zc::String&& outputParent,
    const StableDirectoryIdentity& directoryIdentity, const LinkPlanId& planId,
    CleanupFailureKind kind) noexcept {
  zc::Maybe<StableDirectoryIdentity> identity =
      detail::LinkSnapshotMinter::identity(directoryIdentity.device(), directoryIdentity.inode());
  return detail::LinkSnapshotMinter::obligation(transactionId, zc::mv(outputParent),
                                                zc::mv(identity), planId, kind,
                                                CleanupStage::PublicationRecovery);
}

zc::StringPtr detail::LinkPublicationTransaction::outputParent(
    const LinkedOutputCandidate& candidate) noexcept {
  return candidate.impl->tree.outputParent;
}

const StableDirectoryIdentity& detail::LinkPublicationTransaction::rootIdentity(
    const LinkedOutputCandidate& candidate) noexcept {
  ZC_IREQUIRE(candidate.impl->tree.directoryIdentity != zc::none,
              "Linked output candidate requires an exact root identity");
  return ZC_REQUIRE_NONNULL(candidate.impl->tree.directoryIdentity);
}

const zc::Directory& detail::LinkPublicationTransaction::outputParentDirectory(
    const LinkedOutputCandidate& candidate) noexcept {
  return *candidate.impl->tree.parentDir;
}

zc::Maybe<detail::PublicationFileSnapshot> detail::LinkPublicationTransaction::recheckOutput(
    const LinkedOutputCandidate& candidate) noexcept {
  zc::Maybe<detail::PublicationFileSnapshot> result;
  auto exception = zc::runCatchingExceptions([&]() {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
    const zc::ReadableFile& output = *candidate.impl->outputHandle;
    ZC_IF_SOME(fd, output.getFd()) {
      struct stat st;
      if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_nlink != 1) {
        return;
      }
      zc::Array<zc::byte> bytes = output.readAllBytes();
      if (bytes.size() != static_cast<uint64_t>(st.st_size)) { return; }
      ZC_IF_SOME(digest, identity::sha256(bytes.asPtr())) {
        result = detail::PublicationFileSnapshot{
            detail::LinkSnapshotMinter::fileIdentity(static_cast<uint64_t>(st.st_dev),
                                                     static_cast<uint64_t>(st.st_ino),
                                                     static_cast<uint64_t>(st.st_nlink)),
            static_cast<uint64_t>(st.st_size), digest};
      }
    }
#else
    (void)candidate;
#endif
  });
  if (exception != zc::none) { return zc::none; }
  return result;
}

bool detail::LinkPublicationTransaction::syncOutput(
    const LinkedOutputCandidate& candidate) noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return zc::runCatchingExceptions([&]() { candidate.impl->outputHandle->sync(); }) == zc::none;
#else
  (void)candidate;
  return false;
#endif
}

detail::PublicationRenameResult detail::LinkPublicationTransaction::renameOutputNoReplace(
    const LinkedOutputCandidate& candidate, zc::StringPtr finalLeaf) noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  zc::Maybe<int> fromFd = candidate.impl->tree.snapshotDir->getFd();
  zc::Maybe<int> toFd = candidate.impl->tree.parentDir->getFd();
  if (fromFd == zc::none || toFd == zc::none) {
    return detail::PublicationRenameResult::Unsupported;
  }
  switch (detail::renameExclusive(ZC_REQUIRE_NONNULL(fromFd), kOutputCandidateName,
                                  ZC_REQUIRE_NONNULL(toFd), finalLeaf)) {
    case 0:
      return detail::PublicationRenameResult::Renamed;
    case EEXIST:
      return detail::PublicationRenameResult::DestinationExists;
    case ENOSYS:
    case EINVAL:
    case EOPNOTSUPP:
      return detail::PublicationRenameResult::Unsupported;
    default:
      return detail::PublicationRenameResult::Failed;
  }
#else
  (void)candidate;
  (void)finalLeaf;
  return detail::PublicationRenameResult::Unsupported;
#endif
}

detail::PublicationClaimResult detail::LinkPublicationTransaction::claimParentEntryNoReplace(
    const LinkedOutputCandidate& candidate, zc::StringPtr parentLeaf, zc::StringPtr quarantineLeaf,
    const detail::PublicationFileSnapshot& expected) noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  zc::Maybe<int> parentFd = candidate.impl->tree.parentDir->getFd();
  zc::Maybe<int> rootFd = candidate.impl->tree.snapshotDir->getFd();
  if (parentFd == zc::none || rootFd == zc::none) {
    return detail::PublicationClaimResult::Unsupported;
  }
  const int parent = ZC_REQUIRE_NONNULL(parentFd);
  const int root = ZC_REQUIRE_NONNULL(rootFd);
  switch (detail::renameExclusive(parent, parentLeaf, root, quarantineLeaf)) {
    case 0:
      break;
    case ENOENT: {
      // The public source is gone, but a concurrent recovery of the same token
      // may already have renamed it into this quarantine slot without yet proving
      // ownership. Source-absent alone does not prove the slot is ours: an empty
      // slot is genuinely already clean, but a present slot must be verified
      // against the expected owner proof below (a mismatch is retained, never
      // swept). A slot that exists but cannot be judged (a non-ENOENT stat error)
      // is retained as an unowned entry so the caller abandons the root rather
      // than treating it as clean.
      struct stat slot;
      if (::fstatat(root, quarantineLeaf.cStr(), &slot, AT_SYMLINK_NOFOLLOW) == 0) { break; }
      if (errno == ENOENT) { return detail::PublicationClaimResult::SourceAbsent; }
      return detail::PublicationClaimResult::CompetitorRetained;
    }
    case EEXIST:
      return detail::PublicationClaimResult::QuarantineExists;
    case ENOSYS:
    case EINVAL:
    case EOPNOTSUPP:
      return detail::PublicationClaimResult::Unsupported;
    default:
      return detail::PublicationClaimResult::Failed;
  }

  struct stat claimed;
  const bool identityMatches =
      ::fstatat(root, quarantineLeaf.cStr(), &claimed, AT_SYMLINK_NOFOLLOW) == 0 &&
      S_ISREG(claimed.st_mode) &&
      expected.identity.matches(static_cast<uint64_t>(claimed.st_dev),
                                static_cast<uint64_t>(claimed.st_ino)) &&
      static_cast<uint64_t>(claimed.st_nlink) == expected.identity.linkCount() &&
      static_cast<uint64_t>(claimed.st_size) == expected.byteCount;
  bool contentMatches = false;
  auto readException = zc::runCatchingExceptions([&]() {
    ZC_IF_SOME(file, candidate.impl->tree.snapshotDir->tryOpenFile(zc::Path(quarantineLeaf))) {
      zc::Array<zc::byte> bytes = file->readAllBytes();
      ZC_IF_SOME(digest, identity::sha256(bytes.asPtr())) {
        contentMatches = bytes.size() == expected.byteCount && digest == expected.digest;
      }
    }
  });
  const bool owned = identityMatches && readException == zc::none && contentMatches;
  if (owned) {
    // This call proved the slot holds exactly this transaction's own output, so
    // this call is the one that removes it: the later generic snapshot sweep in
    // removeSnapshotTree never touches a fixed claim slot. The unlink result is
    // authoritative and atomic - trust it rather than a fail-open post-stat:
    //   - success or ENOENT (already absent) => the slot is gone, ClaimedOwned;
    //   - any other errno (EIO/EACCES/EBADF/...) => removal is unprovable, so
    //     fail closed as CompetitorRetained. The caller must then abandon the
    //     root for recovery rather than treating it as clean and discarding it.
    if (::unlinkat(root, quarantineLeaf.cStr(), 0) == 0 || errno == ENOENT) {
      return detail::PublicationClaimResult::ClaimedOwned;
    }
    return detail::PublicationClaimResult::CompetitorRetained;
  }

  return detail::renameExclusive(root, quarantineLeaf, parent, parentLeaf) == 0
             ? detail::PublicationClaimResult::CompetitorRestored
             : detail::PublicationClaimResult::CompetitorRetained;
#else
  (void)candidate;
  (void)parentLeaf;
  (void)quarantineLeaf;
  (void)expected;
  return detail::PublicationClaimResult::Unsupported;
#endif
}

SnapshotCleanupObligation detail::LinkPublicationTransaction::abandonRootForRecovery(
    LinkedOutputCandidate& candidate, CleanupFailureKind kind) noexcept {
  zc::Own<LinkedOutputCandidate::Impl> owned = zc::mv(candidate.impl);
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  owned->outputHandle = nullptr;
  return owned->tree.obligation(cleanupFailed(kind), CleanupStage::PublicationRecovery);
#else
  (void)kind;
  ZC_IREQUIRE(false, "abandonRootForRecovery requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED

const VerifiedLinkPlan& LinkedOutputCandidate::plan() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return impl->plan;
#else
  ZC_IREQUIRE(false, "LinkedOutputCandidate requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

const StableFileIdentity& LinkedOutputCandidate::outputIdentity() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return impl->outputIdentity;
#else
  ZC_IREQUIRE(false, "LinkedOutputCandidate requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

uint64_t LinkedOutputCandidate::outputSize() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return impl->outputSize;
#else
  return 0;
#endif
}

const identity::Sha256Digest& LinkedOutputCandidate::outputDigest() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return impl->outputDigest;
#else
  ZC_IREQUIRE(false, "LinkedOutputCandidate requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

zc::Array<uint8_t> LinkedOutputCandidate::readOutput() const {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // Read through the transaction-owned handle - the single physical authority for
  // the linker output - not by re-opening a pathname.
  zc::Array<zc::byte> bytes = impl->outputHandle->readAllBytes();
  auto owned = zc::heapArray<uint8_t>(bytes.size());
  for (size_t index = 0; index < bytes.size(); ++index) {
    owned[index] = static_cast<uint8_t>(bytes[index]);
  }
  return owned;
#else
  ZC_IREQUIRE(false, "LinkedOutputCandidate requires the snapshot machinery");
  ZC_UNREACHABLE
#endif
}

zc::StringPtr LinkedOutputCandidate::outputCandidatePath() const noexcept {
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  return impl->outputCandidatePath;
#else
  return zc::StringPtr();
#endif
}

CleanupDisposition LinkedOutputCandidate::discardAndCleanup() && noexcept {
  // Consume the candidate: move the impl out so the destructor becomes a no-op
  // and cannot re-remove the tree after this reports an obligation.
  zc::Own<Impl> owned = zc::mv(impl);
#if ZOM_LINK_SNAPSHOT_SUPPORTED
  // Drop the output handle before removing the tree so no descriptor keeps the
  // snapshot inode pinned during removal.
  owned->outputHandle = nullptr;
  return owned->tree.discard(CleanupStage::PostSpawnCleanup);
#else
  (void)owned;
  return CleanupDisposition::clean();
#endif
}

// =======================================================================================
// linkExecutable

#if ZOM_LINK_SNAPSHOT_SUPPORTED

CleanupAwareOutcome<LinkedOutputCandidate> linkExecutableWithObserver(
    VerifiedLinkPlan plan, const zc::Filesystem& filesystem, SpawnAttemptObserver* observer) {
  const zc::Directory& filesystemRoot = filesystem.getRoot();
  using Outcome = CleanupAwareOutcome<LinkedOutputCandidate>;

  // Reject ANY pre-existing entry at the plan's FINAL output path up front (INV-1
  // no-clobber): a link never overwrites an existing final artifact. The probe is
  // a NO-FOLLOW lstat, not a following `exists`, so a broken symlink (or any
  // symlink) already sitting at the final path is also rejected instead of being
  // treated as absent. This does not create, write, or remove the final path - the
  // driver writes only into the transaction root, and the D1 publication step is
  // the sole writer of the final path. The probe can throw (a faulting
  // filesystem); since no tree exists yet, a throw is a Complete rejection with
  // nothing to clean up.
  zc::StringPtr outputPath = plan.outputPath();
  if (outputPath.size() < 2 || outputPath[0] != '/') {
    return Outcome::complete(
        rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::InvalidFact, 20));
  }
  zc::Path outputRelative = zc::Path::parse(outputPath.slice(1));
  bool outputExists = false;
  auto existsException = zc::runCatchingExceptions(
      [&]() { outputExists = filesystemRoot.tryLstat(outputRelative) != zc::none; });
  if (existsException != zc::none) {
    return Outcome::complete(
        rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::OutputCreationFailed, 26));
  }
  if (outputExists) {
    return Outcome::complete(
        rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::InvalidFact, 21));
  }

  // Snapshot and re-verify every input into the unified transaction root.
  CleanupAwareOutcome<PreparedLinkInputs> preparedOutcome =
      PreparedLinkInputs::prepare(plan, filesystem);
  if (preparedOutcome.isRecoveryRequired()) {
    // Preparation itself could not clean up (it never returns RecoveryRequired
    // with a verified PreparedLinkInputs, so its primary is always a rejection).
    RecoveryRequiredOutcome<PreparedLinkInputs> rr = zc::mv(preparedOutcome).takeRecoveryRequired();
    return Outcome::recoveryRequired(remapPreparedRejection(zc::mv(rr.primary)),
                                     zc::mv(rr.obligation));
  }
  ir::IrOperationResult<PreparedLinkInputs> preparedResult = zc::mv(preparedOutcome).takeComplete();
  if (!preparedResult.isVerified()) {
    return Outcome::complete(remapPreparedRejection(zc::mv(preparedResult)));
  }
  PreparedLinkInputs prepared = zc::mv(preparedResult).takeVerified();

  // From here a transaction root is committed and owned by `prepared`. Every
  // remaining step - the spawn (pipe/fork/poll can raise), the output capture +
  // digest, and the candidate allocation - runs inside a closed catcher that
  // produces a rejection instead of unwinding. On a rejection the tree is
  // discarded through `discardAndCleanup` (which never touches the final path); on
  // success the tree ownership is transferred into the returned candidate and NOT
  // removed.

  // A successfully captured output candidate, populated only on the clean path.
  struct CapturedOutput {
    zc::Own<const zc::ReadableFile> handle;
    zc::Maybe<StableFileIdentity> identity;
    uint64_t size = 0;
    zc::Maybe<identity::Sha256Digest> digest;
  };

  // Opens `<root>/output-candidate` with a no-follow open relative to the held
  // snapshot directory, confirms it is a regular, non-empty, singly-linked file,
  // captures its exact identity and byte count from that same handle, and reads +
  // hashes the bytes through the same handle to record the output digest. The
  // directory-entry no-follow open and the fstat/read of the returned handle are a
  // pair: a symlink at the entry is refused by O_NOFOLLOW, and the handle is the
  // only object inspected/read, so a swap between open and stat/read cannot smuggle
  // a different inode. Returns false (fail closed) on any structural violation or a
  // size/hash mismatch.
  auto captureOutput = [&](CapturedOutput& out) -> bool {
    const zc::Directory& snapshotDir = prepared.snapshotDirectory();
    ZC_IF_SOME(rootFd, snapshotDir.getFd()) {
      int fd = ::openat(rootFd, kOutputCandidateName.cStr(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
      if (fd < 0) { return false; }
      zc::OwnFd owned(fd);
      struct stat st;
      if (::fstat(owned.get(), &st) != 0) { return false; }
      // Regular file only: a symlink is already excluded by O_NOFOLLOW (which
      // fails with ELOOP), but a directory/fifo/device must also be rejected.
      if (!S_ISREG(st.st_mode)) { return false; }
      // Non-empty: an empty output is not a link result.
      if (st.st_size <= 0) { return false; }
      // Sole link: st_nlink == 1 proves the transaction is the only link to the
      // inode, so no external path can rewrite the bytes in place.
      if (st.st_nlink != 1) { return false; }
      out.identity = detail::LinkSnapshotMinter::fileIdentity(static_cast<uint64_t>(st.st_dev),
                                                              static_cast<uint64_t>(st.st_ino),
                                                              static_cast<uint64_t>(st.st_nlink));
      out.size = static_cast<uint64_t>(st.st_size);
      // Wrap the same descriptor in a ReadableFile the candidate owns; the exec
      // and this capture never re-open by pathname.
      out.handle = zc::newDiskReadableFile(zc::mv(owned));
      // Read + hash through the SAME handle so the digest is over exactly the bytes
      // the candidate holds. Cross-check the read length against the fstat size so a
      // truncated/racing read fails closed rather than digesting a short buffer.
      zc::Array<zc::byte> bytes = out.handle->readAllBytes();
      if (bytes.size() != out.size) { return false; }
      zc::Maybe<identity::Sha256Digest> computed = identity::sha256(bytes.asPtr());
      ZC_IF_SOME(value, computed) {
        out.digest = value;
        return true;
      }
      return false;
    }
    return false;
  };

  // Classify the spawn + output capture into either a verified CapturedOutput
  // (returned to the caller by transferring the tree) or a rejection.
  CapturedOutput captured;
  ir::IrOperationResult<LinkedOutputCandidate> rejection =
      rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::OutputCreationFailed, 27);
  bool linkVerified = false;

  auto spawnException = zc::runCatchingExceptions([&]() {
    // Spawn the driver by its snapshot descriptor with a strictly empty
    // environment (`envPolicy(Empty)`): no parent variable is inherited, so the
    // link is hermetic. The rewritten argv points every input token at a snapshot
    // path and `-o` at `<root>/output-candidate`; the working directory is the
    // transaction root itself (no input resolves against an ambient cwd).
    zc::SubprocessCommand command(prepared.program());
    command.envPolicy(zc::SubprocessEnvPolicy::Empty);
    command.cwd(prepared.workingDirectory());
    command.executableDescriptor(prepared.driverDescriptor());
    zc::ArrayPtr<const zc::String> argv = prepared.argv();
    if (argv.size() >= 1) { command.argv0(argv[0]); }
    for (size_t index = 1; index < argv.size(); ++index) { command.arg(argv[index]); }

    // Notify the per-call spawn-attempt observer (test-only) at the very last point
    // before the child is launched: every prepare and D4 pre-spawn gate has passed,
    // so a rejection reaching here proves a spawn WAS attempted, and a rejection
    // that returns before here proves it was NOT. Production passes null.
    if (observer != nullptr) { observer->onSpawnAttempt(); }

    zc::SubprocessResult spawnResult = command.run();
    if (!spawnResult.spawned()) {
      rejection = rejectLinkerInvocation<LinkedOutputCandidate>(
          ir::IrFailureKind::OutputCreationFailed, 22);
      return;
    }
    const zc::SubprocessOutput& output = spawnResult.output();
    if (output.terminationKind == zc::SubprocessTerminationKind::Signaled) {
      rejection = rejectLinkerInvocation<LinkedOutputCandidate>(
          ir::IrFailureKind::OutputCreationFailed, 23);
      return;
    }
    if (output.code != 0) {
      rejection = rejectLinkerInvocation<LinkedOutputCandidate>(
          ir::IrFailureKind::OutputCreationFailed, 24);
      return;
    }
    // Capture the output candidate through the held snapshot directory: no-follow
    // open + regular/non-empty/single-link/exact-identity + digest, all from one
    // handle.
    if (!captureOutput(captured) || captured.identity == zc::none || captured.digest == zc::none) {
      rejection = rejectLinkerInvocation<LinkedOutputCandidate>(
          ir::IrFailureKind::OutputCreationFailed, 25);
      return;
    }
    // Transfer the still-live transaction root into the candidate INSIDE the
    // catcher: `intoCandidate` allocates the candidate storage first (its only
    // throwing step) while `prepared` still owns the tree, so a bad_alloc here
    // unwinds to the rejection path with the tree intact and discardable.
    StableFileIdentity identity = ZC_REQUIRE_NONNULL(zc::mv(captured.identity));
    identity::Sha256Digest digest = ZC_REQUIRE_NONNULL(zc::mv(captured.digest));
    LinkedOutputCandidate candidate = zc::mv(prepared).intoCandidate(
        zc::mv(plan), zc::mv(captured.handle), zc::mv(identity), captured.size, zc::mv(digest));
    rejection = ir::IrOperationResult<LinkedOutputCandidate>::verified(zc::mv(candidate));
    linkVerified = true;
  });
  // A spawn/capture/allocation fault that escaped the classification is a
  // capability rejection; the tree (if `prepared` still owns it) is discarded
  // below. `intoCandidate` never consumes `prepared` unless it fully succeeds, so a
  // fault leaves `prepared` owning the tree.
  if (spawnException != zc::none) {
    linkVerified = false;
    rejection =
        rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::OutputCreationFailed, 28);
  }

  if (linkVerified) {
    // Success: the verified candidate now owns the transaction root. Complete here
    // means the cleanup obligation was transferred, not that the tree was removed.
    return Outcome::complete(zc::mv(rejection));
  }

  // Rejection: discard the transaction root and pair the primary rejection with
  // the cleanup disposition. No public final path is ever touched.
  CleanupDisposition disposition = zc::mv(prepared).discardAndCleanup();
  if (disposition.isClean()) { return Outcome::complete(zc::mv(rejection)); }
  return Outcome::recoveryRequired(zc::mv(rejection), zc::mv(disposition).takeObligation());
}

CleanupAwareOutcome<LinkedOutputCandidate> linkExecutable(VerifiedLinkPlan plan,
                                                          const zc::Filesystem& filesystem) {
  return linkExecutableWithObserver(zc::mv(plan), filesystem, /*observer=*/nullptr);
}

#else  // !ZOM_LINK_SNAPSHOT_SUPPORTED

CleanupAwareOutcome<LinkedOutputCandidate> linkExecutableWithObserver(VerifiedLinkPlan,
                                                                      const zc::Filesystem&,
                                                                      SpawnAttemptObserver*) {
  return CleanupAwareOutcome<LinkedOutputCandidate>::complete(
      rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::OutputCreationFailed, 20));
}

CleanupAwareOutcome<LinkedOutputCandidate> linkExecutable(VerifiedLinkPlan, const zc::Filesystem&) {
  return CleanupAwareOutcome<LinkedOutputCandidate>::complete(
      rejectLinkerInvocation<LinkedOutputCandidate>(ir::IrFailureKind::OutputCreationFailed, 20));
}

#endif  // ZOM_LINK_SNAPSHOT_SUPPORTED

}  // namespace zomlang::compiler::artifact
