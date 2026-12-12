// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/mir/built-mir.h"

namespace zomlang::compiler::ownership::aggregate_detail {

/// \brief Recognizes the tag followed by positional payload operands of an enum.
inline bool isRuntimeEnumAggregate(const mir::MirNominalAggregateRvalue& aggregate) {
  if (aggregate.elements.size() < 2) return false;
  const auto& tag = aggregate.elements[0];
  if (tag.field == aggregate.definition || tag.operand.kind() != mir::MirOperandKind::Constant ||
      tag.operand.constantValue().value.integerValue() == zc::none) {
    return false;
  }
  bool runtime = false;
  for (size_t index = 1; index < aggregate.elements.size(); ++index) {
    const auto& element = aggregate.elements[index];
    if (element.field != aggregate.definition) return false;
    runtime |= element.operand.kind() != mir::MirOperandKind::Constant;
  }
  return runtime;
}

inline zc::Maybe<uint32_t> aggregateOperandCount(const mir::MirRvalue& rvalue) {
  if (rvalue.kind() == mir::MirRvalueKind::TupleAggregate) {
    return static_cast<uint32_t>(rvalue.tupleAggregateValue().elements.size());
  }
  if (rvalue.kind() == mir::MirRvalueKind::ArrayAggregate) {
    return static_cast<uint32_t>(rvalue.arrayAggregateValue().elements.size());
  }
  if (rvalue.kind() == mir::MirRvalueKind::ClosureEnvironment) {
    return static_cast<uint32_t>(rvalue.closureEnvironmentValue().elements.size());
  }
  if (rvalue.kind() == mir::MirRvalueKind::NominalAggregate) {
    return static_cast<uint32_t>(rvalue.nominalAggregateValue().elements.size());
  }
  return zc::none;
}

/// \brief Visits the source operands in their event order.
template <typename Visitor>
bool visitAggregateOperands(const mir::MirRvalue& aggregate, Visitor&& visit) {
  uint32_t ordinal = 0;
  if (aggregate.kind() == mir::MirRvalueKind::NominalAggregate) {
    for (const auto& element : aggregate.nominalAggregateValue().elements) {
      if (!visit(element.operand, ordinal++)) return false;
    }
    return true;
  }
  if (aggregate.kind() == mir::MirRvalueKind::ClosureEnvironment) {
    for (const auto& element : aggregate.closureEnvironmentValue().elements) {
      if (!visit(element, ordinal++)) return false;
    }
    return true;
  }
  const auto& elements = aggregate.kind() == mir::MirRvalueKind::TupleAggregate
                             ? aggregate.tupleAggregateValue().elements
                             : aggregate.arrayAggregateValue().elements;
  for (const auto& element : elements) {
    if (!visit(element, ordinal++)) return false;
  }
  return true;
}

/// \brief Visits every value operand at its source ordinal.
/// Discriminant reads a tag directly and FunctionAddress has no value operand.
template <typename Visitor>
bool visitRvalueOperands(const mir::MirRvalue& value, Visitor&& visit) {
  switch (value.kind()) {
    case mir::MirRvalueKind::Use:
      return visit(value.useValue().operand, 0);
    case mir::MirRvalueKind::TakeClosureEnvironment:
      return visit(mir::MirOperand::move(value.takeClosureEnvironmentValue().source.clone()), 0);
    case mir::MirRvalueKind::Comparison:
      return visit(value.comparisonValue().left, 0) && visit(value.comparisonValue().right, 1);
    case mir::MirRvalueKind::Arithmetic:
      return visit(value.arithmeticValue().left, 0) && visit(value.arithmeticValue().right, 1);
    case mir::MirRvalueKind::ExtractField:
      return visit(value.extractFieldValue().source, 0);
    case mir::MirRvalueKind::Erase:
      return visit(value.eraseValue().source, 0);
    case mir::MirRvalueKind::ErrorUnion:
      return visit(value.errorUnionValue().payload, 0);
    case mir::MirRvalueKind::ArrayAggregate:
    case mir::MirRvalueKind::TupleAggregate:
    case mir::MirRvalueKind::ClosureEnvironment:
    case mir::MirRvalueKind::NominalAggregate:
      return visitAggregateOperands(value, visit);
    case mir::MirRvalueKind::Discriminant:
    case mir::MirRvalueKind::FunctionAddress:
      return true;
  }
  return false;
}

/// \brief Visits explicit terminator operands before the effect and normal-edge commit.
template <typename Visitor>
bool visitTerminatorOperands(const mir::MirTerminator& end, Visitor&& visit) {
  const auto arguments = [&](const auto& call, uint32_t first) {
    for (const auto& argument : call.arguments) {
      if (!visit(argument, first++)) return false;
    }
    return true;
  };
  switch (end.kind()) {
    case mir::MirTerminatorKind::Return:
      ZC_IF_SOME(result, end.returnValue().value) { return visit(result, 0); }
      return true;
    case mir::MirTerminatorKind::SwitchInt:
      return visit(end.switchIntValue().discriminant, 0);
    case mir::MirTerminatorKind::Call:
      return arguments(end.callValue(), 0);
    case mir::MirTerminatorKind::IndirectCall:
      return visit(end.indirectCallValue().receiver, 0) && arguments(end.indirectCallValue(), 1);
    case mir::MirTerminatorKind::CodePointerCall:
      return visit(end.codePointerCallValue().function, 0) &&
             arguments(end.codePointerCallValue(), 1);
    case mir::MirTerminatorKind::TaskSpawn:
      return visit(end.taskSpawnValue().argument, 0);
    case mir::MirTerminatorKind::TaskJoin:
      return visit(end.taskJoinValue().handle, 0);
    case mir::MirTerminatorKind::Goto:
    case mir::MirTerminatorKind::Unreachable:
      return true;
  }
  return false;
}

inline bool isClosureEnvironmentAssignment(const mir::MirRvalue& rvalue) {
  return rvalue.kind() == mir::MirRvalueKind::ClosureEnvironment ||
         rvalue.kind() == mir::MirRvalueKind::TakeClosureEnvironment;
}

inline bool hasClosureEnvironment(const mir::MirFunction& function,
                                  zc::Maybe<mir::MirLocalId> local = zc::none) {
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() == mir::MirStatementKind::Assign &&
          isClosureEnvironmentAssignment(statement.assignmentValue().value) &&
          (local == zc::none ||
           statement.assignmentValue().destination.local() == ZC_ASSERT_NONNULL(local))) {
        return true;
      }
    }
  }
  return false;
}

inline bool hasClosureEnvironment(zc::ArrayPtr<const mir::MirFunction> functions) {
  for (const auto& function : functions) {
    if (hasClosureEnvironment(function)) return true;
  }
  return false;
}

inline zc::Maybe<mir::MirPlace> consumedEnvironmentPlace(const mir::MirFunction& function,
                                                         const mir::MirCallTerminator& call) {
  ZC_IF_SOME(local, call.effect.consumedClosureEnvironment()) {
    const auto& declaration = function.locals[local.ordinal() - 1];
    return mir::MirPlace(local, declaration.type, {}, declaration.type);
  }
  return zc::none;
}

inline uint32_t assignmentCommitOrdinal(const mir::MirRvalue& rvalue) {
  ZC_IF_SOME(count, aggregateOperandCount(rvalue)) { return count + 1; }
  if (rvalue.kind() == mir::MirRvalueKind::Comparison ||
      rvalue.kind() == mir::MirRvalueKind::Arithmetic) {
    return 3;
  }
  return 2;
}

}  // namespace zomlang::compiler::ownership::aggregate_detail
