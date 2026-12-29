// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/built-mir.h"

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
MirProjection::MirProjection(MirPositionalFieldProjection value) noexcept : value(value) {}

MirProjection MirProjection::field(identity::DefId field, identity::SemanticTypeId inputType,
                                   identity::SemanticTypeId resultType) noexcept {
  return MirProjection(MirFieldProjection{field, inputType, resultType});
}

MirProjection MirProjection::index(MirLocalId index, identity::SemanticTypeId inputType,
                                   identity::SemanticTypeId resultType) noexcept {
  return MirProjection(MirIndexProjection{index, inputType, resultType});
}

MirProjection MirProjection::dereference(identity::SemanticTypeId inputType,
                                         identity::SemanticTypeId resultType,
                                         zc::Maybe<ir::CompactSpan> rawAccess) noexcept {
  return MirProjection(MirDereferenceProjection{inputType, resultType, rawAccess});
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

MirProjection MirProjection::positionalField(uint32_t index, identity::SemanticTypeId inputType,
                                             identity::SemanticTypeId resultType,
                                             identity::DefId variant) noexcept {
  return MirProjection(MirPositionalFieldProjection{index, inputType, resultType, variant});
}

MirProjection MirProjection::clone() const noexcept {
  switch (kind()) {
    case MirProjectionKind::Field:
      return field(fieldValue().field, inputType(), resultType());
    case MirProjectionKind::Index:
      return index(indexValue().index, inputType(), resultType());
    case MirProjectionKind::Dereference:
      return MirProjection(dereferenceValue());
    case MirProjectionKind::Downcast:
      return downcast(downcastValue().variant, inputType(), resultType());
    case MirProjectionKind::PositionalField:
      return MirProjection(positionalFieldValue());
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
  if (value.is<MirPositionalFieldProjection>()) return MirProjectionKind::PositionalField;
  return MirProjectionKind::Subslice;
}

bool MirProjection::isStructurallyValid() const noexcept {
  switch (kind()) {
    case MirProjectionKind::Field:
      return fieldValue().field.isValid();
    case MirProjectionKind::Index:
      return indexValue().index.isValid();
    case MirProjectionKind::Dereference:
    case MirProjectionKind::PositionalField:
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
    case MirProjectionKind::PositionalField:
      return positionalFieldValue().inputType;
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
    case MirProjectionKind::PositionalField:
      return positionalFieldValue().resultType;
  }
  ZC_UNREACHABLE
}

const MirFieldProjection& MirProjection::fieldValue() const {
  return value.get<MirFieldProjection>();
}

const MirIndexProjection& MirProjection::indexValue() const {
  return value.get<MirIndexProjection>();
}

const MirDereferenceProjection& MirProjection::dereferenceValue() const {
  return value.get<MirDereferenceProjection>();
}

const MirDowncastProjection& MirProjection::downcastValue() const {
  return value.get<MirDowncastProjection>();
}

const MirSubsliceProjection& MirProjection::subsliceValue() const {
  return value.get<MirSubsliceProjection>();
}

const MirPositionalFieldProjection& MirProjection::positionalFieldValue() const {
  return value.get<MirPositionalFieldProjection>();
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

MirRvalue::MirRvalue(MirTupleAggregateRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirArrayAggregateRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirClosureEnvironment&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirTakeClosureEnvironment&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirComparisonRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirArithmeticRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirPointerCastRvalue&& value) noexcept : value(zc::mv(value)) {}
MirRvalue::MirRvalue(MirEraseRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirErrorUnionRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirExtractFieldRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirDiscriminantRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirFunctionAddressRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirGlobalLoadRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue::MirRvalue(MirGlobalAddrRvalue&& value) noexcept : value(zc::mv(value)) {}

MirRvalue MirRvalue::use(MirOperand&& operand) noexcept {
  return MirRvalue(MirUseRvalue{zc::mv(operand)});
}

MirRvalue MirRvalue::nominalAggregate(identity::DefId definition, identity::SemanticTypeId type,
                                      zc::Vector<MirNominalAggregateElement>&& elements) noexcept {
  return MirRvalue(MirNominalAggregateRvalue{definition, type, zc::mv(elements)});
}

MirRvalue MirRvalue::tupleAggregate(identity::SemanticTypeId type,
                                    zc::Vector<MirOperand>&& elements) noexcept {
  return MirRvalue(MirTupleAggregateRvalue{type, zc::mv(elements)});
}

MirRvalue MirRvalue::arrayAggregate(identity::SemanticTypeId type,
                                    zc::Vector<MirOperand>&& elements) noexcept {
  return MirRvalue(MirArrayAggregateRvalue{type, zc::mv(elements)});
}

MirRvalue MirRvalue::closureEnvironment(identity::DefId closure, zc::Vector<MirOperand>&& elements,
                                        zc::Vector<checker::checked::CaptureMode>&& modes,
                                        identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirClosureEnvironment{closure, resultType, zc::mv(elements), zc::mv(modes)});
}

MirRvalue MirRvalue::takeClosureEnvironment(MirPlace&& source) noexcept {
  const auto resultType = source.resultType();
  return MirRvalue(MirTakeClosureEnvironment{zc::mv(source), resultType});
}

MirRvalue MirRvalue::comparison(MirComparisonOperator op, MirOperand&& left, MirOperand&& right,
                                identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirComparisonRvalue{op, zc::mv(left), zc::mv(right), resultType});
}

MirRvalue MirRvalue::arithmetic(MirArithmeticOperator op, MirOperand&& left, MirOperand&& right,
                                identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirArithmeticRvalue{op, zc::mv(left), zc::mv(right), resultType});
}

MirRvalue MirRvalue::pointerCast(MirOperand&& source, identity::SemanticTypeId sourceType,
                                 identity::SemanticTypeId targetType,
                                 checker::checked::CastKind kind) noexcept {
  return MirRvalue(MirPointerCastRvalue{zc::mv(source), sourceType, targetType, kind});
}

MirRvalue MirRvalue::erase(MirOperand&& source, identity::SemanticTypeId sourceType,
                           identity::SemanticTypeId targetType,
                           zc::Maybe<checker::checked::CoercionSite> coercionSite) noexcept {
  return MirRvalue(MirEraseRvalue{zc::mv(source), sourceType, targetType, coercionSite});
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

MirRvalue MirRvalue::globalLoad(identity::DefId global,
                                identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirGlobalLoadRvalue{zc::mv(global), resultType});
}

MirRvalue MirRvalue::globalAddr(identity::DefId global, zc::Vector<MirProjection>&& projections,
                                identity::SemanticTypeId resultType) noexcept {
  return MirRvalue(MirGlobalAddrRvalue{zc::mv(global), zc::mv(projections), resultType});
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
  if (value.is<MirPointerCastRvalue>()) {
    const auto& cast = pointerCastValue();
    return pointerCast(cast.source.clone(), cast.sourceType, cast.targetType, cast.kind);
  }
  if (value.is<MirEraseRvalue>()) {
    const auto& erase = value.get<MirEraseRvalue>();
    return MirRvalue::erase(erase.source.clone(), erase.sourceType, erase.targetType,
                            erase.coercionSite);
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
  if (value.is<MirGlobalLoadRvalue>()) {
    const auto& load = value.get<MirGlobalLoadRvalue>();
    return MirRvalue::globalLoad(load.global, load.resultType);
  }
  if (value.is<MirGlobalAddrRvalue>()) {
    const auto& address = value.get<MirGlobalAddrRvalue>();
    zc::Vector<MirProjection> projections;
    for (const auto& projection : address.projections) { projections.add(projection.clone()); }
    return MirRvalue::globalAddr(address.global, zc::mv(projections), address.resultType);
  }
  if (value.is<MirTupleAggregateRvalue>() || value.is<MirArrayAggregateRvalue>()) {
    const bool isTuple = value.is<MirTupleAggregateRvalue>();
    const auto type = isTuple ? tupleAggregateValue().type : arrayAggregateValue().type;
    const auto& operands =
        isTuple ? tupleAggregateValue().elements : arrayAggregateValue().elements;
    zc::Vector<MirOperand> elements(operands.size());
    for (const auto& element : operands) { elements.add(element.clone()); }
    return isTuple ? tupleAggregate(type, zc::mv(elements))
                   : arrayAggregate(type, zc::mv(elements));
  }
  if (value.is<MirClosureEnvironment>()) {
    const auto& environment = closureEnvironmentValue();
    zc::Vector<MirOperand> elements(environment.elements.size());
    zc::Vector<checker::checked::CaptureMode> modes(environment.modes.size());
    for (const auto& element : environment.elements) elements.add(element.clone());
    for (const auto mode : environment.modes) modes.add(mode);
    return closureEnvironment(environment.closure, zc::mv(elements), zc::mv(modes),
                              environment.resultType);
  }
  if (value.is<MirTakeClosureEnvironment>()) {
    return takeClosureEnvironment(takeClosureEnvironmentValue().source.clone());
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
  if (value.is<MirPointerCastRvalue>()) return MirRvalueKind::PointerCast;
  if (value.is<MirEraseRvalue>()) return MirRvalueKind::Erase;
  if (value.is<MirErrorUnionRvalue>()) return MirRvalueKind::ErrorUnion;
  if (value.is<MirExtractFieldRvalue>()) return MirRvalueKind::ExtractField;
  if (value.is<MirDiscriminantRvalue>()) return MirRvalueKind::Discriminant;
  if (value.is<MirFunctionAddressRvalue>()) return MirRvalueKind::FunctionAddress;
  if (value.is<MirGlobalLoadRvalue>()) return MirRvalueKind::GlobalLoad;
  if (value.is<MirGlobalAddrRvalue>()) return MirRvalueKind::GlobalAddr;
  if (value.is<MirTupleAggregateRvalue>()) return MirRvalueKind::TupleAggregate;
  if (value.is<MirArrayAggregateRvalue>()) return MirRvalueKind::ArrayAggregate;
  if (value.is<MirClosureEnvironment>()) return MirRvalueKind::ClosureEnvironment;
  if (value.is<MirTakeClosureEnvironment>()) return MirRvalueKind::TakeClosureEnvironment;
  return MirRvalueKind::NominalAggregate;
}

const MirUseRvalue& MirRvalue::useValue() const { return value.get<MirUseRvalue>(); }

const MirNominalAggregateRvalue& MirRvalue::nominalAggregateValue() const {
  return value.get<MirNominalAggregateRvalue>();
}

const MirTupleAggregateRvalue& MirRvalue::tupleAggregateValue() const {
  return value.get<MirTupleAggregateRvalue>();
}

const MirArrayAggregateRvalue& MirRvalue::arrayAggregateValue() const {
  return value.get<MirArrayAggregateRvalue>();
}

const MirClosureEnvironment& MirRvalue::closureEnvironmentValue() const {
  return value.get<MirClosureEnvironment>();
}

const MirTakeClosureEnvironment& MirRvalue::takeClosureEnvironmentValue() const {
  return value.get<MirTakeClosureEnvironment>();
}

const MirComparisonRvalue& MirRvalue::comparisonValue() const {
  return value.get<MirComparisonRvalue>();
}

const MirArithmeticRvalue& MirRvalue::arithmeticValue() const {
  return value.get<MirArithmeticRvalue>();
}

const MirPointerCastRvalue& MirRvalue::pointerCastValue() const {
  return value.get<MirPointerCastRvalue>();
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

const MirGlobalLoadRvalue& MirRvalue::globalLoadValue() const {
  return value.get<MirGlobalLoadRvalue>();
}

const MirGlobalAddrRvalue& MirRvalue::globalAddrValue() const {
  return value.get<MirGlobalAddrRvalue>();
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
  return MirTerminator(MirUnreachableTerminator{MirUnreachableKind::Unreachable}, sourceSpan);
}

MirTerminator MirTerminator::forcedUnwrapPanic(ir::CompactSpan sourceSpan) noexcept {
  return MirTerminator(MirUnreachableTerminator{MirUnreachableKind::ForcedUnwrapPanic}, sourceSpan);
}

MirCallableIdentity::MirCallableIdentity(MirSourceCallableIdentity value) noexcept : value(value) {}

MirCallableIdentity::MirCallableIdentity(MirInstanceCallableIdentity value) noexcept
    : value(value) {}

MirCallableIdentity::MirCallableIdentity(MirExternalCallableIdentity value) noexcept
    : value(value) {}

MirCallableIdentity MirCallableIdentity::externalCdecl(identity::DefId definition) noexcept {
  return MirCallableIdentity(MirExternalCallableIdentity{definition});
}

identity::DefId MirCallableIdentity::externalDefinition() const {
  return value.get<MirExternalCallableIdentity>().definition;
}

MirCallableIdentity MirCallableIdentity::source(identity::DefId definition) noexcept {
  return MirCallableIdentity(MirSourceCallableIdentity{definition});
}

MirCallableIdentity MirCallableIdentity::instance(ir::InstanceId instance) noexcept {
  return MirCallableIdentity(MirInstanceCallableIdentity{instance});
}

MirCallableIdentity MirCallableIdentity::clone() const noexcept {
  if (kind() == MirCallableIdentityKind::Instance) { return instance(instanceValue()); }
  if (kind() == MirCallableIdentityKind::ExternalCdecl) return externalCdecl(externalDefinition());
  return source(sourceValue());
}

MirCallableIdentityKind MirCallableIdentity::kind() const noexcept {
  if (value.is<MirExternalCallableIdentity>()) return MirCallableIdentityKind::ExternalCdecl;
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
  if (kind() == MirCallableIdentityKind::ExternalCdecl)
    return externalDefinition() == other.externalDefinition();
  return instanceValue() == other.instanceValue();
}

bool MirCallableIdentity::operator!=(const MirCallableIdentity& other) const noexcept {
  return !(*this == other);
}

MirCallEffect::MirCallEffect(MirNoActivationCallEffect value) noexcept : value(value) {}

MirCallEffect::MirCallEffect(MirActivateMutableReceiverCallEffect value) noexcept : value(value) {}

MirCallEffect::MirCallEffect(MirConsumeClosureEnvironmentCallEffect value) noexcept
    : value(value) {}

MirCallEffect MirCallEffect::noActivation() noexcept {
  return MirCallEffect(MirNoActivationCallEffect{});
}

MirCallEffect MirCallEffect::activateMutableReceiver(MirLocalId temporary) noexcept {
  return MirCallEffect(MirActivateMutableReceiverCallEffect{temporary});
}

MirCallEffect MirCallEffect::consumeClosureEnvironment(MirLocalId environment) noexcept {
  return MirCallEffect(MirConsumeClosureEnvironmentCallEffect{environment});
}

MirCallEffect MirCallEffect::clone() const noexcept {
  ZC_IF_SOME(temporary, activatedMutableReceiver()) { return activateMutableReceiver(temporary); }
  ZC_IF_SOME(environment, consumedClosureEnvironment()) {
    return consumeClosureEnvironment(environment);
  }
  return noActivation();
}

MirCallEffectKind MirCallEffect::kind() const noexcept {
  if (value.is<MirActivateMutableReceiverCallEffect>()) {
    return MirCallEffectKind::ActivateMutableReceiver;
  }
  if (value.is<MirConsumeClosureEnvironmentCallEffect>()) {
    return MirCallEffectKind::ConsumeClosureEnvironment;
  }
  return MirCallEffectKind::NoActivation;
}

bool MirCallEffect::commitsOnNormalEdge() const noexcept {
  return kind() == MirCallEffectKind::ActivateMutableReceiver;
}

zc::Maybe<MirLocalId> MirCallEffect::activatedMutableReceiver() const noexcept {
  if (kind() != MirCallEffectKind::ActivateMutableReceiver) return zc::none;
  return value.get<MirActivateMutableReceiverCallEffect>().temporary;
}

zc::Maybe<MirLocalId> MirCallEffect::consumedClosureEnvironment() const noexcept {
  if (!value.is<MirConsumeClosureEnvironmentCallEffect>()) return zc::none;
  return value.get<MirConsumeClosureEnvironmentCallEffect>().environment;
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
  if (kind() == MirTerminatorKind::Unreachable) {
    const auto unreachableKind = unreachableValue().kind;
    return MirTerminator(MirUnreachableTerminator{unreachableKind}, sourceSpan());
  }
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

const MirUnreachableTerminator& MirTerminator::unreachableValue() const {
  return value.get<MirUnreachableTerminator>();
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

}  // namespace zomlang::compiler::mir
