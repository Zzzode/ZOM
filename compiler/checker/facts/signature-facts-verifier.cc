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

#include "compiler/ast/generated/node-accessors.h"
#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "compiler/identity/canonical/canonical-decoder.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/ownership/admission/surface-admission.h"
#include "zc/core/map.h"
#include "zc/core/one-of.h"

namespace zomlang::compiler::checker::signature {

using detail::checkerInvariant;
using detail::enclosingDefinitionOwner;
using detail::EncodedSignature;
using detail::enumVariantSourceIndex;
using detail::identityInvariant;
using detail::invalidContextInvariant;
using detail::lessBytes;
using detail::RecordFailure;
using detail::RecordFailureKind;
using detail::sameBytes;

namespace {

SignatureFactsVerificationResult reject(CheckerInvariantFact&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

SignatureFactsVerificationResult reject(identity::IdentityInvariant&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

}  // namespace

bool detail::scopeGraphIsValid(zc::ArrayPtr<const SemanticSignature> signatures) {
  constexpr size_t noOwner = SIZE_MAX;
  zc::HashMap<identity::DefId, size_t> indices;
  indices.reserve(signatures.size());
  for (size_t index = 0; index < signatures.size(); ++index) {
    const auto definition = signatures[index].definition;
    if (indices.find(definition) != zc::none) return false;
    indices.insert(definition, index);
  }

  auto owners = zc::heapArray<size_t>(signatures.size());
  for (size_t index = 0; index < signatures.size(); ++index) {
    const auto& scope = signatures[index].scope.variant();
    if (scope.is<ModuleDefinitionSignatureScope>()) {
      owners[index] = noOwner;
      continue;
    }
    const auto member = scope.tryGet<MemberSignatureScope>();
    const auto owner = member != zc::none ? ZC_ASSERT_NONNULL(member).owner
                                          : scope.get<EnclosedSignatureScope>().owner;
    const auto target = indices.find(owner);
    if (target == zc::none) return false;
    owners[index] = ZC_ASSERT_NONNULL(target);
    if (member != zc::none) {
      const auto& payload = signatures[owners[index]].payload.variant();
      if (!payload.is<NominalSignature>() && !payload.is<InterfaceSignature>()) return false;
    }
  }

  enum class Visit : uint8_t { Unseen, Active, Complete };
  auto colors = zc::heapArray<Visit>(signatures.size());
  for (auto& color : colors) { color = Visit::Unseen; }

  // Each signature has at most one parent, so the active DFS path is the owner chain.
  for (size_t root = 0; root < signatures.size(); ++root) {
    size_t index = root;
    while (index != noOwner && colors[index] == Visit::Unseen) {
      colors[index] = Visit::Active;
      index = owners[index];
    }
    if (index != noOwner && colors[index] == Visit::Active) return false;
    index = root;
    while (index != noOwner && colors[index] == Visit::Active) {
      colors[index] = Visit::Complete;
      index = owners[index];
    }
  }
  return true;
}

namespace {

/// \brief True when an enum variant's published discriminant is the one its
/// declaration implies.
///
/// The producer derives the value from source: a written `= N` literal, or the
/// variant's zero-based position among the enum's variants. The verifier
/// re-derives it instead of trusting the record, so a record that carries a
/// different value (or claims the wrong origin) is rejected rather than
/// published and later used to compare against the wrong constant.
bool variantDiscriminantAgreesWithSource(const SemanticSignature& signature,
                                         const SignatureFactsVerificationInput& input) {
  if (!signature.payload.variant().is<EnumVariantSignature>()) return true;
  if (input.syntax == nullptr || input.definitions == nullptr) return true;
  const auto& published = signature.payload.variant().get<EnumVariantSignature>().discriminant;
  const auto& definitions = *input.definitions;
  const auto& tree = *input.syntax;
  // Locate the variant's declaration and its owning enum.
  ast::NodeId variantNode;
  identity::DefId owner;
  bool resolved = false;
  for (const auto& definition : definitions.definitions()) {
    if (definition.definition != signature.definition) continue;
    variantNode = definition.node;
    auto ownerOf = enclosingDefinitionOwner(definition, definitions, input.identities);
    if (ownerOf == zc::none) return false;
    ZC_IF_SOME(value, ownerOf) { owner = value; }
    resolved = true;
    break;
  }
  if (!resolved) return false;
  auto sourceIndex = enumVariantSourceIndex(tree, definitions, owner, signature.definition);
  if (sourceIndex == zc::none) return false;
  if (!tree.contains(variantNode)) return false;
  // The value the source implies.
  CanonicalInteger expected =
      CanonicalInteger::fromScalar(IntegerSign::NonNegative, ZC_ASSERT_NONNULL(sourceIndex));
  bool expectedExplicit = false;
  const auto& syntax = tree.node(variantNode);
  ast::NodeId discriminantNode;
  if (syntax.kind == ast::SyntaxKind::UnitVariant) {
    discriminantNode = ast::NodeId(syntax.payload.words[ast::kUnitVariantDiscriminantWord]);
  } else if (syntax.kind == ast::SyntaxKind::TupleVariant) {
    discriminantNode = ast::NodeId(syntax.payload.words[ast::kTupleVariantDiscriminantWord]);
  } else {
    return false;
  }
  if (tree.contains(discriminantNode)) {
    auto written = scalar_literal::integerLiteralNodeValue(tree, discriminantNode);
    if (written == zc::none) return false;
    ZC_IF_SOME(value, written) { expected = CanonicalInteger{value.sign, value.magnitude.asPtr()}; }
    expectedExplicit = true;
  }
  if (published.explicitValue != expectedExplicit) return false;
  if (published.value.sign != expected.sign) return false;
  const auto& left = published.value.magnitude;
  const auto& right = expected.magnitude;
  if (left.size() != right.size()) return false;
  for (size_t index = 0; index < left.size(); ++index) {
    if (left[index] != right[index]) return false;
  }
  return true;
}

bool attributesAgreeWithPayload(const SemanticSignature& signature) {
  if (signature.attributes.empty()) return true;
  const auto& payload = signature.payload.variant();
  if (!payload.is<CallableSignature>()) return false;
  const auto& callable = payload.get<CallableSignature>();
  for (const auto& attribute : signature.attributes) {
    if (attribute.attribute != NormalizedAttribute::MoveReceiver) return false;
    if (callable.receiver == zc::none) return false;
    ZC_IF_SOME(receiver, callable.receiver) {
      if (receiver.mode != ReceiverMode::Move) return false;
    }
  }
  return true;
}

// A nominal signature's non-canonical `declaredFields` must be a permutation of
// its canonical `fields`: the same set, each field present exactly once, with no
// duplicate. This is checked explicitly because the canonical re-encode path is
// structurally blind to `declaredFields` (the encoder never reads it).
bool declaredFieldsAgreeWithFields(const SemanticSignature& signature) {
  const auto& payload = signature.payload.variant();
  if (!payload.is<NominalSignature>()) return true;
  const auto& nominal = payload.get<NominalSignature>();
  const auto fields = nominal.fields.asPtr();
  const auto declared = nominal.declaredFields.asPtr();
  if (fields.size() != declared.size()) return false;
  zc::HashSet<identity::DefId> remaining;
  remaining.reserve(fields.size());
  for (const auto field : fields) {
    if (remaining.contains(field)) return false;
    remaining.insert(field);
  }
  for (const auto field : declared) {
    const auto found = remaining.find(field);
    if (found == zc::none) return false;
    remaining.erase(ZC_ASSERT_NONNULL(found));
  }
  return true;
}

struct DefinitionAndKind final {
  identity::DefId definition;
  identity::DefinitionKind kind;

  bool operator==(const DefinitionAndKind&) const noexcept = default;
  uint32_t hashCode() const noexcept { return zc::hashCode(definition, kind); }
};

struct MarkerAndSubject final {
  identity::DefId marker;
  identity::SemanticTypeId subject;

  bool operator==(const MarkerAndSubject&) const noexcept = default;
  uint32_t hashCode() const noexcept { return zc::hashCode(marker, subject); }
};

template <typename Key>
bool insertIfMissing(zc::HashSet<Key>& set, Key key) {
  if (set.contains(key)) return false;
  set.insert(key);
  return true;
}

}  // namespace

struct VerifiedSignatureFacts::Impl final {
  Impl(SignatureFactsCandidate&& candidate, SignatureFactsRevision&& revision)
      : revision(zc::mv(revision)),
        semanticContext(candidate.semanticContext),
        contextFingerprint(zc::mv(candidate.contextFingerprint)),
        module(candidate.module),
        sourceContentDigest(candidate.sourceContentDigest),
        parsedModuleReceipt(candidate.parsedModuleReceipt),
        bindingSurfaceRevision(candidate.bindingSurfaceRevision),
        markerPolicyRegistryRevision(candidate.markerPolicyRegistryRevision),
        signatures(zc::mv(candidate.signatures)),
        implHeads(zc::mv(candidate.implHeads)),
        markerFacts(zc::mv(candidate.markerFacts)) {}

  SignatureFactsRevision revision;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  identity::Sha256Digest sourceContentDigest;
  binder::ParsedModuleReceipt parsedModuleReceipt;
  binder::ExportSurfaceRevision bindingSurfaceRevision;
  MarkerPolicyRegistryRevision markerPolicyRegistryRevision;
  zc::Vector<SemanticSignature> signatures;
  zc::Vector<ImplHead> implHeads;
  zc::Vector<MarkerFact> markerFacts;
};

VerifiedSignatureFacts::VerifiedSignatureFacts(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedSignatureFacts::~VerifiedSignatureFacts() noexcept(false) = default;
VerifiedSignatureFacts::VerifiedSignatureFacts(VerifiedSignatureFacts&&) noexcept = default;
VerifiedSignatureFacts& VerifiedSignatureFacts::operator=(VerifiedSignatureFacts&&) noexcept =
    default;

const SignatureFactsRevision& VerifiedSignatureFacts::revision() const noexcept {
  return impl->revision;
}
const MarkerPolicyRegistryRevision& VerifiedSignatureFacts::markerPolicyRegistryRevision()
    const noexcept {
  return impl->markerPolicyRegistryRevision;
}
identity::SemanticContextBrand VerifiedSignatureFacts::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedSignatureFacts::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedSignatureFacts::module() const noexcept { return impl->module; }
const identity::Sha256Digest& VerifiedSignatureFacts::sourceContentDigest() const noexcept {
  return impl->sourceContentDigest;
}
const binder::ParsedModuleReceipt& VerifiedSignatureFacts::parsedModuleReceipt() const noexcept {
  return impl->parsedModuleReceipt;
}
const binder::ExportSurfaceRevision& VerifiedSignatureFacts::bindingSurfaceRevision()
    const noexcept {
  return impl->bindingSurfaceRevision;
}
zc::ArrayPtr<const SemanticSignature> VerifiedSignatureFacts::signatures() const noexcept {
  return impl->signatures.asPtr();
}
zc::ArrayPtr<const ImplHead> VerifiedSignatureFacts::implHeads() const noexcept {
  return impl->implHeads.asPtr();
}
zc::ArrayPtr<const MarkerFact> VerifiedSignatureFacts::markerFacts() const noexcept {
  return impl->markerFacts.asPtr();
}

SignatureFactsVerificationResult SignatureFactsVerifier::verify(
    SignatureFactsCandidate&& candidate, const SignatureFactsVerificationInput& input) {
  if (!candidate.semanticContext.isValid()) { return reject(invalidContextInvariant(0)); }
  const auto& authority = input.identities;
  if (authority.module(candidate.module) == zc::none ||
      authority.sourceFile(input.source) == zc::none) {
    return reject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
  }
  for (size_t index = 0; index < candidate.signatures.size(); ++index) {
    if (authority.definition(candidate.signatures[index].definition) == zc::none) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                     static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < candidate.implHeads.size(); ++index) {
    if (authority.implementation(candidate.implHeads[index].impl) == zc::none) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                     static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
    if (authority.definition(candidate.markerFacts[index].key.marker) == zc::none) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                     static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
    auto subject = input.semanticTypes.get(candidate.markerFacts[index].key.subject);
    if (subject.is<identity::IdentityInvariant>()) {
      return reject(zc::mv(subject.get<identity::IdentityInvariant>()));
    }
  }

  if (candidate.semanticContext != input.semanticContext || candidate.module != input.module ||
      candidate.contextFingerprint.digest() != input.contextFingerprint.digest() ||
      candidate.sourceContentDigest != input.sourceContentDigest ||
      candidate.parsedModuleReceipt.digest() != input.parsedModuleReceipt.digest() ||
      candidate.bindingSurfaceRevision.digest() != input.bindingSurfaceRevision.digest() ||
      candidate.markerPolicyRegistryRevision.digest() !=
          input.markerPolicyRegistryRevision.digest()) {
    return reject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
  }

  auto materializedModule = authority.module(candidate.module);
  auto materializedSource = authority.sourceFile(input.source);
  if (materializedModule == zc::none || materializedSource == zc::none) {
    return reject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
  }
  zc::Maybe<const identity::ModuleKey&> moduleKey;
  ZC_IF_SOME(entry, materializedModule) { moduleKey = entry.key(); }
  if (moduleKey == zc::none) {
    return reject(identityInvariant(identity::IdentityInvariantKind::InvalidHandle,
                                    identity::IdentityAllocationPhase::Module, 0));
  }

  zc::Vector<zc::Array<uint8_t>> records(candidate.signatures.size());
  zc::Vector<zc::Array<uint8_t>> implRecords(candidate.implHeads.size());
  zc::Vector<zc::Array<uint8_t>> markerRecords(candidate.markerFacts.size());
  ZC_IF_SOME(owningModule, moduleKey) {
    if (!input.source.belongsTo(owningModule.crate())) {
      return reject(
          checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, candidate.module, 0));
    }
    SignatureFactsCanonicalEncoder encoder(authority, input.semanticTypes, owningModule,
                                           input.source);
    for (size_t index = 0; index < candidate.signatures.size(); ++index) {
      if (!attributesAgreeWithPayload(candidate.signatures[index])) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      if (!variantDiscriminantAgreesWithSource(candidate.signatures[index], input)) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      if (!declaredFieldsAgreeWithFields(candidate.signatures[index])) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      auto result = encoder.encode(candidate.signatures[index], static_cast<uint32_t>(index));
      if (result.is<identity::IdentityInvariant>()) {
        return reject(zc::mv(result.get<identity::IdentityInvariant>()));
      }
      if (result.is<RecordFailure>()) {
        const auto failure = result.get<RecordFailure>();
        return reject(checkerInvariant(failure.kind == RecordFailureKind::CanonicalCodec
                                           ? CheckerInvariantKind::CanonicalCodecMismatch
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, failure.ordinal));
      }
      records.add(zc::mv(result.get<EncodedSignature>().bytes));
    }
    for (size_t index = 0; index < candidate.implHeads.size(); ++index) {
      auto result = encoder.encode(candidate.implHeads[index], static_cast<uint32_t>(index));
      if (result.is<identity::IdentityInvariant>()) {
        return reject(zc::mv(result.get<identity::IdentityInvariant>()));
      }
      if (result.is<RecordFailure>()) {
        const auto failure = result.get<RecordFailure>();
        return reject(checkerInvariant(failure.kind == RecordFailureKind::CanonicalCodec
                                           ? CheckerInvariantKind::CanonicalCodecMismatch
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, failure.ordinal));
      }
      implRecords.add(zc::mv(result.get<EncodedSignature>().bytes));
    }
    for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
      const auto& fact = candidate.markerFacts[index];
      if (!fact.evidence.variant().is<ExplicitMarkerEvidence>() ||
          fact.declarationSpan == zc::none) {
        return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      auto result = encoder.encode(fact, static_cast<uint32_t>(index));
      if (result.is<identity::IdentityInvariant>()) {
        return reject(zc::mv(result.get<identity::IdentityInvariant>()));
      }
      if (result.is<RecordFailure>()) {
        const auto failure = result.get<RecordFailure>();
        return reject(checkerInvariant(failure.kind == RecordFailureKind::CanonicalCodec
                                           ? CheckerInvariantKind::CanonicalCodecMismatch
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, failure.ordinal));
      }
      markerRecords.add(zc::mv(result.get<EncodedSignature>().bytes));
    }

    const auto recordsAreStrictlySorted = [](zc::ArrayPtr<const zc::Array<uint8_t>> values) {
      for (size_t index = 1; index < values.size(); ++index) {
        if (!lessBytes(values[index - 1].asPtr(), values[index].asPtr())) return false;
      }
      return true;
    };
    if (!recordsAreStrictlySorted(records.asPtr()) ||
        !recordsAreStrictlySorted(implRecords.asPtr()) ||
        !recordsAreStrictlySorted(markerRecords.asPtr())) {
      return reject(
          checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, candidate.module, 0));
    }

    const auto requiredRecordsAreStrictlySorted = [](const auto& requirements) {
      for (size_t index = 1; index < requirements.size(); ++index) {
        if (!lessBytes(requirements[index - 1].canonicalRecord.asPtr(),
                       requirements[index].canonicalRecord.asPtr())) {
          return false;
        }
      }
      return true;
    };
    if (!requiredRecordsAreStrictlySorted(input.requiredSignatures) ||
        !requiredRecordsAreStrictlySorted(input.requiredImplHeads) ||
        !requiredRecordsAreStrictlySorted(input.requiredMarkerFacts)) {
      return reject(
          checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, candidate.module, 0));
    }
    if (records.size() < input.requiredSignatures.size() ||
        implRecords.size() < input.requiredImplHeads.size() ||
        markerRecords.size() < input.requiredMarkerFacts.size()) {
      return reject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
    }
    if (records.size() > input.requiredSignatures.size() ||
        implRecords.size() > input.requiredImplHeads.size() ||
        markerRecords.size() > input.requiredMarkerFacts.size()) {
      return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
    for (size_t index = 0; index < records.size(); ++index) {
      if (!sameBytes(records[index].asPtr(),
                     input.requiredSignatures[index].canonicalRecord.asPtr())) {
        return reject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }
    for (size_t index = 0; index < implRecords.size(); ++index) {
      if (!sameBytes(implRecords[index].asPtr(),
                     input.requiredImplHeads[index].canonicalRecord.asPtr())) {
        return reject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }
    for (size_t index = 0; index < markerRecords.size(); ++index) {
      if (!sameBytes(markerRecords[index].asPtr(),
                     input.requiredMarkerFacts[index].canonicalRecord.asPtr())) {
        return reject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }

    zc::HashMap<identity::DefId, identity::DefinitionKind> signatureKinds;
    signatureKinds.reserve(candidate.signatures.size());
    for (size_t index = 0; index < candidate.signatures.size(); ++index) {
      const auto& signature = candidate.signatures[index];
      if (signatureKinds.find(signature.definition) != zc::none) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      signatureKinds.insert(signature.definition, signature.definitionKind);
    }
    zc::HashSet<identity::ImplId> implHeads;
    implHeads.reserve(candidate.implHeads.size());
    for (size_t index = 0; index < candidate.implHeads.size(); ++index) {
      if (!insertIfMissing(implHeads, candidate.implHeads[index].impl)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
    }
    zc::HashSet<MarkerAndSubject> markers;
    zc::HashMap<identity::ImplId, size_t> markersByImpl;
    markers.reserve(candidate.markerFacts.size());
    markersByImpl.reserve(candidate.markerFacts.size());
    for (size_t index = 0; index < candidate.markerFacts.size(); ++index) {
      const auto& fact = candidate.markerFacts[index];
      if (!insertIfMissing(markers, MarkerAndSubject{fact.key.marker, fact.key.subject})) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module,
                                       static_cast<uint32_t>(index)));
      }
      const auto implementation = fact.evidence.variant().get<ExplicitMarkerEvidence>().impl;
      markersByImpl.upsert(implementation, 1, [](size_t& count, size_t&&) { ++count; });
    }

    if (candidate.signatures.size() < input.sourceSignatureCensus.size() ||
        candidate.implHeads.size() + candidate.markerFacts.size() < input.sourceImplCensus.size()) {
      return reject(
          checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
    }
    if (candidate.signatures.size() > input.sourceSignatureCensus.size() ||
        candidate.implHeads.size() + candidate.markerFacts.size() > input.sourceImplCensus.size()) {
      return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
    zc::HashSet<DefinitionAndKind> sourceSignatures;
    sourceSignatures.reserve(input.sourceSignatureCensus.size());
    for (const auto& expected : input.sourceSignatureCensus) {
      const auto actualKind = signatureKinds.find(expected.definition);
      if (actualKind == zc::none || ZC_ASSERT_NONNULL(actualKind) != expected.definitionKind) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
      insertIfMissing(sourceSignatures,
                      DefinitionAndKind{expected.definition, expected.definitionKind});
    }
    for (const auto& signature : candidate.signatures) {
      if (!sourceSignatures.contains(
              DefinitionAndKind{signature.definition, signature.definitionKind})) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }

    zc::HashSet<identity::ImplId> sourceImpls;
    sourceImpls.reserve(input.sourceImplCensus.size());
    for (const auto& expected : input.sourceImplCensus) {
      const bool behavior = implHeads.contains(expected.implementation);
      size_t markerMatches = 0;
      ZC_IF_SOME(count, markersByImpl.find(expected.implementation)) { markerMatches = count; }
      const bool exactBehavior =
          expected.kind == ImplAuthorityKind::Behavior && behavior && markerMatches == 0;
      const bool exactMarker =
          expected.kind == ImplAuthorityKind::Marker && !behavior && markerMatches == 1;
      if (!exactBehavior && !exactMarker) {
        return reject(checkerInvariant(!behavior && markerMatches == 0
                                           ? CheckerInvariantKind::MissingRequiredFact
                                           : CheckerInvariantKind::InvalidFact,
                                       candidate.module, 0));
      }
      insertIfMissing(sourceImpls, expected.implementation);
    }
    for (const auto& head : candidate.implHeads) {
      if (!sourceImpls.contains(head.impl)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    for (const auto& fact : candidate.markerFacts) {
      const auto implementation = fact.evidence.variant().get<ExplicitMarkerEvidence>().impl;
      if (!sourceImpls.contains(implementation)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }

    zc::HashSet<DefinitionAndKind> requiredSignatures;
    requiredSignatures.reserve(input.requiredSignatures.size());
    for (const auto& requirement : input.requiredSignatures) {
      const auto actualKind = signatureKinds.find(requirement.definition);
      if (actualKind == zc::none || ZC_ASSERT_NONNULL(actualKind) != requirement.definitionKind) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
      insertIfMissing(requiredSignatures,
                      DefinitionAndKind{requirement.definition, requirement.definitionKind});
    }
    for (const auto& signature : candidate.signatures) {
      if (!requiredSignatures.contains(
              DefinitionAndKind{signature.definition, signature.definitionKind})) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    zc::HashSet<identity::ImplId> requiredImpls;
    requiredImpls.reserve(input.requiredImplHeads.size());
    for (const auto& requirement : input.requiredImplHeads) {
      if (!implHeads.contains(requirement.implementation)) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
      insertIfMissing(requiredImpls, requirement.implementation);
    }
    for (const auto& head : candidate.implHeads) {
      if (!requiredImpls.contains(head.impl)) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    zc::HashSet<MarkerAndSubject> requiredMarkers;
    requiredMarkers.reserve(input.requiredMarkerFacts.size());
    for (const auto& requirement : input.requiredMarkerFacts) {
      const MarkerAndSubject key{requirement.key.marker, requirement.key.subject};
      if (!markers.contains(key)) {
        return reject(
            checkerInvariant(CheckerInvariantKind::MissingRequiredFact, candidate.module, 0));
      }
      insertIfMissing(requiredMarkers, key);
    }
    for (const auto& fact : candidate.markerFacts) {
      if (!requiredMarkers.contains(MarkerAndSubject{fact.key.marker, fact.key.subject})) {
        return reject(checkerInvariant(CheckerInvariantKind::AdditionalFact, candidate.module, 0));
      }
    }
    if (!detail::scopeGraphIsValid(candidate.signatures.asPtr())) {
      return reject(checkerInvariant(CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }

    zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(records.size());
    for (const auto& record : records) { recordViews.add(record.asPtr()); }
    zc::Vector<zc::ArrayPtr<const uint8_t>> implRecordViews(implRecords.size());
    for (const auto& record : implRecords) { implRecordViews.add(record.asPtr()); }
    zc::Vector<zc::ArrayPtr<const uint8_t>> markerRecordViews(markerRecords.size());
    for (const auto& record : markerRecords) { markerRecordViews.add(record.asPtr()); }
    auto revision = SignatureFactsRevision::computeFramed(
        candidate.contextFingerprint.digest(), owningModule.encode().asPtr(),
        candidate.sourceContentDigest, candidate.bindingSurfaceRevision.digest(),
        candidate.markerPolicyRegistryRevision.digest(), recordViews.asPtr(),
        implRecordViews.asPtr(), markerRecordViews.asPtr());
    if (revision == zc::none) {
      return reject(
          checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, candidate.module, 0));
    }
    ZC_IF_SOME(value, revision) {
      return VerifiedSignatureFacts(
          zc::heap<VerifiedSignatureFacts::Impl>(zc::mv(candidate), zc::mv(value)));
    }
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::signature
