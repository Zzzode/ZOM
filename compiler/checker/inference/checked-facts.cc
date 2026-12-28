// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/basic/sort.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts-internal.h"
#include "compiler/diagnostics/core/diagnostic-info.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::checked {

zc::Maybe<CastKind> pointerCastKind(const type::SemanticTypeStore& types,
                                    identity::SemanticTypeId source,
                                    identity::SemanticTypeId target) {
  using namespace type::semantic;
  const auto from = types.get(source);
  const auto to = types.get(target);
  if (!from.is<type::SemanticTypeLookup>() || !to.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& input = from.get<type::SemanticTypeLookup>().data();
  const auto& output = to.get<type::SemanticTypeLookup>().data();
  if (!output.is<RawPointerTypeData>()) return zc::none;
  if (source == target) return CastKind::PointerIdentity;
  const auto& pointer = output.get<RawPointerTypeData>();
  const bool writable = pointer.mutability == Mutability::Mutable;
  if (input.is<ReferenceTypeData>()) {
    const auto& reference = input.get<ReferenceTypeData>();
    if (reference.referent != pointer.pointee ||
        (writable && reference.mutability != Mutability::Mutable)) {
      return zc::none;
    }
    return writable ? CastKind::ReferenceToRawMutable : CastKind::ReferenceToRawConst;
  }
  if (!input.is<RawPointerTypeData>()) return zc::none;
  const auto& raw = input.get<RawPointerTypeData>();
  if (writable && raw.mutability != Mutability::Mutable) return zc::none;
  return raw.pointee == pointer.pointee ? CastKind::RawMutToConst : CastKind::RawPointerReinterpret;
}

namespace detail {

void encodeAscii(identity::CanonicalEncoder& encoder, zc::StringPtr value) {
  for (const auto character : value) { encoder.encodeUint8(static_cast<uint8_t>(character)); }
}

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  return !lessBytes(left, right) && !lessBytes(right, left);
}

void encodeRaw(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const uint8_t> bytes) {
  for (const auto byte : bytes) encoder.encodeUint8(byte);
}

bool sameBindingTarget(const binder::BindingTarget& left,
                       const binder::BindingTarget& right) noexcept {
  const auto& leftValue = left.value();
  const auto& rightValue = right.value();
  if (leftValue.is<binder::DefinitionBindingTarget>()) {
    return rightValue.is<binder::DefinitionBindingTarget>() &&
           leftValue.get<binder::DefinitionBindingTarget>().definition ==
               rightValue.get<binder::DefinitionBindingTarget>().definition;
  }
  if (leftValue.is<binder::GenericParameterBindingTarget>()) {
    return rightValue.is<binder::GenericParameterBindingTarget>() &&
           leftValue.get<binder::GenericParameterBindingTarget>().parameter ==
               rightValue.get<binder::GenericParameterBindingTarget>().parameter;
  }
  if (leftValue.is<binder::CallableParameterBindingTarget>()) {
    return rightValue.is<binder::CallableParameterBindingTarget>() &&
           leftValue.get<binder::CallableParameterBindingTarget>().parameter ==
               rightValue.get<binder::CallableParameterBindingTarget>().parameter;
  }
  if (leftValue.is<binder::OwnerLocalBindingTarget>()) {
    return rightValue.is<binder::OwnerLocalBindingTarget>() &&
           leftValue.get<binder::OwnerLocalBindingTarget>().binding ==
               rightValue.get<binder::OwnerLocalBindingTarget>().binding;
  }
  return rightValue.is<binder::ModuleBindingTarget>() &&
         leftValue.get<binder::ModuleBindingTarget>().module ==
             rightValue.get<binder::ModuleBindingTarget>().module;
}

signature::CheckerVerificationFailure checkerInvariant(signature::CheckerInvariantKind kind,
                                                       identity::ModuleId module,
                                                       uint32_t ordinal) {
  zc::Maybe<identity::DefId> noOwner;
  zc::Maybe<ast::NodeId> noNode;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> noPath;
  zc::Maybe<identity::Sha256Digest> noExpected;
  zc::Maybe<identity::Sha256Digest> noActual;
  return signature::CheckerVerificationFailure(signature::CheckerInvariantFact{
      kind, signature::CheckerInvariantStage::Verification, module, zc::mv(noOwner), zc::mv(noNode),
      zc::mv(noSpan), zc::mv(noPath), zc::mv(noExpected), zc::mv(noActual), ordinal});
}

}  // namespace detail

using detail::checkerInvariant;
using detail::encodeAscii;
using detail::lessBytes;
using detail::recoveryIsOwned;
using detail::registeredFailure;
using detail::sameBindingTarget;
using detail::sameBytes;
using detail::validateCrossFactRules;
using detail::validateEmbeddedKeys;
using detail::validateStoreContents;
using detail::validateTypedFacts;
using detail::validDefinition;
using detail::validModuleSpan;
using detail::validSourceFailure;
using detail::validType;

namespace {

bool encodeSortedRecords(identity::CanonicalEncoder& encoder,
                         zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> records) {
  zc::Vector<zc::ArrayPtr<const uint8_t>> sorted(records.size());
  for (const auto record : records) {
    if (record.size() == 0) return false;
    sorted.add(record);
  }
  basic::stableSort(sorted.asPtr(), lessBytes);
  for (size_t index = 1; index < sorted.size(); ++index) {
    if (sameBytes(sorted[index - 1], sorted[index])) return false;
  }
  encoder.encodeSequenceSize(sorted.size());
  for (const auto record : sorted) encoder.encodeByteString(record);
  return true;
}

CheckedFactsVerificationResult reject(signature::CheckerVerificationFailure&& failure) {
  zc::Vector<signature::CheckerVerificationFailure> failures;
  failures.add(zc::mv(failure));
  return CheckedFactsInvariantRejected{zc::mv(failures)};
}

template <typename Key, typename Value>
bool recordsAreCanonical(const ImmutableFactMap<Key, Value>& map) {
  if (!map.hasUniqueKeys()) return false;
  const auto entries = map.entries();
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].canonicalRecord.size() == 0) return false;
    if (index > 0 && !lessBytes(entries[index - 1].canonicalRecord.asPtr(),
                                entries[index].canonicalRecord.asPtr())) {
      return false;
    }
  }
  return true;
}

template <typename Value>
bool storeRecordsAreCanonical(zc::ArrayPtr<const FrozenStoreRecord<Value>> records) {
  for (size_t index = 0; index < records.size(); ++index) {
    if (records[index].canonicalRecord.size() == 0) return false;
    if (index > 0 && !lessBytes(records[index - 1].canonicalRecord.asPtr(),
                                records[index].canonicalRecord.asPtr())) {
      return false;
    }
  }
  return true;
}

template <typename Key, typename Value>
zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(const ImmutableFactMap<Key, Value>& map) {
  zc::Vector<zc::ArrayPtr<const uint8_t>> result(map.size());
  for (const auto& entry : map.entries()) result.add(entry.canonicalRecord.asPtr());
  return result;
}

template <typename Value>
zc::Vector<zc::ArrayPtr<const uint8_t>> storeRecordViews(
    zc::ArrayPtr<const FrozenStoreRecord<Value>> records) {
  zc::Vector<zc::ArrayPtr<const uint8_t>> result(records.size());
  for (const auto& record : records) result.add(record.canonicalRecord.asPtr());
  return result;
}

bool hasNodeFact(const CheckedFactsCandidate& candidate, CheckedFactGroup group, ast::NodeId node) {
  switch (group) {
    case CheckedFactGroup::NodeType:
      return candidate.nodeTypes.indexOf(node) != zc::none;
    case CheckedFactGroup::Literal:
      return candidate.literals.indexOf(node) != zc::none;
    case CheckedFactGroup::Aggregate:
      return candidate.aggregates.indexOf(node) != zc::none;
    case CheckedFactGroup::Place:
      return candidate.places.indexOf(node) != zc::none;
    case CheckedFactGroup::Coercion:
      return candidate.coercions.indexOf(node) != zc::none;
    case CheckedFactGroup::Cast:
      return candidate.casts.indexOf(node) != zc::none;
    case CheckedFactGroup::Call:
      return candidate.calls.indexOf(node) != zc::none;
    case CheckedFactGroup::Member:
      return candidate.members.indexOf(node) != zc::none;
    case CheckedFactGroup::Index:
      return candidate.indexes.indexOf(node) != zc::none;
    case CheckedFactGroup::Pattern:
      return candidate.patterns.indexOf(node) != zc::none;
    case CheckedFactGroup::MarkerObligation:
      return candidate.markerObligations.indexOf(node) != zc::none;
    case CheckedFactGroup::Exhaustiveness:
      return candidate.exhaustiveness.indexOf(node) != zc::none;
    case CheckedFactGroup::UnsafeOperation:
      return candidate.unsafeOperations.indexOf(node) != zc::none;
    case CheckedFactGroup::ErrorUnionShape:
      return candidate.errorUnionShapes.indexOf(node) != zc::none;
    case CheckedFactGroup::ErrorOperator:
      return candidate.errorOperators.indexOf(node) != zc::none;
    case CheckedFactGroup::Spawn:
      return candidate.taskSpawns.indexOf(node) != zc::none;
    case CheckedFactGroup::Join:
      return candidate.taskJoins.indexOf(node) != zc::none;
    case CheckedFactGroup::DefinitionType:
    case CheckedFactGroup::Constant:
    case CheckedFactGroup::Capture:
      return false;
  }
  return false;
}

bool hasDefinitionFact(const CheckedFactsCandidate& candidate, CheckedFactGroup group,
                       identity::DefId definition) {
  switch (group) {
    case CheckedFactGroup::DefinitionType:
      return candidate.definitionTypes.indexOf(definition) != zc::none;
    case CheckedFactGroup::Constant:
      return candidate.constants.indexOf(definition) != zc::none;
    default:
      return false;
  }
}

template <typename Id>
struct FactRequirementKey final {
  CheckedFactGroup group;
  Id id;

  bool operator==(const FactRequirementKey&) const noexcept = default;
  uint32_t hashCode() const noexcept { return zc::hashCode(group, id); }
};

}  // namespace

CaptureKey CaptureKey::clone() const { return CaptureKey{closure.clone(), target.clone()}; }

uint32_t CaptureKey::hashCode() const {
  uint32_t ownerHash = 0;
  const auto& owner = closure.owner();
  ZC_IF_SOME(key, owner.definitionKey()) { ownerHash = zc::hashCode(key.bytes()); }
  ZC_IF_SOME(key, owner.moduleKey()) {
    // Module keys compare structurally. Use their source-independent component path.
    for (const auto& segment : key.path()) { ownerHash = zc::hashCode(ownerHash, segment.text()); }
  }
  const auto& binding = target.value();
  uint32_t targetHash = 0;
  ZC_IF_SOME(value, binding.tryGet<binder::DefinitionBindingTarget>()) {
    targetHash = value.definition.hashCode();
  }
  ZC_IF_SOME(value, binding.tryGet<binder::GenericParameterBindingTarget>()) {
    targetHash = value.parameter.hashCode();
  }
  ZC_IF_SOME(value, binding.tryGet<binder::CallableParameterBindingTarget>()) {
    targetHash = value.parameter.hashCode();
  }
  ZC_IF_SOME(value, binding.tryGet<binder::OwnerLocalBindingTarget>()) {
    targetHash = zc::hashCode(value.binding.index());
  }
  ZC_IF_SOME(value, binding.tryGet<binder::ModuleBindingTarget>()) {
    targetHash = value.module.hashCode();
  }
  return zc::hashCode(ownerHash, closure.role(), closure.path().components(), binding.which(),
                      targetHash);
}

bool CaptureKey::operator==(const CaptureKey& other) const noexcept {
  return closure == other.closure && sameBindingTarget(target, other.target);
}

zc::Maybe<FrozenSubstitutionStore> FrozenSubstitutionStore::from(
    identity::SemanticContextBrand semanticContext, identity::RegistryBrand issuer,
    zc::Vector<Record>&& records) {
  if (!semanticContext.isValid() || !issuer.belongsTo(semanticContext) ||
      records.size() > UINT32_MAX) {
    return zc::none;
  }
  return FrozenSubstitutionStore(
      zc::heap<FrozenSubstitutionStore::Impl>(semanticContext, issuer, zc::mv(records)));
}
FrozenSubstitutionStore::FrozenSubstitutionStore(zc::Own<Impl>&& value) noexcept
    : impl(zc::mv(value)) {}
FrozenSubstitutionStore::~FrozenSubstitutionStore() noexcept(false) = default;
FrozenSubstitutionStore::FrozenSubstitutionStore(FrozenSubstitutionStore&&) noexcept = default;
FrozenSubstitutionStore& FrozenSubstitutionStore::operator=(FrozenSubstitutionStore&&) noexcept =
    default;
identity::SemanticContextBrand FrozenSubstitutionStore::semanticContext() const noexcept {
  return impl->context;
}
identity::RegistryBrand FrozenSubstitutionStore::issuer() const noexcept { return impl->issuer; }
zc::ArrayPtr<const FrozenSubstitutionStore::Record> FrozenSubstitutionStore::records()
    const noexcept {
  return impl->records.asPtr();
}
zc::Maybe<CanonicalSubstitutionId> FrozenSubstitutionStore::idAt(uint32_t index) const noexcept {
  if (index >= impl->records.size()) return zc::none;
  return CanonicalSubstitutionTag::issue(impl->context, impl->issuer, index);
}
bool FrozenSubstitutionStore::contains(CanonicalSubstitutionId id) const noexcept {
  return id.belongsTo(impl->issuer) && CanonicalSubstitutionTag::slot(id) < impl->records.size();
}
zc::Maybe<const FrozenSubstitutionStore::Record&> FrozenSubstitutionStore::lookup(
    CanonicalSubstitutionId id) const noexcept {
  if (!contains(id)) { return zc::none; }
  return impl->records[CanonicalSubstitutionTag::slot(id)];
}

zc::Maybe<FrozenWitnessStore> FrozenWitnessStore::from(
    identity::SemanticContextBrand semanticContext, identity::RegistryBrand issuer,
    zc::Vector<Record>&& records) {
  if (!semanticContext.isValid() || !issuer.belongsTo(semanticContext) ||
      records.size() > UINT32_MAX) {
    return zc::none;
  }
  return FrozenWitnessStore(
      zc::heap<FrozenWitnessStore::Impl>(semanticContext, issuer, zc::mv(records)));
}
FrozenWitnessStore::FrozenWitnessStore(zc::Own<Impl>&& value) noexcept : impl(zc::mv(value)) {}
FrozenWitnessStore::~FrozenWitnessStore() noexcept(false) = default;
FrozenWitnessStore::FrozenWitnessStore(FrozenWitnessStore&&) noexcept = default;
FrozenWitnessStore& FrozenWitnessStore::operator=(FrozenWitnessStore&&) noexcept = default;
identity::SemanticContextBrand FrozenWitnessStore::semanticContext() const noexcept {
  return impl->context;
}
identity::RegistryBrand FrozenWitnessStore::issuer() const noexcept { return impl->issuer; }
zc::ArrayPtr<const FrozenWitnessStore::Record> FrozenWitnessStore::records() const noexcept {
  return impl->records.asPtr();
}
zc::Maybe<WitnessArgumentsId> FrozenWitnessStore::idAt(uint32_t index) const noexcept {
  if (index >= impl->records.size()) return zc::none;
  return WitnessArgumentsTag::issue(impl->context, impl->issuer, index);
}
bool FrozenWitnessStore::contains(WitnessArgumentsId id) const noexcept {
  return id.belongsTo(impl->issuer) && WitnessArgumentsTag::slot(id) < impl->records.size();
}
zc::Maybe<const FrozenWitnessStore::Record&> FrozenWitnessStore::lookup(
    WitnessArgumentsId id) const noexcept {
  if (!contains(id)) { return zc::none; }
  return impl->records[WitnessArgumentsTag::slot(id)];
}

zc::Maybe<FrozenRecoveryLedger> FrozenRecoveryLedger::from(
    identity::SemanticContextBrand semanticContext, identity::RegistryBrand issuer,
    uint32_t errorCount, zc::Array<uint8_t>&& canonicalRecord) {
  if (!semanticContext.isValid() || !issuer.belongsTo(semanticContext) || errorCount == 0 ||
      canonicalRecord.size() == 0) {
    return zc::none;
  }
  return FrozenRecoveryLedger(semanticContext, issuer, errorCount, zc::mv(canonicalRecord));
}
zc::Maybe<TypeErrorId> FrozenRecoveryLedger::idAt(uint32_t index) const noexcept {
  if (index >= errorCountValue) return zc::none;
  return TypeErrorTag::issue(context, registry, index);
}
bool FrozenRecoveryLedger::contains(TypeErrorId id) const noexcept {
  return id.belongsTo(registry) && TypeErrorTag::slot(id) < errorCountValue;
}

CheckedFactsRevision::CheckedFactsRevision(const identity::Sha256Digest& value) noexcept
    : value(value) {}
const identity::Sha256Digest& CheckedFactsRevision::digest() const noexcept { return value; }

zc::Maybe<CheckedFactsRevision> CheckedFactsRevision::computeFramed(
    const identity::Sha256Digest& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedOwningModule,
    const identity::Sha256Digest& sourceContentDigest,
    const identity::Sha256Digest& parsedModuleReceipt,
    const identity::Sha256Digest& signatureFactsRevision,
    const identity::Sha256Digest& importedSignatureViewRevision,
    const identity::Sha256Digest& coherenceViewRevision,
    const identity::SemanticCompilerOptionsKey& semanticOptions,
    const CheckedFactsCanonicalGroups& groups) {
  if (expandedOwningModule.size() == 0) return zc::none;
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.checked-facts-revision"_zcc);
  encoder.encodeUint8(0);
  encoder.encodeDigest(contextFingerprint);
  encoder.encodeByteString(expandedOwningModule);
  encoder.encodeDigest(sourceContentDigest);
  encoder.encodeDigest(parsedModuleReceipt);
  encoder.encodeDigest(signatureFactsRevision);
  encoder.encodeDigest(importedSignatureViewRevision);
  encoder.encodeDigest(coherenceViewRevision);
  semanticOptions.encode(encoder);
  // Keep the canonical position of each retired record group.
  const zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> frame[] = {
      groups.substitutions,
      groups.witnesses,
      groups.nodeTypes,
      groups.definitionTypes,
      groups.literals,
      groups.constants,
      groups.aggregates,
      groups.places,
      groups.coercions,
      groups.casts,
      groups.calls,
      {},  // Reserved compoundAssignments sequence.
      groups.members,
      groups.indexes,
      groups.patterns,
      {},  // Reserved observedOperations sequence.
      groups.captures,
      groups.markerObligations,
      groups.exhaustiveness,
      groups.unsafeOperations,
      {},  // Reserved projections sequence.
      {},  // Reserved obligations sequence.
      groups.errorUnionShapes,
      groups.errorOperators,
      groups.taskSpawns,
      groups.taskJoins,
  };
  for (const auto records : frame) {
    if (!encodeSortedRecords(encoder, records)) return zc::none;
  }
  ZC_IF_SOME(digest, identity::sha256(encoder.finish().asPtr())) {
    return CheckedFactsRevision(digest);
  }
  return zc::none;
}

struct VerifiedCheckedFacts::Impl final {
  Impl(CheckedFactsCandidate&& candidate, CheckedFactsRevision&& revision)
      : revision(zc::mv(revision)),
        semanticContext(candidate.semanticContext),
        contextFingerprint(zc::mv(candidate.contextFingerprint)),
        module(candidate.module),
        sourceContentDigest(candidate.sourceContentDigest),
        parsedModuleReceipt(candidate.parsedModuleReceipt),
        signatureFactsRevision(candidate.signatureFactsRevision),
        importedSignatureViewRevision(candidate.importedSignatureViewRevision),
        coherenceViewRevision(candidate.coherenceViewRevision),
        semanticOptions(candidate.semanticOptions),
        substitutionStore(zc::mv(candidate.substitutionStore)),
        witnessStore(zc::mv(candidate.witnessStore)),
        nodeTypes(zc::mv(candidate.nodeTypes)),
        definitionTypes(zc::mv(candidate.definitionTypes)),
        literals(zc::mv(candidate.literals)),
        constants(zc::mv(candidate.constants)),
        aggregates(zc::mv(candidate.aggregates)),
        places(zc::mv(candidate.places)),
        coercions(zc::mv(candidate.coercions)),
        casts(zc::mv(candidate.casts)),
        calls(zc::mv(candidate.calls)),
        members(zc::mv(candidate.members)),
        indexes(zc::mv(candidate.indexes)),
        patterns(zc::mv(candidate.patterns)),
        captures(zc::mv(candidate.captures)),
        markerObligations(zc::mv(candidate.markerObligations)),
        exhaustiveness(zc::mv(candidate.exhaustiveness)),
        unsafeOperations(zc::mv(candidate.unsafeOperations)),
        errorUnionShapes(zc::mv(candidate.errorUnionShapes)),
        errorOperators(zc::mv(candidate.errorOperators)),
        taskSpawns(zc::mv(candidate.taskSpawns)),
        taskJoins(zc::mv(candidate.taskJoins)),
        advisories(zc::mv(candidate.advisories)) {}

  CheckedFactsRevision revision;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  identity::Sha256Digest sourceContentDigest;
  binder::ParsedModuleReceipt parsedModuleReceipt;
  signature::SignatureFactsRevision signatureFactsRevision;
  cross_module::ImportedSignatureViewRevision importedSignatureViewRevision;
  cross_module::CoherenceViewRevision coherenceViewRevision;
  identity::SemanticCompilerOptionsKey semanticOptions;
  FrozenSubstitutionStore substitutionStore;
  FrozenWitnessStore witnessStore;
  NodeTypeMap nodeTypes;
  DefinitionTypeMap definitionTypes;
  LiteralFactMap literals;
  ConstantFactMap constants;
  AggregateFactMap aggregates;
  PlaceFactMap places;
  CoercionFactMap coercions;
  CastFactMap casts;
  CallFactMap calls;
  MemberFactMap members;
  IndexFactMap indexes;
  PatternFactMap patterns;
  CaptureFactMap captures;
  MarkerObligationFactMap markerObligations;
  ExhaustivenessFactMap exhaustiveness;
  UnsafeOperationFactMap unsafeOperations;
  ErrorUnionShapeFactMap errorUnionShapes;
  ErrorOperatorFactMap errorOperators;
  TaskSpawnFactMap taskSpawns;
  TaskJoinFactMap taskJoins;
  zc::Vector<CheckerAdvisoryRef> advisories;
};

VerifiedCheckedFacts::VerifiedCheckedFacts(zc::Own<Impl>&& value) noexcept : impl(zc::mv(value)) {}
VerifiedCheckedFacts::~VerifiedCheckedFacts() noexcept(false) = default;
VerifiedCheckedFacts::VerifiedCheckedFacts(VerifiedCheckedFacts&&) noexcept = default;
VerifiedCheckedFacts& VerifiedCheckedFacts::operator=(VerifiedCheckedFacts&&) noexcept = default;
const CheckedFactsRevision& VerifiedCheckedFacts::revision() const noexcept {
  return impl->revision;
}
identity::SemanticContextBrand VerifiedCheckedFacts::semanticContext() const noexcept {
  return impl->semanticContext;
}
identity::ModuleId VerifiedCheckedFacts::module() const noexcept { return impl->module; }
const signature::SignatureFactsRevision& VerifiedCheckedFacts::signatureFactsRevision()
    const noexcept {
  return impl->signatureFactsRevision;
}
const cross_module::ImportedSignatureViewRevision&
VerifiedCheckedFacts::importedSignatureViewRevision() const noexcept {
  return impl->importedSignatureViewRevision;
}
const cross_module::CoherenceViewRevision& VerifiedCheckedFacts::coherenceViewRevision()
    const noexcept {
  return impl->coherenceViewRevision;
}
const FrozenSubstitutionStore& VerifiedCheckedFacts::substitutionStore() const noexcept {
  return impl->substitutionStore;
}
const FrozenWitnessStore& VerifiedCheckedFacts::witnessStore() const noexcept {
  return impl->witnessStore;
}

#define ZOM_CHECKED_FACT_ACCESSOR_IMPL(name, Type) \
  const Type& VerifiedCheckedFacts::name() const noexcept { return impl->name; }
ZOM_CHECKED_FACT_ACCESSOR_IMPL(nodeTypes, NodeTypeMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(definitionTypes, DefinitionTypeMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(literals, LiteralFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(constants, ConstantFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(aggregates, AggregateFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(places, PlaceFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(coercions, CoercionFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(casts, CastFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(calls, CallFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(members, MemberFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(indexes, IndexFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(patterns, PatternFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(captures, CaptureFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(markerObligations, MarkerObligationFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(exhaustiveness, ExhaustivenessFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(unsafeOperations, UnsafeOperationFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(errorUnionShapes, ErrorUnionShapeFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(errorOperators, ErrorOperatorFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(taskSpawns, TaskSpawnFactMap)
ZOM_CHECKED_FACT_ACCESSOR_IMPL(taskJoins, TaskJoinFactMap)
#undef ZOM_CHECKED_FACT_ACCESSOR_IMPL

zc::ArrayPtr<const CheckerAdvisoryRef> VerifiedCheckedFacts::advisories() const noexcept {
  return impl->advisories.asPtr();
}

CheckedFactsVerificationResult CheckedFactsVerifier::verify(
    CheckedFactsCandidate&& candidate, const CheckedFactsVerificationInput& input) {
  if (input.identities.module(candidate.module) == zc::none) {
    return reject(checkerInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                   candidate.module, 0));
  }
  if (candidate.semanticContext != input.semanticContext ||
      candidate.semanticContext != input.identities.semanticContext() ||
      candidate.semanticContext != input.semanticTypes.context() ||
      candidate.module != input.module ||
      candidate.contextFingerprint.digest() != input.contextFingerprint.digest() ||
      candidate.sourceContentDigest != input.sourceContentDigest ||
      candidate.parsedModuleReceipt.digest() != input.parsedModuleReceipt.digest() ||
      candidate.signatureFactsRevision.digest() != input.signatureFactsRevision.digest() ||
      candidate.importedSignatureViewRevision.digest() !=
          input.importedSignatureViewRevision.digest() ||
      candidate.coherenceViewRevision.digest() != input.coherenceViewRevision.digest() ||
      candidate.semanticOptions != input.semanticOptions ||
      candidate.substitutionStore.semanticContext() != candidate.semanticContext ||
      candidate.witnessStore.semanticContext() != candidate.semanticContext) {
    return reject(checkerInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                   candidate.module, 0));
  }
  auto verifiedModule = input.identities.module(candidate.module);
  if (verifiedModule == zc::none || input.identities.sourceFile(input.source) == zc::none) {
    return reject(checkerInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                   candidate.module, 0));
  }
  ZC_IF_SOME(entry, verifiedModule) {
    if (!input.source.belongsTo(entry.key().crate())) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                     candidate.module, 0));
    }
  }
#define ZOM_VALIDATE_RECORDS(name)                                                          \
  if (!recordsAreCanonical(candidate.name)) {                                               \
    return reject(checkerInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, \
                                   candidate.module, 0));                                   \
  }
  ZOM_VALIDATE_RECORDS(nodeTypes)
  ZOM_VALIDATE_RECORDS(definitionTypes)
  ZOM_VALIDATE_RECORDS(literals)
  ZOM_VALIDATE_RECORDS(constants)
  ZOM_VALIDATE_RECORDS(aggregates)
  ZOM_VALIDATE_RECORDS(places)
  ZOM_VALIDATE_RECORDS(coercions)
  ZOM_VALIDATE_RECORDS(casts)
  ZOM_VALIDATE_RECORDS(calls)
  ZOM_VALIDATE_RECORDS(members)
  ZOM_VALIDATE_RECORDS(indexes)
  ZOM_VALIDATE_RECORDS(patterns)
  ZOM_VALIDATE_RECORDS(captures)
  ZOM_VALIDATE_RECORDS(markerObligations)
  ZOM_VALIDATE_RECORDS(exhaustiveness)
  ZOM_VALIDATE_RECORDS(unsafeOperations)
  ZOM_VALIDATE_RECORDS(errorUnionShapes)
  ZOM_VALIDATE_RECORDS(errorOperators)
  ZOM_VALIDATE_RECORDS(taskSpawns)
  ZOM_VALIDATE_RECORDS(taskJoins)
#undef ZOM_VALIDATE_RECORDS
  if (!storeRecordsAreCanonical(candidate.substitutionStore.records()) ||
      !storeRecordsAreCanonical(candidate.witnessStore.records())) {
    return reject(checkerInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                   candidate.module, 0));
  }

  using NodeRequirementKey = FactRequirementKey<uint32_t>;
  zc::HashSet<NodeRequirementKey> nodeRequirements;
  nodeRequirements.reserve(input.nodeRequirements.size());
  for (size_t index = 0; index < input.nodeRequirements.size(); ++index) {
    const auto& requirement = input.nodeRequirements[index];
    // Syntax identifies possible unsafe sites. Only the resolved operation
    // determines whether a dereference, cast or call requires acknowledgement.
    const bool optionalGroup = requirement.group == CheckedFactGroup::UnsafeOperation;
    if (!requirement.node || requirement.key.schemaPreorder == UINT32_MAX ||
        (!optionalGroup && !hasNodeFact(candidate, requirement.group, requirement.node))) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                                     candidate.module, static_cast<uint32_t>(index)));
    }
    ZC_IF_SOME(moduleEntry, verifiedModule) {
      if (!validModuleSpan(moduleEntry.key(), input.source, requirement.key.sourceSpan)) {
        return reject(checkerInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                       candidate.module, static_cast<uint32_t>(index)));
      }
    }
    const NodeRequirementKey key{requirement.group, requirement.node.value};
    if (nodeRequirements.contains(key)) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::AdditionalFact,
                                     candidate.module, static_cast<uint32_t>(index)));
    }
    nodeRequirements.insert(key);
  }
  using DefinitionRequirementKey = FactRequirementKey<identity::DefId>;
  zc::HashSet<DefinitionRequirementKey> definitionRequirements;
  definitionRequirements.reserve(input.definitionRequirements.size());
  for (size_t index = 0; index < input.definitionRequirements.size(); ++index) {
    const auto& requirement = input.definitionRequirements[index];
    if (!hasDefinitionFact(candidate, requirement.group, requirement.definition)) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                                     candidate.module, static_cast<uint32_t>(index)));
    }
    const DefinitionRequirementKey key{requirement.group, requirement.definition};
    if (!definitionRequirements.contains(key)) { definitionRequirements.insert(key); }
  }
  for (size_t index = 0; index < input.captureRequirements.size(); ++index) {
    if (candidate.captures.indexOf(input.captureRequirements[index].key) == zc::none) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                                     candidate.module, static_cast<uint32_t>(index)));
    }
  }

#define ZOM_REJECT_ADDITIONAL_NODE(name, group)                                                    \
  for (const auto& entry : candidate.name.entries()) {                                             \
    if (!nodeRequirements.contains(                                                                \
            NodeRequirementKey{CheckedFactGroup::group, entry.key.value})) {                       \
      return reject(                                                                               \
          checkerInvariant(signature::CheckerInvariantKind::AdditionalFact, candidate.module, 0)); \
    }                                                                                              \
  }
  ZOM_REJECT_ADDITIONAL_NODE(nodeTypes, NodeType)
  ZOM_REJECT_ADDITIONAL_NODE(literals, Literal)
  ZOM_REJECT_ADDITIONAL_NODE(aggregates, Aggregate)
  ZOM_REJECT_ADDITIONAL_NODE(places, Place)
  ZOM_REJECT_ADDITIONAL_NODE(coercions, Coercion)
  ZOM_REJECT_ADDITIONAL_NODE(casts, Cast)
  ZOM_REJECT_ADDITIONAL_NODE(calls, Call)
  ZOM_REJECT_ADDITIONAL_NODE(members, Member)
  ZOM_REJECT_ADDITIONAL_NODE(indexes, Index)
  ZOM_REJECT_ADDITIONAL_NODE(patterns, Pattern)
  ZOM_REJECT_ADDITIONAL_NODE(markerObligations, MarkerObligation)
  ZOM_REJECT_ADDITIONAL_NODE(exhaustiveness, Exhaustiveness)
  // ErrorUnionShape facts are produced on the operand (call) node, while the
  // requirement is placed on the error operator node. The cross-fact rules
  // and recordsMatch validate their contents, so no additional-fact check.
  ZOM_REJECT_ADDITIONAL_NODE(errorOperators, ErrorOperator)
  ZOM_REJECT_ADDITIONAL_NODE(taskSpawns, Spawn)
  ZOM_REJECT_ADDITIONAL_NODE(taskJoins, Join)
#undef ZOM_REJECT_ADDITIONAL_NODE

  for (const auto& entry : candidate.definitionTypes.entries()) {
    if (!definitionRequirements.contains(
            DefinitionRequirementKey{CheckedFactGroup::DefinitionType, entry.key})) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
  }
  for (const auto& entry : candidate.constants.entries()) {
    if (!definitionRequirements.contains(
            DefinitionRequirementKey{CheckedFactGroup::Constant, entry.key})) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
  }
  for (const auto& entry : candidate.captures.entries()) {
    bool required = false;
    for (const auto& requirement : input.captureRequirements) {
      if (requirement.key == entry.key) required = true;
    }
    if (!required) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::AdditionalFact, candidate.module, 0));
    }
  }

  if (!CheckedFactsCanonicalCodec::recordsMatch(candidate, input)) {
    return reject(checkerInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                   candidate.module, 0));
  }

  if (!validateEmbeddedKeys(candidate) || !validateCrossFactRules(candidate) ||
      !validateStoreContents(candidate, input)) {
    return reject(
        checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
  }
  ZC_IF_SOME(moduleEntry, verifiedModule) {
    if (!validateTypedFacts(candidate, input, moduleEntry.key())) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }
  }
  for (const auto& entry : candidate.nodeTypes.entries()) {
    if (!entry.key || !validType(input.semanticTypes, entry.value)) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }
  }
  for (const auto& entry : candidate.definitionTypes.entries()) {
    if (!validDefinition(input.identities, entry.key) ||
        !validType(input.semanticTypes, entry.value)) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }
  }
  for (const auto& entry : candidate.literals.entries()) {
    if (entry.value.literal.tag() > signature::CanonicalConstValueTag::Unit ||
        !validType(input.semanticTypes, entry.value.type)) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }
  }
  zc::Vector<uint32_t> constantOrdinals;
  for (const auto& entry : candidate.constants.entries()) {
    if (entry.key != entry.value.definition || !validDefinition(input.identities, entry.key) ||
        !validType(input.semanticTypes, entry.value.type) ||
        !recordsAreCanonical(entry.value.dependencies)) {
      return reject(
          checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
    }
    for (const auto existing : constantOrdinals) {
      if (existing == entry.value.sourceOrdinal) {
        return reject(
            checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
      }
    }
    constantOrdinals.add(entry.value.sourceOrdinal);
    for (const auto& dependency : entry.value.dependencies.entries()) {
      if (dependency.key == entry.key || input.identities.definition(dependency.key) == zc::none) {
        return reject(
            checkerInvariant(signature::CheckerInvariantKind::InvalidFact, candidate.module, 0));
      }
    }
  }

  for (const auto& ledger : candidate.recoveryLedgers) {
    if (ledger.semanticContext() != candidate.semanticContext ||
        ledger.canonicalRecord().size() == 0) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                                     candidate.module, 0));
    }
  }
  for (const auto& failure : candidate.sourceFailures) {
    bool sourceFailureIsValid = false;
    ZC_IF_SOME(moduleEntry, verifiedModule) {
      sourceFailureIsValid =
          validSourceFailure(failure, candidate.module, input, moduleEntry.key());
    }
    if (diagnostics::getDiagnosticInfo(failure.diagnostic.diagnosticId()).argCount !=
            failure.arguments.size() ||
        !registeredFailure(failure, input.registeredPrimaryFailures, candidate.module,
                           input.identities, input.semanticTypes) ||
        !recoveryIsOwned(failure, candidate.recoveryLedgers.asPtr()) || !sourceFailureIsValid) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::InvalidEmitterOrdinal,
                                     candidate.module, 0));
    }
    ZC_IF_SOME(moduleEntry, verifiedModule) {
      if (!validModuleSpan(moduleEntry.key(), input.source, failure.primarySpan)) {
        return reject(checkerInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                       candidate.module, 0));
      }
    }
  }
  if (candidate.sourceFailures.size() != 0) {
    return CheckedFactsSourceRejected{zc::mv(candidate.sourceFailures),
                                      zc::mv(candidate.advisories),
                                      zc::mv(candidate.recoveryLedgers)};
  }
  if (candidate.recoveryLedgers.size() != 0) {
    return reject(
        checkerInvariant(signature::CheckerInvariantKind::InferenceLifecycle, candidate.module, 0));
  }

  zc::Vector<zc::ArrayPtr<const uint8_t>> substitutions =
      storeRecordViews(candidate.substitutionStore.records());
  zc::Vector<zc::ArrayPtr<const uint8_t>> witnesses =
      storeRecordViews(candidate.witnessStore.records());
#define ZOM_RECORD_VIEWS(name) auto name##Records = recordViews(candidate.name)
  ZOM_RECORD_VIEWS(nodeTypes);
  ZOM_RECORD_VIEWS(definitionTypes);
  ZOM_RECORD_VIEWS(literals);
  ZOM_RECORD_VIEWS(constants);
  ZOM_RECORD_VIEWS(aggregates);
  ZOM_RECORD_VIEWS(places);
  ZOM_RECORD_VIEWS(coercions);
  ZOM_RECORD_VIEWS(casts);
  ZOM_RECORD_VIEWS(calls);
  ZOM_RECORD_VIEWS(members);
  ZOM_RECORD_VIEWS(indexes);
  ZOM_RECORD_VIEWS(patterns);
  ZOM_RECORD_VIEWS(captures);
  ZOM_RECORD_VIEWS(markerObligations);
  ZOM_RECORD_VIEWS(exhaustiveness);
  ZOM_RECORD_VIEWS(unsafeOperations);
  ZOM_RECORD_VIEWS(errorUnionShapes);
  ZOM_RECORD_VIEWS(errorOperators);
  ZOM_RECORD_VIEWS(taskSpawns);
  ZOM_RECORD_VIEWS(taskJoins);
#undef ZOM_RECORD_VIEWS

  const CheckedFactsCanonicalGroups groups{substitutions.asPtr(),
                                           witnesses.asPtr(),
                                           nodeTypesRecords.asPtr(),
                                           definitionTypesRecords.asPtr(),
                                           literalsRecords.asPtr(),
                                           constantsRecords.asPtr(),
                                           aggregatesRecords.asPtr(),
                                           placesRecords.asPtr(),
                                           coercionsRecords.asPtr(),
                                           castsRecords.asPtr(),
                                           callsRecords.asPtr(),
                                           membersRecords.asPtr(),
                                           indexesRecords.asPtr(),
                                           patternsRecords.asPtr(),
                                           capturesRecords.asPtr(),
                                           markerObligationsRecords.asPtr(),
                                           exhaustivenessRecords.asPtr(),
                                           unsafeOperationsRecords.asPtr(),
                                           errorUnionShapesRecords.asPtr(),
                                           errorOperatorsRecords.asPtr(),
                                           taskSpawnsRecords.asPtr(),
                                           taskJoinsRecords.asPtr()};
  ZC_IF_SOME(entry, verifiedModule) {
    auto moduleBytes = entry.key().encode();
    auto revision = CheckedFactsRevision::computeFramed(
        candidate.contextFingerprint.digest(), moduleBytes.asPtr(), candidate.sourceContentDigest,
        candidate.parsedModuleReceipt.digest(), candidate.signatureFactsRevision.digest(),
        candidate.importedSignatureViewRevision.digest(), candidate.coherenceViewRevision.digest(),
        candidate.semanticOptions, groups);
    if (revision == zc::none) {
      return reject(checkerInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                     candidate.module, 0));
    }
    ZC_IF_SOME(value, revision) {
      return VerifiedCheckedFacts(
          zc::heap<VerifiedCheckedFacts::Impl>(zc::mv(candidate), zc::mv(value)));
    }
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::checked
