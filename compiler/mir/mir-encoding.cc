// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/mir/built-mir-internal.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::mir::detail {
namespace {

bool encodeDefinition(identity::CanonicalEncoder& encoder, identity::DefId definition,
                      const checker::CheckerIdentityAuthority& identities) {
  auto key = identities.definition(definition);
  if (key == zc::none) return false;
  ZC_IF_SOME(value, key) {
    auto bytes = value.key().encode();
    encoder.encodeByteString(bytes.asPtr());
    return true;
  }
  return false;
}

bool definitionHasKind(const checker::CheckerIdentityAuthority& identities,
                       identity::DefId definition, identity::DefinitionKind kind) {
  if (definition == identity::DefId{} || !definition.isValid()) return false;
  auto entry = identities.definition(definition);
  if (entry == zc::none) return false;
  bool matches = false;
  ZC_IF_SOME(value, entry) { matches = value.record().kind() == kind; }
  return matches;
}

bool definitionIsLocalKind(const checker::CheckerIdentityAuthority& identities,
                           identity::ModuleId module, identity::DefId definition,
                           identity::DefinitionKind kind) {
  if (definition == identity::DefId{} || !definition.isValid()) return false;
  auto moduleEntry = identities.module(module);
  auto definitionEntry = identities.definition(definition);
  if (moduleEntry == zc::none || definitionEntry == zc::none) return false;
  bool matches = false;
  ZC_IF_SOME(value, definitionEntry) {
    matches = value.record().kind() == kind;
    if (matches) {
      auto moduleKey = ZC_ASSERT_NONNULL(moduleEntry).key().encode();
      auto ownerKey = value.record().module().encode();
      matches = moduleKey.asPtr() == ownerKey.asPtr();
    }
  }
  return matches;
}

bool encodeType(identity::CanonicalEncoder& encoder, identity::SemanticTypeId type,
                const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  encoder.encodeByteString(lookup.get<type::SemanticTypeLookup>().key().bytes());
  return true;
}

bool encodeConstant(identity::CanonicalEncoder& encoder,
                    const checker::checked::CanonicalConstValue& value, identity::ModuleId module,
                    const checker::CheckerIdentityAuthority& identities,
                    const type::SemanticTypeStore& semanticTypes) {
  auto bytes =
      checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
          value, module, identities, semanticTypes);
  if (bytes == zc::none) return false;
  ZC_IF_SOME(record, bytes) {
    encoder.encodeByteString(record.asPtr());
    return true;
  }
  return false;
}

bool encodeProjection(identity::CanonicalEncoder& encoder, const MirProjection& projection,
                      const checker::CheckerIdentityAuthority& identities,
                      const type::SemanticTypeStore& semanticTypes) {
  encoder.encodeUint8(static_cast<uint8_t>(projection.kind()));
  if (!encodeType(encoder, projection.inputType(), semanticTypes) ||
      !encodeType(encoder, projection.resultType(), semanticTypes)) {
    return false;
  }
  switch (projection.kind()) {
    case MirProjectionKind::Field:
      return encodeDefinition(encoder, projection.fieldValue().field, identities);
    case MirProjectionKind::Index:
      encoder.encodeUint32(projection.indexValue().index.ordinal());
      return projection.indexValue().index.isValid();
    case MirProjectionKind::Dereference:
      return true;
    case MirProjectionKind::Downcast:
      return encodeDefinition(encoder, projection.downcastValue().variant, identities);
    case MirProjectionKind::Subslice:
      encoder.encodeUint32(projection.subsliceValue().first);
      encoder.encodeUint32(projection.subsliceValue().pastLast);
      return projection.subsliceValue().first <= projection.subsliceValue().pastLast;
    case MirProjectionKind::PositionalField: {
      const auto& field = projection.positionalFieldValue();
      encoder.encodeUint32(field.index);
      encoder.encodeUint8(field.variant.isValid() ? 1 : 0);
      return !field.variant.isValid() || encodeDefinition(encoder, field.variant, identities);
    }
  }
  return false;
}

bool encodePlace(identity::CanonicalEncoder& encoder, const MirPlace& place,
                 const checker::CheckerIdentityAuthority& identities,
                 const type::SemanticTypeStore& semanticTypes) {
  if (!place.local().isValid() || !place.hasConsistentTypeChain() ||
      !encodeType(encoder, place.rootType(), semanticTypes) ||
      !encodeType(encoder, place.resultType(), semanticTypes)) {
    return false;
  }
  encoder.encodeUint32(place.local().ordinal());
  encoder.encodeSequenceSize(place.projections().size());
  for (const auto& projection : place.projections()) {
    if (!projection.isStructurallyValid() ||
        !encodeProjection(encoder, projection, identities, semanticTypes)) {
      return false;
    }
  }
  return true;
}

bool encodeOperand(identity::CanonicalEncoder& encoder, const MirOperand& operand,
                   identity::ModuleId module, const checker::CheckerIdentityAuthority& identities,
                   const type::SemanticTypeStore& semanticTypes) {
  encoder.encodeUint8(static_cast<uint8_t>(operand.kind()));
  if (operand.kind() == MirOperandKind::Copy || operand.kind() == MirOperandKind::Move) {
    return encodePlace(encoder, operand.place(), identities, semanticTypes);
  }
  const auto& constant = operand.constantValue();
  return encodeType(encoder, constant.type, semanticTypes) &&
         encodeConstant(encoder, constant.value, module, identities, semanticTypes);
}

bool encodeRvalue(identity::CanonicalEncoder& encoder, const MirRvalue& value,
                  identity::ModuleId module, const checker::CheckerIdentityAuthority& identities,
                  const type::SemanticTypeStore& semanticTypes) {
  encoder.encodeUint8(static_cast<uint8_t>(value.kind()));
  if (value.kind() == MirRvalueKind::Use) {
    return encodeOperand(encoder, value.useValue().operand, module, identities, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::Comparison) {
    const auto& comparison = value.comparisonValue();
    encoder.encodeUint8(static_cast<uint8_t>(comparison.op));
    return encodeOperand(encoder, comparison.left, module, identities, semanticTypes) &&
           encodeOperand(encoder, comparison.right, module, identities, semanticTypes) &&
           encodeType(encoder, comparison.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::Arithmetic) {
    const auto& arithmetic = value.arithmeticValue();
    encoder.encodeUint8(static_cast<uint8_t>(arithmetic.op));
    return encodeOperand(encoder, arithmetic.left, module, identities, semanticTypes) &&
           encodeOperand(encoder, arithmetic.right, module, identities, semanticTypes) &&
           encodeType(encoder, arithmetic.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::PointerCast) {
    const auto& cast = value.pointerCastValue();
    encoder.encodeUint8(static_cast<uint8_t>(cast.kind));
    return encodeOperand(encoder, cast.source, module, identities, semanticTypes) &&
           encodeType(encoder, cast.sourceType, semanticTypes) &&
           encodeType(encoder, cast.targetType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::Erase) {
    const auto& erase = value.eraseValue();
    if (!encodeOperand(encoder, erase.source, module, identities, semanticTypes) ||
        !encodeType(encoder, erase.sourceType, semanticTypes) ||
        !encodeType(encoder, erase.targetType, semanticTypes)) {
      return false;
    }
    ZC_IF_SOME(site, erase.coercionSite) {
      encoder.encodeUint8(0x01);
      encoder.encodeUint8(static_cast<uint8_t>(site));
      return true;
    }
    encoder.encodeUint8(0x00);
    return true;
  }
  if (value.kind() == MirRvalueKind::ErrorUnion) {
    const auto& errorUnion = value.errorUnionValue();
    encoder.encodeUint8(errorUnion.tag);
    return encodeType(encoder, errorUnion.unionType, semanticTypes) &&
           encodeType(encoder, errorUnion.successType, semanticTypes) &&
           encodeType(encoder, errorUnion.residualType, semanticTypes) &&
           encodeOperand(encoder, errorUnion.payload, module, identities, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::ExtractField) {
    const auto& extract = value.extractFieldValue();
    encoder.encodeUint32(extract.fieldIndex);
    return encodeOperand(encoder, extract.source, module, identities, semanticTypes) &&
           encodeType(encoder, extract.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::Discriminant) {
    const auto& tag = value.discriminantValue();
    return encodePlace(encoder, tag.source, identities, semanticTypes) &&
           encodeType(encoder, tag.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::FunctionAddress) {
    const auto& address = value.functionAddressValue();
    return encodeDefinition(encoder, address.function, identities) &&
           encodeType(encoder, address.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::TupleAggregate) {
    const auto& tuple = value.tupleAggregateValue();
    if (!encodeType(encoder, tuple.type, semanticTypes)) return false;
    encoder.encodeSequenceSize(tuple.elements.size());
    for (const auto& element : tuple.elements) {
      if (!encodeOperand(encoder, element, module, identities, semanticTypes)) return false;
    }
    return true;
  }
  if (value.kind() == MirRvalueKind::ArrayAggregate) {
    const auto& array = value.arrayAggregateValue();
    if (!encodeType(encoder, array.type, semanticTypes)) return false;
    encoder.encodeSequenceSize(array.elements.size());
    for (const auto& element : array.elements) {
      if (!encodeOperand(encoder, element, module, identities, semanticTypes)) return false;
    }
    return true;
  }
  if (value.kind() == MirRvalueKind::ClosureEnvironment) {
    const auto& environment = value.closureEnvironmentValue();
    if (environment.elements.size() != environment.modes.size() ||
        !encodeDefinition(encoder, environment.closure, identities) ||
        !encodeType(encoder, environment.resultType, semanticTypes)) {
      return false;
    }
    encoder.encodeSequenceSize(environment.elements.size());
    for (size_t index = 0; index < environment.elements.size(); ++index) {
      encoder.encodeUint8(static_cast<uint8_t>(environment.modes[index]));
      if (!encodeOperand(encoder, environment.elements[index], module, identities, semanticTypes)) {
        return false;
      }
    }
    return true;
  }
  if (value.kind() == MirRvalueKind::TakeClosureEnvironment) {
    const auto& environment = value.takeClosureEnvironmentValue();
    return encodePlace(encoder, environment.source, identities, semanticTypes) &&
           encodeType(encoder, environment.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::GlobalLoad) {
    const auto& load = value.globalLoadValue();
    return encodeDefinition(encoder, load.global, identities) &&
           encodeType(encoder, load.resultType, semanticTypes);
  }
  if (value.kind() == MirRvalueKind::GlobalAddr) {
    const auto& address = value.globalAddrValue();
    if (!encodeDefinition(encoder, address.global, identities) ||
        !encodeType(encoder, address.resultType, semanticTypes)) {
      return false;
    }
    encoder.encodeSequenceSize(address.projections.size());
    for (const auto& projection : address.projections) {
      if (!projection.isStructurallyValid() ||
          !encodeProjection(encoder, projection, identities, semanticTypes)) {
        return false;
      }
    }
    return true;
  }
  const auto& aggregate = value.nominalAggregateValue();
  if (!encodeDefinition(encoder, aggregate.definition, identities) ||
      !encodeType(encoder, aggregate.type, semanticTypes)) {
    return false;
  }
  encoder.encodeSequenceSize(aggregate.elements.size());
  for (const auto& element : aggregate.elements) {
    if (!encodeDefinition(encoder, element.field, identities) ||
        !encodeOperand(encoder, element.operand, module, identities, semanticTypes)) {
      return false;
    }
  }
  return true;
}

bool encodeStatement(identity::CanonicalEncoder& encoder, const MirStatement& statement,
                     identity::ModuleId module, const checker::CheckerIdentityAuthority& identities,
                     const type::SemanticTypeStore& semanticTypes) {
  encoder.encodeUint8(static_cast<uint8_t>(statement.kind()));
  switch (statement.kind()) {
    case MirStatementKind::Assign: {
      const auto& assignment = statement.assignmentValue();
      if (!encodePlace(encoder, assignment.destination, identities, semanticTypes) ||
          !encodeRvalue(encoder, assignment.value, module, identities, semanticTypes)) {
        return false;
      }
      encoder.encodeUint8(static_cast<uint8_t>(assignment.initialization));
      return true;
    }
    case MirStatementKind::StorageLive:
    case MirStatementKind::StorageDead:
      encoder.encodeUint32(statement.storageLocal().ordinal());
      return statement.storageLocal().isValid();
    case MirStatementKind::BorrowCreation: {
      const auto& borrow = statement.borrowCreationValue();
      if (!encodePlace(encoder, borrow.destination, identities, semanticTypes)) return false;
      encoder.encodeUint8(static_cast<uint8_t>(borrow.kind));
      return encodePlace(encoder, borrow.source, identities, semanticTypes);
    }
    case MirStatementKind::SetDiscriminant: {
      const auto& discriminant = statement.setDiscriminantValue();
      return encodePlace(encoder, discriminant.destination, identities, semanticTypes) &&
             encodeDefinition(encoder, discriminant.variant, identities);
    }
    case MirStatementKind::Deinitialize:
      return encodePlace(encoder, statement.deinitializeValue().destination, identities,
                         semanticTypes);
    case MirStatementKind::UnsafeScopeBoundary: {
      const auto& boundary = statement.unsafeScopeBoundaryValue();
      encoder.encodeUint8(static_cast<uint8_t>(boundary.kind));
      encoder.encodeUint32(boundary.scope.ordinal());
      return boundary.scope.isValid();
    }
  }
  return false;
}

bool encodeCalleeIdentity(identity::CanonicalEncoder& encoder, const MirCallableIdentity& callee,
                          const checker::CheckerIdentityAuthority& identities,
                          zc::Maybe<checker::checked::CheckedFactsRecordView> records) {
  if (callee.kind() == MirCallableIdentityKind::Source) {
    return encodeDefinition(encoder, callee.sourceValue(), identities);
  }
  if (callee.kind() == MirCallableIdentityKind::ExternalCdecl) {
    const auto declaration = identities.definition(callee.externalDefinition());
    if (declaration == zc::none) return false;
    identity::CanonicalEncoder external;
    external.encodeUint8(0x43);
    if (!encodeDefinition(external, callee.externalDefinition(), identities)) return false;
    external.encodeByteString(ZC_ASSERT_NONNULL(declaration).record().name().asBytes());
    encoder.encodeByteString(external.finish().asPtr());
    return true;
  }
  const auto instance = callee.instanceValue();
  auto definition = identities.definition(instance.definition());
  if (definition == zc::none || records == zc::none) { return false; }
  auto substitutionBytes = ZC_ASSERT_NONNULL(records).substitutionRecord(instance.substitution());
  auto witnessBytes = ZC_ASSERT_NONNULL(records).witnessRecord(instance.witnesses());
  if (substitutionBytes == zc::none || witnessBytes == zc::none) { return false; }
  auto definitionKey = ZC_ASSERT_NONNULL(definition).key().encode();
  auto framed = ir::encodeInstanceIdentity(
      definitionKey.asPtr(), ZC_ASSERT_NONNULL(substitutionBytes), ZC_ASSERT_NONNULL(witnessBytes));
  if (framed == zc::none) { return false; }
  // Both callee encodings use one length-framed byte string.
  encoder.encodeByteString(ZC_ASSERT_NONNULL(framed).asPtr());
  return true;
}

bool encodeTerminator(identity::CanonicalEncoder& encoder, const MirTerminator& terminator,
                      const ir::SourceFileTable& sourceFiles, identity::ModuleId module,
                      const checker::CheckerIdentityAuthority& identities,
                      const type::SemanticTypeStore& semanticTypes,
                      zc::Maybe<checker::checked::CheckedFactsRecordView> records) {
  encoder.encodeUint8(static_cast<uint8_t>(terminator.kind()));
  if (terminator.kind() == MirTerminatorKind::Unreachable) {
    encoder.encodeUint8(static_cast<uint8_t>(terminator.unreachableValue().kind));
    return terminator.unreachableValue().kind != MirUnreachableKind::ForcedUnwrapPanic ||
           sourceFiles.encode(encoder, terminator.sourceSpan());
  }
  if (terminator.kind() == MirTerminatorKind::Goto) {
    const auto& gotoTerminator = terminator.gotoValue();
    encoder.encodeUint32(gotoTerminator.target.ordinal());
    return gotoTerminator.target.isValid();
  }
  if (terminator.kind() == MirTerminatorKind::SwitchInt) {
    const auto& switchInt = terminator.switchIntValue();
    if (!encodeOperand(encoder, switchInt.discriminant, module, identities, semanticTypes)) {
      return false;
    }
    encoder.encodeSequenceSize(switchInt.arms.size());
    for (const auto& arm : switchInt.arms) {
      if (!encodeConstant(encoder, arm.value, module, identities, semanticTypes) ||
          !arm.target.isValid()) {
        return false;
      }
      encoder.encodeUint32(arm.target.ordinal());
    }
    encoder.encodeUint32(switchInt.defaultTarget.ordinal());
    return switchInt.defaultTarget.isValid();
  }
  if (terminator.kind() == MirTerminatorKind::Call) {
    const auto& call = terminator.callValue();
    if (!encodeCalleeIdentity(encoder, call.callee, identities, records) ||
        !encodePlace(encoder, call.destination, identities, semanticTypes) ||
        !call.normalTarget.isValid()) {
      return false;
    }
    encoder.encodeUint8(static_cast<uint8_t>(call.effect.kind()));
    ZC_IF_SOME(temporary, call.effect.activatedMutableReceiver()) {
      if (!temporary.isValid()) return false;
      encoder.encodeUint32(temporary.ordinal());
    }
    ZC_IF_SOME(environment, call.effect.consumedClosureEnvironment()) {
      if (!environment.isValid()) return false;
      encoder.encodeUint32(environment.ordinal());
    }
    encoder.encodeSequenceSize(call.arguments.size());
    for (const auto& argument : call.arguments) {
      if (!encodeOperand(encoder, argument, module, identities, semanticTypes)) return false;
    }
    encoder.encodeUint32(call.normalTarget.ordinal());
    ZC_IF_SOME(target, call.unwindTarget) {
      if (!target.isValid()) return false;
      encoder.encodeSome();
      encoder.encodeUint32(target.ordinal());
    } else {
      encoder.encodeNone();
    }
    return true;
  }
  if (terminator.kind() == MirTerminatorKind::IndirectCall) {
    const auto& indirect = terminator.indirectCallValue();
    if (!encodeDefinition(encoder, indirect.interface, identities) ||
        !encodeDefinition(encoder, indirect.method, identities) ||
        !encodeOperand(encoder, indirect.receiver, module, identities, semanticTypes) ||
        !encodePlace(encoder, indirect.destination, identities, semanticTypes) ||
        !indirect.normalTarget.isValid()) {
      return false;
    }
    encoder.encodeUint8(static_cast<uint8_t>(indirect.effect.kind()));
    ZC_IF_SOME(temporary, indirect.effect.activatedMutableReceiver()) {
      if (!temporary.isValid()) return false;
      encoder.encodeUint32(temporary.ordinal());
    }
    encoder.encodeSequenceSize(indirect.arguments.size());
    for (const auto& argument : indirect.arguments) {
      if (!encodeOperand(encoder, argument, module, identities, semanticTypes)) return false;
    }
    encoder.encodeUint32(indirect.normalTarget.ordinal());
    ZC_IF_SOME(target, indirect.unwindTarget) {
      if (!target.isValid()) return false;
      encoder.encodeSome();
      encoder.encodeUint32(target.ordinal());
    } else {
      encoder.encodeNone();
    }
    return true;
  }
  if (terminator.kind() == MirTerminatorKind::CodePointerCall) {
    const auto& pointerCall = terminator.codePointerCallValue();
    if (!encodeOperand(encoder, pointerCall.function, module, identities, semanticTypes) ||
        !encodePlace(encoder, pointerCall.destination, identities, semanticTypes) ||
        !pointerCall.normalTarget.isValid()) {
      return false;
    }
    encoder.encodeUint8(static_cast<uint8_t>(pointerCall.effect.kind()));
    ZC_IF_SOME(temporary, pointerCall.effect.activatedMutableReceiver()) {
      if (!temporary.isValid()) return false;
      encoder.encodeUint32(temporary.ordinal());
    }
    encoder.encodeSequenceSize(pointerCall.arguments.size());
    for (const auto& argument : pointerCall.arguments) {
      if (!encodeOperand(encoder, argument, module, identities, semanticTypes)) return false;
    }
    encoder.encodeUint32(pointerCall.normalTarget.ordinal());
    ZC_IF_SOME(target, pointerCall.unwindTarget) {
      if (!target.isValid()) return false;
      encoder.encodeSome();
      encoder.encodeUint32(target.ordinal());
    } else {
      encoder.encodeNone();
    }
    return true;
  }
  if (terminator.kind() == MirTerminatorKind::TaskSpawn) {
    const auto& spawn = terminator.taskSpawnValue();
    if (!encodeCalleeIdentity(encoder, spawn.entry, identities, records) ||
        !encodeOperand(encoder, spawn.argument, module, identities, semanticTypes) ||
        !encodePlace(encoder, spawn.destination, identities, semanticTypes) ||
        !spawn.normalTarget.isValid()) {
      return false;
    }
    encoder.encodeUint32(spawn.normalTarget.ordinal());
    return true;
  }
  if (terminator.kind() == MirTerminatorKind::TaskJoin) {
    const auto& join = terminator.taskJoinValue();
    if (!encodeOperand(encoder, join.handle, module, identities, semanticTypes) ||
        !encodePlace(encoder, join.destination, identities, semanticTypes) ||
        !join.normalTarget.isValid()) {
      return false;
    }
    encoder.encodeUint32(join.normalTarget.ordinal());
    return true;
  }
  ZC_IF_SOME(value, terminator.returnValue().value) {
    encoder.encodeSome();
    return encodeOperand(encoder, value, module, identities, semanticTypes);
  }
  encoder.encodeNone();
  return true;
}

}  // namespace

namespace {

bool encodeRuntimeInitializerNode(identity::CanonicalEncoder& encoder,
                                  const MirRuntimeInitializerNode& node, size_t index,
                                  identity::DefId owner, identity::ModuleId module,
                                  const checker::CheckerIdentityAuthority& identities,
                                  const type::SemanticTypeStore& semanticTypes) {
  const auto kindByte = static_cast<uint8_t>(node.kind);
  if (kindByte < 0x01 || kindByte > 0x08) return false;
  encoder.encodeUint8(kindByte);
  if (!encodeType(encoder, node.type, semanticTypes)) return false;
  switch (node.kind) {
    case MirRuntimeInitializerOpKind::Literal:
      if (node.constant == zc::none || node.definition != identity::DefId{} || node.operandA != 0 ||
          node.operandB != 0 || node.operands.size() != 0 || node.fields.size() != 0) {
        return false;
      }
      return encodeConstant(encoder, ZC_ASSERT_NONNULL(node.constant), module, identities,
                            semanticTypes);
    case MirRuntimeInitializerOpKind::GlobalLoad:
      if (node.constant != zc::none || node.definition == identity::DefId{} ||
          !node.definition.isValid() || node.definition == owner || node.operandA != 0 ||
          node.operandB != 0 || node.operands.size() != 0 || node.fields.size() != 0 ||
          !definitionIsLocalKind(identities, module, node.definition,
                                 identity::DefinitionKind::Static)) {
        return false;
      }
      return encodeDefinition(encoder, node.definition, identities);
    case MirRuntimeInitializerOpKind::Unary: {
      const auto operationByte = static_cast<uint8_t>(node.operation);
      if (node.constant != zc::none || node.definition != identity::DefId{} ||
          operationByte < 0x01 || operationByte > 0x04 || node.operandA >= index ||
          node.operandB != 0 || node.operands.size() != 0 || node.fields.size() != 0) {
        return false;
      }
      encoder.encodeUint8(operationByte);
      encoder.encodeUint32(node.operandA);
      return true;
    }
    case MirRuntimeInitializerOpKind::Binary: {
      const auto operationByte = static_cast<uint8_t>(node.operation);
      const bool arithmetic =
          operationByte >= 0x0c && operationByte <= 0x19 && operationByte != 0x11;
      const bool comparison = operationByte >= 0x1a && operationByte <= 0x21;
      if (node.constant != zc::none || node.definition != identity::DefId{} ||
          (!arithmetic && !comparison) || node.operandA >= index || node.operandB >= index ||
          node.operands.size() != 0 || node.fields.size() != 0) {
        return false;
      }
      encoder.encodeUint8(operationByte);
      encoder.encodeUint32(node.operandA);
      encoder.encodeUint32(node.operandB);
      return true;
    }
    case MirRuntimeInitializerOpKind::ArrayAggregate:
      if (node.constant != zc::none || node.definition != identity::DefId{} || node.operandA != 0 ||
          node.operandB != 0 || node.operands.size() == 0 || node.fields.size() != 0) {
        return false;
      }
      encoder.encodeSequenceSize(node.operands.size());
      for (const auto operand : node.operands) {
        if (operand >= index) return false;
        encoder.encodeUint32(operand);
      }
      return true;
    case MirRuntimeInitializerOpKind::StructAggregate:
      if (node.constant != zc::none || node.operandA != 0 || node.operandB != 0 ||
          node.operands.size() == 0 || node.fields.size() != node.operands.size() ||
          !definitionHasKind(identities, node.definition, identity::DefinitionKind::Struct) ||
          !encodeDefinition(encoder, node.definition, identities)) {
        return false;
      }
      encoder.encodeSequenceSize(node.fields.size());
      for (const auto field : node.fields) {
        if (!definitionHasKind(identities, field, identity::DefinitionKind::Field) ||
            !encodeDefinition(encoder, field, identities)) {
          return false;
        }
      }
      encoder.encodeSequenceSize(node.operands.size());
      for (const auto operand : node.operands) {
        if (operand >= index) return false;
        encoder.encodeUint32(operand);
      }
      return true;
    case MirRuntimeInitializerOpKind::EnumVariant:
      if (node.constant != zc::none || node.operandA != 0 || node.operandB != 0 ||
          node.operands.size() == 0 || node.fields.size() != 0 ||
          !definitionHasKind(identities, node.definition, identity::DefinitionKind::EnumVariant) ||
          !encodeDefinition(encoder, node.definition, identities)) {
        return false;
      }
      encoder.encodeSequenceSize(node.operands.size());
      for (const auto operand : node.operands) {
        if (operand >= index) return false;
        encoder.encodeUint32(operand);
      }
      return true;
    case MirRuntimeInitializerOpKind::GlobalStore:
      if (node.constant != zc::none || node.operation != checker::PrimitiveOperation::Add ||
          node.operandA >= index || node.operandB != 0 || node.operands.size() != 0 ||
          node.fields.size() != 0 || node.definition != owner ||
          !definitionIsLocalKind(identities, module, node.definition,
                                 identity::DefinitionKind::Static)) {
        return false;
      }
      if (!encodeDefinition(encoder, node.definition, identities)) return false;
      encoder.encodeUint32(node.operandA);
      return true;
  }
  return false;
}

}  // namespace

zc::Maybe<zc::Array<uint8_t>> encodeGlobal(const MirGlobalDeclaration& global,
                                           identity::ModuleId module,
                                           const checker::CheckerIdentityAuthority& identities,
                                           const type::SemanticTypeStore& semanticTypes) {
  if (global.definitionKind != identity::DefinitionKind::Constant &&
      global.definitionKind != identity::DefinitionKind::Static) {
    return zc::none;
  }
  if (!definitionIsLocalKind(identities, module, global.definition, global.definitionKind)) {
    return zc::none;
  }
  if (global.mutability != type::semantic::Mutability::Const &&
      global.mutability != type::semantic::Mutability::Mutable) {
    return zc::none;
  }
  if (global.mutability == type::semantic::Mutability::Mutable &&
      (global.definitionKind != identity::DefinitionKind::Static || !global.runtimeInitialized)) {
    return zc::none;
  }
  if (global.mutability == type::semantic::Mutability::Const && global.constantValue == zc::none) {
    return zc::none;
  }
  const bool internalLinkage = global.linkage == MirGlobalLinkage::Internal &&
                               global.visibility == MirGlobalVisibility::Module;
  const bool externalLinkage = global.linkage == MirGlobalLinkage::External &&
                               global.visibility == MirGlobalVisibility::External;
  if (!internalLinkage && !externalLinkage) return zc::none;
  if (global.runtimeInitialized &&
      (global.mutability != type::semantic::Mutability::Mutable ||
       global.definitionKind != identity::DefinitionKind::Static || !internalLinkage)) {
    return zc::none;
  }
  identity::CanonicalEncoder encoder;
  if (!encodeDefinition(encoder, global.definition, identities)) return zc::none;
  encoder.encodeUint8(static_cast<uint8_t>(global.definitionKind));
  encoder.encodeUint8(static_cast<uint8_t>(global.mutability));
  if (!encodeType(encoder, global.type, semanticTypes)) return zc::none;
  ZC_IF_SOME(image, global.constantValue) {
    encoder.encodeUint8(0x01);
    if (!encodeConstant(encoder, image, module, identities, semanticTypes)) return zc::none;
  }
  if (global.constantValue == zc::none) encoder.encodeUint8(0x00);
  encoder.encodeSequenceSize(global.dependencies.size());
  for (size_t index = 0; index < global.dependencies.size(); ++index) {
    const auto& dependency = global.dependencies[index];
    if (dependency.definition == global.definition) return zc::none;
    for (size_t previous = 0; previous < index; ++previous) {
      if (global.dependencies[previous].definition == dependency.definition) return zc::none;
    }
    auto definitionIdentity = identities.definition(dependency.definition);
    if (definitionIdentity == zc::none) return zc::none;
    bool moduleValueKind = false;
    ZC_IF_SOME(record, definitionIdentity) {
      const auto kind = record.record().kind();
      moduleValueKind =
          kind == identity::DefinitionKind::Constant || kind == identity::DefinitionKind::Static;
    }
    if (!moduleValueKind) return zc::none;
    if (!encodeDefinition(encoder, dependency.definition, identities)) return zc::none;
    encoder.encodeDigest(dependency.digest);
  }
  encoder.encodeUint32(global.sourceOrdinal);
  encoder.encodeUint8(static_cast<uint8_t>(global.linkage));
  encoder.encodeUint8(static_cast<uint8_t>(global.visibility));
  encoder.encodeUint8(global.runtimeInitialized ? 0x01 : 0x00);
  if (!global.runtimeInitialized) {
    if (global.runtimeOperations.size() != 0 || global.runtimeDependencies.size() != 0 ||
        global.runtimeRoot != 0) {
      return zc::none;
    }
    return encoder.finish();
  }
  if (global.runtimeOperations.size() < 2 ||
      global.runtimeRoot >= global.runtimeOperations.size() - 1 ||
      global.runtimeOperations[global.runtimeOperations.size() - 1].kind !=
          MirRuntimeInitializerOpKind::GlobalStore ||
      global.runtimeOperations[global.runtimeOperations.size() - 1].definition !=
          global.definition ||
      global.runtimeOperations[global.runtimeOperations.size() - 1].operandA !=
          global.runtimeRoot ||
      global.runtimeOperations[global.runtimeOperations.size() - 1].type != global.type) {
    return zc::none;
  }
  for (size_t index = 0; index + 1 < global.runtimeOperations.size(); ++index) {
    if (global.runtimeOperations[index].kind == MirRuntimeInitializerOpKind::GlobalStore) {
      return zc::none;
    }
  }
  encoder.encodeUint32(global.runtimeRoot);
  encoder.encodeSequenceSize(global.runtimeOperations.size());
  for (size_t index = 0; index < global.runtimeOperations.size(); ++index) {
    if (!encodeRuntimeInitializerNode(encoder, global.runtimeOperations[index], index,
                                      global.definition, module, identities, semanticTypes)) {
      return zc::none;
    }
  }
  encoder.encodeSequenceSize(global.runtimeDependencies.size());
  for (size_t index = 0; index < global.runtimeDependencies.size(); ++index) {
    const auto dependency = global.runtimeDependencies[index];
    if (dependency == global.definition) return zc::none;
    for (size_t previous = 0; previous < index; ++previous) {
      if (global.runtimeDependencies[previous] == dependency) return zc::none;
    }
    auto definitionIdentity = identities.definition(dependency);
    if (definitionIdentity == zc::none) return zc::none;
    bool moduleValueKind = false;
    ZC_IF_SOME(record, definitionIdentity) {
      const auto kind = record.record().kind();
      moduleValueKind =
          kind == identity::DefinitionKind::Constant || kind == identity::DefinitionKind::Static;
    }
    if (!moduleValueKind) return zc::none;
    if (!encodeDefinition(encoder, dependency, identities)) return zc::none;
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeFunction(
    const MirFunction& function, identity::ModuleId module, const ir::SourceFileTable& sourceFiles,
    const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes,
    zc::Maybe<checker::checked::CheckedFactsRecordView> records) {
  identity::CanonicalEncoder encoder;
  if (!encodeDefinition(encoder, function.owner, identities)) return zc::none;
  encoder.encodeUint8(static_cast<uint8_t>(function.kind));
  encoder.encodeUint8(static_cast<uint8_t>(function.sourceDefinitionKind));
  if (!encodeType(encoder, function.resultType, semanticTypes)) return zc::none;
  if (!sourceFiles.encode(encoder, function.sourceSpan)) { return zc::none; }
  encoder.encodeSequenceSize(function.sourceScopes.size());
  for (const auto& scope : function.sourceScopes) {
    if (!scope.id.isValid()) return zc::none;
    encoder.encodeUint32(scope.id.ordinal());
    ZC_IF_SOME(parent, scope.parent) {
      if (!parent.isValid()) return zc::none;
      encoder.encodeSome();
      encoder.encodeUint32(parent.ordinal());
    } else {
      encoder.encodeNone();
    }
    if (!sourceFiles.encode(encoder, scope.sourceSpan)) { return zc::none; }
  }
  encoder.encodeSequenceSize(function.locals.size());
  for (const auto& local : function.locals) {
    if (!local.id.isValid() || !local.sourceScope.isValid()) return zc::none;
    encoder.encodeUint32(local.id.ordinal());
    encoder.encodeUint8(static_cast<uint8_t>(local.kind));
    if (!encodeType(encoder, local.type, semanticTypes)) return zc::none;
    encoder.encodeUint32(local.sourceScope.ordinal());
    if (!sourceFiles.encode(encoder, local.sourceSpan)) { return zc::none; }
  }
  encoder.encodeSequenceSize(function.blocks.size());
  for (const auto& block : function.blocks) {
    if (!block.id.isValid() || !block.sourceScope.isValid()) return zc::none;
    encoder.encodeUint32(block.id.ordinal());
    encoder.encodeUint32(block.sourceScope.ordinal());
    encoder.encodeSequenceSize(block.statements.size());
    for (const auto& statement : block.statements) {
      if (!encodeStatement(encoder, statement, module, identities, semanticTypes)) {
        return zc::none;
      }
    }
    if (!encodeTerminator(encoder, block.terminator, sourceFiles, module, identities, semanticTypes,
                          records)) {
      return zc::none;
    }
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeInitializationPlan(
    const identity::InitializationPlan& plan, const checker::CheckerIdentityAuthority& identities) {
  identity::CanonicalEncoder encoder;
  const char domain[] = "zom.mir-initialization-plan";
  for (size_t index = 0; index + 1 < sizeof(domain); ++index) {
    encoder.encodeUint8(static_cast<uint8_t>(domain[index]));
  }
  encoder.encodeUint8(0x00);
  const auto crateBytes = plan.crate().encode();
  encoder.encodeByteString(crateBytes.asPtr());
  const auto modules = plan.moduleOrder();
  if (modules.size() == 0) return zc::none;
  encoder.encodeSequenceSize(modules.size());
  for (const auto& module : modules) {
    const auto bytes = module.encode();
    if (bytes.size() == 0) return zc::none;
    encoder.encodeByteString(bytes.asPtr());
  }
  const auto edges = plan.edges();
  encoder.encodeSequenceSize(edges.size());
  for (const auto& edge : edges) {
    const auto kind = static_cast<uint8_t>(edge.kind);
    if (kind < 0x01 || kind > 0x04) return zc::none;
    encoder.encodeUint8(kind);
    const auto requester = edge.requester.encode();
    const auto dependency = edge.dependency.encode();
    if (requester.size() == 0 || dependency.size() == 0) return zc::none;
    encoder.encodeByteString(requester.asPtr());
    encoder.encodeByteString(dependency.asPtr());
  }
  const auto bindings = plan.bindings();
  encoder.encodeSequenceSize(bindings.size());
  for (const auto& binding : bindings) {
    const auto module = binding.module.encode();
    if (module.size() == 0) return zc::none;
    encoder.encodeByteString(module.asPtr());
    if (!encodeDefinition(encoder, binding.definition, identities)) return zc::none;
    encoder.encodeUint32(binding.sourceOrdinal);
    encoder.encodeSequenceSize(binding.dependencies.size());
    for (const auto dependency : binding.dependencies) {
      if (!encodeDefinition(encoder, dependency, identities)) return zc::none;
    }
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeBuiltInitializationPlan(
    const hir::VerifiedHirModule& hirModule, const identity::ModuleKey& moduleKey,
    const identity::InitializationPlan* suppliedPlan,
    const checker::CheckerIdentityAuthority& identities) {
  if (suppliedPlan != nullptr) {
    if (suppliedPlan->crate().encode().asPtr() != moduleKey.crate().encode().asPtr()) {
      return zc::none;
    }
    bool hasModule = false;
    for (const auto& module : suppliedPlan->moduleOrder()) {
      if (module.encode().asPtr() == moduleKey.encode().asPtr()) {
        hasModule = true;
        break;
      }
    }
    if (!hasModule) return zc::none;
    return encodeInitializationPlan(*suppliedPlan, identities);
  }
  zc::Vector<identity::ModuleKey> modules;
  modules.add(moduleKey.clone());
  zc::Vector<identity::InitializationPlanBinding> bindings;
  for (const auto& declaration : hirModule.declarations()) {
    zc::Vector<identity::DefId> dependencies;
    for (const auto& dependency : declaration.dependencies) {
      dependencies.add(dependency.definition);
    }
    bindings.add(identity::InitializationPlanBinding(moduleKey.clone(), declaration.definition,
                                                     declaration.sourceOrdinal,
                                                     zc::mv(dependencies)));
  }
  auto plan = identity::InitializationPlan::from(moduleKey.crate().clone(), zc::mv(modules),
                                                 zc::Vector<identity::InitializationPlanEdge>(),
                                                 zc::mv(bindings));
  if (plan == zc::none) return zc::none;
  return encodeInitializationPlan(ZC_ASSERT_NONNULL(plan), identities);
}

}  // namespace zomlang::compiler::mir::detail
