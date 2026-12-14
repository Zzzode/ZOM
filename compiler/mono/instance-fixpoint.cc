// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mono/instance-fixpoint.h"

#include "compiler/basic/sort.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/ir/instance-identity.h"
#include "compiler/mono/instance-cloner.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/debug.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mono {
namespace {

using checker::checked::CanonicalSubstitutionId;
using checker::checked::SubstitutionData;
using checker::checked::WitnessArgumentsId;
using identity::DefId;
using ir::CompactSpan;
using ir::InstanceId;
using mir::MirFunction;
using type::SemanticTypeLookup;
using type::SemanticTypeStore;
using type::semantic::PrimitiveKind;
using type::semantic::TypeDataTag;
using type::semantic::TypeParameterTypeData;
using type::semantic::TypeSubstitution;

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) { return left[index] < right[index]; }
  }
  return left.size() < right.size();
}

bool hasKey(zc::ArrayPtr<const identity::GenericParameterKey> keys,
            const identity::GenericParameterKey& candidate) {
  for (const auto& key : keys) {
    if (key == candidate) { return true; }
  }
  return false;
}

/// \brief Demand record queued for fixpoint expansion with its expansion chain.
struct PendingDemand final {
  InstanceId instance;
  CompactSpan span;
  zc::Vector<InstanceId> chain;
};

struct FixpointState final {
  const MonoEvidenceProvider& provider;
  SemanticTypeStore& semanticTypes;
  uint64_t instanceBudget;
  uint64_t substitutionNodeBudget;
  uint64_t substitutedNodeCount = 0;
  zc::Vector<MonoRawInstance> collected;
  zc::HashSet<InstanceId> seen;

  explicit FixpointState(const MonoEvidenceProvider& provider, SemanticTypeStore& semanticTypes,
                         uint64_t instanceBudget, uint64_t substitutionNodeBudget)
      : provider(provider),
        semanticTypes(semanticTypes),
        instanceBudget(instanceBudget),
        substitutionNodeBudget(substitutionNodeBudget) {}

  /// \brief Finds the current expansion-chain member with the same definition.
  zc::Maybe<size_t> chainIndexOf(DefId definition,
                                 zc::ArrayPtr<const InstanceId> chain) const noexcept {
    for (size_t index = 0; index < chain.size(); ++index) {
      if (chain[index].definition() == definition) { return index; }
    }
    return zc::none;
  }

  zc::Vector<TypeSubstitution> buildMapping(const SubstitutionData& data) const {
    zc::Vector<TypeSubstitution> mapping;
    ZC_IREQUIRE(data.parameters.size() == data.arguments.size(),
                "verified substitution record must pair every parameter with an argument");
    for (size_t index = 0; index < data.parameters.size(); ++index) {
      mapping.add(TypeSubstitution{data.parameters[index].clone(), data.arguments[index]});
    }
    return mapping;
  }

  /// \brief Produces the canonical instance identity frame for one edge.
  zc::Maybe<zc::Array<uint8_t>> frameFor(const InstanceId& instance) const {
    auto definitionKey = provider.definitionKey(instance.definition());
    auto substitution = provider.substitutionRecord(instance.substitution());
    auto witness = provider.witnessRecord(instance.witnesses());
    if (definitionKey == zc::none || substitution == zc::none || witness == zc::none) {
      return zc::none;
    }
    return ir::encodeInstanceIdentity(ZC_ASSERT_NONNULL(definitionKey).asPtr(),
                                      ZC_ASSERT_NONNULL(substitution), ZC_ASSERT_NONNULL(witness));
  }
};

/// \brief Scans one body for Instance edges and appends demands in CFG order.
void collectEdges(const MirFunction& function, zc::Vector<PendingDemand>& demands,
                  zc::ArrayPtr<const InstanceId> chain) {
  for (const auto& block : function.blocks) {
    if (block.terminator.kind() != mir::MirTerminatorKind::Call) { continue; }
    const auto& call = block.terminator.callValue();
    if (call.callee.kind() != mir::MirCallableIdentityKind::Instance) { continue; }
    zc::Vector<InstanceId> nextChain;
    for (const auto& item : chain) { nextChain.add(item); }
    demands.add(PendingDemand{call.callee.instanceValue(), block.terminator.sourceSpan(),
                              zc::mv(nextChain)});
  }
}

/// \brief Expands one demanded instance: guards, clones, and substitutes.
///
/// The result is one of: a queued raw instance index, a typed failure, or a
/// "shared existing instance" skip signalled by returning zc::none with
/// sharedExisting set.
struct DemandOutcome final {
  zc::Maybe<MonoCycleError> cycle;
  zc::Maybe<MonoBudgetError> budget;
  zc::Maybe<MonoUnresolvedEdgeError> unresolved;
  bool sharedExisting = false;
};

DemandOutcome demand(PendingDemand&& demand, FixpointState& state,
                     zc::Vector<PendingDemand>& queue) {
  DemandOutcome outcome;
  if (state.seen.contains(demand.instance)) {
    outcome.sharedExisting = true;
    return outcome;
  }
  ZC_IF_SOME(chainPosition, state.chainIndexOf(demand.instance.definition(), demand.chain)) {
    // The head definition repeats through a strictly nested instantiation.
    zc::Vector<InstanceId> errorChain;
    for (size_t index = chainPosition; index < demand.chain.size(); ++index) {
      errorChain.add(demand.chain[index]);
    }
    errorChain.add(demand.instance);
    outcome.cycle = MonoCycleError{demand.chain[chainPosition], zc::mv(errorChain), demand.span};
    return outcome;
  }
  if (state.collected.size() + 1 > state.instanceBudget) {
    zc::Vector<InstanceId> chain;
    for (const auto& item : demand.chain) { chain.add(item); }
    chain.add(demand.instance);
    outcome.budget = MonoBudgetError{demand.instance,
                                     zc::mv(chain),
                                     state.collected.size() + 1,
                                     state.substitutedNodeCount,
                                     state.instanceBudget,
                                     state.substitutionNodeBudget,
                                     demand.span};
    return outcome;
  }
  auto templateFunction = state.provider.templateFor(demand.instance.definition());
  auto keys = state.provider.genericParameterKeys(demand.instance.definition());
  auto data = state.provider.substitution(demand.instance.substitution());
  auto frame = state.frameFor(demand.instance);
  if (templateFunction == zc::none || keys == zc::none || data == zc::none || frame == zc::none) {
    outcome.unresolved = MonoUnresolvedEdgeError{demand.instance, demand.span};
    return outcome;
  }
  auto body = cloneTemplateFunction(ZC_ASSERT_NONNULL(templateFunction));
  auto mapping = state.buildMapping(ZC_ASSERT_NONNULL(data));
  uint64_t bodyNodes = 0;
  auto substitutionFailure =
      substituteFunctionTypes(body, mapping.asPtr(), state.semanticTypes, bodyNodes);
  if (substitutionFailure != zc::none) {
    outcome.unresolved = MonoUnresolvedEdgeError{demand.instance, demand.span};
    return outcome;
  }
  state.substitutedNodeCount += bodyNodes;
  if (state.substitutedNodeCount > state.substitutionNodeBudget) {
    zc::Vector<InstanceId> chain;
    for (const auto& item : demand.chain) { chain.add(item); }
    chain.add(demand.instance);
    outcome.budget = MonoBudgetError{demand.instance,
                                     zc::mv(chain),
                                     state.collected.size() + 1,
                                     state.substitutedNodeCount,
                                     state.instanceBudget,
                                     state.substitutionNodeBudget,
                                     demand.span};
    return outcome;
  }
  state.seen.insert(demand.instance);
  state.collected.add(MonoRawInstance{demand.instance, zc::mv(body),
                                      zc::mv(ZC_ASSERT_NONNULL(frame)), demand.span, bodyNodes});
  zc::Vector<InstanceId> nextChain;
  for (const auto& item : demand.chain) { nextChain.add(item); }
  nextChain.add(demand.instance);
  collectEdges(state.collected[state.collected.size() - 1].body, queue, nextChain.asPtr());
  return outcome;
}

}  // namespace

MonoFixpointResult collectInstances(zc::ArrayPtr<const MirFunction* const> roots,
                                    const MonoEvidenceProvider& provider,
                                    SemanticTypeStore& semanticTypes, uint64_t instanceBudget,
                                    uint64_t substitutionNodeBudget) {
  FixpointState state(provider, semanticTypes, instanceBudget, substitutionNodeBudget);
  zc::Vector<PendingDemand> queue;
  zc::ArrayPtr<const InstanceId> emptyChain;
  for (const auto* root : roots) { collectEdges(*root, queue, emptyChain); }
  size_t head = 0;
  while (head < queue.size()) {
    auto pending = zc::mv(queue[head]);
    ++head;
    auto outcome = demand(zc::mv(pending), state, queue);
    ZC_IF_SOME(cycle, outcome.cycle) { return zc::mv(cycle); }
    ZC_IF_SOME(budget, outcome.budget) { return zc::mv(budget); }
    ZC_IF_SOME(unresolved, outcome.unresolved) { return zc::mv(unresolved); }
  }
  return zc::mv(state.collected);
}

void sortInstancesByIdentity(zc::Vector<MonoRawInstance>& instances) noexcept {
  basic::stableSort(instances.asPtr(), [&](const auto& left, const auto& right) {
    return lessBytes(left.identityFrame.asPtr(), right.identityFrame.asPtr());
  });
}

bool instancesAreFrameSorted(zc::ArrayPtr<const MonoRawInstance> instances) noexcept {
  for (size_t index = 1; index < instances.size(); ++index) {
    if (lessBytes(instances[index].identityFrame.asPtr(),
                  instances[index - 1].identityFrame.asPtr())) {
      return false;
    }
  }
  return true;
}

namespace {

/// \brief Which receiver-derived carrier a type slot may name.
enum class ReceiverSlotPolicy : uint8_t {
  /// \brief No receiver carrier is admitted; only scalar carriers.
  Strict = 0x00,
  /// \brief The receiver parameter slot: only the borrowed reference
  /// (&S / &mut S) to the closed receiver nominal.
  ReceiverParameter = 0x01,
  /// \brief A statement/terminator projection slot: the receiver reference or
  /// its closed nominal referent reached through field/deref projections.
  ReceiverProjection = 0x02,
};

/// \brief Accumulates the first carrier or triviality failure in slot order.
class BodyPredicateWalker final {
public:
  BodyPredicateWalker(zc::ArrayPtr<const identity::GenericParameterKey> calleeKeys,
                      const SemanticTypeStore& semanticTypes,
                      identity::SemanticTypeId receiverReferent = identity::SemanticTypeId{})
      : calleeKeys(calleeKeys), semanticTypes(semanticTypes), receiverReferent(receiverReferent) {}

  bool inspectType(identity::SemanticTypeId id, bool allowUnit, MonoBodyRejectionKind& failure,
                   ReceiverSlotPolicy policy = ReceiverSlotPolicy::Strict) {
    auto lookup = semanticTypes.get(id);
    if (!lookup.is<SemanticTypeLookup>()) {
      failure = MonoBodyRejectionKind::NonScalarCarrier;
      return false;
    }
    const auto& data = lookup.get<SemanticTypeLookup>().data();
    if (data.tag() == TypeDataTag::Reference) {
      // Only the receiver parameter and its projection slots may name the
      // closed concrete receiver reference (&S / &mut S). The referent must
      // match exactly; a generic &T or any other reference is rejected.
      const auto& reference = data.get<type::semantic::ReferenceTypeData>();
      const bool receiverAllowed = policy != ReceiverSlotPolicy::Strict &&
                                   receiverReferent.isValid() &&
                                   reference.referent == receiverReferent;
      if (!receiverAllowed) {
        failure = MonoBodyRejectionKind::ReferenceCarrier;
        return false;
      }
      return true;
    }
    // The bare receiver nominal is admitted only in projection slots (field
    // access through the borrowed receiver). It is never admitted in type
    // arguments, the result, or non-receiver locals.
    if (data.tag() == TypeDataTag::Nominal && policy == ReceiverSlotPolicy::ReceiverProjection &&
        receiverReferent.isValid() && id == receiverReferent) {
      return true;
    }
    if (data.tag() == TypeDataTag::RawPointer) {
      failure = MonoBodyRejectionKind::ReferenceCarrier;
      return false;
    }
    if (data.is<TypeParameterTypeData>()) {
      if (hasKey(calleeKeys, data.get<TypeParameterTypeData>().parameter)) {
        failure = MonoBodyRejectionKind::ResidualGenericKey;
        return false;
      }
    }
    auto primitive = data.primitiveKind();
    if (primitive == zc::none ||
        (ZC_ASSERT_NONNULL(primitive) != PrimitiveKind::I32 &&
         ZC_ASSERT_NONNULL(primitive) != PrimitiveKind::I64 &&
         ZC_ASSERT_NONNULL(primitive) != PrimitiveKind::Bool &&
         (!allowUnit || ZC_ASSERT_NONNULL(primitive) != PrimitiveKind::Unit))) {
      failure = MonoBodyRejectionKind::NonScalarCarrier;
      return false;
    }
    return true;
  }

private:
  zc::ArrayPtr<const identity::GenericParameterKey> calleeKeys;
  const SemanticTypeStore& semanticTypes;
  identity::SemanticTypeId receiverReferent;
};

}  // namespace

zc::Maybe<MonoBodyRejection> validateInstanceBody(
    const MirFunction& body, zc::ArrayPtr<const identity::GenericParameterKey> calleeKeys,
    zc::ArrayPtr<const identity::SemanticTypeId> typeArguments,
    const SemanticTypeStore& semanticTypes) noexcept {
  // The first parameter local is the method receiver. When it is a borrowed
  // reference to a closed concrete nominal, record both its local index and
  // referent so only that parameter slot and receiver projection slots may
  // name &S/S; type arguments, the result, and every other local stay strict.
  zc::Maybe<size_t> receiverLocalIndex;
  identity::SemanticTypeId receiverReferent;
  for (size_t index = 0; index < body.locals.size(); ++index) {
    const auto& local = body.locals[index];
    if (local.kind != mir::MirLocalKind::Parameter) { continue; }
    receiverLocalIndex = index;
    auto receiverLookup = semanticTypes.get(local.type);
    if (receiverLookup.is<SemanticTypeLookup>()) {
      const auto& receiverData = receiverLookup.get<SemanticTypeLookup>().data();
      if (receiverData.is<type::semantic::ReferenceTypeData>()) {
        const auto referent = receiverData.get<type::semantic::ReferenceTypeData>().referent;
        auto referentLookup = semanticTypes.get(referent);
        if (referentLookup.is<SemanticTypeLookup>() &&
            referentLookup.get<SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>() &&
            !type::semantic::containsOpenType(semanticTypes, referent)) {
          receiverReferent = referent;
        }
      }
    }
    break;
  }
  BodyPredicateWalker walker(calleeKeys, semanticTypes, receiverReferent);
  MonoBodyRejectionKind failure{};
  // An unused type parameter still contributes to the instance identity,
  // even when its argument appears in no MIR slot. Type arguments are
  // independent of the receiver and must remain scalar carriers.
  for (const auto argument : typeArguments) {
    if (!walker.inspectType(argument, /*allowUnit=*/false, failure, ReceiverSlotPolicy::Strict)) {
      return MonoBodyRejection{failure, 0, 0};
    }
  }
  bool rejected = false;
  size_t slot = 0;
  forEachFunctionTypeSlot(body, [&](identity::SemanticTypeId id) {
    if (rejected) { return; }
    // Callback order is resultType (slot 0), then locals[0..n-1]
    // (slot 1..n), then statement/terminator slots (slot > n).
    const bool resultSlot = slot == 0;
    const bool isLocalSlot = !resultSlot && slot <= body.locals.size();
    const bool parameter =
        isLocalSlot && body.locals[slot - 1].kind == mir::MirLocalKind::Parameter;
    ReceiverSlotPolicy policy = ReceiverSlotPolicy::Strict;
    if (slot > body.locals.size()) {
      policy = ReceiverSlotPolicy::ReceiverProjection;
    } else if (isLocalSlot && receiverLocalIndex == zc::Maybe<size_t>(slot - 1)) {
      policy = ReceiverSlotPolicy::ReceiverParameter;
    }
    ++slot;
    if (!walker.inspectType(id, !parameter, failure, policy)) { rejected = true; }
  });
  if (rejected) { return MonoBodyRejection{failure, 0, 0}; }
  for (uint32_t blockIndex = 0; blockIndex < body.blocks.size(); ++blockIndex) {
    const auto& block = body.blocks[blockIndex];
    for (uint32_t statementIndex = 0; statementIndex < block.statements.size(); ++statementIndex) {
      const auto kind = block.statements[statementIndex].kind();
      if (kind == mir::MirStatementKind::BorrowCreation) {
        return MonoBodyRejection{MonoBodyRejectionKind::BorrowCreationStatement, blockIndex + 1,
                                 statementIndex + 1};
      }
      if (kind == mir::MirStatementKind::UnsafeScopeBoundary) {
        return MonoBodyRejection{MonoBodyRejectionKind::UnsafeScopeBoundaryStatement,
                                 blockIndex + 1, statementIndex + 1};
      }
      if (kind == mir::MirStatementKind::Deinitialize) {
        const auto& place = block.statements[statementIndex].deinitializeValue().destination;
        const auto ordinal = place.local().ordinal();
        if (place.projections().size() != 0 || ordinal == 0 || ordinal > body.locals.size() ||
            body.locals[ordinal - 1].id != place.local() ||
            body.locals[ordinal - 1].kind != mir::MirLocalKind::Temporary) {
          return MonoBodyRejection{MonoBodyRejectionKind::DeinitializeStatement, blockIndex + 1,
                                   statementIndex + 1};
        }
      }
      if (kind == mir::MirStatementKind::Assign) {
        // A parametric template defers arithmetic legality to its concrete
        // instantiations. Re-validate each arithmetic rvalue against its
        // substituted result type: the admitted set is exactly the integer
        // operations the LIR arithmetic slice emits (no exponentiation, no
        // arithmetic over bool or any non-integer carrier).
        const auto& assign = block.statements[statementIndex].assignmentValue();
        if (assign.value.kind() == mir::MirRvalueKind::Arithmetic) {
          const auto& arithmetic = assign.value.arithmeticValue();
          bool operationAdmitted = false;
          switch (arithmetic.op) {
            case mir::MirArithmeticOperator::Add:
            case mir::MirArithmeticOperator::Sub:
            case mir::MirArithmeticOperator::Mul:
            case mir::MirArithmeticOperator::Div:
            case mir::MirArithmeticOperator::Rem:
            case mir::MirArithmeticOperator::Shl:
            case mir::MirArithmeticOperator::Shr:
            case mir::MirArithmeticOperator::UShr:
            case mir::MirArithmeticOperator::BitAnd:
            case mir::MirArithmeticOperator::BitOr:
            case mir::MirArithmeticOperator::BitXor: {
              auto lookup = semanticTypes.get(arithmetic.resultType);
              if (lookup.is<SemanticTypeLookup>()) {
                auto primitive = lookup.get<SemanticTypeLookup>().data().primitiveKind();
                operationAdmitted =
                    primitive != zc::none && (ZC_ASSERT_NONNULL(primitive) == PrimitiveKind::I32 ||
                                              ZC_ASSERT_NONNULL(primitive) == PrimitiveKind::I64);
              }
              break;
            }
            case mir::MirArithmeticOperator::Pow:
              break;
          }
          if (!operationAdmitted) {
            return MonoBodyRejection{MonoBodyRejectionKind::UnsupportedArithmeticOperation,
                                     blockIndex + 1, statementIndex + 1};
          }
        }
      }
    }
    if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
      const auto& call = block.terminator.callValue();
      if (call.effect.kind() != mir::MirCallEffectKind::NoActivation) {
        return MonoBodyRejection{MonoBodyRejectionKind::ReceiverActivationEffect, blockIndex + 1,
                                 0};
      }
    }
  }
  return zc::none;
}

zc::Maybe<MonoEdgeRejection> validateCallEdges(
    const MirFunction& body, const MonoEvidenceProvider& provider,
    zc::FunctionParam<bool(InstanceId)> isMember) noexcept {
  for (uint32_t blockIndex = 0; blockIndex < body.blocks.size(); ++blockIndex) {
    const auto& block = body.blocks[blockIndex];
    if (block.terminator.kind() != mir::MirTerminatorKind::Call) { continue; }
    const auto& call = block.terminator.callValue();
    if (call.callee.kind() != mir::MirCallableIdentityKind::Instance) { continue; }
    const auto instance = call.callee.instanceValue();
    auto keys = provider.genericParameterKeys(instance.definition());
    auto data = provider.substitution(instance.substitution());
    if (keys == zc::none || data == zc::none) {
      return MonoEdgeRejection{MonoEdgeRejectionKind::UnresolvedCallee, blockIndex + 1};
    }
    const auto& substitution = ZC_ASSERT_NONNULL(data);
    const auto& expectedKeys = ZC_ASSERT_NONNULL(keys);
    if (substitution.arguments.size() != expectedKeys.size() ||
        substitution.parameters.size() != expectedKeys.size()) {
      return MonoEdgeRejection{MonoEdgeRejectionKind::ArityMismatch, blockIndex + 1};
    }
    for (size_t index = 0; index < expectedKeys.size(); ++index) {
      if (substitution.parameters[index] != expectedKeys[index]) {
        return MonoEdgeRejection{MonoEdgeRejectionKind::ParameterKeyMismatch, blockIndex + 1};
      }
    }
    if (!isMember(instance)) {
      return MonoEdgeRejection{MonoEdgeRejectionKind::EdgeNotClosed, blockIndex + 1};
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::mono
