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

#include "compiler/checker/facts/signature-facts.h"

namespace zomlang::compiler::checker::signature {
namespace detail {

struct EncodedSignature final {
  zc::Array<uint8_t> bytes;
};

enum class RecordFailureKind : uint8_t { InvalidFact, CanonicalCodec };

struct RecordFailure final {
  RecordFailureKind kind;
  uint32_t ordinal;
};

using RecordEncodingResult =
    zc::OneOf<EncodedSignature, identity::IdentityInvariant, RecordFailure>;

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right);

bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right);

void encodeAscii(identity::CanonicalEncoder& encoder, zc::StringPtr value);

void encodeRaw(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const uint8_t> bytes);

template <typename T>
bool isKnownEnum(T value, T first, T last) {
  const auto encoded = static_cast<uint64_t>(value);
  return encoded >= static_cast<uint64_t>(first) && encoded <= static_cast<uint64_t>(last);
}

identity::IdentityInvariant identityInvariant(identity::IdentityInvariantKind kind,
                                              identity::IdentityAllocationPhase phase,
                                              uint32_t ordinal);

identity::IdentityInvariant invalidContextInvariant(uint32_t ordinal);

bool isNominalDefinition(identity::DefinitionKind kind);

CheckerInvariantFact checkerInvariant(CheckerInvariantKind kind, identity::ModuleId module,
                                      uint32_t ordinal, uint32_t field = 0);

/// \brief Zero-based source index of `variant` among its enum's variants.
///
/// The declaring module owns the variant list, so only it can map a variant to
/// the position that decides an implicit discriminant.
zc::Maybe<uint64_t> enumVariantSourceIndex(const ast::Tree& tree,
                                           const binder::ImmutableDefinitionInventory& definitions,
                                           identity::DefId owner, identity::DefId variant);

zc::Maybe<CanonicalTypeHead> typeHead(identity::SemanticTypeId type,
                                      const type::SemanticTypeStore& store);

zc::Maybe<identity::DefId> enclosingDefinitionOwner(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities);

zc::Maybe<zc::Array<uint8_t>> encodePolicyConfigurationEntry(
    const MarkerPolicyConfigurationEntry& entry);

template <typename T>
zc::Vector<T> clonePlainVector(zc::ArrayPtr<const T> values) {
  zc::Vector<T> result(values.size());
  for (const auto& value : values) { result.add(value); }
  return result;
}

}  // namespace detail

class SignatureFactsCanonicalEncoder final {
public:
  SignatureFactsCanonicalEncoder(const CheckerIdentityAuthority& identities,
                                 const type::SemanticTypeStore& semanticTypes,
                                 const identity::ModuleKey& moduleKey,
                                 const identity::SourceFileKey& sourceKey);
  SignatureFactsCanonicalEncoder(const CheckerIdentityAuthority& identities,
                                 const type::SemanticTypeStore& semanticTypes,
                                 const identity::ModuleKey& moduleKey);
  SignatureFactsCanonicalEncoder(const CheckerIdentityAuthority& identities,
                                 const identity::ModuleKey& moduleKey,
                                 const identity::SourceFileKey& sourceKey);
  detail::RecordEncodingResult encodeCanonicalConstValue(const CanonicalConstValue& value,
                                                         uint32_t ordinal);
  detail::RecordEncodingResult encode(const SemanticSignature& signature, uint32_t ordinal);
  detail::RecordEncodingResult encode(const ImplHead& head, uint32_t ordinal);
  detail::RecordEncodingResult encode(const MarkerFact& fact, uint32_t ordinal);
  detail::RecordEncodingResult encodeCanonicalConstraint(const CanonicalConstraint& constraint,
                                                         uint32_t ordinal);
  detail::RecordEncodingResult encodeInterfaceInstantiation(const InterfaceInstantiation& interface,
                                                            uint32_t ordinal);
  /// \brief Encodes one object-safety cause to standalone canonical bytes.
  ///
  /// Reuses the exact private cause encoder so builders can order and
  /// de-duplicate causes with the same bytes `encodeSorted` requires.
  ZC_NODISCARD zc::Maybe<zc::Array<uint8_t>> encodeObjectSafetyCauseBytes(
      const ObjectSafetyCause& cause, uint32_t ordinal);

private:
  detail::RecordEncodingResult failedRecord(uint32_t ordinal);
  bool encodeImpl(identity::CanonicalEncoder& encoder, identity::ImplId implementation,
                  uint32_t ordinal);
  bool encodeMarkerKey(identity::CanonicalEncoder& encoder, const MarkerFactKey& key,
                       uint32_t ordinal);
  bool encodeConstraint(identity::CanonicalEncoder& encoder, const CanonicalConstraint& constraint,
                        uint32_t ordinal);
  bool encodeTypeHead(identity::CanonicalEncoder& encoder, const CanonicalTypeHead& head,
                      uint32_t ordinal);
  bool encodeMarkerComponentStep(identity::CanonicalEncoder& encoder,
                                 const MarkerComponentStep& step, uint32_t ordinal);
  bool encodeMarkerComponent(identity::CanonicalEncoder& encoder,
                             const MarkerComponentEvidence& component, uint32_t ordinal);
  bool encodeDefinition(identity::CanonicalEncoder& encoder, identity::DefId definition,
                        uint32_t ordinal);
  bool encodeType(identity::CanonicalEncoder& encoder, identity::SemanticTypeId type, uint32_t);
  bool encodeSpan(identity::CanonicalEncoder& encoder, const identity::SourceSpan& span);
  bool encodeDefinitionKind(identity::CanonicalEncoder& encoder, identity::DefinitionKind kind);
  bool encodeScope(identity::CanonicalEncoder& encoder, const SignatureScope& scope,
                   uint32_t ordinal);
  bool encodeModifiers(identity::CanonicalEncoder& encoder,
                       zc::ArrayPtr<const SignatureModifier> modifiers);
  template <typename T, typename Encode>
  bool encodeSorted(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const T> values,
                    Encode encodeValue);
  bool encodeAttributes(identity::CanonicalEncoder& encoder,
                        zc::ArrayPtr<const NormalizedAttributeFact> attributes, uint32_t ordinal);
  bool encodeInterface(identity::CanonicalEncoder& encoder, const InterfaceInstantiation& interface,
                       uint32_t ordinal);
  bool encodeGenericParameterKey(identity::CanonicalEncoder& encoder,
                                 const identity::GenericParameterKey& key, identity::DefId owner,
                                 uint32_t index);
  bool encodeImplGenericParameterKey(identity::CanonicalEncoder& encoder,
                                     const identity::GenericParameterKey& key,
                                     identity::ImplId owner, uint32_t index);
  bool encodeCallableParameterKey(identity::CanonicalEncoder& encoder,
                                  const identity::CallableParameterKey& key, identity::DefId owner,
                                  identity::CallableParameterPositionKind positionKind,
                                  const zc::Maybe<uint32_t>& positionOrdinal,
                                  bool requireExactOrdinal);
  bool callableHeaderMatches(identity::DefId definition, const CallableSignature& signature) const;
  bool encodeGenericParameter(identity::CanonicalEncoder& encoder,
                              const GenericParameterSignature& parameter, identity::DefId owner,
                              uint32_t ordinal);
  bool encodeGenericParameters(identity::CanonicalEncoder& encoder,
                               zc::ArrayPtr<const GenericParameterSignature> parameters,
                               identity::DefId owner, uint32_t ordinal);
  bool encodeTypeSequence(identity::CanonicalEncoder& encoder,
                          zc::ArrayPtr<const identity::SemanticTypeId> values, uint32_t ordinal);
  bool encodeOptionalType(identity::CanonicalEncoder& encoder,
                          const zc::Maybe<identity::SemanticTypeId>& value, uint32_t ordinal);
  template <typename T>
  bool encodeOptionalEnum(identity::CanonicalEncoder& encoder, const zc::Maybe<T>& value, T first,
                          T last);
  bool encodeInteger(identity::CanonicalEncoder& encoder, const CanonicalInteger& value);
  bool encodeConst(identity::CanonicalEncoder& encoder, const CanonicalConstValue& value,
                   uint32_t ordinal);
  bool encodeObjectSafetyCause(identity::CanonicalEncoder& encoder, const ObjectSafetyCause& cause,
                               uint32_t ordinal);
  bool encodePayload(identity::CanonicalEncoder& encoder, const SemanticSignaturePayload& payload,
                     identity::DefId definition, identity::DefinitionKind definitionKind,
                     uint32_t ordinal);
  zc::Maybe<const identity::DefinitionIdentityRecord&> lookupDefinitionRecord(
      identity::DefId definition) const;
  zc::Maybe<const identity::DefinitionKey&> lookupDefinitionKey(identity::DefId definition) const;
  zc::Maybe<const identity::ImplKey&> lookupImplementationKey(
      identity::ImplId implementation) const;
  const CheckerIdentityAuthority& identities;
  zc::Maybe<const type::SemanticTypeStore&> semanticTypes;
  const identity::ModuleKey& moduleKey;
  zc::Maybe<const identity::SourceFileKey&> sourceKey;
  bool spanBelongsToSource(const identity::SourceSpan& span) const;
  zc::Maybe<identity::IdentityInvariant> identityFailure;
  bool invalidFact = false;
};

}  // namespace zomlang::compiler::checker::signature
