// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts-internal.h"
#include "compiler/diagnostics/core/diagnostic-info.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::checked {

namespace detail {

namespace {

bool encodeDisplayType(identity::CanonicalEncoder& encoder, identity::SemanticTypeId semanticType,
                       const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(semanticType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto bytes = lookup.get<type::SemanticTypeLookup>().key().bytes();
  constexpr zc::StringPtr domain = "zom.semantic-type-key\0"_zcc;
  if (bytes.size() <= domain.size()) return false;
  for (size_t index = 0; index < domain.size(); ++index) {
    if (bytes[index] != static_cast<uint8_t>(domain[index])) return false;
  }
  encodeRaw(encoder, bytes.slice(domain.size(), bytes.size()));
  return true;
}

bool encodeDisplayDefinition(identity::CanonicalEncoder& encoder, identity::DefId definition,
                             const CheckerIdentityAuthority& identities) {
  ZC_IF_SOME(entry, identities.definition(definition)) {
    entry.key().encode(encoder);
    return true;
  }
  return false;
}

bool encodeDisplayConstValue(identity::CanonicalEncoder& encoder, const CanonicalConstValue& value,
                             identity::ModuleId module, const CheckerIdentityAuthority& identities,
                             const type::SemanticTypeStore& semanticTypes) {
  auto record = signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
      value, module, identities, semanticTypes);
  ZC_IF_SOME(bytes, record) {
    encodeRaw(encoder, bytes.asPtr());
    return true;
  }
  return false;
}

bool encodeDisplayPattern(identity::CanonicalEncoder& encoder, const PatternConstructor& pattern,
                          identity::ModuleId module, const CheckerIdentityAuthority& identities,
                          const type::SemanticTypeStore& semanticTypes) {
  const auto& value = pattern.variant();
  if (value.is<WildcardPattern>()) {
    encoder.encodeUint8(0x01);
    return true;
  }
  if (value.is<LiteralPattern>()) {
    encoder.encodeUint8(0x02);
    return encodeDisplayConstValue(encoder, value.get<LiteralPattern>().value, module, identities,
                                   semanticTypes);
  }
  if (value.is<TuplePattern>()) {
    encoder.encodeUint8(0x03);
    encoder.encodeUint32(value.get<TuplePattern>().arity);
    return true;
  }
  if (value.is<ObjectPattern>()) {
    encoder.encodeUint8(0x04);
    const auto& fields = value.get<ObjectPattern>().fields;
    encoder.encodeSequenceSize(fields.size());
    for (const auto& field : fields) field.encode(encoder);
    return true;
  }
  if (value.is<UnionAlternativePattern>()) {
    const auto& alternative = value.get<UnionAlternativePattern>();
    encoder.encodeUint8(0x05);
    encoder.encodeUint32(alternative.index);
    return encodeDisplayType(encoder, alternative.type, semanticTypes);
  }
  if (value.is<EnumVariantPattern>()) {
    encoder.encodeUint8(0x06);
    return encodeDisplayDefinition(encoder, value.get<EnumVariantPattern>().variant, identities);
  }
  if (!value.is<NominalPattern>()) return false;
  encoder.encodeUint8(0x07);
  return encodeDisplayDefinition(encoder, value.get<NominalPattern>().definition, identities);
}

zc::Maybe<zc::Array<uint8_t>> encodeDisplayArgumentRecord(
    const CheckerDisplayArgument& argument, identity::ModuleId module,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  if (identities.module(module) == zc::none ||
      semanticTypes.context() != identities.semanticContext()) {
    return zc::none;
  }
  identity::CanonicalEncoder encoder;
  encodeAscii(encoder, "zom.checker-display-argument"_zcc);
  encoder.encodeUint8(0);
  const auto& value = argument.variant();
  if (value.is<TypeDisplayArg>()) {
    encoder.encodeUint8(0x01);
    const auto& type = value.get<TypeDisplayArg>();
    if (!encodeDisplayType(encoder, type.type, semanticTypes)) return zc::none;
    if (type.sourceAlias == zc::none) {
      encoder.encodeNone();
    } else {
      encoder.encodeSome();
      ZC_IF_SOME(alias, type.sourceAlias) { alias.encode(encoder); }
    }
    return encoder.finish();
  }
  if (value.is<PrimitiveTypeDisplayArg>()) {
    const auto kind = value.get<PrimitiveTypeDisplayArg>().kind;
    if (kind < type::semantic::PrimitiveKind::I8 || kind > type::semantic::PrimitiveKind::Null) {
      return zc::none;
    }
    encoder.encodeUint8(0x02);
    encoder.encodeUint8(static_cast<uint8_t>(kind));
    return encoder.finish();
  }
  if (value.is<DefinitionDisplayArg>()) {
    encoder.encodeUint8(0x03);
    if (!encodeDisplayDefinition(encoder, value.get<DefinitionDisplayArg>().definition,
                                 identities)) {
      return zc::none;
    }
    return encoder.finish();
  }
  if (value.is<IdentifierDisplayArg>()) {
    encoder.encodeUint8(0x04);
    value.get<IdentifierDisplayArg>().identifier.encode(encoder);
    return encoder.finish();
  }
  if (value.is<CountDisplayArg>()) {
    encoder.encodeUint8(0x05);
    encoder.encodeUint64(value.get<CountDisplayArg>().count);
    return encoder.finish();
  }
  if (value.is<ConstraintContextDisplayArg>()) {
    const auto reason = value.get<ConstraintContextDisplayArg>().reason;
    if (reason < ConstraintReasonKind::Annotation || reason > ConstraintReasonKind::Cast) {
      return zc::none;
    }
    encoder.encodeUint8(0x06);
    encoder.encodeUint8(static_cast<uint8_t>(reason));
    return encoder.finish();
  }
  if (value.is<OperatorDisplayArg>()) {
    auto operation = checker::encodeOperatorKind(value.get<OperatorDisplayArg>().operation);
    if (operation == zc::none) return zc::none;
    encoder.encodeUint8(0x07);
    ZC_IF_SOME(bytes, operation) { encodeRaw(encoder, bytes.asPtr()); }
    return encoder.finish();
  }
  if (value.is<LiteralDisplayArg>()) {
    encoder.encodeUint8(0x08);
    if (!encodeDisplayConstValue(encoder, value.get<LiteralDisplayArg>().literal, module,
                                 identities, semanticTypes)) {
      return zc::none;
    }
    return encoder.finish();
  }
  if (value.is<DeclaredDefinitionNameDisplayArg>()) {
    encoder.encodeUint8(0x0a);
    value.get<DeclaredDefinitionNameDisplayArg>().name.encode(encoder);
    return encoder.finish();
  }
  if (!value.is<PatternsDisplayArg>()) return zc::none;
  const auto& patterns = value.get<PatternsDisplayArg>().patterns;
  if (patterns.size() == 0) return zc::none;
  encoder.encodeUint8(0x09);
  encoder.encodeSequenceSize(patterns.size());
  for (const auto& pattern : patterns) {
    if (!encodeDisplayPattern(encoder, pattern, module, identities, semanticTypes)) {
      return zc::none;
    }
  }
  return encoder.finish();
}

bool sameDisplayArgument(const CheckerDisplayArgument& left, const CheckerDisplayArgument& right,
                         identity::ModuleId module, const CheckerIdentityAuthority& identities,
                         const type::SemanticTypeStore& semanticTypes) {
  auto leftRecord = encodeDisplayArgumentRecord(left, module, identities, semanticTypes);
  auto rightRecord = encodeDisplayArgumentRecord(right, module, identities, semanticTypes);
  if (leftRecord == zc::none || rightRecord == zc::none) return false;
  zc::ArrayPtr<const uint8_t> leftBytes;
  zc::ArrayPtr<const uint8_t> rightBytes;
  ZC_IF_SOME(value, leftRecord) { leftBytes = value.asPtr(); }
  ZC_IF_SOME(value, rightRecord) { rightBytes = value.asPtr(); }
  return sameBytes(leftBytes, rightBytes);
}

bool sameRecoveryPolicy(const CheckerRecoveryPolicy& left, const CheckerRecoveryPolicy& right) {
  const auto& leftValue = left.variant();
  const auto& rightValue = right.variant();
  if (leftValue.is<NoRecoveryPolicy>()) return rightValue.is<NoRecoveryPolicy>();
  if (leftValue.is<AdvisoryAfterSuccessRecoveryPolicy>()) {
    return rightValue.is<AdvisoryAfterSuccessRecoveryPolicy>();
  }
  return rightValue.is<CreateRootRecoveryPolicy>() &&
         leftValue.get<CreateRootRecoveryPolicy>().recoveryClass ==
             rightValue.get<CreateRootRecoveryPolicy>().recoveryClass &&
         leftValue.get<CreateRootRecoveryPolicy>().suppressIfChildRecovery ==
             rightValue.get<CreateRootRecoveryPolicy>().suppressIfChildRecovery;
}

bool sameFailure(const CheckerFailureRef& left, const CheckerFailureRef& right,
                 identity::ModuleId module, const CheckerIdentityAuthority& identities,
                 const type::SemanticTypeStore& semanticTypes) {
  if (left.diagnostic != right.diagnostic || left.stage != right.stage ||
      left.primaryNode != right.primaryNode || left.primarySpan != right.primarySpan ||
      left.producer != right.producer ||
      left.emitterOrdinal.stageTag != right.emitterOrdinal.stageTag ||
      left.emitterOrdinal.ownerSchemaPreorder != right.emitterOrdinal.ownerSchemaPreorder ||
      left.emitterOrdinal.siteSchemaPreorder != right.emitterOrdinal.siteSchemaPreorder ||
      left.emitterOrdinal.itemOrdinal != right.emitterOrdinal.itemOrdinal ||
      left.arguments.size() != right.arguments.size() || left.notes.size() != right.notes.size() ||
      !sameRecoveryPolicy(left.recoveryPolicy, right.recoveryPolicy)) {
    return false;
  }
  for (size_t index = 0; index < left.arguments.size(); ++index) {
    if (!sameDisplayArgument(left.arguments[index], right.arguments[index], module, identities,
                             semanticTypes)) {
      return false;
    }
  }
  for (size_t index = 0; index < left.notes.size(); ++index) {
    const auto& leftNote = left.notes[index];
    const auto& rightNote = right.notes[index];
    if (!(leftNote.diagnostic == rightNote.diagnostic) || leftNote.span != rightNote.span ||
        (leftNote.causeDefinition == zc::none) != (rightNote.causeDefinition == zc::none) ||
        leftNote.arguments.size() != rightNote.arguments.size()) {
      return false;
    }
    if (leftNote.causeDefinition != zc::none) {
      identity::DefId leftDefinition;
      identity::DefId rightDefinition;
      ZC_IF_SOME(value, leftNote.causeDefinition) { leftDefinition = value; }
      ZC_IF_SOME(value, rightNote.causeDefinition) { rightDefinition = value; }
      if (leftDefinition != rightDefinition) return false;
    }
    for (size_t argument = 0; argument < leftNote.arguments.size(); ++argument) {
      if (!sameDisplayArgument(leftNote.arguments[argument], rightNote.arguments[argument], module,
                               identities, semanticTypes)) {
        return false;
      }
    }
  }
  if ((left.recovery == zc::none) != (right.recovery == zc::none)) return false;
  if (left.recovery != zc::none) {
    TypeErrorId leftId;
    TypeErrorId rightId;
    ZC_IF_SOME(value, left.recovery) { leftId = value; }
    ZC_IF_SOME(value, right.recovery) { rightId = value; }
    if (leftId != rightId) return false;
  }
  return true;
}

}  // namespace

bool registeredFailure(const CheckerFailureRef& failure,
                       zc::ArrayPtr<const CheckerFailureRef> registered, identity::ModuleId module,
                       const CheckerIdentityAuthority& identities,
                       const type::SemanticTypeStore& semanticTypes) {
  for (const auto& candidate : registered) {
    if (sameFailure(failure, candidate, module, identities, semanticTypes)) return true;
  }
  return false;
}

bool recoveryIsOwned(const CheckerFailureRef& failure,
                     zc::ArrayPtr<const FrozenRecoveryLedger> ledgers) {
  if (failure.recovery == zc::none) return true;
  TypeErrorId id;
  ZC_IF_SOME(value, failure.recovery) { id = value; }
  for (const auto& ledger : ledgers) {
    if (ledger.contains(id)) return true;
  }
  return false;
}

bool validType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  return semanticTypes.get(type).is<type::SemanticTypeLookup>();
}

bool validDefinition(const CheckerIdentityAuthority& identities, identity::DefId definition) {
  return identities.definition(definition) != zc::none;
}

namespace {

bool validImpl(const CheckerIdentityAuthority& identities, identity::ImplId impl) {
  return identities.implementation(impl) != zc::none;
}

template <typename Map, typename NodeOf>
bool embeddedNodesMatch(const Map& map, NodeOf&& nodeOf) {
  for (const auto& entry : map.entries()) {
    if (!entry.key || entry.key != nodeOf(entry.value)) return false;
  }
  return true;
}

}  // namespace

bool validateStoreContents(const CheckedFactsCandidate& candidate,
                           const CheckedFactsVerificationInput& input) {
  for (const auto& record : candidate.substitutionStore.records()) {
    if (record.value.parameters.size() != record.value.arguments.size()) return false;
    for (const auto& parameter : record.value.parameters) {
      if (input.identities.genericParameter(parameter) == zc::none) return false;
    }
    for (const auto argument : record.value.arguments) {
      if (!validType(input.semanticTypes, argument)) return false;
    }
  }
  for (const auto& record : candidate.witnessStore.records()) {
    for (const auto& entry : record.value.entries) {
      if (!validType(input.semanticTypes, entry.subject) ||
          !validDefinition(input.identities, entry.interface.interface) ||
          !validImpl(input.identities, entry.impl)) {
        return false;
      }
      for (const auto argument : entry.interface.arguments) {
        if (!validType(input.semanticTypes, argument)) return false;
      }
      for (const auto& binding : entry.associatedBindings) {
        if (!validDefinition(input.identities, binding.associated) ||
            !validType(input.semanticTypes, binding.type)) {
          return false;
        }
      }
      for (const auto nested : entry.nested) {
        if (!candidate.witnessStore.contains(nested)) return false;
      }
    }
  }
  return true;
}

bool validateEmbeddedKeys(const CheckedFactsCandidate& candidate) {
  return embeddedNodesMatch(candidate.literals, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.aggregates, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.casts, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.calls, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.places, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.members, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.indexes, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.patterns, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.markerObligations,
                            [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.exhaustiveness, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.unsafeOperations,
                            [](const auto& fact) { return fact.operationNode; }) &&
         embeddedNodesMatch(candidate.errorUnionShapes,
                            [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.errorOperators, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.taskSpawns, [](const auto& fact) { return fact.node; }) &&
         embeddedNodesMatch(candidate.taskJoins, [](const auto& fact) { return fact.node; });
}

bool validateCrossFactRules(const CheckedFactsCandidate& candidate) {
  for (const auto& entry : candidate.calls.entries()) {
    const auto& invocation = entry.value.invocation;
    if ((invocation.raises == zc::none) && invocation.resultType != invocation.successType)
      return false;
    if (invocation.raises != zc::none) {
      bool matched = false;
      identity::SemanticTypeId raises;
      ZC_IF_SOME(value, invocation.raises) { raises = value; }
      for (const auto& shape : candidate.errorUnionShapes.entries()) {
        if (shape.value.origin == ErrorUnionShapeOrigin::RaisingCall &&
            shape.value.valueType == invocation.resultType &&
            shape.value.successType == invocation.successType &&
            shape.value.residualType == raises) {
          matched = true;
        }
      }
      if (!matched) return false;
    }
  }
  for (const auto& entry : candidate.errorOperators.entries()) {
    bool matched = false;
    for (const auto& shape : candidate.errorUnionShapes.entries()) {
      if (shape.value.valueType == entry.value.operandType &&
          shape.value.successType == entry.value.successType &&
          shape.value.residualType == entry.value.residualType) {
        matched = true;
      }
    }
    if (!matched) return false;
  }
  return true;
}

namespace {

bool sameModule(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  auto leftBytes = left.encode();
  auto rightBytes = right.encode();
  return sameBytes(leftBytes.asPtr(), rightBytes.asPtr());
}

bool authorizedDefinition(identity::DefId definition, identity::ModuleId module,
                          const CheckedFactsVerificationInput& input) {
  auto definitionEntry = input.identities.definition(definition);
  auto moduleEntry = input.identities.module(module);
  if (definitionEntry == zc::none || moduleEntry == zc::none) return false;
  bool local = false;
  ZC_IF_SOME(definitionValue, definitionEntry) {
    ZC_IF_SOME(moduleValue, moduleEntry) {
      local = sameModule(definitionValue.record().module(), moduleValue.key());
    }
  }
  if (local) return true;
  for (const auto imported : input.importedDefinitions) {
    if (imported == definition) return true;
  }
  return false;
}

bool authorizedDefinition(identity::DefId definition, const CheckedFactsCandidate& candidate,
                          const CheckedFactsVerificationInput& input) {
  return authorizedDefinition(definition, candidate.module, input);
}

bool validPlace(const CheckedPlaceFact& fact, const CheckedFactsCandidate& candidate,
                const CheckedFactsVerificationInput& input) {
  if (!fact.node || !validType(input.semanticTypes, fact.type)) return false;
  const auto& root = fact.root.variant();
  if (root.is<DefinitionPlaceRoot>()) {
    if (!authorizedDefinition(root.get<DefinitionPlaceRoot>().definition, candidate, input)) {
      return false;
    }
  } else if (root.is<OwnerLocalPlaceRoot>()) {
    const auto binding = root.get<OwnerLocalPlaceRoot>().binding;
    if (!binding.isValid() || !binding.belongsTo(candidate.module)) return false;
    bool found = false;
    for (const auto& entry : input.ownerLocalBindings) {
      if (entry.binding == binding) found = true;
    }
    if (!found) return false;
  } else if (root.is<CallableParameterPlaceRoot>()) {
    auto parameter =
        input.identities.callableParameter(root.get<CallableParameterPlaceRoot>().parameter);
    auto module = input.identities.module(candidate.module);
    if (parameter == zc::none || module == zc::none) return false;
    bool local = false;
    ZC_IF_SOME(parameterValue, parameter) {
      auto owner = input.identities.definition(parameterValue.record().owner());
      ZC_IF_SOME(ownerValue, owner) {
        ZC_IF_SOME(moduleValue, module) {
          local = sameModule(ownerValue.record().module(), moduleValue.key());
        }
      }
    }
    if (!local) return false;
  } else if (!root.is<DereferencePlaceRoot>() && !root.is<TemporaryPlaceRoot>()) {
    return false;
  }

  for (const auto& projection : fact.projections) {
    const auto& value = projection.variant();
    if (value.is<FieldProjection>()) {
      if (!authorizedDefinition(value.get<FieldProjection>().field, candidate, input)) return false;
    } else if (!value.is<TupleIndexProjection>() && !value.is<IndexProjection>()) {
      return false;
    }
  }
  return true;
}

bool authorizedImpl(identity::ImplId impl, const CheckedFactsVerificationInput& input) {
  if (!validImpl(input.identities, impl)) return false;
  for (const auto coherent : input.coherentImpls) {
    if (coherent == impl) return true;
  }
  return false;
}

}  // namespace

bool validModuleSpan(const identity::ModuleKey& module, const identity::SourceFileKey& source,
                     const identity::SourceSpan& span) {
  return source.belongsTo(module.crate()) && span.belongsTo(source);
}

namespace {

bool validInterface(const InterfaceInstantiation& interface, const CheckedFactsCandidate& candidate,
                    const CheckedFactsVerificationInput& input) {
  if (!authorizedDefinition(interface.interface, candidate, input)) return false;
  for (const auto argument : interface.arguments) {
    if (!validType(input.semanticTypes, argument)) return false;
  }
  return true;
}

bool validDynUpcast(const CheckedCastFact& fact, const CheckedFactsCandidate& candidate,
                    const CheckedFactsVerificationInput& input) {
  using type::semantic::ExistentialTypeData;
  if (fact.mode != CastMode::Guaranteed || fact.result != fact.target || fact.impl != zc::none ||
      fact.witnesses != zc::none || fact.dynPath.size() == 0 ||
      fact.unsafeRequirement != UnsafeRequirement::None) {
    return false;
  }
  auto nodeType = candidate.nodeTypes.entryFor(fact.node);
  if (nodeType == zc::none || ZC_ASSERT_NONNULL(nodeType).value != fact.result) return false;

  // The caller has already validated both semantic type handles.
  const auto sourceLookup = input.semanticTypes.get(fact.source);
  const auto targetLookup = input.semanticTypes.get(fact.target);
  const auto& sourceData = sourceLookup.get<type::SemanticTypeLookup>().data();
  const auto& targetData = targetLookup.get<type::SemanticTypeLookup>().data();
  if (!sourceData.is<ExistentialTypeData>() || !targetData.is<ExistentialTypeData>()) return false;
  const auto& source = sourceData.get<ExistentialTypeData>();
  const auto& target = targetData.get<ExistentialTypeData>();
  if (source.additionalInterfaces.size() != 0 || target.additionalInterfaces.size() != 0 ||
      fact.dynPath.front() != source.principal.definition ||
      fact.dynPath.back() != target.principal.definition) {
    return false;
  }
  if (fact.dynPath.size() == 1 &&
      source.principal.arguments.asPtr() != target.principal.arguments.asPtr()) {
    return false;
  }
  zc::HashSet<identity::DefId> visited;
  for (const auto interface : fact.dynPath) {
    auto definition = input.identities.definition(interface);
    if (definition == zc::none ||
        ZC_ASSERT_NONNULL(definition).record().kind() != identity::DefinitionKind::Interface ||
        visited.contains(interface)) {
      return false;
    }
    visited.insert(interface);
  }
  for (const auto& required : target.associatedBindings) {
    bool found = false;
    for (const auto& binding : source.associatedBindings) {
      if (binding.associated == required.associated && binding.type == required.type) {
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  return true;
}

bool validCoercion(const CoercionAdjustment& adjustment, const CheckedFactsCandidate& candidate,
                   const CheckedFactsVerificationInput& input,
                   const identity::ModuleKey& moduleKey) {
  if (!validType(input.semanticTypes, adjustment.source) ||
      !validType(input.semanticTypes, adjustment.destination) || adjustment.steps.size() == 0 ||
      !validModuleSpan(moduleKey, input.source, adjustment.sourceSpan)) {
    return false;
  }
  for (const auto& step : adjustment.steps) {
    const auto& variant = step.variant();
    if (variant.is<UnionInjectStep>()) {
      if (!validType(input.semanticTypes, variant.get<UnionInjectStep>().alternative)) return false;
    } else if (variant.is<DynEraseStep>()) {
      const auto& dyn = variant.get<DynEraseStep>();
      if (!validInterface(dyn.interface, candidate, input) || !authorizedImpl(dyn.impl, input) ||
          !candidate.witnessStore.contains(dyn.witnesses)) {
        return false;
      }
    } else if (variant.is<DynUpcastStep>()) {
      const auto& path = variant.get<DynUpcastStep>().path;
      if (path.size() == 0) return false;
      for (const auto interface : path) {
        if (!authorizedDefinition(interface, candidate, input)) return false;
      }
    }
  }
  return true;
}

bool validArgument(const CheckedArgumentFact& argument, const CheckedFactsCandidate& candidate,
                   const CheckedFactsVerificationInput& input,
                   const identity::ModuleKey& moduleKey) {
  if (!argument.sourceNode || !validType(input.semanticTypes, argument.sourceType) ||
      !validType(input.semanticTypes, argument.parameterType)) {
    return false;
  }
  ZC_IF_SOME(adjustment, argument.adjustment) {
    if (!validCoercion(adjustment, candidate, input, moduleKey) ||
        adjustment.source != argument.sourceType ||
        adjustment.destination != argument.parameterType) {
      return false;
    }
  }
  return true;
}

bool validSelectedCallable(const SelectedCallable& selected, const CheckedFactsCandidate& candidate,
                           const CheckedFactsVerificationInput& input) {
  const auto& variant = selected.variant();
  if (variant.is<DirectCallable>()) {
    return authorizedDefinition(variant.get<DirectCallable>().callee, candidate, input);
  }
  if (variant.is<ConcreteMethodCallable>()) {
    return authorizedDefinition(variant.get<ConcreteMethodCallable>().method, candidate, input);
  }
  if (variant.is<ImplMethodCallable>()) {
    const auto& method = variant.get<ImplMethodCallable>();
    return authorizedImpl(method.impl, input) &&
           authorizedDefinition(method.method, candidate, input);
  }
  if (variant.is<WitnessMethodCallable>()) {
    const auto& method = variant.get<WitnessMethodCallable>();
    return authorizedDefinition(method.witnessParameter, candidate, input) &&
           authorizedDefinition(method.interface, candidate, input) &&
           authorizedDefinition(method.method, candidate, input);
  }
  if (variant.is<DynMethodCallable>()) {
    const auto& method = variant.get<DynMethodCallable>();
    const auto interface = input.identities.definition(method.interface);
    const auto definition = input.identities.definition(method.method);
    if (interface == zc::none || definition == zc::none ||
        ZC_ASSERT_NONNULL(interface).record().kind() != identity::DefinitionKind::Interface ||
        ZC_ASSERT_NONNULL(definition).record().kind() != identity::DefinitionKind::Method ||
        !authorizedDefinition(method.interface, candidate, input) ||
        !authorizedDefinition(method.method, candidate, input)) {
      return false;
    }
    const auto owners = ZC_ASSERT_NONNULL(definition).record().owners();
    if (owners.size() == 0) return false;
    ZC_IF_SOME(owner, owners.back().definitionKey()) {
      return owner == ZC_ASSERT_NONNULL(interface).key();
    }
    return false;
  }
  return variant.is<PrimitiveCallable>() || variant.is<IndirectCallable>();
}

bool validDynReceiver(const CheckedArgumentFact& receiver, ReceiverMode mode,
                      const ReceiverAdjustment& adjustment,
                      const type::SemanticTypeStore& semanticTypes) {
  using namespace type::semantic;
  if ((mode != ReceiverMode::Shared && mode != ReceiverMode::Mutable) ||
      receiver.adjustment != zc::none || adjustment.source != receiver.sourceType ||
      adjustment.destination != receiver.parameterType || adjustment.steps.size() != 1) {
    return false;
  }
  const bool isMutable = mode == ReceiverMode::Mutable;
  const auto step =
      isMutable ? ReceiverAdjustmentStep::BorrowMutable : ReceiverAdjustmentStep::BorrowShared;
  const auto source = semanticTypes.get(receiver.sourceType);
  const auto parameter = semanticTypes.get(receiver.parameterType);
  if (adjustment.steps[0] != step || !source.is<type::SemanticTypeLookup>() ||
      !parameter.is<type::SemanticTypeLookup>()) {
    return false;
  }
  const auto& sourceType = source.get<type::SemanticTypeLookup>().data();
  const auto& parameterType = parameter.get<type::SemanticTypeLookup>().data();
  if (!sourceType.is<ExistentialTypeData>() ||
      !sourceType.get<ExistentialTypeData>().additionalInterfaces.empty() ||
      !parameterType.is<ReferenceTypeData>()) {
    return false;
  }
  const auto& reference = parameterType.get<ReferenceTypeData>();
  return reference.referent == receiver.sourceType &&
         reference.mutability == (isMutable ? Mutability::Mutable : Mutability::Const);
}

bool validCallEnvelope(const CheckedCallEnvelope& invocation,
                       const CheckedFactsCandidate& candidate,
                       const CheckedFactsVerificationInput& input,
                       const identity::ModuleKey& moduleKey) {
  if (!validSelectedCallable(invocation.selected, candidate, input) ||
      !validType(input.semanticTypes, invocation.calleeType) ||
      !validType(input.semanticTypes, invocation.successType) ||
      !validType(input.semanticTypes, invocation.resultType)) {
    return false;
  }
  const bool hasReceiver = invocation.receiver != zc::none;
  if (hasReceiver != (invocation.receiverMode != zc::none) ||
      hasReceiver != (invocation.receiverAdjustment != zc::none)) {
    return false;
  }
  if (invocation.selected.variant().is<IndirectCallable>()) {
    using type::semantic::FunctionTypeData;
    const auto lookup = input.semanticTypes.get(invocation.calleeType);
    if (hasReceiver || invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
        !lookup.is<type::SemanticTypeLookup>()) {
      return false;
    }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<FunctionTypeData>()) return false;
    const auto& function = data.get<FunctionTypeData>();
    // A raising function value carries its raises effect on both the function
    // type and the envelope; the cross-fact rules additionally bind the
    // RaisingCall role. General indirect lowering stays a downstream gate.
    if (function.raises != invocation.raises || function.success != invocation.successType ||
        function.parameters.size() != invocation.arguments.size()) {
      return false;
    }
    for (size_t index = 0; index < function.parameters.size(); ++index) {
      const auto& argument = invocation.arguments[index];
      if (argument.sourceType != function.parameters[index] ||
          argument.parameterType != function.parameters[index] || argument.adjustment != zc::none) {
        return false;
      }
    }
  }
  if (invocation.selected.variant().is<DynMethodCallable>() &&
      (!hasReceiver || invocation.substitutions != zc::none || invocation.witnesses != zc::none ||
       invocation.raises != zc::none ||
       !validDynReceiver(ZC_ASSERT_NONNULL(invocation.receiver),
                         ZC_ASSERT_NONNULL(invocation.receiverMode),
                         ZC_ASSERT_NONNULL(invocation.receiverAdjustment), input.semanticTypes))) {
    return false;
  }
  if (invocation.selected.variant().is<ConcreteMethodCallable>()) {
    if (!hasReceiver) return false;
    ZC_IF_SOME(receiver, invocation.receiver) {
      ZC_IF_SOME(mode, invocation.receiverMode) {
        ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
          // A call on an owner local borrows it (source is the owner,
          // destination its reference); a self-call through the implicit
          // `this` receiver forwards the existing shared reference parameter,
          // so source and destination are the same reference type and the
          // single step is a shared reborrow.
          const bool forwardsThisReference = mode == ReceiverMode::Shared &&
                                             receiver.sourceType == receiver.parameterType &&
                                             adjustment.source == adjustment.destination;
          if (mode == ReceiverMode::Move) {
            // RFC 0066 step-6 B2: the Move-self call consumes the owner
            // local by value. The destination is the ground nominal
            // parameter type, the source is the owner local's nominal
            // type, and the single adjustment step must be MoveValue.
            // The HIR/MIR rail lowers the admitted return-position carrier
            // on an aggregate-initialized owner local; every other Move
            // position fails closed as a capability drain.
            if (receiver.sourceType != adjustment.source ||
                receiver.parameterType != adjustment.destination || adjustment.steps.size() != 1 ||
                adjustment.steps[0] != ReceiverAdjustmentStep::MoveValue) {
              return false;
            }
          } else {
            const ReceiverAdjustmentStep expectedStep =
                mode == ReceiverMode::Mutable
                    ? ReceiverAdjustmentStep::BorrowMutable
                    : (forwardsThisReference ? ReceiverAdjustmentStep::ReborrowShared
                                             : ReceiverAdjustmentStep::BorrowShared);
            if ((mode != ReceiverMode::Mutable && mode != ReceiverMode::Shared) ||
                receiver.sourceType != adjustment.source ||
                receiver.parameterType != adjustment.destination || adjustment.steps.size() != 1 ||
                adjustment.steps[0] != expectedStep) {
              return false;
            }
          }
        }
      }
    }
  }
  ZC_IF_SOME(receiver, invocation.receiver) {
    if (!validArgument(receiver, candidate, input, moduleKey)) return false;
  }
  ZC_IF_SOME(adjustment, invocation.receiverAdjustment) {
    if (!validType(input.semanticTypes, adjustment.source) ||
        !validType(input.semanticTypes, adjustment.destination) || adjustment.steps.size() == 0 ||
        !validModuleSpan(moduleKey, input.source, adjustment.sourceSpan)) {
      return false;
    }
  }
  for (const auto& argument : invocation.arguments) {
    if (!validArgument(argument, candidate, input, moduleKey)) return false;
  }
  ZC_IF_SOME(substitutions, invocation.substitutions) {
    if (!candidate.substitutionStore.contains(substitutions)) return false;
  }
  ZC_IF_SOME(witnesses, invocation.witnesses) {
    if (!candidate.witnessStore.contains(witnesses)) return false;
  }
  ZC_IF_SOME(raises, invocation.raises) {
    if (!validType(input.semanticTypes, raises)) return false;
  }
  return true;
}

bool validCanonicalValue(const CanonicalConstValue& value, identity::ModuleId module,
                         const CheckedFactsVerificationInput& input) {
  return signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
             value, module, input.identities, input.semanticTypes) != zc::none;
}

bool validCanonicalValue(const CanonicalConstValue& value, const CheckedFactsCandidate& candidate,
                         const CheckedFactsVerificationInput& input) {
  return validCanonicalValue(value, candidate.module, input);
}

bool validPatternConstructor(const PatternConstructor& constructor, identity::ModuleId module,
                             const CheckedFactsVerificationInput& input) {
  const auto& variant = constructor.variant();
  if (variant.is<LiteralPattern>()) {
    const auto& literal = variant.get<LiteralPattern>().value;
    return literal.tag() <= signature::CanonicalConstValueTag::Unit &&
           validCanonicalValue(literal, module, input);
  }
  if (variant.is<UnionAlternativePattern>()) {
    return validType(input.semanticTypes, variant.get<UnionAlternativePattern>().type);
  }
  if (variant.is<EnumVariantPattern>()) {
    return authorizedDefinition(variant.get<EnumVariantPattern>().variant, module, input);
  }
  if (variant.is<NominalPattern>()) {
    return authorizedDefinition(variant.get<NominalPattern>().definition, module, input);
  }
  return true;
}

bool validPatternConstructor(const PatternConstructor& constructor,
                             const CheckedFactsCandidate& candidate,
                             const CheckedFactsVerificationInput& input) {
  return validPatternConstructor(constructor, candidate.module, input);
}

enum class DisplayArgumentKind : uint8_t {
  Type,
  PrimitiveType,
  Definition,
  Identifier,
  Count,
  ConstraintContext,
  Operator,
  Literal,
  Patterns,
  DeclaredDefinitionName
};

DisplayArgumentKind displayArgumentKind(const CheckerDisplayArgument& argument) {
  const auto& value = argument.variant();
  if (value.is<TypeDisplayArg>()) return DisplayArgumentKind::Type;
  if (value.is<PrimitiveTypeDisplayArg>()) return DisplayArgumentKind::PrimitiveType;
  if (value.is<DefinitionDisplayArg>()) return DisplayArgumentKind::Definition;
  if (value.is<IdentifierDisplayArg>()) return DisplayArgumentKind::Identifier;
  if (value.is<CountDisplayArg>()) return DisplayArgumentKind::Count;
  if (value.is<ConstraintContextDisplayArg>()) return DisplayArgumentKind::ConstraintContext;
  if (value.is<OperatorDisplayArg>()) return DisplayArgumentKind::Operator;
  if (value.is<LiteralDisplayArg>()) return DisplayArgumentKind::Literal;
  if (value.is<DeclaredDefinitionNameDisplayArg>())
    return DisplayArgumentKind::DeclaredDefinitionName;
  return DisplayArgumentKind::Patterns;
}

bool argumentKinds(zc::ArrayPtr<const CheckerDisplayArgument> arguments) {
  return arguments.size() == 0;
}

bool argumentKinds(zc::ArrayPtr<const CheckerDisplayArgument> arguments,
                   DisplayArgumentKind first) {
  return arguments.size() == 1 && displayArgumentKind(arguments[0]) == first;
}

bool argumentKinds(zc::ArrayPtr<const CheckerDisplayArgument> arguments, DisplayArgumentKind first,
                   DisplayArgumentKind second) {
  return arguments.size() == 2 && displayArgumentKind(arguments[0]) == first &&
         displayArgumentKind(arguments[1]) == second;
}

bool argumentKinds(zc::ArrayPtr<const CheckerDisplayArgument> arguments, DisplayArgumentKind first,
                   DisplayArgumentKind second, DisplayArgumentKind third) {
  return arguments.size() == 3 && displayArgumentKind(arguments[0]) == first &&
         displayArgumentKind(arguments[1]) == second && displayArgumentKind(arguments[2]) == third;
}

bool validArgumentSchema(const CheckerFailureRef& failure) {
  using diagnostics::DiagID;
  using Kind = DisplayArgumentKind;
  const auto arguments = failure.arguments.asPtr();
  switch (failure.diagnostic.diagnosticId()) {
    case DiagID::DynGenericMethod:
    case DiagID::DynSelfReturn:
    case DiagID::DynMoveSelf:
    case DiagID::DynUnassociatedType:
    case DiagID::DynGatNotAllowed:
    case DiagID::DynSuperNotObjectSafe:
    case DiagID::DynDuplicateAssociatedTypeBinding:
      return argumentKinds(arguments, Kind::Definition, Kind::Definition);
    case DiagID::DynStaticMethod:
    case DiagID::MissingStructField:
      return argumentKinds(arguments, Kind::Definition);
    case DiagID::CannotInferTypeParameter:
      // RFC 0056: the unresolved parameter is named by its parametric type.
      return argumentKinds(arguments, Kind::Type);
    case DiagID::CannotMutateImmutableVariable:
    case DiagID::ConstantAddressUnavailable:
      // Owner locals have no DefId; the offending binding is named by its
      // source identifier.
      return argumentKinds(arguments, Kind::Identifier);
    case DiagID::TypeNameUnresolved:
      // The unresolved name has no DefId by definition; the qualifier is named
      // by its source identifier.
      return argumentKinds(arguments, Kind::Identifier);
    case DiagID::CannotMutateSharedReceiver:
      // The offending place is the implicit receiver keyword; no display
      // arguments are needed.
      return argumentKinds(arguments);
    case DiagID::UninitializedPlaceUse:
      // The place is identified by its primary span and the ZOM4094 note.
      return argumentKinds(arguments);
    case DiagID::DynUnsizedParameter:
      return argumentKinds(arguments, Kind::Definition, Kind::Definition, Kind::Type);
    case DiagID::TypeCheckerTypeMismatch:
    case DiagID::CheckerInvalidCast:
    case DiagID::InvalidDynUpcast:
    case DiagID::ErrorPropagateOutsideRaises:
    case DiagID::ArrayElementTypeMismatch:
      return argumentKinds(arguments, Kind::Type, Kind::Type);
    case DiagID::MatchScrutineePatternMismatch:
      return argumentKinds(arguments, Kind::Type, Kind::Type) ||
             argumentKinds(arguments, Kind::Type, Kind::DeclaredDefinitionName) ||
             argumentKinds(arguments, Kind::Type, Kind::Patterns);
    case DiagID::CannotUnifyTypes:
      return argumentKinds(arguments, Kind::Type, Kind::Type, Kind::ConstraintContext);
    case DiagID::ErrorUnwrapNonUnion:
    case DiagID::CannotDereferenceType:
    case DiagID::PostfixUpdateRequiresNumeric:
    case DiagID::ErrorPropagateNonUnion:
    case DiagID::ConditionMustBeBool:
      return argumentKinds(arguments, Kind::Type);
    case DiagID::ExplicitTypeArgumentCountMismatch:
    case DiagID::CallArgumentCountMismatch:
    case DiagID::ConstantArrayLengthMismatch:
      return argumentKinds(arguments, Kind::Count, Kind::Count);
    case DiagID::ConflictingImpl:
    case DiagID::OrphanImpl:
    case DiagID::NoAssociatedTypeProjection:
      return argumentKinds(arguments, Kind::Definition, Kind::Type);
    case DiagID::CheckerTraitNotImplemented:
      return argumentKinds(arguments, Kind::Type, Kind::Definition);
    case DiagID::GenericConcreteDynErasureUnsupported:
      return argumentKinds(arguments, Kind::Type, Kind::Definition);
    case DiagID::MemberNotFound:
      if (argumentKinds(arguments, Kind::Literal, Kind::Type)) {
        return arguments[0].variant().get<LiteralDisplayArg>().literal.tag() ==
               signature::CanonicalConstValueTag::String;
      }
      return argumentKinds(arguments, Kind::Identifier, Kind::Type);
    case DiagID::AmbiguousAssociatedTypeProjection:
      return argumentKinds(arguments, Kind::Identifier, Kind::Type);
    case DiagID::CheckerNonExhaustiveMatch:
      return argumentKinds(arguments, Kind::Patterns);
    case DiagID::InvalidBinaryOperands:
    case DiagID::InvalidComparisonOperands:
      return argumentKinds(arguments, Kind::Operator, Kind::Type, Kind::Type);
    case DiagID::InvalidUnaryOperands:
      return argumentKinds(arguments, Kind::Operator, Kind::Type);
    case DiagID::BinaryOperatorSemanticsUnavailable:
      return argumentKinds(arguments, Kind::Operator);
    case DiagID::UnknownStructField:
    case DiagID::DuplicateStructField:
      return argumentKinds(arguments, Kind::Identifier);
    case DiagID::MethodCallSemanticsUnavailable:
      return argumentKinds(arguments, Kind::DeclaredDefinitionName);
    case DiagID::FunctionBodySemanticsUnavailable:
    case DiagID::ConcurrencySemanticsUnavailable:
    case DiagID::CrossTaskShareNotSync:
    case DiagID::ScopeChildNotJoined:
      return argumentKinds(arguments);
    case DiagID::BodyLiteralOutOfRange:
      return argumentKinds(arguments, Kind::Literal, Kind::PrimitiveType);
    case DiagID::ConstantArithmeticFailure:
      return argumentKinds(arguments, Kind::Operator);
    case DiagID::ErrorUnionEmpty:
    case DiagID::ExplicitTypeArgumentsRequireGenericCallee:
    case DiagID::RecursiveTypeAliasCycle:
    case DiagID::InitializationDependencyCycle:
    case DiagID::CrossCrateInitializationUnsupported:
    case DiagID::ModuleStorageTypeUnsupported:
    case DiagID::MutableGlobalAcrossTasks:
    case DiagID::ConstantExpressionNotAllowed:
    case DiagID::ConstantEvaluationLimitExceeded:
    case DiagID::ConstantIndexOutOfBounds:
      return argumentKinds(arguments);
    default:
      return false;
  }
}

bool validDisplayArgument(const CheckerDisplayArgument& argument, identity::ModuleId module,
                          const CheckedFactsVerificationInput& input) {
  const auto& value = argument.variant();
  if (value.is<TypeDisplayArg>()) {
    return validType(input.semanticTypes, value.get<TypeDisplayArg>().type);
  }
  if (value.is<PrimitiveTypeDisplayArg>()) {
    const auto kind = value.get<PrimitiveTypeDisplayArg>().kind;
    return kind >= type::semantic::PrimitiveKind::I8 && kind <= type::semantic::PrimitiveKind::Null;
  }
  if (value.is<DefinitionDisplayArg>()) {
    return authorizedDefinition(value.get<DefinitionDisplayArg>().definition, module, input);
  }
  if (value.is<IdentifierDisplayArg>() || value.is<CountDisplayArg>() ||
      value.is<DeclaredDefinitionNameDisplayArg>())
    return true;
  if (value.is<ConstraintContextDisplayArg>()) {
    const auto reason = static_cast<uint8_t>(value.get<ConstraintContextDisplayArg>().reason);
    return reason >= 0x01 && reason <= 0x0c;
  }
  if (value.is<OperatorDisplayArg>()) {
    return checker::encodeOperatorKind(value.get<OperatorDisplayArg>().operation) != zc::none;
  }
  if (value.is<LiteralDisplayArg>()) {
    const auto& literal = value.get<LiteralDisplayArg>().literal;
    return literal.tag() <= signature::CanonicalConstValueTag::Unit &&
           validCanonicalValue(literal, module, input);
  }
  const auto& patterns = value.get<PatternsDisplayArg>().patterns;
  if (patterns.size() == 0) return false;
  for (const auto& pattern : patterns) {
    if (!validPatternConstructor(pattern, module, input)) return false;
  }
  return true;
}

bool hasRootPolicy(const CheckerFailureRef& failure, CheckerRecoveryClass recoveryClass,
                   bool suppressIfChildRecovery) {
  const auto& policy = failure.recoveryPolicy.variant();
  return policy.is<CreateRootRecoveryPolicy>() &&
         policy.get<CreateRootRecoveryPolicy>().recoveryClass == recoveryClass &&
         policy.get<CreateRootRecoveryPolicy>().suppressIfChildRecovery == suppressIfChildRecovery;
}

bool hasNoRecoveryPolicy(const CheckerFailureRef& failure) {
  return failure.recoveryPolicy.variant().is<NoRecoveryPolicy>();
}

bool validDiagnosticProduction(const CheckerFailureRef& failure) {
  using diagnostics::DiagID;
  using Class = CheckerRecoveryClass;
  using Producer = CheckerDiagnosticProducer;
  using Stage = CheckerDiagnosticStage;
  const auto diagnostic = failure.diagnostic.diagnosticId();
  const auto matches = [&](Stage stage, Producer producer, Class recoveryClass,
                           bool suppressIfChildRecovery) {
    return failure.stage == stage && failure.producer == producer &&
           hasRootPolicy(failure, recoveryClass, suppressIfChildRecovery);
  };
  switch (diagnostic) {
    case DiagID::DynGenericMethod:
    case DiagID::DynSelfReturn:
    case DiagID::DynMoveSelf:
    case DiagID::DynUnassociatedType:
    case DiagID::DynStaticMethod:
    case DiagID::DynGatNotAllowed:
    case DiagID::DynUnsizedParameter:
    case DiagID::DynSuperNotObjectSafe:
      return matches(Stage::Body, Producer::DynUse, Class::FailedObligation, true);
    case DiagID::TypeCheckerTypeMismatch:
    case DiagID::CannotUnifyTypes:
      return matches(Stage::Body, Producer::Inference, Class::TypeMismatch, true);
    case DiagID::CannotInferTypeParameter:
      return matches(Stage::Body, Producer::Inference, Class::FailedInference, false);
    case DiagID::ExplicitTypeArgumentsRequireGenericCallee:
      return matches(Stage::Body, Producer::Call, Class::InvalidOperation, true);
    case DiagID::CheckerInvalidCast:
    case DiagID::InvalidDynUpcast:
      return matches(Stage::Body, Producer::Cast, Class::InvalidOperation, true);
    case DiagID::ExplicitTypeArgumentCountMismatch:
    case DiagID::CallArgumentCountMismatch:
      return matches(Stage::Body, Producer::Call, Class::TypeMismatch, true);
    case DiagID::ConflictingImpl:
      return failure.stage == Stage::Coherence && failure.producer == Producer::Coherence &&
             hasNoRecoveryPolicy(failure);
    case DiagID::CheckerTraitNotImplemented:
      return matches(Stage::Body, Producer::Obligation, Class::FailedObligation, true);
    case DiagID::NoAssociatedTypeProjection:
    case DiagID::AmbiguousAssociatedTypeProjection:
      return matches(Stage::Body, Producer::Projection, Class::FailedProjection, true);
    case DiagID::GenericConcreteDynErasureUnsupported:
      // Coherence has a satisfying impl, but the concrete type falls outside
      // the non-generic erasure slice; this is an unsupported operation, not a
      // failed trait obligation.
      return matches(Stage::Body, Producer::Obligation, Class::InvalidOperation, true);
    case DiagID::CheckerNonExhaustiveMatch:
      return failure.stage == Stage::Exhaustiveness &&
             failure.producer == Producer::Exhaustiveness && hasNoRecoveryPolicy(failure);
    case DiagID::CannotMutateImmutableVariable:
      return matches(Stage::Body, Producer::Mutation, Class::InvalidOperation, true);
    case DiagID::UninitializedPlaceUse:
      return matches(Stage::Body, Producer::Mutation, Class::InvalidOperation, true);
    case DiagID::CannotMutateSharedReceiver:
      return matches(Stage::Body, Producer::Mutation, Class::InvalidOperation, true);
    case DiagID::ErrorPropagateOutsideRaises:
    case DiagID::ErrorUnwrapNonUnion:
    case DiagID::ErrorPropagateNonUnion:
      return matches(Stage::Body, Producer::ErrorOperator, Class::InvalidOperation, true);
    case DiagID::ErrorUnionEmpty:
      return matches(Stage::Body, Producer::ErrorOperator, Class::InvalidOperation, false);
    case DiagID::InvalidBinaryOperands:
    case DiagID::InvalidComparisonOperands:
    case DiagID::PostfixUpdateRequiresNumeric:
    case DiagID::InvalidUnaryOperands:
      return matches(Stage::Body, Producer::Operator, Class::InvalidOperation, true);
    case DiagID::BinaryOperatorSemanticsUnavailable:
      return matches(Stage::Body, Producer::Operator, Class::InvalidOperation, true);
    case DiagID::CannotDereferenceType:
      return matches(Stage::Body, Producer::Dereference, Class::InvalidOperation, true);
    case DiagID::MemberNotFound:
      if (argumentKinds(failure.arguments.asPtr(), DisplayArgumentKind::Literal,
                        DisplayArgumentKind::Type)) {
        return matches(Stage::Body, Producer::Inference, Class::InvalidOperation, true);
      }
      return matches(Stage::Body, Producer::Call, Class::InvalidOperation, true) ||
             matches(Stage::Exhaustiveness, Producer::Exhaustiveness, Class::InvalidOperation,
                     true);
    case DiagID::MethodCallSemanticsUnavailable:
      return matches(Stage::Body, Producer::Call, Class::InvalidOperation, true);
    case DiagID::TypeNameUnresolved:
      return matches(Stage::Exhaustiveness, Producer::Exhaustiveness, Class::InvalidOperation,
                     true);
    case DiagID::ConcurrencySemanticsUnavailable:
      // RFC 0066 G2b join-once failures originate at a Move-self method call
      // rejected by the AST-structural pre-pass.
      return matches(Stage::Body, Producer::Call, Class::InvalidOperation, true);
    case DiagID::CrossTaskShareNotSync:
      // RFC 0070 immutable module binding reads and borrows in a task-capable
      // crate require a Sync proof at the access site.
      return matches(Stage::Body, Producer::Call, Class::InvalidOperation, true);
    case DiagID::ScopeChildNotJoined:
      // RFC 0062 scope obligation failures originate at the spawn that owns the
      // child, reported by the same AST-structural pre-pass.
      return matches(Stage::Body, Producer::Call, Class::InvalidOperation, true);
    case DiagID::FunctionBodySemanticsUnavailable:
      return matches(Stage::Body, Producer::Inference, Class::InvalidOperation, true);
    case DiagID::ConditionMustBeBool:
    case DiagID::MatchScrutineePatternMismatch:
      return matches(Stage::Body, Producer::Condition, Class::TypeMismatch, true);
    case DiagID::UnknownStructField:
    case DiagID::MissingStructField:
    case DiagID::DuplicateStructField:
      return matches(Stage::Body, Producer::Aggregate, Class::InvalidOperation, true);
    case DiagID::ArrayElementTypeMismatch:
      return matches(Stage::Body, Producer::Aggregate, Class::TypeMismatch, true);
    case DiagID::RecursiveTypeAliasCycle:
      return matches(Stage::Signature, Producer::Alias, Class::InvalidTypeExpression, false);
    case DiagID::OrphanImpl:
      return failure.stage == Stage::Coherence && failure.producer == Producer::Orphan &&
             hasNoRecoveryPolicy(failure);
    case DiagID::DynDuplicateAssociatedTypeBinding:
      return matches(Stage::Body, Producer::DynUse, Class::InvalidTypeExpression, true);
    case DiagID::BodyLiteralOutOfRange:
      return matches(Stage::Body, Producer::Constant, Class::FailedInference, true);
    case DiagID::InitializationDependencyCycle:
    case DiagID::CrossCrateInitializationUnsupported:
    case DiagID::ModuleStorageTypeUnsupported:
    case DiagID::MutableGlobalAcrossTasks:
    case DiagID::ConstantExpressionNotAllowed:
    case DiagID::ConstantArithmeticFailure:
    case DiagID::ConstantEvaluationLimitExceeded:
    case DiagID::ConstantIndexOutOfBounds:
      return matches(Stage::ConstantEvaluation, Producer::Constant, Class::InvalidOperation, false);
    case DiagID::ConstantArrayLengthMismatch:
      return matches(Stage::ConstantEvaluation, Producer::Constant, Class::TypeMismatch, false);
    case DiagID::ConstantAddressUnavailable:
      return matches(Stage::Body, Producer::Mutation, Class::InvalidOperation, true);
    default:
      return false;
  }
}

}  // namespace

bool validSourceFailure(const CheckerFailureRef& failure, identity::ModuleId module,
                        const CheckedFactsVerificationInput& input,
                        const identity::ModuleKey& moduleKey) {
  if (!failure.primaryNode || failure.stage == CheckerDiagnosticStage::Advisory ||
      failure.emitterOrdinal.stageTag != static_cast<uint8_t>(failure.stage) ||
      !validModuleSpan(moduleKey, input.source, failure.primarySpan) ||
      !validArgumentSchema(failure) || !validDiagnosticProduction(failure)) {
    return false;
  }
  for (const auto& argument : failure.arguments) {
    if (!validDisplayArgument(argument, module, input)) return false;
  }
  for (const auto& note : failure.notes) {
    const auto noteCode = note.diagnostic.diagnosticId();
    if (diagnostics::getDiagnosticInfo(noteCode).argCount != note.arguments.size()) {
      return false;
    }
    if (noteCode == diagnostics::DiagID::AssociatedTypeCandidateHere) {
      if (failure.diagnostic != CheckerErrorId::AmbiguousAssociatedTypeProjection() ||
          note.causeDefinition == zc::none) {
        return false;
      }
      const auto declaration =
          input.identities.definitionDeclaration(ZC_ASSERT_NONNULL(note.causeDefinition));
      if (declaration == zc::none ||
          ZC_ASSERT_NONNULL(declaration).record.kind() !=
              identity::DefinitionKind::AssociatedType ||
          ZC_ASSERT_NONNULL(declaration).source != note.span) {
        return false;
      }
    } else if (!validModuleSpan(moduleKey, input.source, note.span)) {
      return false;
    }
    ZC_IF_SOME(definition, note.causeDefinition) {
      if (!authorizedDefinition(definition, module, input)) return false;
    }
    for (const auto& argument : note.arguments) {
      if (!validDisplayArgument(argument, module, input)) return false;
    }
  }
  const auto& policy = failure.recoveryPolicy.variant();
  if (policy.is<AdvisoryAfterSuccessRecoveryPolicy>()) return false;
  if (policy.is<NoRecoveryPolicy>()) return failure.recovery == zc::none;
  const auto& root = policy.get<CreateRootRecoveryPolicy>();
  const auto recoveryClass = static_cast<uint8_t>(root.recoveryClass);
  return recoveryClass >= 0x01 && recoveryClass <= 0x06 && failure.recovery != zc::none;
}

bool validateTypedFacts(const CheckedFactsCandidate& candidate,
                        const CheckedFactsVerificationInput& input,
                        const identity::ModuleKey& moduleKey) {
  for (const auto& entry : candidate.literals.entries()) {
    if (!validCanonicalValue(entry.value.literal, candidate, input)) return false;
  }
  for (const auto& entry : candidate.constants.entries()) {
    if (!validCanonicalValue(entry.value.value, candidate, input)) return false;
  }
  for (const auto& entry : candidate.coercions.entries()) {
    if (!validCoercion(entry.value, candidate, input, moduleKey)) return false;
  }
  for (const auto& entry : candidate.places.entries()) {
    if (!validPlace(entry.value, candidate, input)) return false;
  }
  for (const auto& entry : candidate.calls.entries()) {
    if (!validModuleSpan(moduleKey, input.source, entry.value.sourceSpan) ||
        !validCallEnvelope(entry.value.invocation, candidate, input, moduleKey)) {
      return false;
    }
  }
  for (const auto& entry : candidate.casts.entries()) {
    const auto& fact = entry.value;
    if (!validType(input.semanticTypes, fact.source) ||
        !validType(input.semanticTypes, fact.target) ||
        !validType(input.semanticTypes, fact.result) ||
        !validModuleSpan(moduleKey, input.source, fact.sourceSpan)) {
      return false;
    }
    ZC_IF_SOME(impl, fact.impl) {
      if (!authorizedImpl(impl, input)) return false;
    }
    ZC_IF_SOME(witnesses, fact.witnesses) {
      if (!candidate.witnessStore.contains(witnesses)) return false;
    }
    for (const auto interface : fact.dynPath) {
      if (!authorizedDefinition(interface, candidate, input)) return false;
    }
    const auto pointer = pointerCastKind(input.semanticTypes, fact.source, fact.target);
    if (pointer != zc::none || fact.kind == CastKind::RawPointerReinterpret ||
        fact.kind == CastKind::ReferenceToRawConst ||
        fact.kind == CastKind::ReferenceToRawMutable || fact.kind == CastKind::RawMutToConst ||
        fact.kind == CastKind::PointerIdentity) {
      const auto unsafe = candidate.unsafeOperations.entryFor(entry.key);
      const bool reinterpret = fact.kind == CastKind::RawPointerReinterpret;
      const auto requirement =
          reinterpret ? UnsafeRequirement::RawPointerBoundary : UnsafeRequirement::None;
      if (pointer != fact.kind || fact.mode != CastMode::Guaranteed || fact.result != fact.target ||
          fact.unsafeRequirement != requirement || (unsafe != zc::none) != reinterpret ||
          (reinterpret && ZC_ASSERT_NONNULL(unsafe).value.operation != UnsafeOperation::RawCast)) {
        return false;
      }
    }
    if (fact.kind == CastKind::ReferenceToRawConst) {
      const auto from = input.semanticTypes.get(fact.source);
      const auto& reference =
          from.get<type::SemanticTypeLookup>().data().get<type::semantic::ReferenceTypeData>();
      if ((reference.mutability == type::semantic::Mutability::Mutable) !=
          (fact.mutableRawIntermediate != zc::none))
        return false;
      ZC_IF_SOME(middle, fact.mutableRawIntermediate) {
        if (pointerCastKind(input.semanticTypes, fact.source, middle) !=
                CastKind::ReferenceToRawMutable ||
            pointerCastKind(input.semanticTypes, middle, fact.target) != CastKind::RawMutToConst) {
          return false;
        }
      }
    } else if (fact.mutableRawIntermediate != zc::none) {
      return false;
    }
    if (fact.kind == CastKind::DynUpcast && !validDynUpcast(fact, candidate, input)) return false;
  }
  for (const auto& entry : candidate.members.entries()) {
    if (!validType(input.semanticTypes, entry.value.receiverType) ||
        !validType(input.semanticTypes, entry.value.memberType) ||
        !authorizedDefinition(entry.value.member, candidate, input)) {
      return false;
    }
  }
  for (const auto& entry : candidate.indexes.entries()) {
    const auto& fact = entry.value;
    if (!validType(input.semanticTypes, fact.collectionType) ||
        !validType(input.semanticTypes, fact.indexType) ||
        !validType(input.semanticTypes, fact.elementType) ||
        !validType(input.semanticTypes, fact.accessResultType) ||
        candidate.calls.indexOf(entry.key) == zc::none) {
      return false;
    }
  }
  for (const auto& entry : candidate.patterns.entries()) {
    if (!validType(input.semanticTypes, entry.value.scrutineeType) ||
        !validPatternConstructor(entry.value.constructor, candidate, input)) {
      return false;
    }
  }
  for (const auto& entry : candidate.exhaustiveness.entries()) {
    if (!validType(input.semanticTypes, entry.value.scrutineeType)) return false;
    for (const auto& constructor : entry.value.coveredConstructors) {
      if (!validPatternConstructor(constructor, candidate, input)) return false;
    }
    for (const auto& constructor : entry.value.missingConstructors) {
      if (!validPatternConstructor(constructor, candidate, input)) return false;
    }
  }
  return true;
}

}  // namespace detail

using detail::checkerInvariant;
using detail::recoveryIsOwned;
using detail::registeredFailure;
using detail::validSourceFailure;

zc::Maybe<zc::Array<uint8_t>> CheckedFactsCanonicalCodec::encodeDisplayArgument(
    const CheckerDisplayArgument& argument, identity::ModuleId module,
    const CheckerIdentityAuthority& identities, const type::SemanticTypeStore& semanticTypes) {
  return detail::encodeDisplayArgumentRecord(argument, module, identities, semanticTypes);
}

CheckedFactsSourceRejectionVerificationResult CheckedFactsSourceRejectionVerifier::verify(
    CheckedFactsSourceRejected&& rejection, const CheckedFactsVerificationInput& input) {
  const auto rejectSourceInvariant = [&](signature::CheckerInvariantKind kind, uint32_t ordinal) {
    zc::Vector<signature::CheckerVerificationFailure> failures;
    failures.add(checkerInvariant(kind, input.module, ordinal));
    return CheckedFactsSourceRejectionVerificationResult(
        CheckedFactsInvariantRejected{zc::mv(failures)});
  };

  if (input.identities.module(input.module) == zc::none ||
      input.semanticContext != input.identities.semanticContext() ||
      input.semanticContext != input.semanticTypes.context() || rejection.failures.size() == 0) {
    return rejectSourceInvariant(signature::CheckerInvariantKind::InputReceiptMismatch, 0);
  }
  auto moduleEntry = input.identities.module(input.module);
  if (moduleEntry == zc::none || input.identities.sourceFile(input.source) == zc::none) {
    return rejectSourceInvariant(signature::CheckerInvariantKind::InputReceiptMismatch, 0);
  }
  ZC_IF_SOME(entry, moduleEntry) {
    if (!input.source.belongsTo(entry.key().crate())) {
      return rejectSourceInvariant(signature::CheckerInvariantKind::InputReceiptMismatch, 0);
    }
  }

  for (size_t ledgerIndex = 0; ledgerIndex < rejection.recoveryLedgers.size(); ++ledgerIndex) {
    const auto& ledger = rejection.recoveryLedgers[ledgerIndex];
    if (ledger.semanticContext() != input.semanticContext || ledger.canonicalRecord().size() == 0 ||
        ledger.errorCount() == 0) {
      return rejectSourceInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                                   static_cast<uint32_t>(ledgerIndex));
    }
    for (size_t previous = 0; previous < ledgerIndex; ++previous) {
      if (rejection.recoveryLedgers[previous].issuer() == ledger.issuer()) {
        return rejectSourceInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                                     static_cast<uint32_t>(ledgerIndex));
      }
    }
  }

  for (size_t index = 0; index < rejection.failures.size(); ++index) {
    const auto& failure = rejection.failures[index];
    bool valid = false;
    ZC_IF_SOME(entry, moduleEntry) {
      valid = validSourceFailure(failure, input.module, input, entry.key());
    }
    if (!valid ||
        diagnostics::getDiagnosticInfo(failure.diagnostic.diagnosticId()).argCount !=
            failure.arguments.size() ||
        !registeredFailure(failure, input.registeredPrimaryFailures, input.module, input.identities,
                           input.semanticTypes) ||
        !recoveryIsOwned(failure, rejection.recoveryLedgers.asPtr())) {
      return rejectSourceInvariant(signature::CheckerInvariantKind::InvalidEmitterOrdinal,
                                   static_cast<uint32_t>(index));
    }
    if (index != 0) {
      const auto& previous = rejection.failures[index - 1].emitterOrdinal;
      const auto& current = failure.emitterOrdinal;
      const bool strictlyOrdered = previous.stageTag < current.stageTag ||
                                   (previous.stageTag == current.stageTag &&
                                    (previous.ownerSchemaPreorder < current.ownerSchemaPreorder ||
                                     (previous.ownerSchemaPreorder == current.ownerSchemaPreorder &&
                                      (previous.siteSchemaPreorder < current.siteSchemaPreorder ||
                                       (previous.siteSchemaPreorder == current.siteSchemaPreorder &&
                                        previous.itemOrdinal < current.itemOrdinal)))));
      if (!strictlyOrdered) {
        return rejectSourceInvariant(signature::CheckerInvariantKind::InvalidEmitterOrdinal,
                                     static_cast<uint32_t>(index));
      }
    }
  }

  for (size_t ledgerIndex = 0; ledgerIndex < rejection.recoveryLedgers.size(); ++ledgerIndex) {
    const auto& ledger = rejection.recoveryLedgers[ledgerIndex];
    for (uint32_t slot = 0; slot < ledger.errorCount(); ++slot) {
      auto id = ledger.idAt(slot);
      if (id == zc::none) {
        return rejectSourceInvariant(signature::CheckerInvariantKind::InferenceLifecycle, slot);
      }
      uint32_t owners = 0;
      ZC_IF_SOME(value, id) {
        for (const auto& failure : rejection.failures) {
          ZC_IF_SOME(recovery, failure.recovery) {
            if (recovery == value) ++owners;
          }
        }
      }
      if (owners != 1) {
        return rejectSourceInvariant(signature::CheckerInvariantKind::InferenceLifecycle, slot);
      }
    }
  }
  return zc::mv(rejection);
}

struct VerifiedBodyProjectionFailure::Impl final {
  explicit Impl(CheckedFactsSourceRejected&& rejection) noexcept : rejection(zc::mv(rejection)) {}
  CheckedFactsSourceRejected rejection;
};

VerifiedBodyProjectionFailure::VerifiedBodyProjectionFailure(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedBodyProjectionFailure::~VerifiedBodyProjectionFailure() noexcept(false) = default;
VerifiedBodyProjectionFailure::VerifiedBodyProjectionFailure(
    VerifiedBodyProjectionFailure&&) noexcept = default;
VerifiedBodyProjectionFailure& VerifiedBodyProjectionFailure::operator=(
    VerifiedBodyProjectionFailure&&) noexcept = default;

const CheckerFailureRef& VerifiedBodyProjectionFailure::failure() const noexcept {
  return impl->rejection.failures[0];
}

zc::Maybe<VerifiedBodyProjectionFailure> VerifiedBodyProjectionFailure::verify(
    CheckedFactsSourceRejected&& rejection, const CheckedFactsVerificationInput& input) {
  if (rejection.failures.size() != 1 || !rejection.advisories.empty() ||
      rejection.recoveryLedgers.size() != 1) {
    return zc::none;
  }
  const auto diagnostic = rejection.failures.front().diagnostic;
  if (diagnostic != CheckerErrorId::NoAssociatedTypeProjection() &&
      diagnostic != CheckerErrorId::AmbiguousAssociatedTypeProjection()) {
    return zc::none;
  }
  auto verified = CheckedFactsSourceRejectionVerifier::verify(zc::mv(rejection), input);
  if (!verified.is<CheckedFactsSourceRejected>()) return zc::none;
  return VerifiedBodyProjectionFailure(
      zc::heap<Impl>(zc::mv(verified).get<CheckedFactsSourceRejected>()));
}

}  // namespace zomlang::compiler::checker::checked
