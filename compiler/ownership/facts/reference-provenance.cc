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
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::ownership::facts::reference_detail {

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

namespace {

using Projections = zc::ArrayPtr<const mir::MirProjection>;
using ParameterList = zc::Maybe<zc::Vector<mir::MirLocalId>&>;

size_t afterLastDereference(Projections projections) {
  for (size_t i = projections.size(); i; --i) {
    if (projections[i - 1].kind() == mir::MirProjectionKind::Dereference) return i;
  }
  return 0;
}

// Indexed places refer to a local, even for literal indices. Only a reaching
// constant in the same block justifies a strong update of a single slot.
zc::Maybe<uint32_t> constantIndex(const mir::MirBasicBlock& block, uint32_t limit,
                                  mir::MirLocalId local) {
  while (limit != 0) {
    const auto& statement = block.statements[--limit];
    if (statement.kind() == mir::MirStatementKind::Assign) {
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.local() != local) continue;
      if (assignment.value.kind() != mir::MirRvalueKind::Use) return zc::none;
      const auto& operand = assignment.value.useValue().operand;
      if (operand.kind() != mir::MirOperandKind::Constant) return zc::none;
      ZC_IF_SOME(integer, operand.constantValue().value.integerValue()) {
        if (integer.sign == checker::signature::IntegerSign::Negative ||
            integer.magnitude.size() > sizeof(uint32_t)) {
          return zc::none;
        }
        uint32_t result = 0;
        for (auto byte : integer.magnitude) { result = (result << 8) | byte; }
        return result;
      }
      return zc::none;
    }
    if ((statement.kind() == mir::MirStatementKind::StorageLive ||
         statement.kind() == mir::MirStatementKind::StorageDead) &&
        statement.storageLocal() == local)
      break;
  }
  return zc::none;
}

enum class StepKind { Field, Position, AnyIndex, Dereference };

struct Step final {
  StepKind kind;
  uint32_t index = 0;
  identity::DefId field{};
  bool operator==(const Step&) const noexcept = default;
};

struct PathNode final {
  Step step;
  size_t tail;
  bool operator==(const PathNode&) const noexcept = default;
};

struct MaskNode final {
  size_t path;
  size_t next;
  bool operator==(const MaskNode&) const noexcept = default;
};

// The requested path selects a value. Its exclusions remove subtrees already
// accounted for by more recent projected writes, including across whole copies.
struct Selection final {
  size_t path = 0;
  size_t exclusions = 0;
  bool reference = false;
  bool operator==(const Selection&) const noexcept = default;
};

struct Traversal final {
  mir::MirBlockId block;
  uint32_t limit;
  mir::MirLocalId local;
  Selection selection;
  bool operator==(const Traversal&) const noexcept = default;
};

struct Context final {
  const mir::MirFunction& function;
  const BlockPredecessors& predecessors;
  const checker::CheckerIdentityAuthority& identities;
  const interface::borrow_evidence::VerifiedBorrowEvidence& evidence;
  zc::Maybe<const type::SemanticTypeStore&> storeTypes = zc::none;
};

class LoanTracer final {
public:
  LoanTracer(Context context, LoanTrace trace, ParameterList parameters, bool resolveWrites = true)
      : context(context), trace(trace), parameters(parameters), resolveWrites(resolveWrites) {
    paths.add(PathNode{{StepKind::AnyIndex}, 0});
    masks.add(MaskNode{0, 0});
  }

  zc::Vector<MirEventKey> fromUse(ReferenceUse start, bool includeValue = false) {
    const auto enqueue = [&](Projections projections, size_t suffix) {
      const auto path = selectPlace(start.block, start.statementLimit, projections, suffix);
      pending.add(Traversal{start.block, start.statementLimit, start.local, {path}});
    };
    // Every pointer used by a chained load must survive the access. An
    // overwrite only uses the pointers, without reading the replaced value.
    if (trace == LoanTrace::Ancestry || (trace == LoanTrace::Immediate && !includeValue)) {
      for (size_t i = 0; i < start.projections.size(); ++i) {
        if (start.projections[i].kind() != mir::MirProjectionKind::Dereference) continue;
        enqueue(start.projections.slice(0, i), 0);
        if (trace == LoanTrace::Immediate) break;
      }
    }
    if (includeValue || pending.empty()) {
      size_t path = 0;
      ZC_IF_SOME(field, start.field) { path = prepend({StepKind::Position, field}, path); }
      enqueue(start.projections, path);
    }
    return run();
  }

  zc::Vector<MirEventKey> fromAssignment(mir::MirBlockId block, uint32_t ordinal) {
    const auto& statement = context.function.blocks[block.ordinal() - 1].statements[ordinal];
    followValue(block, ordinal, statement.assignmentValue().value, {});
    return run();
  }

private:
  Context context;
  LoanTrace trace;
  ParameterList parameters;
  bool resolveWrites;
  zc::Vector<PathNode> paths;
  zc::Vector<MaskNode> masks;
  zc::Vector<Traversal> pending;
  zc::Vector<MirEventKey> origins;

  size_t pathLimit = 0;

  // A path longer than all syntactic transfers combined must revisit a
  // recursive carrier. Interned paths always have a smaller tail ID, so
  // the path ID is a cheap upper bound on depth for ordinary short paths.
  bool recursivePath(size_t path) {
    if (path <= context.function.locals.size()) return false;
    if (!pathLimit) {
      pathLimit = context.function.locals.size() + 1;
      visitReferenceUses(context.function,
                         [&](ReferenceUse source, const MirEventKey&, const mir::MirPlace&,
                             UseKind) { pathLimit += source.projections.size() + 1; });
    }
    if (path <= pathLimit) return false;
    size_t depth = 0;
    for (auto i = path; i; i = paths[i].tail) {
      if (++depth > pathLimit) return true;
    }
    return false;
  }

  size_t prepend(Step step, size_t tail) {
    const PathNode requested{step, tail};
    for (size_t i = 1; i < paths.size(); ++i) {
      if (paths[i] == requested) return i;
    }
    paths.add(requested);
    return paths.size() - 1;
  }

  size_t exclude(size_t path, size_t next) {
    for (auto i = next; i; i = masks[i].next) {
      if (masks[i].path == path) return next;
    }
    const MaskNode requested{path, next};
    for (size_t i = 1; i < masks.size(); ++i) {
      if (masks[i] == requested) return i;
    }
    masks.add(requested);
    return masks.size() - 1;
  }

  size_t selectPlace(mir::MirBlockId block, uint32_t limit, Projections projections, size_t path) {
    for (size_t i = projections.size(); i > 0; --i) {
      const auto& projection = projections[i - 1];
      switch (projection.kind()) {
        case mir::MirProjectionKind::Field:
          path = prepend({StepKind::Field, 0, projection.fieldValue().field}, path);
          break;
        case mir::MirProjectionKind::PositionalField:
          path = prepend({StepKind::Position, projection.positionalFieldValue().index}, path);
          break;
        case mir::MirProjectionKind::Index: {
          const auto index = constantIndex(context.function.blocks[block.ordinal() - 1], limit,
                                           projection.indexValue().index);
          path = prepend(index == zc::none ? Step{StepKind::AnyIndex}
                                           : Step{StepKind::Position, ZC_ASSERT_NONNULL(index)},
                         path);
          break;
        }
        case mir::MirProjectionKind::Dereference:
          path = prepend({StepKind::Dereference}, path);
          break;
        case mir::MirProjectionKind::Subslice:
          path = prepend({StepKind::AnyIndex}, path);
          break;
        case mir::MirProjectionKind::Downcast:
          break;
      }
    }
    return path;
  }

  bool descend(Selection& query, Step step) {
    if (query.path) {
      const auto selected = paths[query.path];
      if (selected.step != step &&
          !(selected.step.kind == StepKind::AnyIndex && step.kind == StepKind::Position) &&
          !(step.kind == StepKind::AnyIndex && selected.step.kind == StepKind::Position)) {
        return false;
      }
      query.path = selected.tail;
      return true;
    }
    if (step.kind == StepKind::Dereference) return false;
    size_t remaining = 0;
    for (size_t i = query.exclusions; i; i = masks[i].next) {
      const auto path = paths[masks[i].path];
      if (path.step != step) continue;
      if (path.tail == 0) return false;
      remaining = exclude(path.tail, remaining);
    }
    query.exclusions = remaining;
    return true;
  }

  // A write to an ancestor replaces the entire selection. A descendant
  // contributes its new RHS and leaves all other descendants reaching.
  bool write(Selection& query, size_t destination, bool weak,
             zc::FunctionParam<void(Selection)> visit) {
    Selection value = query;
    size_t covered = 0;
    while (destination) {
      const auto field = paths[destination];
      weak |= field.step.kind == StepKind::AnyIndex ||
              (value.path && paths[value.path].step.kind == StepKind::AnyIndex);
      if (!value.path && !covered) covered = destination;
      if (!descend(value, field.step)) return false;
      destination = field.tail;
    }
    visit(value);
    if (weak) return false;
    if (!covered) return true;
    query.exclusions = exclude(covered, query.exclusions);
    return false;
  }

  void follow(mir::MirBlockId block, uint32_t limit, const mir::MirPlace& place, Selection query) {
    // An escaping store needs the type of the selected value. A scalar
    // loaded through an input has no lifetime, but a loaded reference does.
    ZC_IF_SOME(types, context.storeTypes) {
      if (!query.path) {
        auto lookup = types.get(place.resultType());
        query.reference =
            lookup.is<type::SemanticTypeLookup>() &&
            lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>();
      }
    }
    query.path = selectPlace(block, limit, place.projections(), query.path);
    pending.add(Traversal{block, limit, place.local(), query});
  }

  void followOperand(mir::MirBlockId block, uint32_t limit, const mir::MirOperand& value,
                     Selection query) {
    if (value.kind() != mir::MirOperandKind::Constant) follow(block, limit, value.place(), query);
  }

  void followValue(mir::MirBlockId block, uint32_t limit, const mir::MirRvalue& value,
                   Selection query) {
    const auto operand = [&](const mir::MirOperand& item) {
      followOperand(block, limit, item, query);
    };
    switch (value.kind()) {
      case mir::MirRvalueKind::Use:
        operand(value.useValue().operand);
        break;
      case mir::MirRvalueKind::Erase:
        operand(value.eraseValue().source);
        break;
      case mir::MirRvalueKind::ErrorUnion:
        if (descend(query, {StepKind::Position, 1})) operand(value.errorUnionValue().payload);
        break;
      case mir::MirRvalueKind::TakeClosureEnvironment:
        follow(block, limit, value.takeClosureEnvironmentValue().source, query);
        break;
      case mir::MirRvalueKind::ExtractField: {
        const auto& extraction = value.extractFieldValue();
        query.path = prepend({StepKind::Position, extraction.fieldIndex}, query.path);
        operand(extraction.source);
        break;
      }
      case mir::MirRvalueKind::NominalAggregate:
      case mir::MirRvalueKind::ArrayAggregate:
      case mir::MirRvalueKind::TupleAggregate:
      case mir::MirRvalueKind::ClosureEnvironment: {
        const bool named = value.kind() == mir::MirRvalueKind::NominalAggregate &&
                           !aggregate_detail::isRuntimeEnumAggregate(value.nominalAggregateValue());
        aggregate_detail::visitAggregateOperands(
            value, [&](const mir::MirOperand& item, uint32_t i) {
              auto child = query;
              const auto field =
                  named ? Step{StepKind::Field, 0, value.nominalAggregateValue().elements[i].field}
                        : Step{StepKind::Position, i};
              if (descend(child, field)) followOperand(block, limit, item, child);
              return true;
            });
        break;
      }
      // A raw pointer carries no safe-reference origin, even when converted
      // from a reference. Operand access is still checked at the cast site.
      case mir::MirRvalueKind::PointerCast:
      case mir::MirRvalueKind::Discriminant:
      case mir::MirRvalueKind::Arithmetic:
      case mir::MirRvalueKind::Comparison:
      case mir::MirRvalueKind::FunctionAddress:
      case mir::MirRvalueKind::GlobalLoad:
      case mir::MirRvalueKind::GlobalAddr:
        break;
    }
  }

  void followBorrow(mir::MirBlockId block, uint32_t ordinal, const mir::MirPlace& source,
                    Selection query) {
    if (query.path && paths[query.path].step.kind == StepKind::Dereference) {
      // Loading a pointee transports the value stored there, not its address.
      query.path = paths[query.path].tail;
      follow(block, ordinal, source, query);
      return;
    }
    const auto projections = source.projections();
    const auto prefix = afterLastDereference(projections);
    if (prefix && trace != LoanTrace::Immediate) {
      const auto path = selectPlace(block, ordinal, projections.slice(0, prefix - 1), 0);
      pending.add(Traversal{block, ordinal, source.local(), {path, 0, true}});
    }
    if (!prefix || trace != LoanTrace::Origin) {
      const MirEventKey issue{{context.function.owner, MirPoint::beforeStatement(block, ordinal)},
                              1};
      if (!origins.contains(issue)) origins.add(issue);
    }
  }

  bool assignment(Traversal& current, uint32_t ordinal,
                  const mir::MirAssignmentStatement& assignment) {
    const auto& destination = assignment.destination;
    const auto projections = destination.projections();
    auto visit = [&](Selection value) {
      followValue(current.block, ordinal, assignment.value, value);
    };
    if (current.local == destination.local() &&
        write(current.selection, selectPlace(current.block, ordinal, projections, 0), false,
              visit)) {
      return true;
    }
    if (!resolveWrites || !afterLastDereference(projections)) return false;

    // Resolve each pointer at its own issue point. Keep field suffixes
    // across reborrows so a store through &mut (*parent).field cannot
    // replace a sibling. Auxiliary pointer walks never start other walks.
    struct Target final {
      mir::MirBlockId block;
      uint32_t limit;
      const mir::MirPlace& place;
      size_t suffix;
      bool weak;
    };
    struct Route final {
      MirEventKey issue;
      size_t suffix;
      bool operator==(const Route&) const noexcept = default;
    };
    zc::Vector<Target> targets;
    zc::Vector<Route> visited;
    targets.add(Target{current.block, ordinal, destination, 0, false});
    while (!targets.empty()) {
      const auto target = targets.back();
      targets.removeLast();
      const auto path = target.place.projections();
      const auto split = afterLastDereference(path);
      if (!split) {
        if (target.place.local() == current.local &&
            write(current.selection, selectPlace(target.block, target.limit, path, target.suffix),
                  target.weak, visit))
          return true;
        continue;
      }
      auto suffix = selectPlace(target.block, target.limit, path.slice(split), target.suffix);
      const bool widened = recursivePath(suffix);
      if (widened) suffix = 0;
      zc::Vector<mir::MirLocalId> inputs;
      LoanTracer pointer(context, LoanTrace::Immediate, inputs, false);
      const auto issues = pointer.fromUse(
          {target.block, target.limit, target.place.local(), zc::none, path.slice(0, split - 1)},
          true);
      for (const auto& issue : issues) {
        const Route route{issue, suffix};
        if (visited.contains(route)) continue;
        visited.add(route);
        const auto& point = issue.location.point.beforeStatementValue();
        const auto& block = context.function.blocks[point.block.ordinal() - 1];
        const auto& source = block.statements[point.ordinal].borrowCreationValue().source;
        targets.add(Target{point.block, point.ordinal, source, suffix,
                           target.weak || widened || issues.size() != 1 || !inputs.empty()});
      }
    }
    return false;
  }

  bool processStatement(Traversal& current, uint32_t ordinal, const mir::MirStatement& statement) {
    switch (statement.kind()) {
      case mir::MirStatementKind::Assign:
        return assignment(current, ordinal, statement.assignmentValue());
      case mir::MirStatementKind::BorrowCreation: {
        const auto& borrow = statement.borrowCreationValue();
        if (borrow.destination.local() != current.local) return false;
        return write(
            current.selection,
            selectPlace(current.block, ordinal, borrow.destination.projections(), 0), false,
            [&](Selection value) { followBorrow(current.block, ordinal, borrow.source, value); });
      }
      case mir::MirStatementKind::StorageLive:
      case mir::MirStatementKind::StorageDead:
        return statement.storageLocal() == current.local;
      case mir::MirStatementKind::Deinitialize: {
        const auto& destination = statement.deinitializeValue().destination;
        return destination.local() == current.local &&
               write(current.selection,
                     selectPlace(current.block, ordinal, destination.projections(), 0), false,
                     [](Selection) {});
      }
      case mir::MirStatementKind::SetDiscriminant:
      case mir::MirStatementKind::UnsafeScopeBoundary:
        return false;
    }
    ZC_UNREACHABLE
  }

  void incoming(Traversal current, mir::MirBlockId predecessor) {
    const auto& block = context.function.blocks[predecessor.ordinal() - 1];
    const auto limit = static_cast<uint32_t>(block.statements.size());
    const auto& end = block.terminator;
    const auto defines = [&](const auto& call, zc::Maybe<BorrowedArgument> argument = zc::none) {
      return call.normalTarget == current.block && call.destination.local() == current.local &&
             write(current.selection,
                   selectPlace(predecessor, limit, call.destination.projections(), 0), false,
                   [&](Selection value) {
                     ZC_IF_SOME(source, argument) {
                       followOperand(predecessor, limit, source.operand, value);
                     }
                   });
    };
    if (end.kind() == mir::MirTerminatorKind::Call) {
      const auto& call = end.callValue();
      if (defines(call, borrowedArgument(call, context.identities, context.evidence))) return;
    } else if (end.kind() == mir::MirTerminatorKind::IndirectCall) {
      const auto& call = end.indirectCallValue();
      if (defines(call, borrowedArgument(call, context.evidence))) return;
    } else if (end.kind() == mir::MirTerminatorKind::CodePointerCall &&
               defines(end.codePointerCallValue())) {
      return;
    }
    pending.add(Traversal{predecessor, limit, current.local, current.selection});
  }

  zc::Vector<MirEventKey> run() {
    zc::Vector<Traversal> visited;
    while (!pending.empty()) {
      auto current = pending.back();
      pending.removeLast();
      if (recursivePath(current.selection.path)) current.selection = {};
      if (visited.contains(current)) continue;
      visited.add(current);
      const auto& block = context.function.blocks[current.block.ordinal() - 1];
      bool defined = false;
      for (auto ordinal = current.limit; ordinal != 0; --ordinal) {
        if (processStatement(current, ordinal - 1, block.statements[ordinal - 1])) {
          defined = true;
          break;
        }
      }
      if (defined) continue;
      if (current.block.ordinal() == 1 &&
          context.function.locals[current.local.ordinal() - 1].kind ==
              mir::MirLocalKind::Parameter) {
        ZC_IF_SOME(inputs, parameters) {
          if ((trace != LoanTrace::Origin || current.selection.reference) &&
              !inputs.contains(current.local)) {
            inputs.add(current.local);
          }
        }
      }
      for (auto predecessor : context.predecessors[current.block.ordinal() - 1]) {
        incoming(current, predecessor);
      }
    }
    return zc::mv(origins);
  }
};

}  // namespace

zc::Vector<MirEventKey> reachingLoans(
    const mir::MirFunction& function, const BlockPredecessors& predecessors, ReferenceUse start,
    const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence, LoanTrace trace,
    ParameterList parameters) {
  LoanTracer tracer({function, predecessors, identities, evidence}, trace, parameters);
  return tracer.fromUse(start);
}

zc::Vector<MirEventKey> storedLoans(
    const mir::MirFunction& function, const BlockPredecessors& predecessors, mir::MirBlockId block,
    uint32_t ordinal, const checker::CheckerIdentityAuthority& identities,
    const interface::borrow_evidence::VerifiedBorrowEvidence& evidence,
    const type::SemanticTypeStore& types, zc::Vector<mir::MirLocalId>& parameters) {
  LoanTracer tracer({function, predecessors, identities, evidence, types}, LoanTrace::Origin,
                    parameters);
  return tracer.fromAssignment(block, ordinal);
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
                place, kind);
      };
      if (statement.kind() == mir::MirStatementKind::BorrowCreation) {
        const auto& source = statement.borrowCreationValue().source;
        if (source.projections().size() != 0) visit(source, 0, UseKind::Lineage);
      } else if (statement.kind() == mir::MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        const auto& rvalue = assign.value;
        if (rvalue.kind() == mir::MirRvalueKind::Discriminant) {
          visit(rvalue.discriminantValue().source, 0, UseKind::Read);
        } else if (rvalue.kind() == mir::MirRvalueKind::TakeClosureEnvironment) {
          // The compiler-owned frame is received through its entry pointer.
          visit(rvalue.takeClosureEnvironmentValue().source, 0, UseKind::Lineage);
        } else {
          zc::Maybe<uint32_t> field;
          if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
            field = rvalue.extractFieldValue().fieldIndex;
          }
          aggregate_detail::visitRvalueOperands(
              rvalue, [&](const mir::MirOperand& value, uint32_t ordinal) {
                if (value.kind() != mir::MirOperandKind::Constant) {
                  visit(value.place(), ordinal,
                        value.kind() == mir::MirOperandKind::Move ? UseKind::Move : UseKind::Read,
                        field);
                }
                return true;
              });
        }
        if (assign.destination.projections().size() != 0) {
          visit(assign.destination, aggregate_detail::assignmentCommitOrdinal(rvalue),
                UseKind::Lineage);
        }
      }
    }
    const auto& end = block.terminator;
    aggregate_detail::visitTerminatorOperands(
        end, [&](const mir::MirOperand& value, uint32_t ordinal) {
          if (value.kind() == mir::MirOperandKind::Constant) return true;
          const auto& place = value.place();
          observe(ReferenceUse{block.id, static_cast<uint32_t>(block.statements.size()),
                               place.local(), zc::none, place.projections()},
                  MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                              ordinal},
                  place, value.kind() == mir::MirOperandKind::Move ? UseKind::Move : UseKind::Read);
          return true;
        });
    if (hasEnvironment && end.kind() == mir::MirTerminatorKind::Call) {
      ZC_IF_SOME(borrow, capture_detail::callEnvironmentBorrow(function, block)) {
        const auto& place = borrow.value.source;
        observe(
            ReferenceUse{block.id, borrow.ordinal, place.local(), zc::none, place.projections()},
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0},
            place, UseKind::Lineage);
      }
    }
  }
}

zc::Vector<LoanUse> loanUses(const mir::MirFunction& function,
                             const BlockPredecessors& predecessors,
                             const checker::CheckerIdentityAuthority& identities,
                             const interface::borrow_evidence::VerifiedBorrowEvidence& evidence) {
  zc::Vector<LoanUse> result;
  visitReferenceUses(function, [&](ReferenceUse source, const MirEventKey& use,
                                   const mir::MirPlace& place, UseKind kind) {
    if (kind == UseKind::Lineage && !afterLastDereference(place.projections()) &&
        use.location.point.kind() == MirPointKind::BeforeStatement) {
      const auto& statement =
          function.blocks[source.block.ordinal() - 1].statements[source.statementLimit];
      if (statement.kind() == mir::MirStatementKind::Assign &&
          use.operandOrdinal ==
              aggregate_detail::assignmentCommitOrdinal(statement.assignmentValue().value)) {
        return;
      }
    }
    LoanTracer tracer({function, predecessors, identities, evidence}, LoanTrace::Ancestry,
                      zc::none);
    for (const auto& origin : tracer.fromUse(source, kind != UseKind::Lineage)) {
      result.add(LoanUse{origin, use});
    }
  });
  return result;
}

}  // namespace zomlang::compiler::ownership::facts::reference_detail
