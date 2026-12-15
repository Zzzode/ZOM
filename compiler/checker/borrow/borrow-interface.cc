// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/borrow/borrow-interface.h"

#include "compiler/basic/sort.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/string.h"

namespace zomlang::compiler::checker::borrow {
namespace {

void append(zc::Vector<uint8_t>& output, zc::ArrayPtr<const uint8_t> bytes) {
  output.addAll(bytes);
}

void appendDomain(zc::Vector<uint8_t>& output, zc::StringPtr domain) {
  for (const auto byte : domain) { output.add(static_cast<uint8_t>(byte)); }
  output.add(0);
}

void appendUint32(zc::Vector<uint8_t>& output, uint32_t value) {
  for (uint32_t index = 0; index < 4; ++index) {
    output.add(static_cast<uint8_t>((value >> (24U - index * 8U)) & 0xffU));
  }
}

void appendUint64(zc::Vector<uint8_t>& output, uint64_t value) {
  for (uint32_t index = 0; index < 8; ++index) {
    output.add(static_cast<uint8_t>((value >> (56U - index * 8U)) & 0xffU));
  }
}

void appendByteString(zc::Vector<uint8_t>& output, zc::ArrayPtr<const uint8_t> bytes) {
  appendUint64(output, bytes.size());
  append(output, bytes);
}

bool less(const BorrowInputRegion& left, const BorrowInputRegion& right) {
  if (left.tag() != right.tag()) {
    return static_cast<uint8_t>(left.tag()) < static_cast<uint8_t>(right.tag());
  }
  return left.tag() == BorrowInputRegionTag::Parameter &&
         left.parameterIndex() < right.parameterIndex();
}

bool less(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const size_t common = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < common; ++index) {
    if (left[index] != right[index]) { return left[index] < right[index]; }
  }
  return left.size() < right.size();
}

void appendInput(zc::Vector<uint8_t>& output, const BorrowInputRegion& input) {
  output.add(static_cast<uint8_t>(input.tag()));
  if (input.tag() == BorrowInputRegionTag::Parameter) {
    appendUint32(output, input.parameterIndex());
  }
}

}  // namespace

BorrowInputRegion::BorrowInputRegion(BorrowInputRegionTag tag, uint32_t parameterIndex) noexcept
    : tagValue(tag), parameterIndexValue(parameterIndex) {}

BorrowInputRegion BorrowInputRegion::receiver() noexcept {
  return BorrowInputRegion(BorrowInputRegionTag::Receiver, 0);
}

BorrowInputRegion BorrowInputRegion::parameter(uint32_t index) noexcept {
  return BorrowInputRegion(BorrowInputRegionTag::Parameter, index);
}

BorrowInputRegionTag BorrowInputRegion::tag() const noexcept { return tagValue; }
uint32_t BorrowInputRegion::parameterIndex() const noexcept { return parameterIndexValue; }

bool BorrowInputRegion::operator==(const BorrowInputRegion& other) const noexcept {
  return tagValue == other.tagValue && (tagValue == BorrowInputRegionTag::Receiver ||
                                        parameterIndexValue == other.parameterIndexValue);
}

BorrowReturnRelation::BorrowReturnRelation(BorrowReturnRelationTag tag,
                                           BorrowInputRegion source) noexcept
    : tagValue(tag), sourceValue(source) {}

BorrowReturnRelation BorrowReturnRelation::none() noexcept {
  return BorrowReturnRelation(BorrowReturnRelationTag::None, BorrowInputRegion::receiver());
}

BorrowReturnRelation BorrowReturnRelation::directRoot(BorrowInputRegion source) noexcept {
  return BorrowReturnRelation(BorrowReturnRelationTag::DirectRoot, source);
}

BorrowReturnRelationTag BorrowReturnRelation::tag() const noexcept { return tagValue; }
const BorrowInputRegion& BorrowReturnRelation::source() const noexcept { return sourceValue; }

BorrowSignatureSummary BorrowSignatureSummary::clone() const {
  zc::Vector<BorrowInputRegion> inputs(directInputs.size());
  for (const auto& input : directInputs) { inputs.add(input); }
  return BorrowSignatureSummary{callable, zc::mv(inputs), returnRelation};
}

BorrowSignatureFailure BorrowSignatureFailure::clone() const {
  return BorrowSignatureFailure{kind, callable, primarySpan.clone(), declarationSpan.clone(),
                                traversalOrdinal};
}

zc::Maybe<zc::Array<uint8_t>> BorrowSignatureCanonicalCodec::encodeFramed(
    const BorrowSignatureSummary& summary, zc::ArrayPtr<const uint8_t> expandedCallableKey) {
  if (expandedCallableKey.size() == 0) { return zc::none; }
  for (size_t index = 0; index < summary.directInputs.size(); ++index) {
    if (index != 0 && !less(summary.directInputs[index - 1], summary.directInputs[index])) {
      return zc::none;
    }
  }
  if (summary.returnRelation.tag() == BorrowReturnRelationTag::DirectRoot) {
    bool found = false;
    for (const auto& input : summary.directInputs) {
      if (input == summary.returnRelation.source()) { found = true; }
    }
    if (!found) { return zc::none; }
  }

  zc::Vector<uint8_t> output;
  appendDomain(output, "zom.borrow-signature-summary"_zc);
  appendByteString(output, expandedCallableKey);
  appendUint64(output, summary.directInputs.size());
  for (const auto& input : summary.directInputs) { appendInput(output, input); }
  output.add(static_cast<uint8_t>(summary.returnRelation.tag()));
  if (summary.returnRelation.tag() == BorrowReturnRelationTag::DirectRoot) {
    appendInput(output, summary.returnRelation.source());
  }
  return output.releaseAsArray();
}

zc::Maybe<zc::Array<uint8_t>> BorrowSignatureCanonicalCodec::encode(
    const BorrowSignatureSummary& summary, const CheckerIdentityAuthority& identities) {
  auto definition = identities.definition(summary.callable);
  ZC_IF_SOME(value, definition) {
    const auto bytes = value.key().encode();
    return encodeFramed(summary, bytes.asPtr());
  }
  return zc::none;
}

BorrowInterfaceRevision::BorrowInterfaceRevision(const identity::Sha256Digest& value) noexcept
    : value(value) {}

const identity::Sha256Digest& BorrowInterfaceRevision::digest() const noexcept { return value; }

zc::Maybe<BorrowInterfaceRevision> BorrowInterfaceRevision::computeFramed(
    const identity::Sha256Digest& contextFingerprint, zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const identity::Sha256Digest& signatureFactsRevision,
    const identity::Sha256Digest& importedSignatureViewRevision,
    zc::ArrayPtr<const zc::ArrayPtr<const uint8_t>> summaryRecords) {
  if (expandedModuleKey.size() == 0) { return zc::none; }
  zc::Vector<uint8_t> output;
  appendDomain(output, "zom.borrow-interface"_zc);
  append(output, contextFingerprint.bytes());
  appendByteString(output, expandedModuleKey);
  append(output, signatureFactsRevision.bytes());
  append(output, importedSignatureViewRevision.bytes());
  appendUint64(output, summaryRecords.size());
  for (size_t index = 0; index < summaryRecords.size(); ++index) {
    if (summaryRecords[index].size() == 0 ||
        (index != 0 && !less(summaryRecords[index - 1], summaryRecords[index]))) {
      return zc::none;
    }
    appendByteString(output, summaryRecords[index]);
  }
  ZC_IF_SOME(digest, identity::sha256(output.asPtr())) { return BorrowInterfaceRevision(digest); }
  return zc::none;
}

namespace {

using ClassifyResult =
    zc::OneOf<BorrowShape, identity::IdentityInvariant, signature::CheckerInvariantFact>;

using TypeSubstitution = type::semantic::TypeSubstitution;

/// \brief Looks one parameter up in the active nominal environment. Borrow
/// classification is a read-only analysis (including the const-store
/// cross-module rebuild), so it resolves parameters lazily here instead of
/// canonicalizing through type::semantic::substituteType.
zc::Maybe<identity::SemanticTypeId> mappedParameter(
    const identity::GenericParameterKey& parameter,
    zc::ArrayPtr<const TypeSubstitution> substitutions) {
  for (const auto& candidate : substitutions) {
    if (candidate.parameter == parameter) { return candidate.argument; }
  }
  return zc::none;
}

zc::Maybe<const signature::SemanticSignature&> findSignature(
    identity::DefId definition, const BorrowInterfaceBuildInput& input) {
  for (const auto& candidate : input.definitions) {
    if (candidate.definition == definition) { return candidate; }
  }
  for (const auto& candidate : input.supportDefinitions) {
    if (candidate.definition == definition) { return candidate; }
  }
  // A definition this module does not own is a verified import: its nominal
  // shape and field records live in the requester-scoped imported view, which
  // is the only authority for a foreign definition.
  if (input.importedSignatures != nullptr) {
    auto imported = input.importedSignatures->lookupDefinition(definition);
    if (imported != zc::none) { return imported; }
    return input.importedSignatures->supportDefinition(definition);
  }
  return zc::none;
}

/// \brief True when the callable definition is a concrete method provided by a
/// standalone `impl Interface for Type` block (an Implementation owner in its
/// stable owner chain), mirroring signature-facts' implementationOccurrence
/// owner detection.
///
/// Such a method publishes its signature at module scope
/// (`implementationSignatureScope`), so an implicit receiver legitimately has
/// no member-scope owner nominal even though the callable carries one. A
/// receiver on any other module-scoped callable stays a malformed signature.
bool providedByImplementation(identity::DefId callable, const BorrowInterfaceBuildInput& input) {
  ZC_IF_SOME(entry, input.identities.definition(callable)) {
    for (const auto& owner : entry.record().owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) { return true; }
    }
  }
  return false;
}

signature::CheckerInvariantFact checkerFailure(const BorrowInterfaceBuildInput& input,
                                               signature::CheckerInvariantKind kind,
                                               zc::Maybe<identity::DefId>&& owner,
                                               zc::Maybe<identity::SourceSpan>&& span,
                                               uint32_t ordinal) {
  return signature::CheckerInvariantFact{kind,
                                         signature::CheckerInvariantStage::Signature,
                                         input.module,
                                         zc::mv(owner),
                                         zc::none,
                                         zc::mv(span),
                                         zc::Vector<uint32_t>(),
                                         zc::none,
                                         zc::none,
                                         ordinal};
}

BorrowShape contained(BorrowShape shape) {
  return shape == BorrowShape::DirectRootRegion ? BorrowShape::NestedRegion : shape;
}

BorrowShape join(BorrowShape left, BorrowShape right) {
  left = contained(left);
  right = contained(right);
  const auto rank = [](BorrowShape shape) {
    switch (shape) {
      case BorrowShape::NoRegion:
        return uint8_t{0};
      case BorrowShape::NestedRegion:
        return uint8_t{1};
      case BorrowShape::ParametricRegion:
        return uint8_t{2};
      case BorrowShape::OpaqueRegion:
        return uint8_t{3};
      case BorrowShape::DirectRootRegion:
        return uint8_t{1};
    }
    ZC_UNREACHABLE
  };
  return rank(left) < rank(right) ? right : left;
}

ClassifyResult classifyType(identity::SemanticTypeId typeId, const BorrowInterfaceBuildInput& input,
                            zc::ArrayPtr<const TypeSubstitution> substitutions,
                            zc::Vector<identity::DefId>& activeNominals, identity::DefId owner,
                            uint32_t ordinal) {
  auto lookup = input.semanticTypes.get(typeId);
  if (lookup.is<identity::IdentityInvariant>()) {
    return zc::mv(lookup.get<identity::IdentityInvariant>());
  }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  using namespace type::semantic;
  switch (data.tag()) {
    case TypeDataTag::Primitive:
    case TypeDataTag::RawPointer:
    case TypeDataTag::Function:
      return BorrowShape::NoRegion;
    case TypeDataTag::Reference:
      return BorrowShape::DirectRootRegion;
    case TypeDataTag::TypeParameter: {
      const auto& parameter = data.get<TypeParameterTypeData>().parameter;
      ZC_IF_SOME(argument, mappedParameter(parameter, substitutions)) {
        return classifyType(argument, input, substitutions, activeNominals, owner, ordinal);
      }
      return BorrowShape::ParametricRegion;
    }
    case TypeDataTag::InterfaceBound:
    case TypeDataTag::InterfaceSelf:
      return BorrowShape::OpaqueRegion;
    case TypeDataTag::Existential:
      // An existential (dyn) value carries no expressible region contract in
      // the current slice. The body checker admits concrete-to-dyn erasure at
      // annotated initializer, argument, and return sites; classifying the
      // existential as no-region lets the borrow signature check publish
      // instead of rejecting the signature before the body checker runs.
      return BorrowShape::NoRegion;
    case TypeDataTag::Intersection: {
      zc::Maybe<identity::DefId> ownerValue = owner;
      return checkerFailure(input, signature::CheckerInvariantKind::InvalidFact, zc::mv(ownerValue),
                            zc::none, ordinal);
    }
    case TypeDataTag::Slice: {
      auto classified = classifyType(data.get<SliceTypeData>().element, input, substitutions,
                                     activeNominals, owner, ordinal);
      if (!classified.is<BorrowShape>()) { return classified; }
      return contained(classified.get<BorrowShape>());
    }
    case TypeDataTag::Tuple: {
      BorrowShape result = BorrowShape::NoRegion;
      for (const auto child : data.get<TupleTypeData>().elements) {
        auto classified = classifyType(child, input, substitutions, activeNominals, owner, ordinal);
        if (!classified.is<BorrowShape>()) { return classified; }
        result = join(result, classified.get<BorrowShape>());
      }
      return result;
    }
    case TypeDataTag::Object: {
      BorrowShape result = BorrowShape::NoRegion;
      for (const auto& field : data.get<ObjectTypeData>().fields) {
        auto classified =
            classifyType(field.type, input, substitutions, activeNominals, owner, ordinal);
        if (!classified.is<BorrowShape>()) { return classified; }
        result = join(result, classified.get<BorrowShape>());
      }
      return result;
    }
    case TypeDataTag::DynamicArray: {
      auto classified = classifyType(data.get<DynamicArrayTypeData>().element, input, substitutions,
                                     activeNominals, owner, ordinal);
      if (!classified.is<BorrowShape>()) { return classified; }
      return contained(classified.get<BorrowShape>());
    }
    case TypeDataTag::FixedArray: {
      auto classified = classifyType(data.get<FixedArrayTypeData>().element, input, substitutions,
                                     activeNominals, owner, ordinal);
      if (!classified.is<BorrowShape>()) { return classified; }
      return contained(classified.get<BorrowShape>());
    }
    case TypeDataTag::Union: {
      BorrowShape result = BorrowShape::NoRegion;
      for (const auto child : data.get<UnionTypeData>().alternatives) {
        auto classified = classifyType(child, input, substitutions, activeNominals, owner, ordinal);
        if (!classified.is<BorrowShape>()) { return classified; }
        result = join(result, classified.get<BorrowShape>());
      }
      return result;
    }
    case TypeDataTag::Nominal: {
      const auto& nominalType = data.get<NominalTypeData>();
      for (const auto active : activeNominals) {
        if (active == nominalType.definition) { return BorrowShape::NoRegion; }
      }
      auto nominal = findSignature(nominalType.definition, input);
      if (nominal == zc::none) {
        zc::Maybe<identity::DefId> ownerValue = owner;
        return checkerFailure(input, signature::CheckerInvariantKind::MissingRequiredFact,
                              zc::mv(ownerValue), zc::none, ordinal);
      }
      zc::Maybe<const signature::NominalSignature&> nominalPayload;
      ZC_IF_SOME(nominalValue, nominal) {
        if (!nominalValue.payload.variant().is<signature::NominalSignature>()) {
          zc::Maybe<identity::DefId> ownerValue = owner;
          return checkerFailure(input, signature::CheckerInvariantKind::InvalidFact,
                                zc::mv(ownerValue), zc::none, ordinal);
        }
        nominalPayload = nominalValue.payload.variant().get<signature::NominalSignature>();
      }
      ZC_IF_SOME(payload, nominalPayload) {
        if (payload.genericParameters.size() != nominalType.arguments.size()) {
          zc::Maybe<identity::DefId> ownerValue = owner;
          return checkerFailure(input, signature::CheckerInvariantKind::InvalidFact,
                                zc::mv(ownerValue), zc::none, ordinal);
        }
        zc::Vector<TypeSubstitution> nested(substitutions.size() +
                                            payload.genericParameters.size());
        for (const auto& item : substitutions) {
          nested.add(TypeSubstitution{item.parameter.clone(), item.argument});
        }
        for (size_t index = 0; index < payload.genericParameters.size(); ++index) {
          nested.add(TypeSubstitution{payload.genericParameters[index].parameter.clone(),
                                      nominalType.arguments[index]});
        }
        activeNominals.add(nominalType.definition);
        ZC_DEFER(activeNominals.removeLast());
        BorrowShape result = BorrowShape::NoRegion;
        const auto addComponent = [&](identity::SemanticTypeId component) -> ClassifyResult {
          auto classified =
              classifyType(component, input, nested.asPtr(), activeNominals, owner, ordinal);
          if (classified.is<BorrowShape>()) result = join(result, classified.get<BorrowShape>());
          return classified;
        };
        for (const auto field : payload.fields) {
          auto fieldSignature = findSignature(field, input);
          if (fieldSignature == zc::none) {
            zc::Maybe<identity::DefId> ownerValue = owner;
            return checkerFailure(input, signature::CheckerInvariantKind::MissingRequiredFact,
                                  zc::mv(ownerValue), zc::none, ordinal);
          }
          identity::SemanticTypeId fieldType;
          ZC_IF_SOME(fieldValue, fieldSignature) {
            if (!fieldValue.payload.variant().is<signature::ValueSignature>()) {
              zc::Maybe<identity::DefId> ownerValue = owner;
              return checkerFailure(input, signature::CheckerInvariantKind::InvalidFact,
                                    zc::mv(ownerValue), zc::none, ordinal);
            }
            fieldType = fieldValue.payload.variant().get<signature::ValueSignature>().type;
          }
          auto classified = addComponent(fieldType);
          if (!classified.is<BorrowShape>()) return classified;
        }
        for (const auto variant : payload.variants) {
          const auto signature = findSignature(variant, input);
          if (signature == zc::none) {
            return checkerFailure(input, signature::CheckerInvariantKind::MissingRequiredFact,
                                  zc::Maybe<identity::DefId>(owner), zc::none, ordinal);
          }
          const auto& variantPayload = ZC_ASSERT_NONNULL(signature).payload.variant();
          if (!variantPayload.is<signature::EnumVariantSignature>()) {
            return checkerFailure(input, signature::CheckerInvariantKind::InvalidFact,
                                  zc::Maybe<identity::DefId>(owner), zc::none, ordinal);
          }
          for (const auto type : variantPayload.get<signature::EnumVariantSignature>().payload) {
            auto classified = addComponent(type);
            if (!classified.is<BorrowShape>()) return classified;
          }
        }
        return result;
      }
      ZC_UNREACHABLE
    }
  }
  ZC_UNREACHABLE
}

struct EncodedSummary final {
  BorrowSignatureSummary summary;
  zc::Array<uint8_t> bytes;
};

bool bytesLess(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  return less(left, right);
}

}  // namespace

struct VerifiedBorrowInterfaceSurface::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint, identity::ModuleId module,
       signature::SignatureFactsRevision signatureRevision,
       cross_module::ImportedSignatureViewRevision importedRevision,
       zc::Vector<BorrowSignatureSummary>&& summaries, BorrowInterfaceRevision revision)
      : semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        module(module),
        signatureRevision(signatureRevision),
        importedRevision(importedRevision),
        summaries(zc::mv(summaries)),
        revision(revision) {}

  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  signature::SignatureFactsRevision signatureRevision;
  cross_module::ImportedSignatureViewRevision importedRevision;
  zc::Vector<BorrowSignatureSummary> summaries;
  BorrowInterfaceRevision revision;
};

VerifiedBorrowInterfaceSurface::VerifiedBorrowInterfaceSurface(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedBorrowInterfaceSurface::~VerifiedBorrowInterfaceSurface() noexcept(false) = default;
VerifiedBorrowInterfaceSurface::VerifiedBorrowInterfaceSurface(
    VerifiedBorrowInterfaceSurface&&) noexcept = default;
VerifiedBorrowInterfaceSurface& VerifiedBorrowInterfaceSurface::operator=(
    VerifiedBorrowInterfaceSurface&&) noexcept = default;
identity::SemanticContextBrand VerifiedBorrowInterfaceSurface::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedBorrowInterfaceSurface::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedBorrowInterfaceSurface::module() const noexcept { return impl->module; }
const signature::SignatureFactsRevision& VerifiedBorrowInterfaceSurface::signatureFactsRevision()
    const noexcept {
  return impl->signatureRevision;
}
const cross_module::ImportedSignatureViewRevision&
VerifiedBorrowInterfaceSurface::importedSignatureViewRevision() const noexcept {
  return impl->importedRevision;
}
zc::ArrayPtr<const BorrowSignatureSummary> VerifiedBorrowInterfaceSurface::summaries()
    const noexcept {
  return impl->summaries;
}
const BorrowInterfaceRevision& VerifiedBorrowInterfaceSurface::revision() const noexcept {
  return impl->revision;
}
VerifiedBorrowInterfaceSurface VerifiedBorrowInterfaceSurface::clone() const {
  zc::Vector<BorrowSignatureSummary> summaries;
  for (const auto& summary : impl->summaries) { summaries.add(summary.clone()); }
  return VerifiedBorrowInterfaceSurface(zc::heap<Impl>(
      impl->semanticContext, impl->contextFingerprint.clone(), impl->module,
      impl->signatureRevision, impl->importedRevision, zc::mv(summaries), impl->revision));
}

BorrowInterfaceBuildResult BorrowInterfaceBuilder::build(const BorrowInterfaceBuildInput& input) {
  // A supplied imported view must be the exact requester capability whose
  // revision the caller sealed into the input; anything else would let the
  // classifier read another module's signatures.
  const bool importedViewMismatch =
      input.importedSignatures != nullptr &&
      (input.importedSignatures->semanticContext() != input.semanticContext ||
       input.importedSignatures->requester() != input.module ||
       input.importedSignatures->contextFingerprint().digest() !=
           input.contextFingerprint.digest() ||
       input.importedSignatures->revision().digest() !=
           input.importedSignatureViewRevision.digest());
  if (!input.semanticContext.isValid() || !input.module.belongsTo(input.semanticContext) ||
      input.identities.semanticContext() != input.semanticContext ||
      input.identities.module(input.module) == zc::none ||
      input.semanticTypes.context() != input.semanticContext || importedViewMismatch) {
    zc::Vector<signature::CheckerVerificationFailure> failures;
    failures.add(signature::CheckerVerificationFailure(checkerFailure(
        input, signature::CheckerInvariantKind::InputReceiptMismatch, zc::none, zc::none, 0)));
    return BorrowInterfaceInvariantRejected{zc::mv(failures)};
  }

  zc::Vector<EncodedSummary> encoded;
  zc::Vector<BorrowSignatureFailure> sourceFailures;
  uint32_t ordinal = 0;
  const auto process = [&](const signature::SemanticSignature& semanticSignature)
      -> zc::Maybe<signature::CheckerVerificationFailure> {
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    for (const auto& existing : encoded) {
      if (existing.summary.callable == semanticSignature.definition) {
        return signature::CheckerVerificationFailure(checkerFailure(
            input, signature::CheckerInvariantKind::AdditionalFact,
            zc::Maybe<identity::DefId>(semanticSignature.definition),
            zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
      }
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    zc::Vector<BorrowInputRegion> directInputs;
    bool hasReceiver = false;
    ZC_IF_SOME(receiver, callable.receiver) {
      const auto& scope = semanticSignature.scope.variant();
      if (scope.is<signature::ModuleDefinitionSignatureScope>()) {
        // An impl-provided trait method publishes at module scope; its
        // implicit receiver has no member-scope owner nominal to close over
        // (the implementee type is published through coherence/impl heads).
        // Any other receiver with a module scope is malformed.
        if (!providedByImplementation(semanticSignature.definition, input)) {
          return signature::CheckerVerificationFailure(checkerFailure(
              input, signature::CheckerInvariantKind::InvalidFact,
              zc::Maybe<identity::DefId>(semanticSignature.definition),
              zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
        }
      } else {
        if (!scope.is<signature::MemberSignatureScope>()) {
          return signature::CheckerVerificationFailure(checkerFailure(
              input, signature::CheckerInvariantKind::InvalidFact,
              zc::Maybe<identity::DefId>(semanticSignature.definition),
              zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
        }
        const auto owner = scope.get<signature::MemberSignatureScope>().owner;
        auto ownerSignature = findSignature(owner, input);
        if (ownerSignature == zc::none) {
          return signature::CheckerVerificationFailure(checkerFailure(
              input, signature::CheckerInvariantKind::InvalidFact,
              zc::Maybe<identity::DefId>(semanticSignature.definition),
              zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
        }
        ZC_IF_SOME(ownerValue, ownerSignature) {
          const auto& payload = ownerValue.payload.variant();
          if (!payload.is<signature::NominalSignature>() &&
              !payload.is<signature::InterfaceSignature>()) {
            return signature::CheckerVerificationFailure(checkerFailure(
                input, signature::CheckerInvariantKind::InvalidFact,
                zc::Maybe<identity::DefId>(semanticSignature.definition),
                zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()),
                ordinal));
          }
        }
      }
      if (receiver.mode == signature::ReceiverMode::Shared ||
          receiver.mode == signature::ReceiverMode::Mutable) {
        directInputs.add(BorrowInputRegion::receiver());
        hasReceiver = true;
      }
    }

    bool hiddenInputRegion = false;
    bool hasNonNoRegionInput = hasReceiver;
    zc::Vector<identity::DefId> activeNominals;
    const zc::ArrayPtr<const TypeSubstitution> noSubstitutions;
    for (size_t index = 0; index < callable.parameters.size(); ++index) {
      const auto& parameter = callable.parameters[index];
      auto classified = classifyType(parameter.type, input, noSubstitutions, activeNominals,
                                     semanticSignature.definition, ordinal);
      if (classified.is<identity::IdentityInvariant>()) {
        return signature::CheckerVerificationFailure(
            zc::mv(classified.get<identity::IdentityInvariant>()));
      }
      if (classified.is<signature::CheckerInvariantFact>()) {
        return signature::CheckerVerificationFailure(
            zc::mv(classified.get<signature::CheckerInvariantFact>()));
      }
      const auto shape = classified.get<BorrowShape>();
      hasNonNoRegionInput = hasNonNoRegionInput || shape != BorrowShape::NoRegion;
      hiddenInputRegion = hiddenInputRegion || shape == BorrowShape::NestedRegion ||
                          shape == BorrowShape::ParametricRegion ||
                          shape == BorrowShape::OpaqueRegion;
      if (parameter.mode == signature::ParameterMode::SharedReference ||
          parameter.mode == signature::ParameterMode::MutableReference) {
        auto parameterType = input.semanticTypes.get(parameter.type);
        if (!parameterType.is<type::SemanticTypeLookup>() ||
            !parameterType.get<type::SemanticTypeLookup>()
                 .data()
                 .is<type::semantic::ReferenceTypeData>()) {
          return signature::CheckerVerificationFailure(checkerFailure(
              input, signature::CheckerInvariantKind::InvalidFact,
              zc::Maybe<identity::DefId>(semanticSignature.definition),
              zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
        }
        const auto required = parameter.mode == signature::ParameterMode::MutableReference
                                  ? type::semantic::Mutability::Mutable
                                  : type::semantic::Mutability::Const;
        if (parameterType.get<type::SemanticTypeLookup>()
                .data()
                .get<type::semantic::ReferenceTypeData>()
                .mutability != required) {
          return signature::CheckerVerificationFailure(checkerFailure(
              input, signature::CheckerInvariantKind::InvalidFact,
              zc::Maybe<identity::DefId>(semanticSignature.definition),
              zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
        }
        if (index > 0xffffffffULL) {
          return signature::CheckerVerificationFailure(checkerFailure(
              input, signature::CheckerInvariantKind::InvalidFact,
              zc::Maybe<identity::DefId>(semanticSignature.definition),
              zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
        }
        directInputs.add(BorrowInputRegion::parameter(static_cast<uint32_t>(index)));
      }
    }

    auto resultShape = classifyType(callable.success, input, noSubstitutions, activeNominals,
                                    semanticSignature.definition, ordinal);
    if (resultShape.is<identity::IdentityInvariant>()) {
      return signature::CheckerVerificationFailure(
          zc::mv(resultShape.get<identity::IdentityInvariant>()));
    }
    if (resultShape.is<signature::CheckerInvariantFact>()) {
      return signature::CheckerVerificationFailure(
          zc::mv(resultShape.get<signature::CheckerInvariantFact>()));
    }

    const auto result = resultShape.get<BorrowShape>();
    // A `raises` effect participates in the callable's observable reference
    // result: `?!` and `!!` observe the residual component, so an error-union
    // value carrying a reference must keep the same region discipline as a
    // success reference. Classify it with the same rules as the success type.
    auto raisesShape = BorrowShape::NoRegion;
    if (callable.raises != zc::none) {
      auto classified = classifyType(ZC_ASSERT_NONNULL(callable.raises), input, noSubstitutions,
                                     activeNominals, semanticSignature.definition, ordinal);
      if (classified.is<identity::IdentityInvariant>()) {
        return signature::CheckerVerificationFailure(
            zc::mv(classified.get<identity::IdentityInvariant>()));
      }
      if (classified.is<signature::CheckerInvariantFact>()) {
        return signature::CheckerVerificationFailure(
            zc::mv(classified.get<signature::CheckerInvariantFact>()));
      }
      raisesShape = classified.get<BorrowShape>();
    }
    // A plain or generic raises effect (`str`, `E`, `E1 | E2`, `raises T`)
    // contributes no fixed reference region and keeps the previous result
    // logic. A reference residual must be expressible by the two-variant
    // relation: a direct-root residual joins a region-free or direct-root
    // success, while any hidden or opaque residual region is unexpressible.
    auto outputShape = result;
    if (raisesShape == BorrowShape::DirectRootRegion) {
      if (result != BorrowShape::NoRegion && result != BorrowShape::DirectRootRegion) {
        sourceFailures.add(BorrowSignatureFailure{
            BorrowSignatureFailureKind::UnexpressibleResult, semanticSignature.definition,
            semanticSignature.declarationSpan.clone(), semanticSignature.declarationSpan.clone(),
            ordinal++});
        return zc::none;
      }
      outputShape = BorrowShape::DirectRootRegion;
    } else if (raisesShape == BorrowShape::NestedRegion ||
               raisesShape == BorrowShape::OpaqueRegion) {
      outputShape = raisesShape;
    }
    if (callable.abi != zc::none && (hasNonNoRegionInput || outputShape != BorrowShape::NoRegion ||
                                     raisesShape != BorrowShape::NoRegion)) {
      sourceFailures.add(BorrowSignatureFailure{
          BorrowSignatureFailureKind::UnverifiedExternContract, semanticSignature.definition,
          semanticSignature.declarationSpan.clone(), semanticSignature.declarationSpan.clone(),
          ordinal++});
      return zc::none;
    }

    auto returnRelation = BorrowReturnRelation::none();
    if (outputShape == BorrowShape::DirectRootRegion) {
      if (hiddenInputRegion) {
        sourceFailures.add(BorrowSignatureFailure{
            BorrowSignatureFailureKind::UnexpressibleResult, semanticSignature.definition,
            semanticSignature.declarationSpan.clone(), semanticSignature.declarationSpan.clone(),
            ordinal++});
        return zc::none;
      }
      if (directInputs.size() == 1) {
        returnRelation = BorrowReturnRelation::directRoot(directInputs[0]);
      } else if (directInputs.size() > 1 && hasReceiver) {
        returnRelation = BorrowReturnRelation::directRoot(BorrowInputRegion::receiver());
      } else if (directInputs.size() > 1) {
        sourceFailures.add(BorrowSignatureFailure{
            BorrowSignatureFailureKind::AmbiguousDirectResult, semanticSignature.definition,
            semanticSignature.declarationSpan.clone(), semanticSignature.declarationSpan.clone(),
            ordinal++});
        return zc::none;
      }
    } else if (outputShape == BorrowShape::ParametricRegion) {
      // A generic result whose region is supplied by the caller through a type
      // argument: `fn id<T>(x: T) -> T`. The callee neither establishes nor
      // forwards a region of its own — whatever `T` carries at the call site
      // constrains the caller, not this signature — so the relation is none.
      // This keeps the summary expressible in the two-variant relation codec
      // instead of rejecting a well-formed generic declaration.
      returnRelation = BorrowReturnRelation::none();
    } else if (outputShape != BorrowShape::NoRegion) {
      sourceFailures.add(BorrowSignatureFailure{
          BorrowSignatureFailureKind::UnexpressibleResult, semanticSignature.definition,
          semanticSignature.declarationSpan.clone(), semanticSignature.declarationSpan.clone(),
          ordinal++});
      return zc::none;
    }

    BorrowSignatureSummary summary{semanticSignature.definition, zc::mv(directInputs),
                                   returnRelation};
    auto bytes = BorrowSignatureCanonicalCodec::encode(summary, input.identities);
    if (bytes == zc::none) {
      return signature::CheckerVerificationFailure(checkerFailure(
          input, signature::CheckerInvariantKind::CanonicalCodecMismatch,
          zc::Maybe<identity::DefId>(semanticSignature.definition),
          zc::Maybe<identity::SourceSpan>(semanticSignature.declarationSpan.clone()), ordinal));
    }
    ZC_IF_SOME(value, bytes) { encoded.add(EncodedSummary{zc::mv(summary), zc::mv(value)}); }
    ++ordinal;
    return zc::none;
  };

  for (const auto& definition : input.definitions) {
    ZC_IF_SOME(failure, process(definition)) {
      zc::Vector<signature::CheckerVerificationFailure> failures;
      failures.add(zc::mv(failure));
      return BorrowInterfaceInvariantRejected{zc::mv(failures)};
    }
  }
  for (const auto& definition : input.supportDefinitions) {
    ZC_IF_SOME(failure, process(definition)) {
      zc::Vector<signature::CheckerVerificationFailure> failures;
      failures.add(zc::mv(failure));
      return BorrowInterfaceInvariantRejected{zc::mv(failures)};
    }
  }
  if (sourceFailures.size() != 0) { return BorrowInterfaceSourceRejected{zc::mv(sourceFailures)}; }

  basic::stableSort(encoded.asPtr(), [](const auto& left, const auto& right) {
    return bytesLess(left.bytes.asPtr(), right.bytes.asPtr());
  });
  zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(encoded.size());
  for (const auto& item : encoded) { recordViews.add(item.bytes.asPtr()); }
  auto moduleKey = input.identities.module(input.module);
  if (moduleKey == zc::none) {
    zc::Vector<signature::CheckerVerificationFailure> failures;
    failures.add(signature::CheckerVerificationFailure(checkerFailure(
        input, signature::CheckerInvariantKind::InputReceiptMismatch, zc::none, zc::none, 0)));
    return BorrowInterfaceInvariantRejected{zc::mv(failures)};
  }
  ZC_IF_SOME(module, moduleKey) {
    const auto moduleBytes = module.key().encode();
    auto revision = BorrowInterfaceRevision::computeFramed(
        input.contextFingerprint.digest(), moduleBytes.asPtr(),
        input.signatureFactsRevision.digest(), input.importedSignatureViewRevision.digest(),
        recordViews.asPtr());
    if (revision == zc::none) {
      zc::Vector<signature::CheckerVerificationFailure> failures;
      failures.add(signature::CheckerVerificationFailure(checkerFailure(
          input, signature::CheckerInvariantKind::CanonicalCodecMismatch, zc::none, zc::none, 0)));
      return BorrowInterfaceInvariantRejected{zc::mv(failures)};
    }
    zc::Vector<BorrowSignatureSummary> summaries(encoded.size());
    for (auto& item : encoded) { summaries.add(zc::mv(item.summary)); }
    ZC_IF_SOME(revisionValue, revision) {
      return VerifiedBorrowInterfaceSurface(zc::heap<VerifiedBorrowInterfaceSurface::Impl>(
          input.semanticContext, input.contextFingerprint.clone(), input.module,
          input.signatureFactsRevision, input.importedSignatureViewRevision, zc::mv(summaries),
          revisionValue));
    }
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::borrow
