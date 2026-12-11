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

#include "compiler/ownership/facts/paths.h"

#include "compiler/basic/sort.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/ownership/aggregate-events.h"

namespace zomlang::compiler::ownership::facts {
namespace {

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

template <typename Result>
ir::IrOperationResult<Result> reject(const mir::VerifiedBuiltMir& builtMir,
                                     const checker::CheckerIdentityAuthority& identities,
                                     ir::IrFailureKind kind, uint32_t ordinal) {
  identity::DefId definition;
  if (builtMir.functions().size() != 0) definition = builtMir.functions()[0].owner;
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::ProofValidation,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Move-path failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> noPath;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, ir::IrFailurePhase::ProofValidation, kind,
      ir::IrFailureOwner::definition(definition), zc::mv(noSite), ir::IrFailureDetail::none(),
      zc::mv(noSpan), zc::mv(noPath), ordinal);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
      zc::Vector<identity::IdentityInvariant> failures;
      failures.add(zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
      auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<Result>::identityInvariantRejected(zc::mv(values));
      }
      ZC_UNREACHABLE
    }
    zc::Vector<ir::IrFailureFact> failureFacts;
    failureFacts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto facts = ir::SortedIrInvariantFailureFacts::from(zc::mv(failureFacts));
    ZC_IF_SOME(values, facts) {
      return ir::IrOperationResult<Result>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

bool matchesPlace(const mir::MirFunction& function, const mir::MirPlace& place) {
  if (!place.hasConsistentTypeChain()) return false;
  for (const auto& local : function.locals) {
    if (local.id != place.local() || place.rootType() != local.type) continue;
    for (const auto& projection : place.projections()) {
      if (!projection.isStructurallyValid()) return false;
      if (projection.kind() != mir::MirProjectionKind::Index) continue;
      bool foundIndex = false;
      for (const auto& index : function.locals) {
        if (index.id == projection.indexValue().index) {
          foundIndex = true;
          break;
        }
      }
      if (!foundIndex) return false;
    }
    return place.projections().size() != 0 || place.resultType() == local.type;
  }
  return false;
}

bool validOperand(const mir::MirFunction& function, const mir::MirOperand& operand) {
  if (operand.kind() == mir::MirOperandKind::Constant) return true;
  return matchesPlace(function, operand.place());
}

bool validRvalue(const mir::MirFunction& function, const mir::MirRvalue& rvalue) {
  if (rvalue.kind() == mir::MirRvalueKind::Use) {
    return validOperand(function, rvalue.useValue().operand);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Comparison) {
    const auto& comparison = rvalue.comparisonValue();
    return validOperand(function, comparison.left) && validOperand(function, comparison.right);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Arithmetic) {
    const auto& arithmetic = rvalue.arithmeticValue();
    return validOperand(function, arithmetic.left) && validOperand(function, arithmetic.right);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Erase) {
    return validOperand(function, rvalue.eraseValue().source);
  }
  if (rvalue.kind() == mir::MirRvalueKind::ErrorUnion) {
    const auto& errorUnion = rvalue.errorUnionValue();
    if (!errorUnion.unionType.isValid() || !errorUnion.successType.isValid() ||
        !errorUnion.residualType.isValid() || errorUnion.tag > 1) {
      return false;
    }
    return validOperand(function, errorUnion.payload);
  }
  if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
    const auto& extract = rvalue.extractFieldValue();
    return extract.resultType.isValid() && validOperand(function, extract.source);
  }
  if (rvalue.kind() == mir::MirRvalueKind::Discriminant) {
    const auto& tag = rvalue.discriminantValue();
    return tag.resultType.isValid() && matchesPlace(function, tag.source);
  }
  if (rvalue.kind() == mir::MirRvalueKind::FunctionAddress) {
    // A code pointer references no owned local; only the target identity and
    // result type must be valid.
    return rvalue.functionAddressValue().function.isValid() &&
           rvalue.functionAddressValue().resultType.isValid();
  }
  if (rvalue.kind() == mir::MirRvalueKind::TakeClosureEnvironment) {
    return matchesPlace(function, rvalue.takeClosureEnvironmentValue().source);
  }
  if (rvalue.kind() == mir::MirRvalueKind::ClosureEnvironment) {
    const auto& environment = rvalue.closureEnvironmentValue();
    return environment.closure.isValid() && environment.resultType.isValid() &&
           aggregate_detail::visitAggregateOperands(rvalue,
                                                    [&](const mir::MirOperand& operand, uint32_t) {
                                                      return validOperand(function, operand);
                                                    });
  }
  if (rvalue.kind() == mir::MirRvalueKind::TupleAggregate ||
      rvalue.kind() == mir::MirRvalueKind::ArrayAggregate) {
    const auto type = rvalue.kind() == mir::MirRvalueKind::TupleAggregate
                          ? rvalue.tupleAggregateValue().type
                          : rvalue.arrayAggregateValue().type;
    if (!type.isValid()) return false;
    return aggregate_detail::visitAggregateOperands(
        rvalue,
        [&](const mir::MirOperand& operand, uint32_t) { return validOperand(function, operand); });
  }
  const auto& aggregate = rvalue.nominalAggregateValue();
  if (!aggregate.definition.isValid() || !aggregate.type.isValid()) return false;
  for (const auto& element : aggregate.elements) {
    if (!element.field.isValid() || !validOperand(function, element.operand)) { return false; }
  }
  return true;
}

bool sameProjection(const mir::MirProjection& left, const mir::MirProjection& right) {
  if (left.kind() != right.kind() || left.inputType() != right.inputType() ||
      left.resultType() != right.resultType()) {
    return false;
  }
  switch (left.kind()) {
    case mir::MirProjectionKind::Field:
      return left.fieldValue().field == right.fieldValue().field;
    case mir::MirProjectionKind::Index:
      return left.indexValue().index == right.indexValue().index;
    case mir::MirProjectionKind::Dereference:
      return true;
    case mir::MirProjectionKind::Downcast:
      return left.downcastValue().variant == right.downcastValue().variant;
    case mir::MirProjectionKind::PositionalField:
      return left.positionalFieldValue() == right.positionalFieldValue();
    case mir::MirProjectionKind::Subslice:
      return left.subsliceValue().first == right.subsliceValue().first &&
             left.subsliceValue().pastLast == right.subsliceValue().pastLast;
  }
  return false;
}

/// \brief Returns whether two non-identical projections at one prefix position overlap.
///
/// Callers skip identical projections first so the shared prefix keeps walking.
bool projectionsConflict(const mir::MirProjection& first,
                         const mir::MirProjection& second) noexcept {
  // Distinct sibling fields of one aggregate are disjoint.
  if (first.kind() == mir::MirProjectionKind::Field &&
      second.kind() == mir::MirProjectionKind::Field) {
    return false;
  }

  if (first.kind() == mir::MirProjectionKind::PositionalField &&
      second.kind() == mir::MirProjectionKind::PositionalField) {
    const auto& left = first.positionalFieldValue();
    const auto& right = second.positionalFieldValue();
    return left.variant == right.variant && left.index == right.index;
  }
  // Downcasts to distinct variants of one enum are disjoint.
  if (first.kind() == mir::MirProjectionKind::Downcast &&
      second.kind() == mir::MirProjectionKind::Downcast) {
    return false;
  }
  // Subslices conflict exactly when their half-open ranges overlap.
  if (first.kind() == mir::MirProjectionKind::Subslice &&
      second.kind() == mir::MirProjectionKind::Subslice) {
    const auto overlapStart = zc::max(first.subsliceValue().first, second.subsliceValue().first);
    const auto overlapEnd =
        zc::min(first.subsliceValue().pastLast, second.subsliceValue().pastLast);
    return overlapStart < overlapEnd;
  }
  // Indices may alias, dereferences may alias, and every mixed-kind pair
  // (including Field vs Subslice) potentially overlaps.
  return true;
}

bool samePlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  if (left.local() != right.local() || left.rootType() != right.rootType() ||
      left.resultType() != right.resultType() ||
      left.projections().size() != right.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < left.projections().size(); ++index) {
    if (!sameProjection(left.projections()[index], right.projections()[index])) return false;
  }
  return true;
}

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = zc::min(left.size(), right.size());
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

struct ProjectionOrderKey final {
  mir::MirProjectionKind kind;
  uint32_t first = 0;
  uint32_t second = 0;
  zc::Array<uint8_t> definitionKey;
};

zc::Maybe<ProjectionOrderKey> projectionOrderKey(
    const mir::MirProjection& projection, const checker::CheckerIdentityAuthority& identities) {
  const auto kind = projection.kind();
  switch (kind) {
    case mir::MirProjectionKind::Field:
    case mir::MirProjectionKind::Downcast: {
      const auto id = kind == mir::MirProjectionKind::Field ? projection.fieldValue().field
                                                            : projection.downcastValue().variant;
      ZC_IF_SOME(definition, identities.definition(id)) {
        return ProjectionOrderKey{kind, 0, 0, definition.key().encode()};
      }
      return zc::none;
    }
    case mir::MirProjectionKind::Index:
      return ProjectionOrderKey{kind, projection.indexValue().index.ordinal(), 0, {}};
    case mir::MirProjectionKind::Dereference:
      return ProjectionOrderKey{kind, 0, 0, {}};
    case mir::MirProjectionKind::PositionalField: {
      const auto& field = projection.positionalFieldValue();
      if (!field.variant.isValid()) return ProjectionOrderKey{kind, field.index, 0, {}};
      ZC_IF_SOME(definition, identities.definition(field.variant)) {
        return ProjectionOrderKey{kind, field.index, 0, definition.key().encode()};
      }
      return zc::none;
    }
    case mir::MirProjectionKind::Subslice:
      return ProjectionOrderKey{
          kind, projection.subsliceValue().first, projection.subsliceValue().pastLast, {}};
  }
  ZC_UNREACHABLE
}

int compareProjectionKey(const ProjectionOrderKey& left, const ProjectionOrderKey& right) {
  if (left.kind != right.kind) return left.kind < right.kind ? -1 : 1;
  if (left.first != right.first) return left.first < right.first ? -1 : 1;
  if (left.second != right.second) return left.second < right.second ? -1 : 1;
  if (left.definitionKey.asPtr() == right.definitionKey.asPtr()) return 0;
  return lessBytes(left.definitionKey.asPtr(), right.definitionKey.asPtr()) ? -1 : 1;
}

bool sortFacts(zc::Vector<MovePathFact>& facts,
               const checker::CheckerIdentityAuthority& identities) {
  if (facts.size() < 2) return true;
  struct Entry final {
    size_t index;
    uint32_t localOrdinal;
    zc::Vector<ProjectionOrderKey> projections;
  };

  zc::Vector<Entry> order(facts.size());
  for (size_t index = 0; index < facts.size(); ++index) {
    const auto& key = facts[index].key;
    if (key.owner != facts[0].key.owner) return false;
    Entry entry{index, key.place.local().ordinal(), {}};
    for (const auto& projection : key.place.projections()) {
      auto sortKey = projectionOrderKey(projection, identities);
      if (sortKey == zc::none) return false;
      entry.projections.add(zc::mv(ZC_ASSERT_NONNULL(sortKey)));
    }
    order.add(zc::mv(entry));
  }
  basic::stableSort(order.asPtr(), [](const Entry& left, const Entry& right) {
    if (left.localOrdinal != right.localOrdinal) return left.localOrdinal < right.localOrdinal;
    const auto shared = zc::min(left.projections.size(), right.projections.size());
    for (size_t index = 0; index < shared; ++index) {
      const auto comparison =
          compareProjectionKey(left.projections[index], right.projections[index]);
      if (comparison != 0) return comparison < 0;
    }
    return left.projections.size() < right.projections.size();
  });

  // Every common canonical prefix occupies one contiguous range after sorting.
  // Two paths sharing that prefix must describe it with the same identity and types.
  for (size_t index = 1; index < order.size(); ++index) {
    const auto& left = order[index - 1];
    const auto& right = order[index];
    if (left.localOrdinal != right.localOrdinal) continue;
    const auto shared = zc::min(left.projections.size(), right.projections.size());
    for (size_t ordinal = 0; ordinal < shared; ++ordinal) {
      if (compareProjectionKey(left.projections[ordinal], right.projections[ordinal]) != 0) break;
      if (!sameProjection(facts[left.index].key.place.projections()[ordinal],
                          facts[right.index].key.place.projections()[ordinal])) {
        return false;
      }
    }
  }

  zc::Vector<MovePathFact> sorted(facts.size());
  for (const auto& entry : order) { sorted.add(zc::mv(facts[entry.index])); }
  facts = zc::mv(sorted);
  return true;
}

bool validateFunction(const mir::MirFunction& function);

bool appendPlace(zc::Vector<mir::MirPlace>& paths, const mir::MirPlace& place) {
  if (!place.hasConsistentTypeChain()) return false;
  for (const auto& projection : place.projections()) {
    if (!projection.isStructurallyValid()) return false;
  }
  for (size_t length = 0; length <= place.projections().size(); ++length) {
    zc::Vector<mir::MirProjection> projections;
    for (size_t index = 0; index < length; ++index) {
      projections.add(place.projections()[index].clone());
    }
    const auto resultType =
        length == 0 ? place.rootType() : place.projections()[length - 1].resultType();
    auto prefix = mir::MirPlace(place.local(), place.rootType(), zc::mv(projections), resultType);
    bool found = false;
    for (const auto& existing : paths) {
      if (samePlace(existing, prefix)) {
        found = true;
        break;
      }
    }
    if (!found) paths.add(zc::mv(prefix));
  }
  return true;
}

zc::Maybe<MovePathKey> cloneKey(const MovePathKey& key) {
  return MovePathKey{key.owner, key.place.clone()};
}

zc::Maybe<MovePathFunction> deriveFunction(const mir::MirFunction& function,
                                           const FunctionEventOverlay& overlay,
                                           const checker::CheckerIdentityAuthority& identities) {
  if (!validateFunction(function)) return zc::none;
  zc::Vector<mir::MirPlace> paths;
  for (const auto& local : function.locals) {
    zc::Vector<mir::MirProjection> projections;
    if (!appendPlace(paths, mir::MirPlace(local.id, local.type, zc::mv(projections), local.type))) {
      return zc::none;
    }
  }
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      switch (statement.kind()) {
        case mir::MirStatementKind::Assign: {
          const auto& assignment = statement.assignmentValue();
          if (!appendPlace(paths, assignment.destination)) return zc::none;
          const auto appendOperand = [&](const mir::MirOperand& operand) {
            return operand.kind() == mir::MirOperandKind::Constant ||
                   appendPlace(paths, operand.place());
          };
          const auto& value = assignment.value;
          if (value.kind() == mir::MirRvalueKind::Use) {
            if (!appendOperand(value.useValue().operand)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::Erase) {
            if (!appendOperand(value.eraseValue().source)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::Comparison) {
            const auto& binary = value.comparisonValue();
            if (!appendOperand(binary.left) || !appendOperand(binary.right)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::Arithmetic) {
            const auto& binary = value.arithmeticValue();
            if (!appendOperand(binary.left) || !appendOperand(binary.right)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::ExtractField) {
            if (!appendOperand(value.extractFieldValue().source)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::Discriminant) {
            if (!appendPlace(paths, value.discriminantValue().source)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::TakeClosureEnvironment) {
            if (!appendPlace(paths, value.takeClosureEnvironmentValue().source)) return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::ErrorUnion) {
            if (!appendOperand(value.errorUnionValue().payload)) return zc::none;
          } else if (aggregate_detail::aggregateOperandCount(value) != zc::none) {
            // Tuple positions and enum payload positions have no nominal field identity.
            if (!aggregate_detail::visitAggregateOperands(
                    value, [&](const mir::MirOperand& operand, uint32_t) {
                      return appendOperand(operand);
                    }))
              return zc::none;
          } else if (value.kind() == mir::MirRvalueKind::NominalAggregate) {
            const auto& aggregate = value.nominalAggregateValue();
            // Only create field-projection paths when the aggregate has
            // non-constant (Move) operands. All-constant aggregates are
            // fully handled by the existing path set and do not need
            // component places for drop planning.
            bool hasMoveOperand = false;
            for (const auto& element : aggregate.elements) {
              if (element.operand.kind() != mir::MirOperandKind::Constant) {
                hasMoveOperand = true;
                break;
              }
            }
            if (hasMoveOperand) {
              for (const auto& element : aggregate.elements) {
                identity::SemanticTypeId fieldType;
                if (element.operand.kind() == mir::MirOperandKind::Constant) {
                  fieldType = element.operand.constantValue().type;
                } else {
                  fieldType = element.operand.place().resultType();
                }
                zc::Vector<mir::MirProjection> fieldProjections;
                for (const auto& proj : assignment.destination.projections()) {
                  fieldProjections.add(proj.clone());
                }
                fieldProjections.add(mir::MirProjection::field(
                    element.field, assignment.destination.resultType(), fieldType));
                auto fieldPlace =
                    mir::MirPlace(assignment.destination.local(), assignment.destination.rootType(),
                                  zc::mv(fieldProjections), fieldType);
                if (!appendPlace(paths, fieldPlace) || !appendOperand(element.operand)) {
                  return zc::none;
                }
              }
            }
          }
          break;
        }
        case mir::MirStatementKind::StorageLive:
        case mir::MirStatementKind::StorageDead:
          break;
        case mir::MirStatementKind::BorrowCreation: {
          const auto& borrow = statement.borrowCreationValue();
          if (!appendPlace(paths, borrow.destination) || !appendPlace(paths, borrow.source)) {
            return zc::none;
          }
          break;
        }
        case mir::MirStatementKind::SetDiscriminant:
          if (!appendPlace(paths, statement.setDiscriminantValue().destination)) return zc::none;
          break;
        case mir::MirStatementKind::Deinitialize:
          if (!appendPlace(paths, statement.deinitializeValue().destination)) return zc::none;
          break;
        case mir::MirStatementKind::UnsafeScopeBoundary:
          break;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
      ZC_IF_SOME(operand, block.terminator.returnValue().value) {
        if (operand.kind() != mir::MirOperandKind::Constant &&
            !appendPlace(paths, operand.place())) {
          return zc::none;
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
      const auto& call = block.terminator.callValue();
      if (!appendPlace(paths, call.destination)) return zc::none;
      for (const auto& argument : call.arguments) {
        if (argument.kind() != mir::MirOperandKind::Constant &&
            !appendPlace(paths, argument.place())) {
          return zc::none;
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
      const auto& call = block.terminator.indirectCallValue();
      if (!appendPlace(paths, call.destination)) return zc::none;
      if (call.receiver.kind() != mir::MirOperandKind::Constant &&
          !appendPlace(paths, call.receiver.place())) {
        return zc::none;
      }
      for (const auto& argument : call.arguments) {
        if (argument.kind() != mir::MirOperandKind::Constant &&
            !appendPlace(paths, argument.place())) {
          return zc::none;
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
      const auto& call = block.terminator.codePointerCallValue();
      if (!appendPlace(paths, call.destination)) return zc::none;
      if (call.function.kind() != mir::MirOperandKind::Constant &&
          !appendPlace(paths, call.function.place())) {
        return zc::none;
      }
      for (const auto& argument : call.arguments) {
        if (argument.kind() != mir::MirOperandKind::Constant &&
            !appendPlace(paths, argument.place())) {
          return zc::none;
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
      const auto& spawn = block.terminator.taskSpawnValue();
      if (!appendPlace(paths, spawn.destination)) return zc::none;
      if (spawn.argument.kind() != mir::MirOperandKind::Constant &&
          !appendPlace(paths, spawn.argument.place())) {
        return zc::none;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
      const auto& join = block.terminator.taskJoinValue();
      if (!appendPlace(paths, join.destination)) return zc::none;
      if (join.handle.kind() != mir::MirOperandKind::Constant &&
          !appendPlace(paths, join.handle.place())) {
        return zc::none;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
      const auto& discriminant = block.terminator.switchIntValue().discriminant;
      if (discriminant.kind() != mir::MirOperandKind::Constant &&
          !appendPlace(paths, discriminant.place())) {
        return zc::none;
      }
    }
  }

  for (const auto& plan : overlay.logicalDropPlans) {
    const auto& point = plan.initialization.location.point;
    if (point.kind() != MirPointKind::Entry) {
      if (point.kind() != MirPointKind::BeforeStatement) continue;
      const auto& site = point.beforeStatementValue();
      const auto& statement = function.blocks[site.block.ordinal() - 1].statements[site.ordinal];
      if (statement.kind() != mir::MirStatementKind::Assign ||
          !aggregate_detail::isClosureEnvironmentAssignment(statement.assignmentValue().value)) {
        continue;
      }
    }
    for (const auto& component : plan.components) {
      if (!appendPlace(paths, component.place)) return zc::none;
    }
  }

  zc::Vector<MovePathFact> facts;
  for (const auto& path : paths) {
    zc::Maybe<MovePathKey> parent;
    if (path.projections().size() != 0) {
      zc::Vector<mir::MirProjection> parentProjections;
      for (size_t index = 0; index + 1 < path.projections().size(); ++index) {
        parentProjections.add(path.projections()[index].clone());
      }
      const auto parentType = path.projections().size() == 1
                                  ? path.rootType()
                                  : path.projections()[path.projections().size() - 2].resultType();
      auto parentPlace =
          mir::MirPlace(path.local(), path.rootType(), zc::mv(parentProjections), parentType);
      bool foundRoot = false;
      for (const auto& candidate : paths) {
        if (samePlace(candidate, parentPlace)) {
          foundRoot = true;
          break;
        }
      }
      if (!foundRoot) return zc::none;
      parent = MovePathKey{function.owner, zc::mv(parentPlace)};
    }
    facts.add(MovePathFact{MovePathKey{function.owner, path.clone()}, zc::mv(parent)});
  }
  if (!sortFacts(facts, identities)) return zc::none;
  zc::Vector<MovePathPair> pairs;
  for (size_t first = 0; first < facts.size(); ++first) {
    for (size_t second = first + 1; second < facts.size(); ++second) {
      if (!placesConflict(facts[first].key.place, facts[second].key.place)) continue;
      auto firstKey = cloneKey(facts[first].key);
      auto secondKey = cloneKey(facts[second].key);
      ZC_IF_SOME(firstValue, firstKey) {
        ZC_IF_SOME(secondValue, secondKey) {
          pairs.add(MovePathPair{zc::mv(firstValue), zc::mv(secondValue)});
        }
      }
    }
  }
  return MovePathFunction{function.owner, zc::mv(facts), zc::mv(pairs)};
}

bool validateFunction(const mir::MirFunction& function) {
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      switch (statement.kind()) {
        case mir::MirStatementKind::Assign: {
          const auto& assignment = statement.assignmentValue();
          if (!matchesPlace(function, assignment.destination) ||
              !validRvalue(function, assignment.value)) {
            return false;
          }
          break;
        }
        case mir::MirStatementKind::StorageLive:
        case mir::MirStatementKind::StorageDead:
          break;
        case mir::MirStatementKind::BorrowCreation: {
          const auto& borrow = statement.borrowCreationValue();
          if (!matchesPlace(function, borrow.destination) ||
              !matchesPlace(function, borrow.source)) {
            return false;
          }
          break;
        }
        case mir::MirStatementKind::SetDiscriminant:
          if (!matchesPlace(function, statement.setDiscriminantValue().destination)) return false;
          break;
        case mir::MirStatementKind::Deinitialize:
          if (!matchesPlace(function, statement.deinitializeValue().destination)) return false;
          break;
        case mir::MirStatementKind::UnsafeScopeBoundary:
          break;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
      ZC_IF_SOME(value, block.terminator.returnValue().value) {
        if (!validOperand(function, value)) return false;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
      const auto& call = block.terminator.callValue();
      if (!matchesPlace(function, call.destination)) return false;
      for (const auto& argument : call.arguments) {
        if (!validOperand(function, argument)) return false;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
      const auto& call = block.terminator.indirectCallValue();
      if (!matchesPlace(function, call.destination)) return false;
      if (!validOperand(function, call.receiver)) return false;
      for (const auto& argument : call.arguments) {
        if (!validOperand(function, argument)) return false;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
      const auto& call = block.terminator.codePointerCallValue();
      if (!matchesPlace(function, call.destination)) return false;
      if (!validOperand(function, call.function)) return false;
      for (const auto& argument : call.arguments) {
        if (!validOperand(function, argument)) return false;
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
      const auto& spawn = block.terminator.taskSpawnValue();
      if (!matchesPlace(function, spawn.destination)) return false;
      if (!validOperand(function, spawn.argument)) return false;
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
      const auto& join = block.terminator.taskJoinValue();
      if (!matchesPlace(function, join.destination)) return false;
      if (!validOperand(function, join.handle)) return false;
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
      if (!validOperand(function, block.terminator.switchIntValue().discriminant)) return false;
    }
  }
  return true;
}

zc::Maybe<zc::Vector<MovePathFunction>> derive(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay,
    const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<MovePathFunction> functions;
  for (const auto& function : builtMir.functions()) {
    if (!mir::isOwnershipAnalyzedFunction(function)) continue;
    zc::Maybe<const FunctionEventOverlay&> functionOverlay;
    for (const auto& events : overlay.functions()) {
      if (events.owner == function.owner) functionOverlay = events;
    }
    if (functionOverlay == zc::none) return zc::none;
    auto paths = deriveFunction(function, ZC_ASSERT_NONNULL(functionOverlay), identities);
    if (paths == zc::none) return zc::none;
    ZC_IF_SOME(value, paths) { functions.add(zc::mv(value)); }
  }
  return functions;
}

bool inputsMatch(const mir::VerifiedBuiltMir& builtMir,
                 const VerifiedOwnershipEventOverlay& overlay) {
  return overlay.semanticContext() == builtMir.semanticContext() &&
         overlay.module() == builtMir.module() &&
         overlay.contextFingerprint().digest() == builtMir.contextFingerprint().digest() &&
         overlay.builtRevision().digest() == builtMir.revision().digest();
}

}  // namespace

bool placesConflict(const mir::MirPlace& first, const mir::MirPlace& second) noexcept {
  if (first.local() != second.local()) return false;
  const auto shared = zc::min(first.projections().size(), second.projections().size());
  for (size_t index = 0; index < shared; ++index) {
    const auto& firstProjection = first.projections()[index];
    const auto& secondProjection = second.projections()[index];
    if (sameProjection(firstProjection, secondProjection)) continue;
    return projectionsConflict(firstProjection, secondProjection);
  }
  // One place is a projection prefix of the other, so the ancestor contains
  // the descendant.
  return true;
}

struct VerifiedMovePaths::Impl final {
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  mir::MirRevisionId builtRevision;
  EventOverlayRevision overlayRevision;
  zc::Vector<MovePathFunction> functions;
};

VerifiedMovePaths::VerifiedMovePaths(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedMovePaths::~VerifiedMovePaths() noexcept(false) = default;
VerifiedMovePaths::VerifiedMovePaths(VerifiedMovePaths&&) noexcept = default;
VerifiedMovePaths& VerifiedMovePaths::operator=(VerifiedMovePaths&&) noexcept = default;
identity::SemanticContextBrand VerifiedMovePaths::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedMovePaths::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedMovePaths::module() const noexcept { return impl->module; }
const mir::MirRevisionId& VerifiedMovePaths::builtRevision() const noexcept {
  return impl->builtRevision;
}
const EventOverlayRevision& VerifiedMovePaths::overlayRevision() const noexcept {
  return impl->overlayRevision;
}
zc::ArrayPtr<const MovePathFunction> VerifiedMovePaths::functions() const noexcept {
  return impl->functions;
}

bool VerifiedMovePaths::conflicts(const MovePathKey& first,
                                  const MovePathKey& second) const noexcept {
  if (first.owner != second.owner) return false;
  for (const auto& function : impl->functions) {
    if (function.owner != first.owner) continue;
    bool hasFirst = false;
    bool hasSecond = false;
    for (const auto& fact : function.facts) {
      if (samePlace(fact.key.place, first.place)) hasFirst = true;
      if (samePlace(fact.key.place, second.place)) hasSecond = true;
    }
    if (!hasFirst || !hasSecond) return false;
    if (samePlace(first.place, second.place)) return true;
    for (const auto& pair : function.conflicts) {
      if ((samePlace(pair.first.place, first.place) &&
           samePlace(pair.second.place, second.place)) ||
          (samePlace(pair.first.place, second.place) &&
           samePlace(pair.second.place, first.place))) {
        return true;
      }
    }
    return false;
  }
  return false;
}

ir::IrOperationResult<VerifiedMovePaths> MovePathBuilder::build(
    const mir::VerifiedBuiltMir& builtMir, const VerifiedOwnershipEventOverlay& overlay) {
  const auto identities = builtMir.retainIdentityAuthority();
  if (!inputsMatch(builtMir, overlay)) {
    return reject<VerifiedMovePaths>(builtMir, identities, ir::IrFailureKind::InputRevisionMismatch,
                                     0);
  }
  auto functions = derive(builtMir, overlay, identities);
  if (functions == zc::none) {
    return reject<VerifiedMovePaths>(builtMir, identities, ir::IrFailureKind::InvalidOwnershipProof,
                                     1);
  }
  ZC_IF_SOME(value, functions) {
    return ir::IrOperationResult<VerifiedMovePaths>::verified(
        VerifiedMovePaths(zc::heap<VerifiedMovePaths::Impl>(VerifiedMovePaths::Impl{
            builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
            builtMir.revision(), overlay.revision(), zc::mv(value)})));
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::ownership::facts
