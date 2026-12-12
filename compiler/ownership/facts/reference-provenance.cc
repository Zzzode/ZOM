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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/ownership/facts/reference-provenance.h"

#include "compiler/identity/canonical/overload-header.h"
#include "compiler/mir/mir-cfg.h"
#include "compiler/ownership/aggregate-events.h"
#include "compiler/ownership/facts/capture-detail.h"

namespace zomlang::compiler::ownership::facts::reference_detail {

bool canTraceReference(const mir::MirPlace& place) {
  if (place.projections().size() == 0) return true;
  const auto kind = place.projections()[0].kind();
  return kind == mir::MirProjectionKind::Dereference ||
         kind == mir::MirProjectionKind::PositionalField || kind == mir::MirProjectionKind::Index;
}

bool writesReferenceRoot(const mir::MirPlace& place, mir::MirLocalId local) {
  return place.local() == local && place.projections().size() == 0;
}

zc::Maybe<checker::borrow::BorrowInputRegion> borrowedCallResult(
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence, identity::DefId callee) {
  const auto find = [&](zc::ArrayPtr<const checker::borrow::BorrowSignatureSummary> summaries)
      -> zc::Maybe<checker::borrow::BorrowInputRegion> {
    for (const auto& summary : summaries) {
      if (summary.callable == callee &&
          summary.returnRelation.tag() == checker::borrow::BorrowReturnRelationTag::DirectRoot) {
        return summary.returnRelation.source();
      }
    }
    return zc::none;
  };
  ZC_IF_SOME(source, find(evidence.localSummaries())) { return source; }
  for (const auto& imported : evidence.importedSurfaces()) {
    ZC_IF_SOME(source, find(imported.surface().summaries())) { return source; }
  }
  return zc::none;
}

zc::Maybe<BorrowedArgument> borrowedArgument(
    const mir::MirCallTerminator& call, const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  if (call.callee.kind() != mir::MirCallableIdentityKind::Source) return zc::none;
  const auto callee = call.callee.sourceValue();
  const auto input = borrowedCallResult(evidence, callee);
  if (input == zc::none) return zc::none;
  const auto& region = ZC_ASSERT_NONNULL(input);
  if (region.tag() == checker::borrow::BorrowInputRegionTag::Receiver) {
    if (call.arguments.empty()) return zc::none;
    return BorrowedArgument{call.arguments[0], 0};
  }
  size_t index = region.parameterIndex();
  ZC_IF_SOME(authority, identities.definitionAuthority(callee)) {
    ZC_IF_SOME(overload, authority.overloadHeaderAuthority()) {
      if (overload.header().receiver() != zc::none) ++index;
    }
  }
  if (index >= call.arguments.size()) return zc::none;
  return BorrowedArgument{call.arguments[index], static_cast<uint32_t>(index)};
}

zc::Maybe<BorrowedArgument> borrowedArgument(
    const mir::MirIndirectCallTerminator& call,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  ZC_IF_SOME(region, borrowedCallResult(evidence, call.method)) {
    if (region.tag() == checker::borrow::BorrowInputRegionTag::Receiver)
      return BorrowedArgument{call.receiver, 0};
    if (region.parameterIndex() < call.arguments.size()) {
      return BorrowedArgument{call.arguments[region.parameterIndex()], region.parameterIndex() + 1};
    }
  }
  return zc::none;
}

BlockPredecessors predecessorsOf(const mir::MirFunction& function) {
  auto predecessors = zc::heapArray<zc::Vector<mir::MirBlockId>>(function.blocks.size());
  for (const auto& block : function.blocks) {
    mir::forEachMirSuccessor(block.terminator, [&](mir::MirBlockId next) {
      predecessors[next.ordinal() - 1].add(block.id);
      return true;
    });
  }
  return predecessors;
}

zc::Vector<MirEventKey> reachingLoans(
    const mir::MirFunction& function, const BlockPredecessors& predecessors, ReferenceUse start,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence, LoanTrace trace) {
  struct SelectedField final {
    zc::Maybe<uint32_t> index;
    size_t tail;
    bool operator==(const SelectedField&) const noexcept = default;
  };
  struct Traversal final {
    ReferenceUse use;
    size_t selection;
    bool operator==(const Traversal&) const noexcept = default;
  };
  zc::Vector<SelectedField> fields;
  fields.add(SelectedField{zc::none, 0});
  const auto select = [&](zc::Maybe<uint32_t> index, size_t tail) {
    const SelectedField requested{index, tail};
    for (size_t field = 1; field < fields.size(); ++field) {
      if (fields[field] == requested) return field;
    }
    fields.add(requested);
    return fields.size() - 1;
  };
  zc::Vector<MirEventKey> origins;
  zc::Vector<Traversal> pending;
  zc::Vector<Traversal> visited;
  const auto selectPlace = [&](zc::ArrayPtr<const mir::MirProjection> projections,
                               size_t selection) {
    // Record the longest prefix that selects fields of evaluated aggregates.
    size_t count = 0;
    for (const auto& projection : projections) {
      if (projection.kind() != mir::MirProjectionKind::PositionalField &&
          projection.kind() != mir::MirProjectionKind::Index) {
        break;
      }
      ++count;
    }
    while (count != 0) {
      const auto& projection = projections[--count];
      zc::Maybe<uint32_t> index;
      if (projection.kind() == mir::MirProjectionKind::PositionalField) {
        index = projection.positionalFieldValue().index;
      }
      selection = select(index, selection);
    }
    return selection;
  };
  const auto follow = [&](mir::MirBlockId block, uint32_t limit, const mir::MirOperand& value,
                          size_t selection) {
    if (value.kind() == mir::MirOperandKind::Constant) return;
    const auto& place = value.place();
    if (place.projections().size() != 0 &&
        place.projections()[0].kind() != mir::MirProjectionKind::PositionalField &&
        place.projections()[0].kind() != mir::MirProjectionKind::Index) {
      return;
    }
    pending.add(
        Traversal{{block, limit, place.local()}, selectPlace(place.projections(), selection)});
  };
  size_t selection = 0;
  ZC_IF_SOME(field, start.field) { selection = select(field, 0); }
  selection = selectPlace(start.projections, selection);
  start.field = zc::none;
  start.projections = {};
  pending.add(Traversal{start, selection});
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.removeLast();
    if (visited.contains(current)) continue;
    visited.add(current);
    const auto& use = current.use;
    const auto& block = function.blocks[use.block.ordinal() - 1];
    bool foundDefinition = false;
    for (uint32_t index = use.statementLimit; index > 0; --index) {
      const auto ordinal = index - 1;
      const auto& statement = block.statements[ordinal];
      if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& assignment = statement.assignmentValue();
        if (!writesReferenceRoot(assignment.destination, use.local)) continue;
        const auto& rvalue = assignment.value;
        if (rvalue.kind() == mir::MirRvalueKind::Use) {
          follow(block.id, ordinal, rvalue.useValue().operand, current.selection);
        } else if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
          const auto& extraction = rvalue.extractFieldValue();
          follow(block.id, ordinal, extraction.source,
                 select(extraction.fieldIndex, current.selection));
        } else if (aggregate_detail::aggregateOperandCount(rvalue) != zc::none) {
          const auto& selected = fields[current.selection];
          const bool selectsEveryField = current.selection == 0 || selected.index == zc::none;
          const auto selectedIndex = selectsEveryField ? 0u : ZC_ASSERT_NONNULL(selected.index);
          const auto tail = selected.tail;
          aggregate_detail::visitAggregateOperands(
              rvalue, [&](const mir::MirOperand& element, uint32_t index) {
                if (selectsEveryField || selectedIndex == index) {
                  follow(block.id, ordinal, element, tail);
                }
                return true;
              });
        }
      } else if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& borrow = statement.borrowCreationValue();
        if (!writesReferenceRoot(borrow.destination, use.local)) continue;
        const bool reborrow =
            borrow.source.projections().size() != 0 &&
            borrow.source.projections()[0].kind() == mir::MirProjectionKind::Dereference;
        if (reborrow && trace != LoanTrace::Immediate) {
          pending.add(Traversal{{block.id, ordinal, borrow.source.local()}, 0});
        }
        if (!reborrow || trace != LoanTrace::Origin) {
          origins.add(MirEventKey{
              MirLocation{function.owner, MirPoint::beforeStatement(block.id, ordinal)}, 1});
        }
      } else if (statement.kind() == mir::MirStatementKind::StorageLive ||
                 statement.kind() == mir::MirStatementKind::StorageDead) {
        if (statement.storageLocal() != use.local) continue;
      } else if (statement.kind() == mir::MirStatementKind::Deinitialize) {
        if (!writesReferenceRoot(statement.deinitializeValue().destination, use.local)) continue;
      } else {
        continue;
      }
      foundDefinition = true;
      break;
    }
    if (foundDefinition) continue;
    for (const auto predecessor : predecessors[use.block.ordinal() - 1]) {
      const auto& incoming = function.blocks[predecessor.ordinal() - 1];
      const auto limit = static_cast<uint32_t>(incoming.statements.size());
      const auto& end = incoming.terminator;
      if (end.kind() == mir::MirTerminatorKind::Call) {
        const auto& call = end.callValue();
        if (call.normalTarget == use.block && writesReferenceRoot(call.destination, use.local)) {
          ZC_IF_SOME(value, borrowedArgument(call, identities, evidence)) {
            follow(predecessor, limit, value.operand, current.selection);
          }
          continue;
        }
      } else if (end.kind() == mir::MirTerminatorKind::IndirectCall) {
        const auto& call = end.indirectCallValue();
        if (call.normalTarget == use.block && writesReferenceRoot(call.destination, use.local)) {
          ZC_IF_SOME(value, borrowedArgument(call, evidence)) {
            follow(predecessor, limit, value.operand, current.selection);
          }
          continue;
        }
      } else if (end.kind() == mir::MirTerminatorKind::CodePointerCall &&
                 end.codePointerCallValue().normalTarget == use.block &&
                 writesReferenceRoot(end.codePointerCallValue().destination, use.local)) {
        continue;
      }
      pending.add(Traversal{{predecessor, limit, use.local}, current.selection});
    }
  }
  return origins;
}

void visitReferenceUses(const mir::MirFunction& function, ReferenceUseVisitor observe) {
  const bool hasEnvironment = aggregate_detail::hasClosureEnvironment(function);
  for (const auto& block : function.blocks) {
    for (uint32_t index = 0; index < block.statements.size(); ++index) {
      const auto& statement = block.statements[index];
      const auto visit = [&](const mir::MirPlace& place, uint32_t ordinal, UseKind kind,
                             zc::Maybe<uint32_t> field = zc::none) {
        observe(ReferenceUse{block.id, index, place.local(), field, place.projections()},
                MirEventKey{MirLocation{function.owner, MirPoint::beforeStatement(block.id, index)},
                            ordinal},
                statement.sourceSpan(), place, kind);
      };
      const auto operand = [&](const mir::MirOperand& value, uint32_t ordinal) {
        if (value.kind() != mir::MirOperandKind::Constant) {
          visit(value.place(), ordinal,
                value.kind() == mir::MirOperandKind::Move ? UseKind::Move : UseKind::Read);
        }
      };
      if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& source = statement.borrowCreationValue().source;
        if (source.projections().size() != 0) visit(source, 0, UseKind::Lineage);
      } else if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        const auto& rvalue = assign.value;
        switch (rvalue.kind()) {
          case mir::MirRvalueKind::Use:
            operand(rvalue.useValue().operand, 0);
            break;
          case mir::MirRvalueKind::Arithmetic:
            operand(rvalue.arithmeticValue().left, 0);
            operand(rvalue.arithmeticValue().right, 1);
            break;
          case mir::MirRvalueKind::Comparison:
            operand(rvalue.comparisonValue().left, 0);
            operand(rvalue.comparisonValue().right, 1);
            break;
          case mir::MirRvalueKind::ExtractField: {
            const auto& extraction = rvalue.extractFieldValue();
            if (extraction.source.kind() != mir::MirOperandKind::Constant) {
              visit(extraction.source.place(), 0,
                    extraction.source.kind() == mir::MirOperandKind::Move ? UseKind::Move
                                                                          : UseKind::Read,
                    extraction.fieldIndex);
            }
            break;
          }
          case mir::MirRvalueKind::NominalAggregate:
            if (!aggregate_detail::isRuntimeEnumAggregate(rvalue.nominalAggregateValue())) {
              for (const auto& element : rvalue.nominalAggregateValue().elements) {
                operand(element.operand, 0);
              }
              break;
            }
            [[fallthrough]];
          case mir::MirRvalueKind::ArrayAggregate:
          case mir::MirRvalueKind::TupleAggregate:
          case mir::MirRvalueKind::ClosureEnvironment:
            aggregate_detail::visitAggregateOperands(
                rvalue, [&](const mir::MirOperand& element, uint32_t operandOrdinal) {
                  operand(element, operandOrdinal);
                  return true;
                });
            break;
          case mir::MirRvalueKind::Discriminant:
            visit(rvalue.discriminantValue().source, 0, UseKind::Read);
            break;
          case mir::MirRvalueKind::Erase:
            operand(rvalue.eraseValue().source, 0);
            break;
          case mir::MirRvalueKind::ErrorUnion:
            operand(rvalue.errorUnionValue().payload, 0);
            break;
          case mir::MirRvalueKind::FunctionAddress:
            break;
          case mir::MirRvalueKind::TakeClosureEnvironment:
            visit(rvalue.takeClosureEnvironmentValue().source, 0, UseKind::Move);
            break;
        }
        if (assign.destination.projections().size() != 0) {
          visit(assign.destination, aggregate_detail::assignmentCommitOrdinal(rvalue),
                UseKind::Lineage);
        }
      }
    }
    const auto& end = block.terminator;
    const auto use = [&](const mir::MirOperand& value, uint32_t ordinal) {
      if (value.kind() == mir::MirOperandKind::Constant) return;
      const auto& place = value.place();
      observe(
          ReferenceUse{block.id, static_cast<uint32_t>(block.statements.size()), place.local(),
                       zc::none, place.projections()},
          MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, ordinal},
          end.sourceSpan(), place,
          value.kind() == mir::MirOperandKind::Move ? UseKind::Move : UseKind::Read);
    };
    const auto arguments = [&](const auto& call, uint32_t first) {
      for (const auto& argument : call.arguments) { use(argument, first++); }
    };
    switch (end.kind()) {
      case mir::MirTerminatorKind::Return:
        ZC_IF_SOME(value, end.returnValue().value) { use(value, 0); }
        break;
      case mir::MirTerminatorKind::Call:
        arguments(end.callValue(), 0);
        if (!hasEnvironment) break;
        ZC_IF_SOME(borrow, capture_detail::callEnvironmentBorrow(function, block)) {
          const auto& place = borrow.value.source;
          observe(
              ReferenceUse{block.id, borrow.ordinal, place.local(), zc::none, place.projections()},
              MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0},
              end.sourceSpan(), place, UseKind::Lineage);
        }
        break;
      case mir::MirTerminatorKind::IndirectCall:
        use(end.indirectCallValue().receiver, 0);
        arguments(end.indirectCallValue(), 1);
        break;
      case mir::MirTerminatorKind::CodePointerCall:
        use(end.codePointerCallValue().function, 0);
        arguments(end.codePointerCallValue(), 1);
        break;
      case mir::MirTerminatorKind::SwitchInt:
        use(end.switchIntValue().discriminant, 0);
        break;
      case mir::MirTerminatorKind::TaskSpawn:
        use(end.taskSpawnValue().argument, 0);
        break;
      case mir::MirTerminatorKind::TaskJoin:
        use(end.taskJoinValue().handle, 0);
        break;
      case mir::MirTerminatorKind::Goto:
      case mir::MirTerminatorKind::Unreachable:
        break;
    }
  }
}

zc::Vector<LoanUse> loanUses(const mir::MirFunction& function,
                             const BlockPredecessors& predecessors,
                             const checker::CheckerIdentityAuthority& identities,
                             const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  zc::Vector<LoanUse> result;
  visitReferenceUses(function, [&](ReferenceUse source, const MirEventKey& use,
                                   ir::CompactSpan span, const mir::MirPlace& place, UseKind) {
    if (!canTraceReference(place)) return;
    for (const auto& origin :
         reachingLoans(function, predecessors, source, identities, evidence, LoanTrace::Ancestry)) {
      result.add(LoanUse{origin, use, span});
    }
  });
  return result;
}

}  // namespace zomlang::compiler::ownership::facts::reference_detail
