// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/mir-unsafe-scopes.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/overlay/overlay-internal.h"

namespace zomlang::compiler::ownership::overlay_detail {
namespace {

using checker::checked::UnsafeOperation;

zc::Maybe<ir::CompactSpan> sourceOf(const EventOverlayInput& input, ast::NodeId node) {
  const auto& tree = input.admitted.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& parsed = input.admitted.parsedModule();
  const auto range = tree.node(node).range;
  ZC_IF_SOME(start, parsed.byteOffsetFor(range.getStart())) {
    ZC_IF_SOME(end, parsed.byteOffsetFor(range.getEnd())) {
      return input.built.sourceFiles().span(start, end);
    }
  }
  return zc::none;
}

// Check the occurrence stream against MIR uses directly. No marker queries,
// ownership slots, or drop plans are constructed during validation.
struct UnsafeCursor final {
  const CheckedUnsafeSites& sites;
  zc::ArrayPtr<const MirUnsafeOccurrence> records;
  const mir::MirFunction& function;
  size_t next = 0;
  zc::Vector<mir::MirUnsafeScopeEntry> scopes;
  zc::HashSet<uint64_t> seenAccesses;

  bool consume(const MirEventKey& event, UnsafeOperation operation, ir::CompactSpan source) {
    if (next >= records.size()) return false;
    const auto& record = records[next++];
    if (record.key.event != event || record.operation != operation || record.sourceSpan != source)
      return false;
    const auto found = sites.find(unsafeSourceKey(source));
    if (found == zc::none) return false;
    const auto& site = ZC_ASSERT_NONNULL(found);
    if (site.operation != operation) return false;
    if (scopes.empty()) return site.enclosing == zc::none && record.acknowledgement == zc::none;
    const auto& scope = scopes.back();
    const MirEventKey enter{
        {function.owner, MirPoint::beforeStatement(scope.block, scope.statementOrdinal)}, 0};
    return record.acknowledgement == enter &&
           site.enclosing == function.sourceScopes[scope.scope.ordinal() - 1].sourceSpan;
  }

  bool place(const MirEventKey& event, const mir::MirPlace& value) {
    for (const auto& step : value.projections()) {
      if (step.kind() != mir::MirProjectionKind::Dereference) continue;
      ZC_IF_SOME(access, step.dereferenceValue().rawAccess) {
        const auto key = unsafeSourceKey(access);
        if (seenAccesses.contains(key)) continue;
        seenAccesses.insert(key);
        if (!consume(event, UnsafeOperation::RawDereference, access)) return false;
      }
    }
    return true;
  }

  bool statement(const mir::MirBasicBlock& block, uint32_t index) {
    const auto& item = block.statements[index];
    const MirLocation location{function.owner, MirPoint::beforeStatement(block.id, index)};
    switch (item.kind()) {
      case mir::MirStatementKind::UnsafeScopeBoundary: {
        const auto& boundary = item.unsafeScopeBoundaryValue();
        if (boundary.kind == mir::MirUnsafeScopeBoundaryKind::Enter) {
          scopes.add(mir::MirUnsafeScopeEntry{boundary.scope, block.id, index});
        } else {
          scopes.removeLast();
        }
        return true;
      }
      case mir::MirStatementKind::Assign: {
        const auto& assign = item.assignmentValue();
        const auto& value = assign.value;
        if (!aggregate_detail::visitRvalueOperands(
                value, [&](const mir::MirOperand& operand, uint32_t ordinal) {
                  return operand.kind() == mir::MirOperandKind::Constant ||
                         place({location, ordinal}, operand.place());
                }))
          return false;
        if (value.kind() == mir::MirRvalueKind::PointerCast &&
            value.pointerCastValue().kind == checker::checked::CastKind::RawPointerReinterpret &&
            !consume({location, 0}, UnsafeOperation::RawCast, item.sourceSpan()))
          return false;
        if (value.kind() == mir::MirRvalueKind::Discriminant &&
            !place({location, 0}, value.discriminantValue().source))
          return false;
        return place({location, aggregate_detail::assignmentCommitOrdinal(value)},
                     assign.destination);
      }
      case mir::MirStatementKind::BorrowCreation:
        return place({location, 0}, item.borrowCreationValue().source) &&
               place({location, 2}, item.borrowCreationValue().destination);
      case mir::MirStatementKind::SetDiscriminant:
        return place({location, 1}, item.setDiscriminantValue().destination);
      case mir::MirStatementKind::Deinitialize:
        return place({location, 0}, item.deinitializeValue().destination);
      case mir::MirStatementKind::StorageLive:
      case mir::MirStatementKind::StorageDead:
        return true;
    }
    return false;
  }

  bool terminator(const mir::MirBasicBlock& block) {
    const auto& end = block.terminator;
    const MirLocation before{function.owner, MirPoint::beforeTerminator(block.id)};
    if (!aggregate_detail::visitTerminatorOperands(
            end, [&](const mir::MirOperand& operand, uint32_t ordinal) {
              return operand.kind() == mir::MirOperandKind::Constant ||
                     place({before, ordinal}, operand.place());
            }))
      return false;
    const auto destination = [&](const auto& call) {
      return place({{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0},
                   call.destination);
    };
    switch (end.kind()) {
      case mir::MirTerminatorKind::Call: {
        const auto& call = end.callValue();
        if (call.callee.kind() == mir::MirCallableIdentityKind::ExternalCdecl &&
            !consume({before, static_cast<uint32_t>(call.arguments.size())},
                     UnsafeOperation::ExternCall, end.sourceSpan()))
          return false;
        return destination(call);
      }
      case mir::MirTerminatorKind::IndirectCall:
        return destination(end.indirectCallValue());
      case mir::MirTerminatorKind::CodePointerCall:
        return destination(end.codePointerCallValue());
      case mir::MirTerminatorKind::TaskSpawn:
        return destination(end.taskSpawnValue());
      case mir::MirTerminatorKind::TaskJoin:
        return destination(end.taskJoinValue());
      case mir::MirTerminatorKind::Goto:
      case mir::MirTerminatorKind::Return:
      case mir::MirTerminatorKind::SwitchInt:
      case mir::MirTerminatorKind::Unreachable:
        return true;
    }
    return false;
  }
};

}  // namespace

zc::Maybe<CheckedUnsafeSites> checkedUnsafeSites(const EventOverlayInput& input) {
  CheckedUnsafeSites sites;
  const auto& operations = input.checked.unsafeOperations();
  sites.reserve(operations.size());
  for (const auto& entry : operations.entries()) {
    const auto& fact = entry.value;
    const auto source = sourceOf(input, entry.key);
    if (entry.key != fact.operationNode || source == zc::none) return zc::none;
    const auto key = unsafeSourceKey(ZC_ASSERT_NONNULL(source));
    if (sites.find(key) != zc::none) return zc::none;
    zc::Maybe<ir::CompactSpan> enclosing;
    ZC_IF_SOME(scope, fact.enclosingUnsafeNode) {
      enclosing = sourceOf(input, scope);
      if (enclosing == zc::none) return zc::none;
    }
    if (fact.acknowledged != (enclosing != zc::none)) return zc::none;
    sites.insert(key, CheckedUnsafeSite{fact.operation, enclosing});
  }
  return sites;
}

bool verifyUnsafeSites(const FunctionEventOverlay& overlay, const mir::MirFunction& function,
                       const CheckedUnsafeSites& sites) {
  if (sites.size() == 0 && overlay.unsafeOccurrences.empty()) return true;
  const auto entries = mir::computeUnsafeScopeEntries(function);
  if (entries == zc::none) return false;
  UnsafeCursor cursor{sites, overlay.unsafeOccurrences.asPtr(), function, 0, {}, {}};
  for (const auto& block : function.blocks) {
    cursor.scopes.clear();
    cursor.scopes.addAll(ZC_ASSERT_NONNULL(entries)[block.id.ordinal() - 1].asPtr());
    for (uint32_t index = 0; index < block.statements.size(); ++index) {
      if (!cursor.statement(block, index)) return false;
    }
    if (!cursor.terminator(block)) return false;
  }
  return cursor.next == cursor.records.size();
}

}  // namespace zomlang::compiler::ownership::overlay_detail
