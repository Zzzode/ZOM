// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/build/recursive-mir-internal.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::mir::detail {

using hir::HirNodeKind;
using type::semantic::RawPointerTypeData;
using type::semantic::ReferenceTypeData;

MirPlace localPlace(MirLocalId local, SemanticTypeId type) {
  return MirPlace(local, type, {}, type);
}

MirPlace project(const MirPlace& base, MirProjection projection) {
  zc::Vector<MirProjection> projections;
  for (const auto& step : base.projections()) { projections.add(step.clone()); }
  const auto type = projection.resultType();
  projections.add(zc::mv(projection));
  return MirPlace(base.local(), base.rootType(), zc::mv(projections), type);
}

zc::Maybe<MirOperand> placeUse(checker::marker::MarkerProofEngine& proofs, identity::DefId copy,
                               MirPlace place, bool carrierTransfer) {
  const auto proof = proofs.prove(copy, place.resultType());
  if (proof.is<checker::marker::MarkerProofPositive>()) {
    if (carrierTransfer) return MirOperand::move(zc::mv(place));
    return MirOperand::copy(zc::mv(place));
  }
  if (proof.is<checker::marker::MarkerProofNegative>() ||
      proof.is<checker::marker::MarkerProofUnsatisfied>())
    return MirOperand::move(zc::mv(place));
  return zc::none;
}

zc::Maybe<FunctionBuilder::Local> FunctionBuilder::parameter(
    const identity::CallableParameterKey& key) const {
  ZC_IF_SOME(receiver, declaration.receiver) {
    if (receiver.key == key) return parameters[0];
  }
  const size_t offset = declaration.receiver != zc::none ? 1 : 0;
  for (size_t index = 0; index < declaration.parameters.size(); ++index) {
    if (declaration.parameters[index].key == key) return parameters[index + offset];
  }
  return zc::none;
}

zc::Maybe<const type::semantic::TypeData&> FunctionBuilder::typeData(SemanticTypeId type) const {
  const auto result = types.get(type);
  if (result.is<type::SemanticTypeLookup>()) return result.get<type::SemanticTypeLookup>().data();
  return zc::none;
}

SemanticTypeId FunctionBuilder::expressionType(HirNodeId node) const {
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
#define TYPE_CASE(kind, accessor, member) \
  case HirNodeKind::kind:                 \
    return ZC_ASSERT_NONNULL(module.accessor(node)).member;
    TYPE_CASE(ScalarLiteral, expressions, type)
    TYPE_CASE(Aggregate, aggregates, type)
    TYPE_CASE(TupleAggregate, tupleAggregates, type)
    TYPE_CASE(ArrayAggregate, arrayAggregates, type)
    TYPE_CASE(MatchExpression, matchExpressions, type)
    TYPE_CASE(TupleProjection, tupleProjections, type)
    TYPE_CASE(EnumConstruction, enumConstructions, type)
    TYPE_CASE(DynUpcastExpression, dynUpcasts, type)
    TYPE_CASE(LocalReference, localReferences, type)
    TYPE_CASE(GlobalReference, globalReferences, type)
    TYPE_CASE(LocalIndexProjection, localIndexProjections, type)
    TYPE_CASE(LocalFieldProjection, localFieldProjections, type)
    TYPE_CASE(ParameterReference, parameterReferences, type)
    TYPE_CASE(ParameterFieldProjection, parameterFieldProjections, type)
    TYPE_CASE(PointerCast, pointerCasts, type)
    TYPE_CASE(Borrow, borrows, type)
    TYPE_CASE(Dereference, dereferences, type)
    TYPE_CASE(FieldProjection, fieldProjections, type)
    TYPE_CASE(IndexProjection, indexProjections, type)
    TYPE_CASE(DirectCall, calls, resultType)
    TYPE_CASE(ReceiverCall, receiverCalls, resultType)
    TYPE_CASE(ClosureEnvironment, closureEnvironments, type)
    TYPE_CASE(ClosureCall, closureCalls, resultType)
    TYPE_CASE(FunctionAddress, functionAddresses, functionType)
    TYPE_CASE(FunctionValueCall, functionValueCalls, resultType)
    TYPE_CASE(TaskSpawn, taskSpawns, resultType)
    TYPE_CASE(TaskJoin, taskJoins, resultType)
    TYPE_CASE(UnsafeBlock, unsafeBlocks, type)
    TYPE_CASE(PrimitiveBinary, primitiveBinaryOperations, type)
    TYPE_CASE(Conditional, conditionals, type)
    TYPE_CASE(ScopeExpression, scopeExpressions, type)
    TYPE_CASE(ErrorOperator, errorOperators, type)
    TYPE_CASE(ErrorUnionConstruction, errorUnionConstructions, type)
#undef TYPE_CASE
    default:
      return {};
  }
}

zc::Maybe<MirOperand> FunctionBuilder::read(MirPlace place) {
  const auto type = typeData(place.resultType());
  // A marker proof for the hidden value describes its capabilities. Built MIR
  // transfers the owned existential carrier by move.
  const bool carrierTransfer =
      type != zc::none && ZC_ASSERT_NONNULL(type).is<type::semantic::ExistentialTypeData>();
  auto use = placeUse(proofs, copyMarker, zc::mv(place), carrierTransfer);
  if (use != zc::none && ZC_ASSERT_NONNULL(use).kind() == MirOperandKind::Move &&
      guardedPlace(ZC_ASSERT_NONNULL(use).place())) {
    unsupported(ZC_ASSERT_NONNULL(guardSpan));
    return zc::none;
  }
  return zc::mv(use);
}

MirPlace FunctionBuilder::field(const MirPlace& base, identity::DefId definition,
                                SemanticTypeId type) const {
  const auto data = typeData(base.resultType());
  ZC_IF_SOME(value, data) {
    if (value.is<type::semantic::ReferenceTypeData>()) {
      const auto referent = value.get<type::semantic::ReferenceTypeData>().referent;
      auto dereference = project(base, MirProjection::dereference(base.resultType(), referent));
      return project(dereference, MirProjection::field(definition, referent, type));
    }
  }
  return project(base, MirProjection::field(definition, base.resultType(), type));
}

zc::Maybe<MirPlace> FunctionBuilder::indexed(const MirPlace& base, HirNodeId index,
                                             SemanticTypeId type) {
  const auto indexType = expressionType(index);
  if (!indexType.isValid()) return zc::none;
  const auto drop = proofs.hasDropComponent(type);
  if (drop == zc::none) return zc::none;
  const bool owned = ZC_ASSERT_NONNULL(drop) ||
                     !proofs.prove(copyMarker, type).is<checker::marker::MarkerProofPositive>();
  // Literal slots in a fixed array of owned values share their typed path
  // with array construction and owned iteration.
  ZC_IF_SOME(literal, module.expressions(index)) {
    ZC_IF_SOME(integer, literal.value.integerValue()) {
      const auto data = typeData(base.resultType());
      if (data != zc::none && ZC_ASSERT_NONNULL(data).is<type::semantic::FixedArrayTypeData>() &&
          integer.sign != checker::signature::IntegerSign::Negative &&
          integer.magnitude.size() <= sizeof(uint32_t)) {
        const auto& array = ZC_ASSERT_NONNULL(data).get<type::semantic::FixedArrayTypeData>();
        uint32_t position = 0;
        for (const auto byte : integer.magnitude) position = (position << 8) | byte;
        if (owned && position < array.length && array.element == type)
          return project(base, MirProjection::positionalField(position, base.resultType(), type));
      }
    }
  }
  auto slot = storage(MirLocalKind::Temporary, indexType, span(index));
  if (!into(index, slot.clone(), MirInitializationKind::Initialize, span(index))) return zc::none;
  if (!fallsThrough) return zc::none;
  return project(base, MirProjection::index(slot.local(), base.resultType(), type));
}

bool FunctionBuilder::globalAddress(HirNodeId node, identity::DefId& global,
                                    zc::Vector<MirProjection>& projections,
                                    SemanticTypeId& pointeeType) {
  ZC_IF_SOME(reference, module.globalReferences(node)) {
    if (reference.category != hir::HirValueCategory::Place) return false;
    for (const auto& declaration : module.declarations()) {
      if (declaration.definition != reference.definition) continue;
      if (declaration.definitionKind != identity::DefinitionKind::Static ||
          declaration.mutability != type::semantic::Mutability::Const ||
          declaration.inferredType != reference.type) {
        return false;
      }
      global = reference.definition;
      pointeeType = reference.type;
      return true;
    }
    const auto& imported = module.admittedCheckedModule().importedSignatures();
    auto signature = imported.lookupDefinition(reference.definition);
    if (signature == zc::none) { signature = imported.supportDefinition(reference.definition); }
    if (signature == zc::none) return false;
    if (ZC_ASSERT_NONNULL(signature).definitionKind != identity::DefinitionKind::Static) {
      return false;
    }
    const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
    if (!payload.is<checker::signature::ValueSignature>()) return false;
    const auto& value = payload.get<checker::signature::ValueSignature>();
    if (value.mutability != type::semantic::Mutability::Const || value.type != reference.type) {
      return false;
    }
    global = reference.definition;
    pointeeType = reference.type;
    return true;
  }
  ZC_IF_SOME(field, module.fieldProjections(node)) {
    if (!globalAddress(field.object, global, projections, pointeeType)) return false;
    if (pointeeType != field.receiverType) return false;
    projections.add(MirProjection::field(field.field, field.receiverType, field.type));
    pointeeType = field.type;
    return true;
  }
  ZC_IF_SOME(index, module.indexProjections(node)) {
    if (!globalAddress(index.object, global, projections, pointeeType)) return false;
    if (pointeeType != index.arrayType) return false;
    const auto indexType = expressionType(index.index);
    if (!indexType.isValid()) return false;
    auto slot = storage(MirLocalKind::Temporary, indexType, span(index.index));
    if (!fallsThrough ||
        !into(index.index, slot.clone(), MirInitializationKind::Initialize, span(index.index)) ||
        !fallsThrough) {
      return false;
    }
    projections.add(MirProjection::index(slot.local(), index.arrayType, index.type));
    pointeeType = index.type;
    return true;
  }
  return false;
}

zc::Maybe<MirPlace> FunctionBuilder::placeOrTemporary(HirNodeId node, SemanticTypeId type) {
  auto source = place(node);
  if (source != zc::none || !fallsThrough) return zc::mv(source);
  if (expressionType(node) != type) return zc::none;
  auto slot = storage(MirLocalKind::Temporary, type, span(node));
  if (!into(node, slot.clone(), MirInitializationKind::Initialize, span(node)) || !fallsThrough)
    return zc::none;
  return zc::mv(slot);
}

zc::Maybe<MirPlace> FunctionBuilder::dereferenced(HirNodeId node, SemanticTypeId type,
                                                  bool isRawPointer, CompactSpan access) {
  const auto data = typeData(type);
  if (data == zc::none) return zc::none;
  const auto& pointer = ZC_ASSERT_NONNULL(data);
  SemanticTypeId referent;
  if (isRawPointer && !unsafeRegions.empty() && pointer.is<RawPointerTypeData>()) {
    referent = pointer.get<RawPointerTypeData>().pointee;
  } else if (!isRawPointer && pointer.is<ReferenceTypeData>()) {
    referent = pointer.get<ReferenceTypeData>().referent;
  } else {
    return zc::none;
  }
  ZC_IF_SOME(source, placeOrTemporary(node, type)) {
    if (ownedClosureEnvironment != zc::none && !parameters.empty() &&
        source.local() == parameters[0].id && source.projections().size() == 0) {
      return ZC_ASSERT_NONNULL(ownedClosureEnvironment).clone();
    }
    const zc::Maybe<CompactSpan> rawAccess =
        isRawPointer ? zc::Maybe<CompactSpan>(access) : zc::none;
    return project(source, MirProjection::dereference(type, referent, rawAccess));
  }
  return zc::none;
}

bool FunctionBuilder::hasRawDereference(const MirPlace& place) const {
  for (const auto& projection : place.projections()) {
    if (projection.kind() != MirProjectionKind::Dereference) continue;
    ZC_IF_SOME(data, typeData(projection.inputType())) {
      if (data.is<RawPointerTypeData>()) return true;
    }
  }
  return false;
}

zc::Maybe<MirPlace> FunctionBuilder::localReference(hir::HirLocalId id) {
  ZC_IF_SOME(place, guardAliases.find(id.ordinal())) { return place.clone(); }
  ZC_IF_SOME(local, locals.find(id.ordinal())) { return localPlace(local.id, local.type); }
  return zc::none;
}

zc::Maybe<MirPlace> FunctionBuilder::place(HirNodeId node) {
  ZC_IF_SOME(value, module.localReferences(node)) { return localReference(value.local); }
  ZC_IF_SOME(value, module.parameterReferences(node)) {
    ZC_IF_SOME(local, parameter(value.parameter)) { return localPlace(local.id, local.type); }
  }
  ZC_IF_SOME(value, module.localIndexProjections(node)) {
    ZC_IF_SOME(local, localReference(value.local)) {
      return indexed(local, value.index, value.type);
    }
  }
  ZC_IF_SOME(value, module.localFieldProjections(node)) {
    ZC_IF_SOME(local, localReference(value.local)) { return field(local, value.field, value.type); }
  }
  ZC_IF_SOME(value, module.parameterFieldProjections(node)) {
    ZC_IF_SOME(local, parameter(value.parameter)) {
      if (value.fieldIndex != 0) {
        const auto drop = proofs.hasDropComponent(local.type);
        if (drop == zc::none || !ZC_ASSERT_NONNULL(drop)) return zc::none;
      }
      return field(localPlace(local.id, local.type), value.field, value.type);
    }
  }
  ZC_IF_SOME(value, module.dereferences(node)) {
    return dereferenced(value.operand, value.sourceType, value.isRawPointer, value.sourceSpan);
  }
  ZC_IF_SOME(value, module.fieldProjections(node)) {
    ZC_IF_SOME(base, placeOrTemporary(value.object, value.receiverType)) {
      return project(base, MirProjection::field(value.field, value.receiverType, value.type));
    }
  }
  ZC_IF_SOME(value, module.indexProjections(node)) {
    ZC_IF_SOME(base, placeOrTemporary(value.object, value.arrayType)) {
      return indexed(base, value.index, value.type);
    }
  }
  ZC_IF_SOME(value, module.tupleProjections(node)) {
    const auto needsDrop = proofs.hasDropComponent(value.tupleType);
    if (needsDrop == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(needsDrop) || guardAliases.size() != 0 || closureBody) {
      auto tuple = ZC_ASSERT_NONNULL(needsDrop) ? placeOrTemporary(value.object, value.tupleType)
                                                : place(value.object);
      ZC_IF_SOME(base, tuple) {
        return project(base,
                       MirProjection::positionalField(value.index, value.tupleType, value.type));
      }
    }
  }
  return zc::none;
}

bool FunctionBuilder::dereferenceWrite(const hir::HirDereferenceWriteStatement& write) {
  auto target = dereferenced(write.target, write.targetType, write.isRawPointer, write.targetSpan);
  if (target == zc::none) return !fallsThrough;
  auto destination = zc::mv(ZC_ASSERT_NONNULL(target));
  ZC_IF_SOME(member, write.field) {
    destination =
        project(destination, MirProjection::field(member, destination.resultType(), write.type));
  }
  ZC_IF_SOME(operation, module.primitiveBinaryOperations(write.value)) {
    if (operation.isCompoundAssignmentDesugar || operation.isIncrementDesugar) {
      auto left = operation.left;
      ZC_IF_SOME(member, write.field) {
        ZC_IF_SOME(field, module.fieldProjections(left)) {
          if (field.field == member) left = field.object;
        }
      }
      ZC_IF_SOME(dereference, module.dereferences(left)) {
        if (dereference.operand == write.target) {
          auto readValue = read(destination.clone());
          if (readValue == zc::none) return false;
          return binary(operation, zc::mv(destination), MirInitializationKind::Overwrite,
                        write.sourceSpan, zc::mv(readValue));
        }
      }
    }
  }
  return into(write.value, zc::mv(destination), MirInitializationKind::Overwrite, write.sourceSpan);
}

MirSourceScopeId FunctionBuilder::enterUnsafe(CompactSpan source) {
  const auto parent = scope;
  scope = ctx.pushScope(parent, source);
  ctx.appendStatement(
      MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter, scope, source));
  unsafeRegions.add(UnsafeRegion{scope, source});
  return parent;
}

void FunctionBuilder::appendUnsafeExits(size_t depth) {
  for (size_t index = unsafeRegions.size(); index > depth; --index) {
    const auto& region = unsafeRegions[index - 1];
    ctx.appendStatement(MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                          region.scope, region.source));
  }
}

void FunctionBuilder::leaveUnsafe(MirSourceScopeId parent) {
  if (fallsThrough) appendUnsafeExits(unsafeRegions.size() - 1);
  unsafeRegions.removeLast();
  scope = parent;
}

zc::Maybe<MirOperand> FunctionBuilder::unsafeOperand(const hir::HirUnsafeBlockExpression& block,
                                                     SemanticTypeId type) {
  const auto parent = enterUnsafe(block.sourceSpan);
  if (!block.body.isValid()) {
    if (!scopedContents(block.statements, block.sourceSpan)) return zc::none;
    leaveUnsafe(parent);
    if (!fallsThrough) return zc::none;
    return MirOperand::constant(type, checker::checked::CanonicalConstValue::unit());
  }
  auto temporary = storage(MirLocalKind::Temporary, type, block.sourceSpan);
  if (!scopedContents(block.statements, block.sourceSpan, block.body, temporary.clone(),
                      MirInitializationKind::Initialize)) {
    return zc::none;
  }
  leaveUnsafe(parent);
  if (!fallsThrough) return zc::none;
  return read(zc::mv(temporary));
}

zc::Maybe<MirOperand> FunctionBuilder::operand(HirNodeId node, SemanticTypeId expected,
                                               bool moveMaterializedTemporary) {
  if (!expected.isValid()) expected = expressionType(node);
  if (!expected.isValid()) {
    unsupported(span(node));
    return zc::none;
  }
  ZC_IF_SOME(value, module.expressions(node)) {
    if (expected == value.type) return MirOperand::constant(value.type, value.value.clone());
    return zc::none;
  }
  ZC_IF_SOME(source, place(node)) {
    if (source.resultType() == expected) return read(zc::mv(source));
    ZC_IF_SOME(data, typeData(source.resultType())) {
      if (data.is<type::semantic::RawPointerTypeData>() &&
          data.get<type::semantic::RawPointerTypeData>().pointee == expected &&
          !unsafeRegions.empty()) {
        return read(
            project(source, MirProjection::dereference(source.resultType(), expected, span(node))));
      }
    }
    return zc::none;
  }
  if (!fallsThrough) return zc::none;
  ZC_IF_SOME(block, module.unsafeBlocks(node)) { return unsafeOperand(block, expected); }
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
    case HirNodeKind::LocalReference:
    case HirNodeKind::ParameterReference:
    case HirNodeKind::LocalFieldProjection:
    case HirNodeKind::LocalIndexProjection:
    case HirNodeKind::Dereference:
    case HirNodeKind::FieldProjection:
    case HirNodeKind::IndexProjection:
      return zc::none;
    default:
      break;
  }
  auto temp = storage(MirLocalKind::Temporary, expected, span(node));
  if (!into(node, temp.clone(), MirInitializationKind::Initialize, span(node))) return zc::none;
  if (!fallsThrough) return zc::none;
  if (moveMaterializedTemporary) return MirOperand::move(zc::mv(temp));
  return read(zc::mv(temp));
}

zc::Maybe<MirOperand> FunctionBuilder::capture(MirOperand operand, SemanticTypeId type,
                                               CompactSpan source) {
  if (operand.kind() == MirOperandKind::Constant) return zc::mv(operand);
  auto temporary = storage(MirLocalKind::Temporary, type, source);
  assign(temporary.clone(), MirRvalue::use(zc::mv(operand)), MirInitializationKind::Initialize,
         source);
  return read(zc::mv(temporary));
}

bool FunctionBuilder::hasEvaluationEffects(HirNodeId node) {
  ZC_IF_SOME(cached, expressionEffects.find(node.ordinal())) { return cached; }
  bool effectful = false;
  switch (module.lookupHirNodeKind(node).orDefault(HirNodeKind::Invalid)) {
    case HirNodeKind::DirectCall:
    case HirNodeKind::ClosureCall:
    case HirNodeKind::ClosureEnvironment:
    case HirNodeKind::ReceiverCall:
    case HirNodeKind::FunctionValueCall:
    case HirNodeKind::TaskSpawn:
    case HirNodeKind::TaskJoin:
    case HirNodeKind::ScopeExpression:
    case HirNodeKind::MatchExpression:
      effectful = true;
      break;
    case HirNodeKind::PrimitiveBinary: {
      const auto& value = ZC_ASSERT_NONNULL(module.primitiveBinaryOperations(node));
      effectful = hasEvaluationEffects(value.left) || hasEvaluationEffects(value.right);
      break;
    }
    case HirNodeKind::Conditional: {
      const auto& value = ZC_ASSERT_NONNULL(module.conditionals(node));
      effectful = hasEvaluationEffects(value.condition) ||
                  hasEvaluationEffects(value.thenReturnValue) ||
                  hasEvaluationEffects(value.elseReturnValue);
      break;
    }
    case HirNodeKind::LocalIndexProjection:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.localIndexProjections(node)).index);
      break;
    case HirNodeKind::Dereference:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.dereferences(node)).operand);
      break;
    case HirNodeKind::FieldProjection:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.fieldProjections(node)).object);
      break;
    case HirNodeKind::TupleProjection:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.tupleProjections(node)).object);
      break;
    case HirNodeKind::IndexProjection: {
      const auto& value = ZC_ASSERT_NONNULL(module.indexProjections(node));
      effectful = hasEvaluationEffects(value.object) || hasEvaluationEffects(value.index);
      break;
    }
    case HirNodeKind::Borrow:
      // Issuing a loan must precede uses embedded in subsequent operands.
      effectful = true;
      break;
    case HirNodeKind::ErrorOperator:
      // The operator branches on the tag and may return or trap.
      effectful = true;
      break;
    case HirNodeKind::ErrorUnionConstruction:
      effectful =
          hasEvaluationEffects(ZC_ASSERT_NONNULL(module.errorUnionConstructions(node)).value);
      break;
    case HirNodeKind::PointerCast:
      // A cast materializes its operand, including all raw reads, before the next operand.
      effectful = true;
      break;
    case HirNodeKind::DynUpcastExpression:
      effectful = hasEvaluationEffects(ZC_ASSERT_NONNULL(module.dynUpcasts(node)).operand);
      break;
    case HirNodeKind::UnsafeBlock: {
      const auto& block = ZC_ASSERT_NONNULL(module.unsafeBlocks(node));
      effectful = !block.statements.empty() || hasEvaluationEffects(block.body);
      break;
    }
    case HirNodeKind::Aggregate:
      for (const auto& field : ZC_ASSERT_NONNULL(module.aggregates(node)).evaluatedElements) {
        if (hasEvaluationEffects(field.expression)) {
          effectful = true;
          break;
        }
      }
      break;
    case HirNodeKind::TupleAggregate:
    case HirNodeKind::ArrayAggregate: {
      const auto kind = ZC_ASSERT_NONNULL(module.lookupHirNodeKind(node));
      const auto& elements = kind == HirNodeKind::TupleAggregate
                                 ? ZC_ASSERT_NONNULL(module.tupleAggregates(node)).elements
                                 : ZC_ASSERT_NONNULL(module.arrayAggregates(node)).elements;
      for (const auto element : elements) {
        if (hasEvaluationEffects(element)) {
          effectful = true;
          break;
        }
      }
      break;
    }
    case HirNodeKind::EnumConstruction:
      for (const auto& element : ZC_ASSERT_NONNULL(module.enumConstructions(node)).elements) {
        if (hasEvaluationEffects(element.expression)) {
          effectful = true;
          break;
        }
      }
      break;
    default:
      break;
  }
  expressionEffects.insert(node.ordinal(), effectful);
  return effectful;
}

bool FunctionBuilder::borrow(MirPlace destination, MirPlace source, MirBorrowKind kind,
                             CompactSpan span) {
  if (kind == MirBorrowKind::Mutable && guardedPlace(source)) {
    return unsupported(ZC_ASSERT_NONNULL(guardSpan));
  }
  prepareRepeatedDestination(destination, span);
  ctx.appendStatement(
      MirStatement::borrowCreation(zc::mv(destination), kind, zc::mv(source), span));
  return true;
}

}  // namespace zomlang::compiler::mir::detail
