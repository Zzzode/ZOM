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

#include "compiler/basic/sort.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/ownership/overlay/overlay-internal.h"
#include "zc/core/hash.h"

namespace zomlang::compiler::ownership {

MirPoint::MirPoint(MirEntryPoint point) noexcept : value(point) {}
MirPoint::MirPoint(MirBeforeStatementPoint point) noexcept : value(point) {}
MirPoint::MirPoint(MirAfterStatementPoint point) noexcept : value(point) {}
MirPoint::MirPoint(MirBeforeTerminatorPoint point) noexcept : value(point) {}
MirPoint::MirPoint(MirEdgePoint point) noexcept : value(point) {}
MirPoint::MirPoint(MirExitPoint point) noexcept : value(point) {}

MirPoint MirPoint::entry() noexcept { return MirPoint(MirEntryPoint{}); }
MirPoint MirPoint::beforeStatement(mir::MirBlockId block, uint32_t ordinal) noexcept {
  return MirPoint(MirBeforeStatementPoint{block, ordinal});
}
MirPoint MirPoint::afterStatement(mir::MirBlockId block, uint32_t ordinal) noexcept {
  return MirPoint(MirAfterStatementPoint{block, ordinal});
}
MirPoint MirPoint::beforeTerminator(mir::MirBlockId block) noexcept {
  return MirPoint(MirBeforeTerminatorPoint{block});
}
MirPoint MirPoint::edge(mir::MirBlockId from, uint32_t edgeOrdinal, mir::MirBlockId to) noexcept {
  return MirPoint(MirEdgePoint{from, edgeOrdinal, to});
}
MirPoint MirPoint::exit(mir::MirBlockId block, MirExitKind kind) noexcept {
  return MirPoint(MirExitPoint{block, kind});
}

MirPointKind MirPoint::kind() const noexcept {
  if (value.is<MirEntryPoint>()) return MirPointKind::Entry;
  if (value.is<MirBeforeStatementPoint>()) return MirPointKind::BeforeStatement;
  if (value.is<MirAfterStatementPoint>()) return MirPointKind::AfterStatement;
  if (value.is<MirBeforeTerminatorPoint>()) return MirPointKind::BeforeTerminator;
  if (value.is<MirEdgePoint>()) return MirPointKind::Edge;
  return MirPointKind::Exit;
}
const MirBeforeStatementPoint& MirPoint::beforeStatementValue() const {
  return value.get<MirBeforeStatementPoint>();
}
const MirAfterStatementPoint& MirPoint::afterStatementValue() const {
  return value.get<MirAfterStatementPoint>();
}
const MirBeforeTerminatorPoint& MirPoint::beforeTerminatorValue() const {
  return value.get<MirBeforeTerminatorPoint>();
}
const MirEdgePoint& MirPoint::edgeValue() const { return value.get<MirEdgePoint>(); }
const MirExitPoint& MirPoint::exitValue() const { return value.get<MirExitPoint>(); }

bool MirPoint::operator==(const MirPoint& other) const noexcept {
  if (kind() != other.kind()) return false;
  switch (kind()) {
    case MirPointKind::Entry:
      return true;
    case MirPointKind::BeforeStatement:
      return beforeStatementValue().block == other.beforeStatementValue().block &&
             beforeStatementValue().ordinal == other.beforeStatementValue().ordinal;
    case MirPointKind::AfterStatement:
      return afterStatementValue().block == other.afterStatementValue().block &&
             afterStatementValue().ordinal == other.afterStatementValue().ordinal;
    case MirPointKind::BeforeTerminator:
      return beforeTerminatorValue().block == other.beforeTerminatorValue().block;
    case MirPointKind::Edge:
      return edgeValue().from == other.edgeValue().from &&
             edgeValue().edgeOrdinal == other.edgeValue().edgeOrdinal &&
             edgeValue().to == other.edgeValue().to;
    case MirPointKind::Exit:
      return exitValue().block == other.exitValue().block &&
             exitValue().kind == other.exitValue().kind;
  }
  return false;
}

bool MirPoint::operator<(const MirPoint& other) const noexcept {
  if (kind() != other.kind()) {
    return static_cast<uint8_t>(kind()) < static_cast<uint8_t>(other.kind());
  }
  switch (kind()) {
    case MirPointKind::Entry:
      return false;
    case MirPointKind::BeforeStatement: {
      const auto& left = beforeStatementValue();
      const auto& right = other.beforeStatementValue();
      if (left.block != right.block) return left.block.ordinal() < right.block.ordinal();
      return left.ordinal < right.ordinal;
    }
    case MirPointKind::AfterStatement: {
      const auto& left = afterStatementValue();
      const auto& right = other.afterStatementValue();
      if (left.block != right.block) return left.block.ordinal() < right.block.ordinal();
      return left.ordinal < right.ordinal;
    }
    case MirPointKind::BeforeTerminator:
      return beforeTerminatorValue().block.ordinal() <
             other.beforeTerminatorValue().block.ordinal();
    case MirPointKind::Edge: {
      const auto& left = edgeValue();
      const auto& right = other.edgeValue();
      if (left.from != right.from) return left.from.ordinal() < right.from.ordinal();
      if (left.edgeOrdinal != right.edgeOrdinal) return left.edgeOrdinal < right.edgeOrdinal;
      return left.to.ordinal() < right.to.ordinal();
    }
    case MirPointKind::Exit: {
      const auto& left = exitValue();
      const auto& right = other.exitValue();
      if (left.block != right.block) return left.block.ordinal() < right.block.ordinal();
      return static_cast<uint8_t>(left.kind) < static_cast<uint8_t>(right.kind);
    }
  }
  return false;
}

uint32_t MirPoint::hashCode() const noexcept {
  const auto tag = static_cast<uint8_t>(kind());
  switch (kind()) {
    case MirPointKind::Entry:
      return zc::hashCode(tag);
    case MirPointKind::BeforeStatement: {
      const auto& point = beforeStatementValue();
      return zc::hashCode(tag, point.block.ordinal(), point.ordinal);
    }
    case MirPointKind::AfterStatement: {
      const auto& point = afterStatementValue();
      return zc::hashCode(tag, point.block.ordinal(), point.ordinal);
    }
    case MirPointKind::BeforeTerminator:
      return zc::hashCode(tag, beforeTerminatorValue().block.ordinal());
    case MirPointKind::Edge: {
      const auto& point = edgeValue();
      return zc::hashCode(tag, point.from.ordinal(), point.edgeOrdinal, point.to.ordinal());
    }
    case MirPointKind::Exit: {
      const auto& point = exitValue();
      return zc::hashCode(tag, point.block.ordinal(), static_cast<uint8_t>(point.kind));
    }
  }
  ZC_UNREACHABLE
}

uint32_t MirEventKey::hashCode() const noexcept {
  return zc::hashCode(location.owner, location.point, operandOrdinal);
}

namespace overlay_detail {

namespace {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

bool encodeMirPoint(identity::CanonicalEncoder& encoder, const MirPoint& point) {
  encoder.encodeUint8(static_cast<uint8_t>(point.kind()));
  switch (point.kind()) {
    case MirPointKind::Entry:
      return true;
    case MirPointKind::BeforeStatement: {
      const auto& value = point.beforeStatementValue();
      if (!value.block.isValid()) return false;
      encoder.encodeUint32(value.block.ordinal());
      encoder.encodeUint32(value.ordinal);
      return true;
    }
    case MirPointKind::AfterStatement: {
      const auto& value = point.afterStatementValue();
      if (!value.block.isValid()) return false;
      encoder.encodeUint32(value.block.ordinal());
      encoder.encodeUint32(value.ordinal);
      return true;
    }
    case MirPointKind::BeforeTerminator: {
      const auto& value = point.beforeTerminatorValue();
      if (!value.block.isValid()) return false;
      encoder.encodeUint32(value.block.ordinal());
      return true;
    }
    case MirPointKind::Edge: {
      const auto& value = point.edgeValue();
      if (!value.from.isValid() || !value.to.isValid()) return false;
      encoder.encodeUint32(value.from.ordinal());
      encoder.encodeUint32(value.edgeOrdinal);
      encoder.encodeUint32(value.to.ordinal());
      return true;
    }
    case MirPointKind::Exit: {
      const auto& value = point.exitValue();
      const uint8_t exitKind = static_cast<uint8_t>(value.kind);
      if (!value.block.isValid() || exitKind < static_cast<uint8_t>(MirExitKind::Return) ||
          exitKind > static_cast<uint8_t>(MirExitKind::Unreachable)) {
        return false;
      }
      encoder.encodeUint32(value.block.ordinal());
      encoder.encodeUint8(exitKind);
      return true;
    }
  }
  return false;
}

zc::Maybe<zc::Array<uint8_t>> encodeEventKey(const MirEventKey& event,
                                             const checker::CheckerIdentityAuthority& identities) {
  identity::CanonicalEncoder encoder;
  auto owner = identities.definition(event.location.owner);
  if (owner == zc::none) return zc::none;
  ZC_IF_SOME(key, owner) {
    auto bytes = key.key().encode();
    encoder.encodeByteString(bytes.asPtr());
  }
  if (!encodeMirPoint(encoder, event.location.point)) return zc::none;
  encoder.encodeUint32(event.operandOrdinal);
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeMarkerUseKey(
    const MarkerUseKey& key, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  auto event = encodeEventKey(key.event, identities);
  auto marker = identities.definition(key.marker);
  auto subject = semanticTypes.get(key.subject);
  if (event == zc::none || marker == zc::none || !subject.is<type::SemanticTypeLookup>()) {
    return zc::none;
  }
  identity::CanonicalEncoder encoder;
  ZC_IF_SOME(value, event) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, marker) {
    auto bytes = value.key().encode();
    encoder.encodeByteString(bytes.asPtr());
  }
  encoder.encodeByteString(subject.get<type::SemanticTypeLookup>().key().bytes());
  encoder.encodeDigest(key.markerPolicyRevision.digest());
  encoder.encodeDigest(key.coherenceRevision.digest());
  return encoder.finish();
}

void sortRoles(zc::Vector<EventRole>& roles) {
  basic::stableSort(roles.asPtr(), [&](const auto& left, const auto& right) {
    return static_cast<uint8_t>(left) < static_cast<uint8_t>(right);
  });
}

zc::Maybe<MarkerDecision> markerDecision(checker::marker::MarkerProofEngine& proofs,
                                         identity::DefId marker, identity::SemanticTypeId subject) {
  auto result = proofs.prove(marker, subject);
  if (result.is<checker::marker::MarkerProofPositive>()) {
    return MarkerDecision(
        MarkerDecisionPositive{result.get<checker::marker::MarkerProofPositive>().proof.clone()});
  }
  if (result.is<checker::marker::MarkerProofNegative>()) {
    return MarkerDecision(MarkerDecisionExplicitNegative{
        result.get<checker::marker::MarkerProofNegative>().explicitFact.clone()});
  }
  if (result.is<checker::marker::MarkerProofUnsatisfied>()) {
    return MarkerDecision(MarkerDecisionUnsatisfied{});
  }
  return zc::none;
}

template <typename Record>
void sortByEncodedKey(zc::Vector<Record>& records, zc::Vector<zc::Array<uint8_t>>& keys) {
  zc::Vector<size_t> order(keys.size());
  for (size_t index = 0; index < keys.size(); ++index) { order.add(index); }
  basic::stableSort(order.asPtr(), [&](size_t left, size_t right) {
    return lessBytes(keys[left].asPtr(), keys[right].asPtr());
  });

  zc::Vector<Record> sortedRecords(records.size());
  zc::Vector<zc::Array<uint8_t>> sortedKeys(keys.size());
  for (const auto index : order) {
    sortedRecords.add(zc::mv(records[index]));
    sortedKeys.add(zc::mv(keys[index]));
  }
  records = zc::mv(sortedRecords);
  keys = zc::mv(sortedKeys);
}

struct ProjectionQueryNode final {
  mir::MirPlace place;
  identity::SemanticTypeId valueType;
  MarkerUseKey copyKey;
  MarkerUseKey linearKey;
  bool copyPositive;
  bool linearPositive;
  zc::Maybe<identity::DefId> directDeinitializer;
  zc::Maybe<identity::SemanticTypeId> erasedConcreteType;
  zc::Vector<ProjectionQueryNode> children;
};

zc::Maybe<zc::Vector<mir::MirProjection>> storedFieldProjections(
    checker::marker::MarkerProofEngine& proofs, const EventOverlayInput& input,
    identity::SemanticTypeId typeId, const checker::marker::OwnedStructure& structure,
    bool copyPositive) {
  zc::Vector<mir::MirProjection> projections;
  const auto lookup = input.body.semanticTypes.get(typeId);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  const bool tuple = data.is<type::semantic::TupleTypeData>();
  const bool array = data.is<type::semantic::FixedArrayTypeData>();
  const bool object = data.is<type::semantic::ObjectTypeData>();
  const bool unionType = data.is<type::semantic::UnionTypeData>();
  const bool tagged = !structure.fields.empty() && structure.fields[0].payloadIndex != 0;
  // Positional Copy storage needs no descendant keys unless a component
  // carries its own cleanup or Linear obligation.
  if (copyPositive && (tuple || array || tagged || object || unionType)) {
    const auto drop = proofs.hasDropComponent(typeId);
    if (drop == zc::none) return zc::none;
    if (!ZC_ASSERT_NONNULL(drop)) return projections;
  }
  if (tuple) {
    const auto& elements = data.get<type::semantic::TupleTypeData>().elements;
    if (elements.size() > UINT32_MAX) return zc::none;
    for (uint32_t index = 0; index < elements.size(); ++index)
      projections.add(mir::MirProjection::positionalField(index, typeId, elements[index]));
  } else if (array) {
    const auto& storage = data.get<type::semantic::FixedArrayTypeData>();
    if (storage.length > UINT32_MAX) return zc::none;
    for (uint32_t index = 0; index < storage.length; ++index)
      projections.add(mir::MirProjection::positionalField(index, typeId, storage.element));
  } else if (object) {
    const auto& fields = data.get<type::semantic::ObjectTypeData>().fields;
    if (fields.size() > UINT32_MAX) return zc::none;
    for (uint32_t index = 0; index < fields.size(); ++index) {
      if (fields[index].presence != type::semantic::FieldPresence::Required) return zc::none;
      projections.add(mir::MirProjection::positionalField(index, typeId, fields[index].type));
    }
  } else if (unionType) {
    const auto& alternatives = data.get<type::semantic::UnionTypeData>().alternatives;
    if (alternatives.size() > UINT32_MAX) return zc::none;
    for (uint32_t index = 0; index < alternatives.size(); ++index)
      projections.add(mir::MirProjection::positionalField(index, typeId, alternatives[index]));
  }
  for (const auto& field : structure.fields) {
    if (field.payloadIndex != 0) {
      projections.add(mir::MirProjection::positionalField(field.payloadIndex, typeId, field.type,
                                                          field.definition));
    } else {
      projections.add(mir::MirProjection::field(field.definition, typeId, field.type));
    }
  }
  return projections;
}

mir::MirPlace projectChild(const mir::MirPlace& place, mir::MirProjection&& projection) {
  zc::Vector<mir::MirProjection> projections;
  for (const auto& parent : place.projections()) { projections.add(parent.clone()); }
  const auto type = projection.resultType();
  projections.add(zc::mv(projection));
  return mir::MirPlace(place.local(), place.rootType(), zc::mv(projections), type);
}

/// \brief Phase one: query Copy and Linear at one place and recursively discover descendants.
zc::Maybe<ProjectionQueryNode> discoverProjectionNode(
    zc::Vector<MarkerUse>& markerUses, checker::marker::MarkerProofEngine& proofs,
    const EventOverlayInput& input, const MirEventKey& initialization, mir::MirPlace&& place,
    identity::DefId copy, identity::DefId linear,
    zc::Maybe<identity::SemanticTypeId> erasedConcreteType = zc::none) {
  const auto valueType = place.resultType();
  auto copyDecision = markerDecision(proofs, copy, valueType);
  if (copyDecision == zc::none) return zc::none;
  auto linearDecision = markerDecision(proofs, linear, valueType);
  if (linearDecision == zc::none) return zc::none;
  MarkerUseKey copyKey{initialization, copy, valueType, input.body.markerPolicies.revision(),
                       input.body.coherence.revision()};
  MarkerUseKey linearKey{initialization, linear, valueType, input.body.markerPolicies.revision(),
                         input.body.coherence.revision()};
  bool copyPositive = false;
  bool linearPositive = false;
  ZC_IF_SOME(decision, copyDecision) {
    copyPositive = decision.is<MarkerDecisionPositive>();
    markerUses.add(MarkerUse{copyKey, zc::mv(decision)});
  }
  ZC_IF_SOME(decision, linearDecision) {
    linearPositive = decision.is<MarkerDecisionPositive>();
    markerUses.add(MarkerUse{linearKey, zc::mv(decision)});
  }
  auto structure = proofs.ownedStructure(valueType);
  if (structure == zc::none) return zc::none;
  auto& storage = ZC_ASSERT_NONNULL(structure);
  zc::Vector<ProjectionQueryNode> children;
  if (storage.deinitializer == zc::none) {
    auto fields = storedFieldProjections(proofs, input, valueType, storage, copyPositive);
    if (fields == zc::none) return zc::none;
    for (auto& projection : ZC_ASSERT_NONNULL(fields)) {
      auto child = discoverProjectionNode(markerUses, proofs, input, initialization,
                                          projectChild(place, zc::mv(projection)), copy, linear);
      if (child == zc::none) return zc::none;
      ZC_IF_SOME(value, child) { children.add(zc::mv(value)); }
    }
  }
  return ProjectionQueryNode{zc::mv(place),
                             valueType,
                             copyKey,
                             linearKey,
                             copyPositive,
                             linearPositive,
                             zc::mv(storage.deinitializer),
                             zc::mv(erasedConcreteType),
                             zc::mv(children)};
}

/// \brief Phase two: postorder fold of one projection query node into drop-plan components.
bool isExistentialType(identity::SemanticTypeId type, const EventOverlayInput& input) {
  const auto lookup = input.body.semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
}

zc::Maybe<zc::Vector<LogicalDropPlanComponent>> foldProjectionTree(
    ProjectionQueryNode&& node, const EventOverlayInput& input,
    checker::marker::MarkerProofEngine& proofs) {
  if (node.directDeinitializer == zc::none && isExistentialType(node.valueType, input)) {
    if (node.copyPositive && !node.linearPositive) {
      bool requiresDynamicDrop = true;
      ZC_IF_SOME(concreteType, node.erasedConcreteType) {
        auto closure = proofs.concreteDropClosure(concreteType);
        if (closure == zc::none) return zc::none;
        const auto& value = ZC_ASSERT_NONNULL(closure);
        requiresDynamicDrop = value.cleanup || value.linear;
      }
      if (!requiresDynamicDrop) return zc::Vector<LogicalDropPlanComponent>{};
    }
    zc::Vector<LogicalDropPlanComponent> result;
    zc::Maybe<LogicalDropAction> action;
    action = LogicalDropAction(LogicalDropDynamicAction{node.valueType});
    result.add(LogicalDropPlanComponent{zc::mv(node.place), node.valueType, zc::mv(action),
                                        node.copyKey, node.linearKey, 0});
    return result;
  }
  if (node.directDeinitializer != zc::none) {
    // Case 1: direct deinitializer action; emit maximal component, suppress descendants.
    if (node.copyPositive) return zc::none;
    zc::Maybe<LogicalDropAction> action;
    ZC_IF_SOME(deinitializer, node.directDeinitializer) {
      action = LogicalDropAction(LogicalDropDeclaredAction{deinitializer});
    }
    zc::Vector<LogicalDropPlanComponent> result;
    result.add(LogicalDropPlanComponent{zc::mv(node.place), node.valueType, zc::mv(action),
                                        node.copyKey, node.linearKey, 0});
    return result;
  }
  if (node.linearPositive && node.copyPositive) {
    // Case 2: Linear+ Copy+; require every immediate child Copy+; retain every
    // child obligation and emit an action-free root component.
    for (const auto& child : node.children) {
      if (!child.copyPositive) return zc::none;
    }
    zc::Vector<LogicalDropPlanComponent> result;
    for (size_t i = node.children.size(); i > 0; --i) {
      auto folded = foldProjectionTree(zc::mv(node.children[i - 1]), input, proofs);
      if (folded == zc::none) return zc::none;
      ZC_IF_SOME(value, folded) {
        for (auto& component : value) { result.add(zc::mv(component)); }
      }
    }
    zc::Maybe<LogicalDropAction> noAction;
    result.add(LogicalDropPlanComponent{zc::mv(node.place), node.valueType, zc::mv(noAction),
                                        node.copyKey, node.linearKey, 0});
    return result;
  }
  // Fold children in reverse declaration order (cleanup order: last-declared field first).
  zc::Vector<LogicalDropPlanComponent> childComponents;
  for (size_t i = node.children.size(); i > 0; --i) {
    auto folded = foldProjectionTree(zc::mv(node.children[i - 1]), input, proofs);
    if (folded == zc::none) return zc::none;
    ZC_IF_SOME(value, folded) {
      for (auto& comp : value) { childComponents.add(zc::mv(comp)); }
    }
  }
  if (node.linearPositive) {
    // Case 3: Linear+ Copy-; retain every child component. A root builtin
    // action is emitted only when no retained child carries a cleanup action.
    bool childAction = false;
    for (const auto& component : childComponents) {
      childAction |= component.dropAction != zc::none;
    }
    zc::Maybe<LogicalDropAction> action;
    if (!childComponents.empty() && !childAction) {
      action = LogicalDropAction(LogicalDropBuiltinAction{node.valueType});
    }
    zc::Vector<LogicalDropPlanComponent> result;
    for (auto& component : childComponents) { result.add(zc::mv(component)); }
    result.add(LogicalDropPlanComponent{zc::mv(node.place), node.valueType, zc::mv(action),
                                        node.copyKey, node.linearKey, 0});
    return result;
  }
  // Case 4: Linear-.
  if (!childComponents.empty()) {
    // Retain child fold, omit current.
    return childComponents;
  }
  if (node.copyPositive) {
    // Copy+ leaf: emit nothing.
    return zc::Vector<LogicalDropPlanComponent>{};
  }
  // Copy- leaf: emit one action-free component.
  zc::Vector<LogicalDropPlanComponent> result;
  zc::Maybe<LogicalDropAction> noAction;
  result.add(LogicalDropPlanComponent{zc::mv(node.place), node.valueType, zc::mv(noAction),
                                      node.copyKey, node.linearKey, 0});
  return result;
}

}  // namespace

bool lessEventKey(const MirEventKey& left, const MirEventKey& right) noexcept {
  if (left.location.point < right.location.point) return true;
  if (right.location.point < left.location.point) return false;
  return left.operandOrdinal < right.operandOrdinal;
}

void sortSlots(zc::Vector<MirEventSlot>& slots) {
  for (auto& slot : slots) { sortRoles(slot.roles); }
  basic::stableSort(slots.asPtr(), [&](const auto& left, const auto& right) {
    return lessEventKey(left.key, right.key);
  });
}

void sortDeferredActivations(zc::Vector<DeferredActivationFact>& activations) {
  basic::stableSort(activations.asPtr(), [&](const auto& left, const auto& right) {
    return lessEventKey(left.loan.issue, right.loan.issue);
  });
}

bool appendMarkerUse(zc::Vector<MarkerUse>& uses, checker::marker::MarkerProofEngine& proofs,
                     const EventOverlayInput& input, const MirEventKey& event,
                     identity::DefId marker, identity::SemanticTypeId subject) {
  auto decision = markerDecision(proofs, marker, subject);
  if (decision == zc::none) return false;
  ZC_IF_SOME(value, decision) {
    uses.add(MarkerUse{MarkerUseKey{event, marker, subject, input.body.markerPolicies.revision(),
                                    input.body.coherence.revision()},
                       zc::mv(value)});
  }
  return true;
}

// Sorts marker uses into strict canonical key order. Two sibling fields of the
// same marker-relevant type (for example two `i32` struct fields queried at one
// initialization event) legitimately produce identical marker-use keys because
// the marker decision is per type, not per place. Such exact duplicates are
// collapsed to one use. The proof engine serves every use of a key in the
// same function under the same checker authorities.
bool sortMarkerUses(zc::Vector<MarkerUse>& uses,
                    const checker::CheckerIdentityAuthority& identities,
                    const type::SemanticTypeStore& semanticTypes) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& use : uses) {
    auto key = encodeMarkerUseKey(use.key, identities, semanticTypes);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(zc::mv(value)); }
  }
  sortByEncodedKey(uses, keys);
  zc::Vector<MarkerUse> uniqueUses;
  for (size_t index = 0; index < uses.size(); ++index) {
    if (index + 1 < uses.size() && !lessBytes(keys[index].asPtr(), keys[index + 1].asPtr())) {
      continue;
    }
    uniqueUses.add(zc::mv(uses[index]));
  }
  uses = zc::mv(uniqueUses);
  return true;
}

bool appendLogicalDropPlan(zc::Vector<LogicalDropPlan>& plans, zc::Vector<MarkerUse>& markerUses,
                           checker::marker::MarkerProofEngine& proofs,
                           const EventOverlayInput& input, const MirEventKey& initialization,
                           const mir::MirPlace& root, identity::DefId copy, identity::DefId linear,
                           zc::Maybe<identity::SemanticTypeId> erasedConcreteType) {
  if (erasedConcreteType != zc::none &&
      isExistentialType(ZC_ASSERT_NONNULL(erasedConcreteType), input)) {
    erasedConcreteType = zc::none;
  }
  auto rootNode = discoverProjectionNode(markerUses, proofs, input, initialization, root.clone(),
                                         copy, linear, zc::mv(erasedConcreteType));
  if (rootNode == zc::none) return false;
  auto components = foldProjectionTree(zc::mv(ZC_ASSERT_NONNULL(rootNode)), input, proofs);
  if (components == zc::none) return false;
  ZC_IF_SOME(value, components) {
    // Components are already in cleanup order, which reverses declaration order.
    auto declarationOrdinal = static_cast<uint32_t>(value.size());
    for (auto& component : value) { component.declarationOrdinal = --declarationOrdinal; }
    plans.add(LogicalDropPlan{initialization, root.clone(), zc::mv(value)});
  }
  return true;
}

bool sortLogicalDropPlans(zc::Vector<LogicalDropPlan>& plans,
                          const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& plan : plans) {
    auto key = encodeEventKey(plan.initialization, identities);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(zc::mv(value)); }
  }
  sortByEncodedKey(plans, keys);
  for (size_t index = 1; index < keys.size(); ++index) {
    if (!lessBytes(keys[index - 1].asPtr(), keys[index].asPtr())) return false;
  }
  return true;
}

bool sortErasureSites(zc::Vector<ErasureSiteFact>& sites,
                      const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& site : sites) {
    auto key = encodeEventKey(site.initialization, identities);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(zc::mv(value)); }
  }
  sortByEncodedKey(sites, keys);
  for (size_t index = 1; index < keys.size(); ++index) {
    if (!lessBytes(keys[index - 1].asPtr(), keys[index].asPtr())) return false;
  }
  return true;
}

bool sortFunctions(zc::Vector<FunctionEventOverlay>& functions,
                   const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& function : functions) {
    auto key = identities.definition(function.owner);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(value.key().encode()); }
  }
  sortByEncodedKey(functions, keys);
  return true;
}

bool sortCastResourcePlans(zc::Vector<VerifiedCastResourcePlanFact>& plans,
                           const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& plan : plans) {
    auto key = encodeEventKey(plan.key.check, identities);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(zc::mv(value)); }
  }
  sortByEncodedKey(plans, keys);
  for (size_t index = 1; index < keys.size(); ++index) {
    if (!lessBytes(keys[index - 1].asPtr(), keys[index].asPtr())) return false;
  }
  return true;
}

}  // namespace overlay_detail

}  // namespace zomlang::compiler::ownership
