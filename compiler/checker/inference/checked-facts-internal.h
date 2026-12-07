// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/inference/checked-facts.h"

namespace zomlang::compiler::checker::checked {

struct FrozenSubstitutionStore::Impl final {
  Impl(identity::SemanticContextBrand context, identity::RegistryBrand issuer,
       zc::Vector<Record>&& records)
      : context(context), issuer(issuer), records(zc::mv(records)) {}
  identity::SemanticContextBrand context;
  identity::RegistryBrand issuer;
  zc::Vector<Record> records;
};

struct FrozenWitnessStore::Impl final {
  Impl(identity::SemanticContextBrand context, identity::RegistryBrand issuer,
       zc::Vector<Record>&& records)
      : context(context), issuer(issuer), records(zc::mv(records)) {}
  identity::SemanticContextBrand context;
  identity::RegistryBrand issuer;
  zc::Vector<Record> records;
};

namespace detail {

void encodeAscii(identity::CanonicalEncoder& encoder, zc::StringPtr value);
bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;
bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;
void encodeRaw(identity::CanonicalEncoder& encoder, zc::ArrayPtr<const uint8_t> bytes);
bool sameBindingTarget(const binder::BindingTarget& left,
                       const binder::BindingTarget& right) noexcept;

signature::CheckerVerificationFailure checkerInvariant(signature::CheckerInvariantKind kind,
                                                       identity::ModuleId module, uint32_t ordinal);
bool validType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type);
bool validDefinition(const CheckerIdentityAuthority& identities, identity::DefId definition);
bool validModuleSpan(const identity::ModuleKey& module, const identity::SourceFileKey& source,
                     const identity::SourceSpan& span);
bool validateStoreContents(const CheckedFactsCandidate& candidate,
                           const CheckedFactsVerificationInput& input);
bool validateEmbeddedKeys(const CheckedFactsCandidate& candidate);
bool validateCrossFactRules(const CheckedFactsCandidate& candidate);
bool validateTypedFacts(const CheckedFactsCandidate& candidate,
                        const CheckedFactsVerificationInput& input,
                        const identity::ModuleKey& moduleKey);
bool validSourceFailure(const CheckerFailureRef& failure, identity::ModuleId module,
                        const CheckedFactsVerificationInput& input,
                        const identity::ModuleKey& moduleKey);
bool registeredFailure(const CheckerFailureRef& failure,
                       zc::ArrayPtr<const CheckerFailureRef> registered, identity::ModuleId module,
                       const CheckerIdentityAuthority& identities,
                       const type::SemanticTypeStore& semanticTypes);
bool recoveryIsOwned(const CheckerFailureRef& failure,
                     zc::ArrayPtr<const FrozenRecoveryLedger> ledgers);

}  // namespace detail

}  // namespace zomlang::compiler::checker::checked
