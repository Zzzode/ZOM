// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/built-mir.h"

#include "compiler/basic/crypto/sha256.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/mir/build/recursive-mir-builder.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir {

zc::Maybe<MirLocalId> MirLocalId::fromOrdinal(uint32_t ordinal) noexcept {
  if (ordinal == 0) return zc::none;
  return MirLocalId(ordinal);
}

zc::Maybe<MirSourceScopeId> MirSourceScopeId::fromOrdinal(uint32_t ordinal) noexcept {
  if (ordinal == 0) return zc::none;
  return MirSourceScopeId(ordinal);
}

MirProjection::MirProjection(MirFieldProjection value) noexcept : value(value) {}
MirProjection::MirProjection(MirIndexProjection value) noexcept : value(value) {}
MirProjection::MirProjection(MirDereferenceProjection value) noexcept : value(value) {}
MirProjection::MirProjection(MirDowncastProjection value) noexcept : value(value) {}
MirProjection::MirProjection(MirSubsliceProjection value) noexcept : value(value) {}

MirProjection MirProjection::field(identity::DefId field, identity::SemanticTypeId inputType,
                                   identity::SemanticTypeId resultType) noexcept {
  return MirProjection(MirFieldProjection{field, inputType, resultType});
}

MirProjection MirProjection::index(MirLocalId index, identity::SemanticTypeId inputType,
                                   identity::SemanticTypeId resultType) noexcept {
  return MirProjection(MirIndexProjection{index, inputType, resultType});
}

MirProjection MirProjection::dereference(identity::SemanticTypeId inputType,
                                         identity::SemanticTypeId resultType) noexcept {
  return MirProjection(MirDereferenceProjection{inputType, resultType});
}

MirProjection MirProjection::downcast(identity::DefId variant, identity::SemanticTypeId inputType,
                                      identity::SemanticTypeId resultType) noexcept {
  return MirProjection(MirDowncastProjection{variant, inputType, resultType});
}

zc::Maybe<MirProjection> MirProjection::subslice(uint32_t first, uint32_t pastLast,
                                                 identity::SemanticTypeId inputType,
                                                 identity::SemanticTypeId resultType) noexcept {
  if (first > pastLast) return zc::none;
  return MirProjection(MirSubsliceProjection{first, pastLast, inputType, resultType});
}

MirProjection MirProjection::clone() const noexcept {
  switch (kind()) {
    case MirProjectionKind::Field:
      return field(fieldValue().field, inputType(), resultType());
    case MirProjectionKind::Index:
      return index(indexValue().index, inputType(), resultType());
    case MirProjectionKind::Dereference:
      return dereference(inputType(), resultType());
    case MirProjectionKind::Downcast:
      return downcast(downcastValue().variant, inputType(), resultType());
    case MirProjectionKind::Subslice:
      return MirProjection(MirSubsliceProjection{subsliceValue().first, subsliceValue().pastLast,
                                                 inputType(), resultType()});
  }
  ZC_UNREACHABLE
}

MirProjectionKind MirProjection::kind() const noexcept {
  if (value.is<MirFieldProjection>()) return MirProjectionKind::Field;
  if (value.is<MirIndexProjection>()) return MirProjectionKind::Index;
  if (value.is<MirDereferenceProjection>()) return MirProjectionKind::Dereference;
  if (value.is<MirDowncastProjection>()) return MirProjectionKind::Downcast;
  return MirProjectionKind::Subslice;
}

bool MirProjection::isStructurallyValid() const noexcept {
  switch (kind()) {
    case MirProjectionKind::Field:
      return fieldValue().field.isValid();
    case MirProjectionKind::Index:
      return indexValue().index.isValid();
    case MirProjectionKind::Dereference:
      return true;
    case MirProjectionKind::Downcast:
      return downcastValue().variant.isValid();
    case MirProjectionKind::Subslice:
      return subsliceValue().first <= subsliceValue().pastLast;
  }
  return false;
}

identity::SemanticTypeId MirProjection::inputType() const noexcept {
  switch (kind()) {
    case MirProjectionKind::Field:
      return fieldValue().inputType;
    case MirProjectionKind::Index:
      return indexValue().inputType;
    case MirProjectionKind::Dereference:
      return value.get<MirDereferenceProjection>().inputType;
    case MirProjectionKind::Downcast:
      return downcastValue().inputType;
    case MirProjectionKind::Subslice:
      return subsliceValue().inputType;
  }
  ZC_UNREACHABLE
}

identity::SemanticTypeId MirProjection::resultType() const noexcept {
  switch (kind()) {
    case MirProjectionKind::Field:
      return fieldValue().resultType;
    case MirProjectionKind::Index:
      return indexValue().resultType;
    case MirProjectionKind::Dereference:
      return value.get<MirDereferenceProjection>().resultType;
    case MirProjectionKind::Downcast:
      return downcastValue().resultType;
    case MirProjectionKind::Subslice:
      return subsliceValue().resultType;
  }
  ZC_UNREACHABLE
}

const MirFieldProjection& MirProjection::fieldValue() const {
  return value.get<MirFieldProjection>();
}

const MirIndexProjection& MirProjection::indexValue() const {
  return value.get<MirIndexProjection>();
}

const MirDowncastProjection& MirProjection::downcastValue() const {
  return value.get<MirDowncastProjection>();
}

const MirSubsliceProjection& MirProjection::subsliceValue() const {
  return value.get<MirSubsliceProjection>();
}

MirPlace::MirPlace(MirLocalId local, identity::SemanticTypeId rootType,
                   zc::Vector<MirProjection>&& projections,
                   identity::SemanticTypeId resultType) noexcept
    : projectionPath(zc::mv(projections)),
      rootTypeId(rootType),
      resultTypeId(resultType),
      localId(local) {}
MirPlace::MirPlace(MirPlace&&) noexcept = default;
MirPlace& MirPlace::operator=(MirPlace&&) noexcept = default;

MirPlace MirPlace::clone() const {
  if (projectionPath.empty()) { return MirPlace(localId, rootTypeId, {}, resultTypeId); }
  zc::Vector<MirProjection> projections(projectionPath.size());
  for (const auto& projection : projectionPath) { projections.add(projection.clone()); }
  return MirPlace(localId, rootTypeId, zc::mv(projections), resultTypeId);
}

MirLocalId MirPlace::local() const noexcept { return localId; }

identity::SemanticTypeId MirPlace::rootType() const noexcept { return rootTypeId; }

zc::ArrayPtr<const MirProjection> MirPlace::projections() const noexcept {
  return projectionPath.asPtr();
}

identity::SemanticTypeId MirPlace::resultType() const noexcept { return resultTypeId; }

bool MirPlace::hasConsistentTypeChain() const noexcept {
  auto previous = rootType();
  for (const auto& projection : projections()) {
    if (projection.inputType() != previous) return false;
    previous = projection.resultType();
  }
  return previous == resultType();
}

MirOperand::MirOperand(MirCopyOperand&& value) noexcept : value(zc::mv(value)) {}
MirOperand::MirOperand(MirMoveOperand&& value) noexcept : value(zc::mv(value)) {}
MirOperand::MirOperand(MirConstantOperand&& value) noexcept : value(zc::mv(value)) {}

MirOperand MirOperand::copy(MirPlace&& place) noexcept {
  return MirOperand(MirCopyOperand{zc::mv(place)});
}

MirOperand MirOperand::move(MirPlace&& place) noexcept {
  return MirOperand(MirMoveOperand{zc::mv(place)});
}

MirOperand MirOperand::constant(identity::SemanticTypeId type,
                                checker::checked::CanonicalConstValue&& value) noexcept {
  return MirOperand(MirConstantOperand{type, zc::mv(value)});
}

MirOperand MirOperand::clone() const {
  if (value.is<MirCopyOperand>()) return copy(value.get<MirCopyOperand>().place.clone());
  if (value.is<MirMoveOperand>()) return move(value.get<MirMoveOperand>().place.clone());
  const auto& constant = value.get<MirConstantOperand>();
  return MirOperand::constant(constant.type, constant.value.clone());
}

MirOperandKind MirOperand::kind() const noexcept {
  if (value.is<MirCopyOperand>()) return MirOperandKind::Copy;
  if (value.is<MirMoveOperand>()) return MirOperandKind::Move;
  return MirOperandKind::Constant;
}

const MirPlace& MirOperand::place() const {
  if (value.is<MirCopyOperand>()) return value.get<MirCopyOperand>().place;
  return value.get<MirMoveOperand>().place;
}

const MirConstantOperand& MirOperand::constantValue() const {
  return value.get<MirConstantOperand>();
}

MirRvalue::MirRvalue(MirUseRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirNominalAggregateRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirComparisonRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirArithmeticRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirEraseRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirErrorUnionRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirExtractFieldRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirDiscriminantRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirFunctionAddressRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue MirRvalue::use(MirOperand&& operand) noexcept {
  return MirRvalue(MirUseRvalue{zc::mv(operand)});
}

MirRvalue MirRvalue::nominalAggregate(identity::DefId definition, identity::SemanticTypeId type,
                                      zc::Vector<MirNominalAggregateElement>&& elements) noexcept {
  return MirRvalue(MirNominalAggregateRvalue{definition, type, zc::mv(elements)});
}

MirRvalue MirRvalue::comparison(MirComparisonOperator op, MirOperand&& left, MirOperand&& right,
                                identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirComparisonRvalue{op, zc::mv(left), zc::mv(right), resultType});
}

MirRvalue MirRvalue::arithmetic(MirArithmeticOperator op, MirOperand&& left, MirOperand&& right,
                                identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirArithmeticRvalue{op, zc::mv(left), zc::mv(right), resultType});
}

MirRvalue MirRvalue::erase(MirOperand&& source, identity::SemanticTypeId sourceType,
                           identity::SemanticTypeId targetType) noexcept {
  return MirRvalue(MirEraseRvalue{zc::mv(source), sourceType, targetType});
}

MirRvalue MirRvalue::errorUnion(identity::SemanticTypeId unionType,
                                identity::SemanticTypeId successType,
                                identity::SemanticTypeId residualType, uint8_t tag,
                                MirOperand&& payload) noexcept {
  return MirRvalue(MirErrorUnionRvalue{unionType, successType, residualType, tag, zc::mv(payload)});
}

MirRvalue MirRvalue::extractField(MirOperand&& source, uint32_t fieldIndex,
                                  identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirExtractFieldRvalue{zc::mv(source), fieldIndex, resultType});
}

MirRvalue MirRvalue::discriminant(MirPlace&& source, identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirDiscriminantRvalue{zc::mv(source), resultType});
}

MirRvalue MirRvalue::functionAddress(identity::DefId function,
                                     identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirFunctionAddressRvalue{zc::mv(function), resultType});
}

MirRvalue MirRvalue::clone() const {
  if (value.is<MirUseRvalue>()) return use(value.get<MirUseRvalue>().operand.clone());
  if (value.is<MirComparisonRvalue>()) {
    const auto& comparison = value.get<MirComparisonRvalue>();
    return MirRvalue::comparison(comparison.op, comparison.left.clone(), comparison.right.clone(),
                                 comparison.resultType);
  }
  if (value.is<MirArithmeticRvalue>()) {
    const auto& arithmetic = value.get<MirArithmeticRvalue>();
    return MirRvalue::arithmetic(arithmetic.op, arithmetic.left.clone(), arithmetic.right.clone(),
                                 arithmetic.resultType);
  }
  if (value.is<MirEraseRvalue>()) {
    const auto& erase = value.get<MirEraseRvalue>();
    return MirRvalue::erase(erase.source.clone(), erase.sourceType, erase.targetType);
  }
  if (value.is<MirErrorUnionRvalue>()) {
    const auto& errorUnion = value.get<MirErrorUnionRvalue>();
    return MirRvalue::errorUnion(errorUnion.unionType, errorUnion.successType,
                                 errorUnion.residualType, errorUnion.tag,
                                 errorUnion.payload.clone());
  }
  if (value.is<MirExtractFieldRvalue>()) {
    const auto& extract = value.get<MirExtractFieldRvalue>();
    return MirRvalue::extractField(extract.source.clone(), extract.fieldIndex, extract.resultType);
  }
  if (value.is<MirDiscriminantRvalue>()) {
    const auto& tag = value.get<MirDiscriminantRvalue>();
    return MirRvalue::discriminant(tag.source.clone(), tag.resultType);
  }
  if (value.is<MirFunctionAddressRvalue>()) {
    const auto& address = value.get<MirFunctionAddressRvalue>();
    return MirRvalue::functionAddress(address.function, address.resultType);
  }
  const auto& aggregate = value.get<MirNominalAggregateRvalue>();
  zc::Vector<MirNominalAggregateElement> elements;
  for (const auto& element : aggregate.elements) {
    elements.add(MirNominalAggregateElement{element.field, element.operand.clone()});
  }
  return nominalAggregate(aggregate.definition, aggregate.type, zc::mv(elements));
}

MirRvalueKind MirRvalue::kind() const noexcept {
  if (value.is<MirUseRvalue>()) return MirRvalueKind::Use;
  if (value.is<MirComparisonRvalue>()) return MirRvalueKind::Comparison;
  if (value.is<MirArithmeticRvalue>()) return MirRvalueKind::Arithmetic;
  if (value.is<MirEraseRvalue>()) return MirRvalueKind::Erase;
  if (value.is<MirErrorUnionRvalue>()) return MirRvalueKind::ErrorUnion;
  if (value.is<MirExtractFieldRvalue>()) return MirRvalueKind::ExtractField;
  if (value.is<MirDiscriminantRvalue>()) return MirRvalueKind::Discriminant;
  if (value.is<MirFunctionAddressRvalue>()) return MirRvalueKind::FunctionAddress;
  return MirRvalueKind::NominalAggregate;
}

const MirUseRvalue& MirRvalue::useValue() const { return value.get<MirUseRvalue>(); }

const MirNominalAggregateRvalue& MirRvalue::nominalAggregateValue() const {
  return value.get<MirNominalAggregateRvalue>();
}

const MirComparisonRvalue& MirRvalue::comparisonValue() const {
  return value.get<MirComparisonRvalue>();
}

const MirArithmeticRvalue& MirRvalue::arithmeticValue() const {
  return value.get<MirArithmeticRvalue>();
}

const MirEraseRvalue& MirRvalue::eraseValue() const { return value.get<MirEraseRvalue>(); }

const MirErrorUnionRvalue& MirRvalue::errorUnionValue() const {
  return value.get<MirErrorUnionRvalue>();
}

const MirExtractFieldRvalue& MirRvalue::extractFieldValue() const {
  return value.get<MirExtractFieldRvalue>();
}

const MirDiscriminantRvalue& MirRvalue::discriminantValue() const {
  return value.get<MirDiscriminantRvalue>();
}

const MirFunctionAddressRvalue& MirRvalue::functionAddressValue() const {
  return value.get<MirFunctionAddressRvalue>();
}

MirStatement::MirStatement(MirAssignmentStatement&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirStatement::MirStatement(MirStorageLiveStatement value, ir::CompactSpan sourceSpan) noexcept
    : value(value), sourceSpanValue(sourceSpan) {}
MirStatement::MirStatement(MirStorageDeadStatement value, ir::CompactSpan sourceSpan) noexcept
    : value(value), sourceSpanValue(sourceSpan) {}
MirStatement::MirStatement(MirBorrowCreationStatement&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirStatement::MirStatement(MirSetDiscriminantStatement&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirStatement::MirStatement(MirDeinitializeStatement&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirStatement::MirStatement(MirUnsafeScopeBoundaryStatement value,
                           ir::CompactSpan sourceSpan) noexcept
    : value(value), sourceSpanValue(sourceSpan) {}

MirStatement MirStatement::assign(MirPlace&& destination, MirRvalue&& value,
                                  MirInitializationKind initialization,
                                  ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirAssignmentStatement{zc::mv(destination), zc::mv(value), initialization},
                      sourceSpan);
}

MirStatement MirStatement::storageLive(MirLocalId local, ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirStorageLiveStatement{local}, sourceSpan);
}

MirStatement MirStatement::storageDead(MirLocalId local, ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirStorageDeadStatement{local}, sourceSpan);
}

MirStatement MirStatement::borrowCreation(MirPlace&& destination, MirBorrowKind kind,
                                          MirPlace&& source, ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirBorrowCreationStatement{zc::mv(destination), kind, zc::mv(source)},
                      sourceSpan);
}

MirStatement MirStatement::setDiscriminant(MirPlace&& destination, identity::DefId variant,
                                           ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirSetDiscriminantStatement{zc::mv(destination), variant}, sourceSpan);
}

MirStatement MirStatement::deinitialize(MirPlace&& destination,
                                        ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirDeinitializeStatement{zc::mv(destination)}, sourceSpan);
}

MirStatement MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind kind,
                                               MirSourceScopeId scope,
                                               ir::CompactSpan sourceSpan) noexcept {
  return MirStatement(MirUnsafeScopeBoundaryStatement{kind, scope}, sourceSpan);
}

MirStatement MirStatement::clone() const {
  switch (kind()) {
    case MirStatementKind::Assign: {
      const auto& assignment = assignmentValue();
      return assign(assignment.destination.clone(), assignment.value.clone(),
                    assignment.initialization, sourceSpan());
    }
    case MirStatementKind::StorageLive:
      return storageLive(storageLocal(), sourceSpan());
    case MirStatementKind::StorageDead:
      return storageDead(storageLocal(), sourceSpan());
    case MirStatementKind::BorrowCreation: {
      const auto& borrow = borrowCreationValue();
      return borrowCreation(borrow.destination.clone(), borrow.kind, borrow.source.clone(),
                            sourceSpan());
    }
    case MirStatementKind::SetDiscriminant: {
      const auto& discriminant = setDiscriminantValue();
      return setDiscriminant(discriminant.destination.clone(), discriminant.variant, sourceSpan());
    }
    case MirStatementKind::Deinitialize:
      return deinitialize(deinitializeValue().destination.clone(), sourceSpan());
    case MirStatementKind::UnsafeScopeBoundary: {
      const auto& boundary = unsafeScopeBoundaryValue();
      return unsafeScopeBoundary(boundary.kind, boundary.scope, sourceSpan());
    }
  }
  ZC_UNREACHABLE
}

MirStatementKind MirStatement::kind() const noexcept {
  if (value.is<MirAssignmentStatement>()) return MirStatementKind::Assign;
  if (value.is<MirStorageLiveStatement>()) return MirStatementKind::StorageLive;
  if (value.is<MirStorageDeadStatement>()) return MirStatementKind::StorageDead;
  if (value.is<MirBorrowCreationStatement>()) return MirStatementKind::BorrowCreation;
  if (value.is<MirSetDiscriminantStatement>()) return MirStatementKind::SetDiscriminant;
  if (value.is<MirDeinitializeStatement>()) return MirStatementKind::Deinitialize;
  return MirStatementKind::UnsafeScopeBoundary;
}

ir::CompactSpan MirStatement::sourceSpan() const noexcept { return sourceSpanValue; }

const MirAssignmentStatement& MirStatement::assignmentValue() const {
  return value.get<MirAssignmentStatement>();
}

MirLocalId MirStatement::storageLocal() const {
  if (value.is<MirStorageLiveStatement>()) return value.get<MirStorageLiveStatement>().local;
  return value.get<MirStorageDeadStatement>().local;
}

const MirBorrowCreationStatement& MirStatement::borrowCreationValue() const {
  return value.get<MirBorrowCreationStatement>();
}

const MirSetDiscriminantStatement& MirStatement::setDiscriminantValue() const {
  return value.get<MirSetDiscriminantStatement>();
}

const MirDeinitializeStatement& MirStatement::deinitializeValue() const {
  return value.get<MirDeinitializeStatement>();
}

const MirUnsafeScopeBoundaryStatement& MirStatement::unsafeScopeBoundaryValue() const {
  return value.get<MirUnsafeScopeBoundaryStatement>();
}

MirTerminator::MirTerminator(MirReturnTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirUnreachableTerminator value, ir::CompactSpan sourceSpan) noexcept
    : value(value), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirCallTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirGotoTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirSwitchIntTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirIndirectCallTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirCodePointerCallTerminator&& value,
                             ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirTaskSpawnTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}
MirTerminator::MirTerminator(MirTaskJoinTerminator&& value, ir::CompactSpan sourceSpan) noexcept
    : value(zc::mv(value)), sourceSpanValue(sourceSpan) {}

MirTerminator MirTerminator::returnValue(MirOperand&& value, ir::CompactSpan sourceSpan) noexcept {
  zc::Maybe<MirOperand> result = zc::mv(value);
  return MirTerminator(MirReturnTerminator{zc::mv(result)}, sourceSpan);
}

MirTerminator MirTerminator::returnVoid(ir::CompactSpan sourceSpan) noexcept {
  zc::Maybe<MirOperand> value;
  return MirTerminator(MirReturnTerminator{zc::mv(value)}, sourceSpan);
}

MirTerminator MirTerminator::unreachable(ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(MirUnreachableTerminator{}, sourceSpan);
}

MirCallableIdentity::MirCallableIdentity(MirSourceCallableIdentity value) noexcept : value(value) {}

MirCallableIdentity::MirCallableIdentity(MirInstanceCallableIdentity value) noexcept
    : value(value) {}

MirCallableIdentity MirCallableIdentity::source(identity::DefId definition) noexcept {
  return MirCallableIdentity(MirSourceCallableIdentity{definition});
}

MirCallableIdentity MirCallableIdentity::instance(ir::InstanceId instance) noexcept {
  return MirCallableIdentity(MirInstanceCallableIdentity{instance});
}

MirCallableIdentity MirCallableIdentity::clone() const noexcept {
  if (kind() == MirCallableIdentityKind::Instance) { return instance(instanceValue()); }
  return source(sourceValue());
}

MirCallableIdentityKind MirCallableIdentity::kind() const noexcept {
  return value.is<MirSourceCallableIdentity>() ? MirCallableIdentityKind::Source
                                               : MirCallableIdentityKind::Instance;
}

identity::DefId MirCallableIdentity::sourceValue() const {
  return value.get<MirSourceCallableIdentity>().definition;
}

ir::InstanceId MirCallableIdentity::instanceValue() const {
  return value.get<MirInstanceCallableIdentity>().instance;
}

bool MirCallableIdentity::isSourceFor(identity::DefId definition) const noexcept {
  return kind() == MirCallableIdentityKind::Source && sourceValue() == definition;
}

bool MirCallableIdentity::operator==(const MirCallableIdentity& other) const noexcept {
  if (kind() != other.kind()) return false;
  if (kind() == MirCallableIdentityKind::Source) return sourceValue() == other.sourceValue();
  return instanceValue() == other.instanceValue();
}

bool MirCallableIdentity::operator!=(const MirCallableIdentity& other) const noexcept {
  return !(*this == other);
}

MirCallEffect::MirCallEffect(MirNoActivationCallEffect value) noexcept : value(value) {}

MirCallEffect::MirCallEffect(MirActivateMutableReceiverCallEffect value) noexcept : value(value) {}

MirCallEffect MirCallEffect::noActivation() noexcept {
  return MirCallEffect(MirNoActivationCallEffect{});
}

MirCallEffect MirCallEffect::activateMutableReceiver(MirLocalId temporary) noexcept {
  return MirCallEffect(MirActivateMutableReceiverCallEffect{temporary});
}

MirCallEffect MirCallEffect::clone() const noexcept {
  if (kind() == MirCallEffectKind::NoActivation) return noActivation();
  return activateMutableReceiver(value.get<MirActivateMutableReceiverCallEffect>().temporary);
}

MirCallEffectKind MirCallEffect::kind() const noexcept {
  return value.is<MirNoActivationCallEffect>() ? MirCallEffectKind::NoActivation
                                               : MirCallEffectKind::ActivateMutableReceiver;
}

bool MirCallEffect::commitsOnNormalEdge() const noexcept {
  return kind() == MirCallEffectKind::ActivateMutableReceiver;
}

zc::Maybe<MirLocalId> MirCallEffect::activatedMutableReceiver() const noexcept {
  if (kind() != MirCallEffectKind::ActivateMutableReceiver) return zc::none;
  return value.get<MirActivateMutableReceiverCallEffect>().temporary;
}

MirTerminator MirTerminator::call(MirCallableIdentity&& callee, zc::Vector<MirOperand>&& arguments,
                                  MirCallEffect&& effect, MirPlace&& destination,
                                  MirBlockId normalTarget, zc::Maybe<MirBlockId>&& unwindTarget,
                                  ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(MirCallTerminator{zc::mv(callee), zc::mv(arguments), zc::mv(effect),
                                         zc::mv(destination), normalTarget, zc::mv(unwindTarget)},
                       sourceSpan);
}

MirTerminator MirTerminator::gotoTarget(MirBlockId target, ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(MirGotoTerminator{target}, sourceSpan);
}

MirTerminator MirTerminator::switchInt(MirOperand&& discriminant,
                                       zc::Vector<MirSwitchIntArm>&& arms, MirBlockId defaultTarget,
                                       ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(MirSwitchIntTerminator{zc::mv(discriminant), zc::mv(arms), defaultTarget},
                       sourceSpan);
}

MirTerminator MirTerminator::indirectCall(identity::DefId interface, identity::DefId method,
                                          MirOperand&& receiver, zc::Vector<MirOperand>&& arguments,
                                          MirCallEffect&& effect, MirPlace&& destination,
                                          MirBlockId normalTarget,
                                          zc::Maybe<MirBlockId>&& unwindTarget,
                                          ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(
      MirIndirectCallTerminator{interface, method, zc::mv(receiver), zc::mv(arguments),
                                zc::mv(effect), zc::mv(destination), normalTarget,
                                zc::mv(unwindTarget)},
      sourceSpan);
}

MirTerminator MirTerminator::codePointerCall(MirOperand&& function,
                                             zc::Vector<MirOperand>&& arguments,
                                             MirCallEffect&& effect, MirPlace&& destination,
                                             MirBlockId normalTarget,
                                             zc::Maybe<MirBlockId>&& unwindTarget,
                                             ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(
      MirCodePointerCallTerminator{zc::mv(function), zc::mv(arguments), zc::mv(effect),
                                   zc::mv(destination), normalTarget, zc::mv(unwindTarget)},
      sourceSpan);
}

MirTerminator MirTerminator::taskSpawn(MirCallableIdentity&& entry, MirOperand&& argument,
                                       MirPlace&& destination, MirBlockId normalTarget,
                                       ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(
      MirTaskSpawnTerminator{zc::mv(entry), zc::mv(argument), zc::mv(destination), normalTarget},
      sourceSpan);
}

MirTerminator MirTerminator::taskJoin(MirOperand&& handle, MirPlace&& destination,
                                      MirBlockId normalTarget,
                                      ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(MirTaskJoinTerminator{zc::mv(handle), zc::mv(destination), normalTarget},
                       sourceSpan);
}

MirTerminator MirTerminator::clone() const {
  if (kind() == MirTerminatorKind::Unreachable) return unreachable(sourceSpan());
  if (kind() == MirTerminatorKind::Call) {
    const auto& source = callValue();
    zc::Vector<MirOperand> arguments;
    for (const auto& argument : source.arguments) arguments.add(argument.clone());
    zc::Maybe<MirBlockId> unwindTarget;
    ZC_IF_SOME(target, source.unwindTarget) { unwindTarget = target; }
    return call(source.callee.clone(), zc::mv(arguments), source.effect.clone(),
                source.destination.clone(), source.normalTarget, zc::mv(unwindTarget),
                sourceSpan());
  }
  if (kind() == MirTerminatorKind::IndirectCall) {
    const auto& source = indirectCallValue();
    zc::Vector<MirOperand> arguments;
    for (const auto& argument : source.arguments) arguments.add(argument.clone());
    zc::Maybe<MirBlockId> unwindTarget;
    ZC_IF_SOME(target, source.unwindTarget) { unwindTarget = target; }
    return indirectCall(source.interface, source.method, source.receiver.clone(), zc::mv(arguments),
                        source.effect.clone(), source.destination.clone(), source.normalTarget,
                        zc::mv(unwindTarget), sourceSpan());
  }
  if (kind() == MirTerminatorKind::CodePointerCall) {
    const auto& source = codePointerCallValue();
    zc::Vector<MirOperand> arguments;
    for (const auto& argument : source.arguments) arguments.add(argument.clone());
    zc::Maybe<MirBlockId> unwindTarget;
    ZC_IF_SOME(target, source.unwindTarget) { unwindTarget = target; }
    return codePointerCall(source.function.clone(), zc::mv(arguments), source.effect.clone(),
                           source.destination.clone(), source.normalTarget, zc::mv(unwindTarget),
                           sourceSpan());
  }
  if (kind() == MirTerminatorKind::TaskSpawn) {
    const auto& source = taskSpawnValue();
    return taskSpawn(source.entry.clone(), source.argument.clone(), source.destination.clone(),
                     source.normalTarget, sourceSpan());
  }
  if (kind() == MirTerminatorKind::TaskJoin) {
    const auto& source = taskJoinValue();
    return taskJoin(source.handle.clone(), source.destination.clone(), source.normalTarget,
                    sourceSpan());
  }
  if (kind() == MirTerminatorKind::Goto) { return gotoTarget(gotoValue().target, sourceSpan()); }
  if (kind() == MirTerminatorKind::SwitchInt) {
    const auto& source = switchIntValue();
    zc::Vector<MirSwitchIntArm> arms;
    for (const auto& arm : source.arms) {
      arms.add(MirSwitchIntArm{arm.value.clone(), arm.target});
    }
    return switchInt(source.discriminant.clone(), zc::mv(arms), source.defaultTarget, sourceSpan());
  }
  ZC_IF_SOME(operand, returnValue().value) {
    return MirTerminator::returnValue(operand.clone(), sourceSpan());
  }
  return returnVoid(sourceSpan());
}

MirTerminatorKind MirTerminator::kind() const noexcept {
  if (value.is<MirReturnTerminator>()) return MirTerminatorKind::Return;
  if (value.is<MirUnreachableTerminator>()) return MirTerminatorKind::Unreachable;
  if (value.is<MirCallTerminator>()) return MirTerminatorKind::Call;
  if (value.is<MirGotoTerminator>()) return MirTerminatorKind::Goto;
  if (value.is<MirIndirectCallTerminator>()) return MirTerminatorKind::IndirectCall;
  if (value.is<MirCodePointerCallTerminator>()) return MirTerminatorKind::CodePointerCall;
  if (value.is<MirTaskSpawnTerminator>()) return MirTerminatorKind::TaskSpawn;
  if (value.is<MirTaskJoinTerminator>()) return MirTerminatorKind::TaskJoin;
  return MirTerminatorKind::SwitchInt;
}

ir::CompactSpan MirTerminator::sourceSpan() const noexcept { return sourceSpanValue; }

const MirReturnTerminator& MirTerminator::returnValue() const {
  return value.get<MirReturnTerminator>();
}

const MirCallTerminator& MirTerminator::callValue() const { return value.get<MirCallTerminator>(); }

const MirGotoTerminator& MirTerminator::gotoValue() const { return value.get<MirGotoTerminator>(); }

const MirSwitchIntTerminator& MirTerminator::switchIntValue() const {
  return value.get<MirSwitchIntTerminator>();
}

const MirIndirectCallTerminator& MirTerminator::indirectCallValue() const {
  return value.get<MirIndirectCallTerminator>();
}

const MirCodePointerCallTerminator& MirTerminator::codePointerCallValue() const {
  return value.get<MirCodePointerCallTerminator>();
}

const MirTaskSpawnTerminator& MirTerminator::taskSpawnValue() const {
  return value.get<MirTaskSpawnTerminator>();
}

const MirTaskJoinTerminator& MirTerminator::taskJoinValue() const {
  return value.get<MirTaskJoinTerminator>();
}

namespace {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

identity::IdentityInvariant invalidIdentity(identity::IdentityAllocationPhase phase,
                                            uint32_t ordinal) {
  zc::Maybe<zc::Array<uint8_t>> noKey;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto invariant = identity::IdentityInvariant::from(
      identity::IdentityInvariantKind::InvalidHandle, phase, zc::mv(noKey), zc::mv(noRange),
      identity::IdentityApiSite::HandleLookup, ordinal);
  ZC_IF_SOME(value, invariant) { return zc::mv(value); }
  ZC_UNREACHABLE
}

class AuthorityIdentityResolver final : public ir::IrFailureIdentityResolver {
public:
  explicit AuthorityIdentityResolver(const checker::CheckerIdentityAuthority& identities) noexcept
      : identities(identities) {}

  ir::ExpandedIrIdentityResult expand(identity::ModuleId module) const override {
    auto key = identities.module(module);
    if (key == zc::none) {
      return ir::RejectedIrIdentityValue{
          invalidIdentity(identity::IdentityAllocationPhase::Module, 0)};
    }
    ZC_IF_SOME(value, key) {
      auto expanded = ir::ExpandedIrIdentity::from(value.key().encode());
      ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    }
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Encoding, 0)};
  }

  ir::ExpandedIrIdentityResult expand(identity::DefId definition) const override {
    auto key = identities.definition(definition);
    if (key == zc::none) {
      return ir::RejectedIrIdentityValue{
          invalidIdentity(identity::IdentityAllocationPhase::Definition, 0)};
    }
    ZC_IF_SOME(value, key) {
      auto expanded = ir::ExpandedIrIdentity::from(value.key().encode());
      ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    }
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Encoding, 0)};
  }

  ir::ExpandedIrIdentityResult expand(ir::InstanceId) const override {
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Definition, 0)};
  }

private:
  const checker::CheckerIdentityAuthority& identities;
};

template <typename VerifiedValue>
ir::IrOperationResult<VerifiedValue> rejectMir(
    ir::IrFailurePhase phase, ir::IrFailureKind kind, identity::ModuleId module,
    zc::Maybe<identity::DefId> definition, const checker::CheckerIdentityAuthority& identities,
    uint32_t ordinal, zc::Vector<uint32_t>&& fieldPath = zc::Vector<uint32_t>()) {
  AuthorityIdentityResolver resolver(identities);
  if (definition == zc::none) {
    zc::Vector<identity::IdentityInvariant> failures;
    failures.add(invalidIdentity(identity::IdentityAllocationPhase::Definition, ordinal));
    auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
    }
    ZC_UNREACHABLE
  }
  identity::DefId owner;
  ZC_IF_SOME(value, definition) { owner = value; }
  auto fallback = ir::IrFailureFallbackContext::from(phase, ir::IrFailureOwner::definition(owner));
  ZC_IREQUIRE(fallback != zc::none, "Built MIR failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, phase, kind, ir::IrFailureOwner::definition(owner),
      zc::mv(noSite), ir::IrFailureDetail::none(), zc::mv(noSpan), zc::mv(fieldPath), ordinal);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
      zc::Vector<identity::IdentityInvariant> failures;
      failures.add(zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
      auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
      }
      ZC_UNREACHABLE
    }
    zc::Vector<ir::IrFailureFact> failures;
    if (admitted.is<ir::AcceptedIrFailureDescriptor>()) {
      failures.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    } else {
      failures.add(zc::mv(admitted).get<ir::FallbackIrFailureDescriptor>().fact);
    }
    auto sorted = ir::SortedIrInvariantFailureFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

// Fails Mir construction as a per-definition *capability* rejection projected
// to a user diagnostic, rather than as an internal invariant. Used for
// type-checked source constructs the current MIR lowering slice cannot emit
// (RFC 0048); definition owner with no site is legal at MirConstruction.
template <typename VerifiedValue>
ir::IrOperationResult<VerifiedValue> rejectMirCapability(
    ir::IrFailureKind kind, identity::DefId definition,
    const checker::CheckerIdentityAuthority& identities, zc::Maybe<identity::SourceSpan> span) {
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::MirConstruction,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Mir capability failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::CapabilityRejected, ir::IrFailurePhase::MirConstruction, kind,
      ir::IrFailureOwner::definition(definition), zc::mv(noSite), ir::IrFailureDetail::none(),
      zc::mv(span), zc::Vector<uint32_t>(), 0);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    ZC_IREQUIRE(admitted.is<ir::AcceptedIrFailureDescriptor>(),
                "Mir capability rejection must admit without identity expansion");
    zc::Vector<ir::IrFailureFact> facts;
    facts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto sorted = ir::SortedCapabilityFailureFacts::from(zc::mv(facts));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::capabilityRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::DefId> firstDefinition(const hir::VerifiedHirModule& module) {
  if (module.declarations().size() != 0) return module.declarations()[0].definition;
  if (module.functions().size() != 0) return module.functions()[0].definition;
  return zc::none;
}

MirLocalId localId(uint32_t ordinal) {
  auto value = MirLocalId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

MirSourceScopeId scopeId(uint32_t ordinal) {
  auto value = MirSourceScopeId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

MirBlockId blockId(uint32_t ordinal) {
  auto value = MirBlockId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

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
  if (value.kind() == MirRvalueKind::Erase) {
    const auto& erase = value.eraseValue();
    return encodeOperand(encoder, erase.source, module, identities, semanticTypes) &&
           encodeType(encoder, erase.sourceType, semanticTypes) &&
           encodeType(encoder, erase.targetType, semanticTypes);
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
  // The callee slot stays one length-framed byte string for both framings;
  // the instance frame already opens with its domain tag.
  encoder.encodeByteString(ZC_ASSERT_NONNULL(framed).asPtr());
  return true;
}

bool encodeTerminator(identity::CanonicalEncoder& encoder, const MirTerminator& terminator,
                      identity::ModuleId module,
                      const checker::CheckerIdentityAuthority& identities,
                      const type::SemanticTypeStore& semanticTypes,
                      zc::Maybe<checker::checked::CheckedFactsRecordView> records) {
  encoder.encodeUint8(static_cast<uint8_t>(terminator.kind()));
  if (terminator.kind() == MirTerminatorKind::Unreachable) return true;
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
    if (!encodeTerminator(encoder, block.terminator, module, identities, semanticTypes, records)) {
      return zc::none;
    }
  }
  return encoder.finish();
}

struct PendingMirFunction final {
  MirFunction function;
  zc::Array<uint8_t> ownerKey;
};

void sortFunctions(zc::Vector<PendingMirFunction>& functions) {
  basic::stableSort(functions.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.ownerKey.asPtr(), right.ownerKey.asPtr());
  });
}

bool validBuiltMirInput(const hir::VerifiedHirModule& hirModule,
                        const checker::body::BodyCheckingInput& body) {
  const auto copy = body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  return copy.isValid() && body.boundModule.semanticContext() == hirModule.semanticContext() &&
         body.boundModule.module() == hirModule.module() &&
         body.identities.semanticContext() == hirModule.semanticContext() &&
         body.identities.fingerprint().digest() == hirModule.contextFingerprint().digest();
}

}  // namespace

/// \brief Extracts the result type from an operand.
static identity::SemanticTypeId operandResultType(const MirOperand& operand) {
  if (operand.kind() == MirOperandKind::Constant) { return operand.constantValue().type; }
  return operand.place().resultType();
}

/// \brief Extracts the result type from an rvalue.
static identity::SemanticTypeId rvalueResultType(const MirRvalue& rvalue) {
  switch (rvalue.kind()) {
    case MirRvalueKind::Use:
      return operandResultType(rvalue.useValue().operand);
    case MirRvalueKind::NominalAggregate:
      return rvalue.nominalAggregateValue().type;
    case MirRvalueKind::Comparison:
      return rvalue.comparisonValue().resultType;
    case MirRvalueKind::Arithmetic:
      return rvalue.arithmeticValue().resultType;
    case MirRvalueKind::Erase:
      return rvalue.eraseValue().targetType;
    case MirRvalueKind::ErrorUnion:
      return rvalue.errorUnionValue().unionType;
    case MirRvalueKind::ExtractField:
      return rvalue.extractFieldValue().resultType;
    case MirRvalueKind::Discriminant:
      return rvalue.discriminantValue().resultType;
    case MirRvalueKind::FunctionAddress:
      return rvalue.functionAddressValue().resultType;
  }
  ZC_UNREACHABLE
}

bool verifyMirStructure(const MirFunction& function,
                        zc::Maybe<const type::SemanticTypeStore&> semanticTypes) {
  const auto validType = [&](identity::SemanticTypeId id) {
    ZC_IF_SOME(store, semanticTypes) { return store.get(id).is<type::SemanticTypeLookup>(); }
    return id.isValid();
  };
  const auto taskCarrier = [&](identity::SemanticTypeId id, bool allowsNominal) {
    ZC_IF_SOME(store, semanticTypes) {
      auto found = store.get(id);
      if (!found.is<type::SemanticTypeLookup>()) return false;
      const auto& data = found.get<type::SemanticTypeLookup>().data();
      return data.primitiveKind() == type::semantic::PrimitiveKind::I64 ||
             (allowsNominal && data.tag() == type::semantic::TypeDataTag::Nominal);
    }
    return id.isValid();
  };
  const auto validDefinition = [&](identity::DefId id) {
    ZC_IF_SOME(store, semanticTypes) { return id.belongsTo(store.context()); }
    return id.isValid();
  };
  if (!validType(function.resultType)) { return false; }
  // Dense contiguous ordinals: ids are 1-indexed and match vector position.
  for (size_t i = 0; i < function.sourceScopes.size(); ++i) {
    if (function.sourceScopes[i].id != scopeId(static_cast<uint32_t>(i + 1))) return false;
  }
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (function.locals[i].id != localId(static_cast<uint32_t>(i + 1))) return false;
  }
  for (size_t i = 0; i < function.blocks.size(); ++i) {
    if (function.blocks[i].id != blockId(static_cast<uint32_t>(i + 1))) return false;
  }
  const auto validScope = [&](MirSourceScopeId scope) {
    return scope.isValid() && scope.ordinal() <= function.sourceScopes.size();
  };
  for (const auto& scope : function.sourceScopes) {
    ZC_IF_SOME(parent, scope.parent) {
      if (!validScope(parent) || parent.ordinal() >= scope.id.ordinal()) return false;
    } else if (scope.id.ordinal() != 1) {
      return false;
    }
  }
  for (const auto& local : function.locals) {
    if (!validScope(local.sourceScope) || !validType(local.type)) return false;
  }
  for (const auto& block : function.blocks) {
    if (!validScope(block.sourceScope)) return false;
  }
  // Parameter locals must precede all non-parameter locals.
  bool seenNonParameter = false;
  for (const auto& local : function.locals) {
    if (local.kind == MirLocalKind::Parameter) {
      if (seenNonParameter) return false;
    } else {
      seenNonParameter = true;
    }
  }
  // Follow every successor once and reject edges outside the function.
  if (function.blocks.empty()) return false;
  auto reached = zc::heapArray<bool>(function.blocks.size());
  for (auto& value : reached) { value = false; }
  zc::Vector<uint32_t> worklist;
  worklist.add(0);
  reached[0] = true;
  size_t visited = 0;
  while (!worklist.empty()) {
    const uint32_t index = worklist.back();
    worklist.removeLast();
    ++visited;
    const auto addTarget = [&](MirBlockId target) {
      if (!target.isValid() || target.ordinal() > function.blocks.size()) return false;
      const uint32_t successor = target.ordinal() - 1;
      if (!reached[successor]) {
        reached[successor] = true;
        worklist.add(successor);
      }
      return true;
    };
    const auto addCallTargets = [&](const auto& call) {
      if (!addTarget(call.normalTarget)) return false;
      ZC_IF_SOME(unwind, call.unwindTarget) { return addTarget(unwind); }
      return true;
    };
    const auto& terminator = function.blocks[index].terminator;
    switch (terminator.kind()) {
      case MirTerminatorKind::Return:
      case MirTerminatorKind::Unreachable:
        break;
      case MirTerminatorKind::Call:
        if (!addCallTargets(terminator.callValue())) return false;
        break;
      case MirTerminatorKind::IndirectCall:
        if (!addCallTargets(terminator.indirectCallValue())) return false;
        break;
      case MirTerminatorKind::CodePointerCall:
        if (!addCallTargets(terminator.codePointerCallValue())) return false;
        break;
      case MirTerminatorKind::TaskSpawn:
        if (!addTarget(terminator.taskSpawnValue().normalTarget)) return false;
        break;
      case MirTerminatorKind::TaskJoin:
        if (!addTarget(terminator.taskJoinValue().normalTarget)) return false;
        break;
      case MirTerminatorKind::Goto:
        if (!addTarget(terminator.gotoValue().target)) return false;
        break;
      case MirTerminatorKind::SwitchInt:
        for (const auto& arm : terminator.switchIntValue().arms) {
          if (!addTarget(arm.target)) return false;
        }
        if (!addTarget(terminator.switchIntValue().defaultTarget)) return false;
        break;
    }
  }
  if (visited != function.blocks.size()) return false;

  // StorageLive before first use: every non-parameter local must have a
  // StorageLive statement before any statement or terminator that references
  // it. This is a linear scan over block order; it is a conservative
  // approximation that catches missing StorageLive without a full dataflow
  // analysis (the ownership overlay in RFC 0007 owns precise liveness).
  zc::Vector<bool> storageLive;
  storageLive.resize(function.locals.size());
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (function.locals[i].kind == MirLocalKind::Parameter) {
      storageLive[i] = true;  // Parameters are live from entry.
    } else {
      storageLive[i] = false;
    }
  }
  const auto validLocal = [&](MirLocalId id) {
    return id.isValid() && id.ordinal() <= function.locals.size();
  };
  const auto liveLocal = [&](MirLocalId id) {
    return validLocal(id) && storageLive[id.ordinal() - 1];
  };
  const auto checkPlace = [&](const MirPlace& place) {
    if (!liveLocal(place.local()) || !place.hasConsistentTypeChain() ||
        place.rootType() != function.locals[place.local().ordinal() - 1].type) {
      return false;
    }
    for (const auto& projection : place.projections()) {
      if (!projection.isStructurallyValid() || !validType(projection.resultType()) ||
          (projection.kind() == MirProjectionKind::Index &&
           !liveLocal(projection.indexValue().index)) ||
          (projection.kind() == MirProjectionKind::Field &&
           !validDefinition(projection.fieldValue().field)) ||
          (projection.kind() == MirProjectionKind::Downcast &&
           !validDefinition(projection.downcastValue().variant))) {
        return false;
      }
    }
    return true;
  };
  const auto checkOperand = [&](const MirOperand& operand) {
    if (operand.kind() == MirOperandKind::Constant) return validType(operand.constantValue().type);
    return checkPlace(operand.place());
  };
  const auto checkCallEffect = [&](const MirCallEffect& effect) {
    ZC_IF_SOME(local, effect.activatedMutableReceiver()) { return liveLocal(local); }
    return true;
  };
  const auto checkRvalue = [&](const MirRvalue& rvalue) -> bool {
    if (!validType(rvalueResultType(rvalue))) return false;
    switch (rvalue.kind()) {
      case MirRvalueKind::Use:
        return checkOperand(rvalue.useValue().operand);
      case MirRvalueKind::NominalAggregate: {
        for (const auto& element : rvalue.nominalAggregateValue().elements) {
          if (!checkOperand(element.operand)) return false;
        }
        return true;
      }
      case MirRvalueKind::Comparison:
        return checkOperand(rvalue.comparisonValue().left) &&
               checkOperand(rvalue.comparisonValue().right);
      case MirRvalueKind::Arithmetic:
        return checkOperand(rvalue.arithmeticValue().left) &&
               checkOperand(rvalue.arithmeticValue().right);
      case MirRvalueKind::Erase:
        return validType(rvalue.eraseValue().sourceType) &&
               checkOperand(rvalue.eraseValue().source);
      case MirRvalueKind::ErrorUnion:
        return validType(rvalue.errorUnionValue().successType) &&
               validType(rvalue.errorUnionValue().residualType) &&
               rvalue.errorUnionValue().tag <= 1 && checkOperand(rvalue.errorUnionValue().payload);
      case MirRvalueKind::ExtractField:
        return checkOperand(rvalue.extractFieldValue().source);
      case MirRvalueKind::Discriminant: {
        const auto& tag = rvalue.discriminantValue();
        if (!checkPlace(tag.source)) return false;
        ZC_IF_SOME(store, semanticTypes) {
          const auto source = store.get(tag.source.resultType());
          const auto result = store.get(tag.resultType);
          return source.is<type::SemanticTypeLookup>() &&
                 source.get<type::SemanticTypeLookup>()
                     .data()
                     .is<type::semantic::UnionTypeData>() &&
                 result.is<type::SemanticTypeLookup>() &&
                 result.get<type::SemanticTypeLookup>().data().primitiveKind() ==
                     type::semantic::PrimitiveKind::I32;
        }
        return true;
      }
      case MirRvalueKind::FunctionAddress:
        return true;
    }
    ZC_UNREACHABLE
  };
  auto openUnsafe = zc::heapArray<bool>(function.sourceScopes.size());
  for (auto& value : openUnsafe) { value = false; }
  zc::Vector<MirSourceScopeId> unsafeStack;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::StorageLive ||
          statement.kind() == MirStatementKind::StorageDead) {
        const auto local = statement.storageLocal();
        if (!validLocal(local)) return false;
        if (statement.kind() == MirStatementKind::StorageLive) {
          storageLive[local.ordinal() - 1] = true;
        }
        continue;
      }
      if (statement.kind() == MirStatementKind::UnsafeScopeBoundary) {
        const auto& boundary = statement.unsafeScopeBoundaryValue();
        if (!validScope(boundary.scope)) return false;
        const auto index = boundary.scope.ordinal() - 1;
        if (boundary.kind == MirUnsafeScopeBoundaryKind::Enter) {
          if (openUnsafe[index]) return false;
          openUnsafe[index] = true;
          unsafeStack.add(boundary.scope);
        } else {
          if (boundary.kind != MirUnsafeScopeBoundaryKind::Exit || unsafeStack.empty() ||
              unsafeStack.back() != boundary.scope)
            return false;
          openUnsafe[index] = false;
          unsafeStack.removeLast();
        }
      }
      if (statement.kind() == MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        if (!checkPlace(assign.destination)) return false;
        if (!checkRvalue(assign.value)) return false;
        // Type agreement: the rvalue result type must match the destination.
        if (rvalueResultType(assign.value) != assign.destination.resultType()) return false;
        // Internal operand type agreement for binary rvalues: comparison and
        // arithmetic require same-typed operands, and arithmetic preserves the
        // operand type as its result.
        if (assign.value.kind() == MirRvalueKind::Comparison) {
          const auto& comp = assign.value.comparisonValue();
          if (operandResultType(comp.left) != operandResultType(comp.right)) return false;
        } else if (assign.value.kind() == MirRvalueKind::Arithmetic) {
          const auto& arith = assign.value.arithmeticValue();
          if (operandResultType(arith.left) != operandResultType(arith.right)) return false;
          if (arith.resultType != operandResultType(arith.left)) return false;
        }
      } else if (statement.kind() == MirStatementKind::BorrowCreation) {
        const auto& borrow = statement.borrowCreationValue();
        if (!checkPlace(borrow.destination)) return false;
        if (!checkPlace(borrow.source)) return false;
      } else if (statement.kind() == MirStatementKind::SetDiscriminant) {
        if (!checkPlace(statement.setDiscriminantValue().destination)) return false;
      } else if (statement.kind() == MirStatementKind::Deinitialize) {
        if (!checkPlace(statement.deinitializeValue().destination)) return false;
      }
    }
    // Terminator operand liveness and return type agreement.
    const auto& terminator = block.terminator;
    if (terminator.kind() == MirTerminatorKind::Return) {
      ZC_IF_SOME(value, terminator.returnValue().value) {
        if (!checkOperand(value)) return false;
        if (operandResultType(value) != function.resultType) return false;
      }
    } else if (terminator.kind() == MirTerminatorKind::Call) {
      const auto& call = terminator.callValue();
      for (const auto& argument : call.arguments) {
        if (!checkOperand(argument)) return false;
      }
      if (!checkPlace(call.destination) || !checkCallEffect(call.effect)) return false;
    } else if (terminator.kind() == MirTerminatorKind::SwitchInt) {
      if (!checkOperand(terminator.switchIntValue().discriminant)) return false;
    } else if (terminator.kind() == MirTerminatorKind::IndirectCall) {
      const auto& call = terminator.indirectCallValue();
      if (!checkOperand(call.receiver)) return false;
      for (const auto& argument : call.arguments) {
        if (!checkOperand(argument)) return false;
      }
      if (!checkPlace(call.destination) || !checkCallEffect(call.effect)) return false;
    } else if (terminator.kind() == MirTerminatorKind::CodePointerCall) {
      const auto& call = terminator.codePointerCallValue();
      if (!checkOperand(call.function)) return false;
      for (const auto& argument : call.arguments) {
        if (!checkOperand(argument)) return false;
      }
      if (!checkPlace(call.destination) || !checkCallEffect(call.effect)) return false;
    } else if (terminator.kind() == MirTerminatorKind::TaskSpawn) {
      const auto& spawn = terminator.taskSpawnValue();
      if (!checkOperand(spawn.argument) || !checkPlace(spawn.destination) ||
          !taskCarrier(operandResultType(spawn.argument), false) ||
          !taskCarrier(spawn.destination.resultType(), true))
        return false;
    } else if (terminator.kind() == MirTerminatorKind::TaskJoin) {
      const auto& join = terminator.taskJoinValue();
      if (join.handle.kind() != MirOperandKind::Move || !checkOperand(join.handle) ||
          !checkPlace(join.destination) || !taskCarrier(operandResultType(join.handle), true) ||
          !taskCarrier(join.destination.resultType(), false))
        return false;
    }
  }
  return unsafeStack.empty();
}

MirRevisionId MirRevisionId::fromDigest(const identity::Sha256Digest& digest) noexcept {
  return MirRevisionId(digest);
}

zc::Maybe<zc::Array<uint8_t>> MirRevisionCodec::encodeBuiltFramed(
    const identity::Sha256Digest& contextFingerprint, zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const identity::Sha256Digest& checkedFactsRevision,
    const identity::Sha256Digest& dispatchFactsRevision,
    const identity::Sha256Digest& borrowEvidenceRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions) {
  if (expandedModuleKey.size() == 0) return zc::none;
  identity::CanonicalEncoder encoder;
  constexpr char domain[] = "zom.mir-revision";
  for (size_t index = 0; index + 1 < sizeof(domain); ++index) {
    encoder.encodeUint8(static_cast<uint8_t>(domain[index]));
  }
  encoder.encodeUint8(0x00);
  encoder.encodeDigest(contextFingerprint);
  encoder.encodeByteString(expandedModuleKey);
  encoder.encodeDigest(checkedFactsRevision);
  encoder.encodeDigest(dispatchFactsRevision);
  encoder.encodeDigest(borrowEvidenceRevision);
  encoder.encodeSequenceSize(canonicalFunctions.size());
  for (const auto& function : canonicalFunctions) {
    if (function.size() == 0) return zc::none;
    encoder.encodeByteString(function.asPtr());
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> MirRevisionCodec::encodeBuilt(
    const identity::ContextFingerprint& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checker::checked::CheckedFactsRevision& checkedFactsRevision,
    const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
    const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions) {
  return encodeBuiltFramed(contextFingerprint.digest(), expandedModuleKey,
                           checkedFactsRevision.digest(), dispatchFactsRevision.digest(),
                           borrowEvidenceRevision.digest(), canonicalFunctions);
}

zc::Maybe<MirRevisionId> MirRevisionCodec::computeBuilt(
    const identity::ContextFingerprint& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checker::checked::CheckedFactsRevision& checkedFactsRevision,
    const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
    const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions) {
  auto bytes = encodeBuilt(contextFingerprint, expandedModuleKey, checkedFactsRevision,
                           dispatchFactsRevision, borrowEvidenceRevision, canonicalFunctions);
  if (bytes == zc::none) return zc::none;
  ZC_IF_SOME(value, bytes) {
    auto digest = identity::sha256(value.asPtr());
    ZC_IF_SOME(hash, digest) { return MirRevisionId::fromDigest(hash); }
  }
  return zc::none;
}

BuiltMirCandidate::BuiltMirCandidate(const hir::VerifiedHirModule& sourceHir,
                                     zc::Vector<MirFunction>&& functions,
                                     MirRevisionId revision) noexcept
    : sourceHir(sourceHir), builtFunctions(zc::mv(functions)), revision(revision) {}

struct VerifiedBuiltMir::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint,
       identity::CompilationUnitId compilationUnit, identity::CrateId crate,
       identity::ModuleId module,
       const checker::checked::CheckedFactsRevision& checkedFactsRevision,
       const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
       const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
       ownership::AdmittedBoundModule&& boundModule, checker::CheckerIdentityAuthority&& identities,
       interface::borrow_evidence::VerifiedBorrowEvidenceLease&& borrowEvidenceLease,
       interface::borrow_evidence::BorrowEvidenceRepositoryCapability&& borrowEvidenceCapability,
       zc::Vector<MirFunction>&& functions, MirRevisionId revision,
       const ir::SourceFileTable& sourceFiles)
      : boundModule(zc::mv(boundModule)),
        identities(zc::mv(identities)),
        semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        compilationUnit(compilationUnit),
        crate(crate),
        module(module),
        checkedFactsRevision(checkedFactsRevision),
        dispatchFactsRevision(dispatchFactsRevision),
        borrowEvidenceRevision(borrowEvidenceRevision),
        borrowEvidenceCapability(zc::mv(borrowEvidenceCapability)),
        functions(zc::mv(functions)),
        revision(revision),
        borrowEvidenceLease(zc::mv(borrowEvidenceLease)),
        sourceFileTable(sourceFiles) {}

  ownership::AdmittedBoundModule boundModule;
  checker::CheckerIdentityAuthority identities;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::CompilationUnitId compilationUnit;
  identity::CrateId crate;
  identity::ModuleId module;
  checker::checked::CheckedFactsRevision checkedFactsRevision;
  checker::dispatch::DispatchFactsRevision dispatchFactsRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  interface::borrow_evidence::BorrowEvidenceRepositoryCapability borrowEvidenceCapability;
  zc::Vector<MirFunction> functions;
  MirRevisionId revision;
  interface::borrow_evidence::VerifiedBorrowEvidenceLease borrowEvidenceLease;
  ir::SourceFileTable sourceFileTable;
};

VerifiedBuiltMir::VerifiedBuiltMir(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedBuiltMir::~VerifiedBuiltMir() noexcept(false) = default;
VerifiedBuiltMir::VerifiedBuiltMir(VerifiedBuiltMir&&) noexcept = default;
VerifiedBuiltMir& VerifiedBuiltMir::operator=(VerifiedBuiltMir&&) noexcept = default;

const ir::SourceFileTable& VerifiedBuiltMir::sourceFiles() const noexcept {
  return impl->sourceFileTable;
}

identity::SemanticContextBrand VerifiedBuiltMir::semanticContext() const noexcept {
  return impl->semanticContext;
}

const identity::ContextFingerprint& VerifiedBuiltMir::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}

identity::CompilationUnitId VerifiedBuiltMir::compilationUnit() const noexcept {
  return impl->compilationUnit;
}
identity::CrateId VerifiedBuiltMir::crate() const noexcept { return impl->crate; }
identity::ModuleId VerifiedBuiltMir::module() const noexcept { return impl->module; }

const checker::checked::CheckedFactsRevision& VerifiedBuiltMir::checkedFactsRevision()
    const noexcept {
  return impl->checkedFactsRevision;
}

const checker::dispatch::DispatchFactsRevision& VerifiedBuiltMir::dispatchFactsRevision()
    const noexcept {
  return impl->dispatchFactsRevision;
}

const interface::borrow_evidence::BorrowEvidenceRevision& VerifiedBuiltMir::borrowEvidenceRevision()
    const noexcept {
  return impl->borrowEvidenceRevision;
}

const interface::borrow_evidence::VerifiedBorrowEvidenceLease&
VerifiedBuiltMir::borrowEvidenceLease() const noexcept {
  return impl->borrowEvidenceLease;
}

ownership::AdmittedBoundModule VerifiedBuiltMir::retainAdmittedBoundModule() const {
  return impl->boundModule.retain();
}

checker::CheckerIdentityAuthority VerifiedBuiltMir::retainIdentityAuthority() const {
  return impl->identities.clone();
}

interface::borrow_evidence::VerifiedBorrowEvidenceLease
VerifiedBuiltMir::retainBorrowEvidenceLease() const {
  return impl->borrowEvidenceLease.clone();
}

interface::borrow_evidence::BorrowEvidenceRepositoryCapability
VerifiedBuiltMir::retainBorrowEvidenceCapability() const {
  return impl->borrowEvidenceCapability.clone();
}

bool VerifiedBuiltMir::matchesBorrowEvidenceInput(
    const interface::borrow_evidence::VerifiedBorrowEvidenceLease& lease,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& capability)
    const noexcept {
  if (!impl->borrowEvidenceLease.matches(lease) ||
      !impl->borrowEvidenceCapability.matches(capability)) {
    return false;
  }
  const auto resolved = capability.lookup(lease);
  const auto embedded = impl->borrowEvidenceCapability.lookup(impl->borrowEvidenceLease);
  return resolved.isResolved() && embedded.isResolved() &&
         resolved.evidence().semanticContext() == embedded.evidence().semanticContext() &&
         resolved.evidence().contextFingerprint().digest() ==
             embedded.evidence().contextFingerprint().digest() &&
         resolved.evidence().module() == embedded.evidence().module() &&
         resolved.evidence().revision().digest() == embedded.evidence().revision().digest();
}

interface::borrow_evidence::BorrowEvidenceLookupResult VerifiedBuiltMir::borrowEvidence()
    const noexcept {
  return impl->borrowEvidenceCapability.lookup(impl->borrowEvidenceLease);
}

const MirRevisionId& VerifiedBuiltMir::revision() const noexcept { return impl->revision; }

zc::ArrayPtr<const MirFunction> VerifiedBuiltMir::functions() const noexcept {
  return impl->functions.asPtr();
}

zc::Maybe<zc::Array<uint8_t>> VerifiedBuiltMir::encodeFunctionRecord(
    const MirFunction& function, const type::SemanticTypeStore& semanticTypes,
    zc::Maybe<checker::checked::CheckedFactsRecordView> records) const {
  return encodeFunction(function, module(), sourceFiles(), impl->identities, semanticTypes,
                        zc::mv(records));
}

ir::IrOperationResult<BuiltMirCandidate> BuiltMirBuilder::build(const BuiltMirInput& input) {
  const auto& hirModule = input.hir;
  const auto module = hirModule.module();
  const auto identities = hirModule.retainIdentityAuthority();
  const auto& semanticTypes = hirModule.semanticTypes();
  if (!validBuiltMirInput(hirModule, input.body)) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  auto proofInput = checker::marker::MarkerProofInput::from(input.body);
  if (proofInput == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  checker::marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
  const auto copy = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  const auto borrowCapability = hirModule.borrowEvidenceCapability();
  const auto evidence = borrowCapability.lookup(hirModule.borrowEvidenceLease());
  if (!evidence.isResolved() ||
      evidence.evidence().revision().digest() != hirModule.borrowEvidenceRevision().digest() ||
      hirModule.borrowEvidenceLease().key().revision.digest() !=
          hirModule.borrowEvidenceRevision().digest()) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }

  zc::Vector<PendingMirFunction> pending;
  const auto collect =
      [&](identity::DefId definition,
          RecursiveMirResult result) -> zc::Maybe<ir::IrOperationResult<BuiltMirCandidate>> {
    if (result.is<UnsupportedHirConstruct>()) {
      return rejectMirCapability<BuiltMirCandidate>(
          ir::IrFailureKind::UnsupportedSourceConstruct, definition, identities,
          hirModule.sourceFiles().expand(result.get<UnsupportedHirConstruct>().span));
    }
    const auto owner = identities.definition(definition);
    if (owner == zc::none || result.is<InvalidHirInput>()) {
      return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                          ir::IrFailureKind::InvalidFact, module, definition,
                                          identities, static_cast<uint32_t>(pending.size() + 1));
    }
    pending.add(PendingMirFunction{zc::mv(result).get<MirFunction>(),
                                   ZC_ASSERT_NONNULL(owner).key().encode()});
    return zc::none;
  };
  for (const auto& declaration : hirModule.declarations()) {
    auto failure = collect(declaration.definition,
                           buildModuleInitializer(hirModule, declaration, proofs, copy));
    ZC_IF_SOME(rejected, failure) { return zc::mv(rejected); }
  }
  for (const auto& declaration : hirModule.functions()) {
    auto failure = collect(
        declaration.definition,
        buildRecursiveFunction(hirModule, declaration, identities, semanticTypes, proofs, copy));
    ZC_IF_SOME(rejected, failure) { return zc::mv(rejected); }
  }

  sortFunctions(pending);
  zc::Vector<MirFunction> functions;
  zc::Vector<zc::Array<uint8_t>> canonicalFunctions;
  for (auto& item : pending) {
    auto encoded = encodeFunction(item.function, module, hirModule.sourceFiles(), identities,
                                  semanticTypes, input.records);
    if (encoded == zc::none) {
      return rejectMir<BuiltMirCandidate>(
          ir::IrFailurePhase::MirConstruction, ir::IrFailureKind::CanonicalCodecMismatch, module,
          item.function.owner, identities, static_cast<uint32_t>(functions.size() + 1));
    }
    ZC_IF_SOME(record, encoded) { canonicalFunctions.add(zc::mv(record)); }
    functions.add(zc::mv(item.function));
  }
  auto moduleKey = identities.module(module);
  if (moduleKey == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InvalidFact, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  zc::Maybe<MirRevisionId> revision;
  ZC_IF_SOME(key, moduleKey) {
    auto expanded = key.key().encode();
    revision = MirRevisionCodec::computeBuilt(
        hirModule.contextFingerprint(), expanded.asPtr(), hirModule.checkedFactsRevision(),
        hirModule.dispatchFactsRevision(), hirModule.borrowEvidenceRevision(),
        canonicalFunctions.asPtr());
  }
  if (revision == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::CanonicalCodecMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  ZC_IF_SOME(value, revision) {
    return ir::IrOperationResult<BuiltMirCandidate>::verified(
        BuiltMirCandidate(hirModule, zc::mv(functions), value));
  }
  ZC_UNREACHABLE
}

ir::IrOperationResult<VerifiedBuiltMir> BuiltMirVerifier::verify(BuiltMirCandidate&& candidate,
                                                                 const BuiltMirInput& input) {
  const auto& hirModule = candidate.sourceHir;
  const auto module = hirModule.module();
  const auto identities = hirModule.retainIdentityAuthority();
  const auto& semanticTypes = hirModule.semanticTypes();
  if (&input.hir != &hirModule || !validBuiltMirInput(hirModule, input.body)) {
    return rejectMir<VerifiedBuiltMir>(ir::IrFailurePhase::BuiltMirVerification,
                                       ir::IrFailureKind::InputRevisionMismatch, module,
                                       firstDefinition(hirModule), identities, 0);
  }
  const auto borrowCapability = hirModule.borrowEvidenceCapability();
  const auto evidence = borrowCapability.lookup(hirModule.borrowEvidenceLease());
  const auto rejectModule = [&](ir::IrFailureKind kind) {
    return rejectMir<VerifiedBuiltMir>(ir::IrFailurePhase::BuiltMirVerification, kind, module,
                                       firstDefinition(hirModule), identities, 0);
  };
  if (!evidence.isResolved() ||
      evidence.evidence().revision().digest() != hirModule.borrowEvidenceRevision().digest() ||
      candidate.builtFunctions.size() !=
          hirModule.declarations().size() + hirModule.functions().size()) {
    return rejectModule(ir::IrFailureKind::InputRevisionMismatch);
  }

  struct SourceOwner {
    identity::SemanticTypeId type;
    zc::Maybe<identity::DefinitionKind> valueKind;
  };
  zc::HashMap<identity::DefId, SourceOwner> owners;
  for (const auto& declaration : hirModule.declarations()) {
    owners.insert(declaration.definition,
                  SourceOwner{declaration.inferredType, declaration.definitionKind});
  }
  for (const auto& function : hirModule.functions()) {
    owners.insert(function.definition, SourceOwner{function.resultType, zc::none});
  }
  using identity::DefinitionKind;
  zc::HashMap<identity::DefId, DefinitionKind> definitions;
  for (const auto& retained : identities.modules()) {
    const auto& inventory = retained.definitions();
    for (const auto& entry : inventory.identities().definitions()) {
      definitions.upsert(entry.handle(), entry.record().kind());
    }
    for (const auto& closure : inventory.closureDefinitions()) {
      definitions.upsert(closure.definition, DefinitionKind::Closure);
    }
  }
  zc::HashSet<identity::DefId> emittedFunctions;
  for (const auto& function : hirModule.functions()) {
    emittedFunctions.insert(function.definition);
  }
  zc::Maybe<const checker::checked::VerifiedCheckedFacts&> facts;
  ZC_IF_SOME(records, input.records) { facts = records.facts(); }
  const auto validCallee = [&](const MirCallableIdentity& callee) {
    if (callee.kind() == MirCallableIdentityKind::Source) {
      return definitions.find(callee.sourceValue()) != zc::none;
    }
    const auto instance = callee.instanceValue();
    ZC_IF_SOME(checked, facts) {
      return instance.isValid() && definitions.find(instance.definition()) != zc::none &&
             checked.substitutionStore().contains(instance.substitution()) &&
             checked.witnessStore().contains(instance.witnesses());
    }
    return false;
  };
  for (size_t index = 0; index < candidate.builtFunctions.size(); ++index) {
    const auto& function = candidate.builtFunctions[index];
    const auto rejectFunction = [&](ir::IrFailureKind kind) {
      return rejectMir<VerifiedBuiltMir>(ir::IrFailurePhase::BuiltMirVerification, kind, module,
                                         function.owner, identities,
                                         static_cast<uint32_t>(index + 1));
    };
    auto owner = owners.findEntry(function.owner);
    if (owner == zc::none) { return rejectFunction(ir::IrFailureKind::AdditionalFact); }
    const auto& source = ZC_ASSERT_NONNULL(owner).value;
    if (source.type != function.resultType) return rejectFunction(ir::IrFailureKind::InvalidFact);
    ZC_IF_SOME(kind, source.valueKind) {
      if (function.kind != MirFunctionKind::ModuleInitializer ||
          function.sourceDefinitionKind != kind) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
    } else {
      const auto kind = definitions.find(function.owner);
      if (kind == zc::none || function.kind != MirFunctionKind::Function ||
          (ZC_ASSERT_NONNULL(kind) == DefinitionKind::Destructor) !=
              (function.sourceDefinitionKind == DefinitionKind::Destructor)) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
    }
    owners.erase(ZC_ASSERT_NONNULL(owner));
    const auto& sourceFiles = hirModule.sourceFiles();
    if (!verifyMirStructure(function, semanticTypes) ||
        !sourceFiles.contains(function.sourceSpan)) {
      return rejectFunction(ir::IrFailureKind::InvalidFact);
    }
    for (const auto& scope : function.sourceScopes) {
      if (!sourceFiles.contains(scope.sourceSpan)) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
    }
    for (const auto& local : function.locals) {
      if (!sourceFiles.contains(local.sourceSpan)) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
    }
    for (const auto& block : function.blocks) {
      const auto& terminator = block.terminator;
      if (!sourceFiles.contains(terminator.sourceSpan())) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
      for (const auto& statement : block.statements) {
        if (!sourceFiles.contains(statement.sourceSpan())) {
          return rejectFunction(ir::IrFailureKind::InvalidFact);
        }
      }
      if (terminator.kind() == MirTerminatorKind::Call &&
          !validCallee(terminator.callValue().callee)) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
      if (terminator.kind() == MirTerminatorKind::TaskSpawn) {
        const auto& entry = terminator.taskSpawnValue().entry;
        if (entry.kind() != MirCallableIdentityKind::Source ||
            !emittedFunctions.contains(entry.sourceValue())) {
          return rejectFunction(ir::IrFailureKind::InvalidFact);
        }
      }
    }
  }
  auto impl = zc::heap<VerifiedBuiltMir::Impl>(
      hirModule.semanticContext(), hirModule.contextFingerprint().clone(),
      hirModule.compilationUnit(), hirModule.crate(), module, hirModule.checkedFactsRevision(),
      hirModule.dispatchFactsRevision(), hirModule.borrowEvidenceRevision(),
      hirModule.retainAdmittedBoundModule(), hirModule.retainIdentityAuthority(),
      hirModule.borrowEvidenceLease().clone(), hirModule.borrowEvidenceCapability(),
      zc::mv(candidate.builtFunctions), candidate.revision, hirModule.sourceFiles());
  return ir::IrOperationResult<VerifiedBuiltMir>::verified(VerifiedBuiltMir(zc::mv(impl)));
}

}  // namespace zomlang::compiler::mir
