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

#include "compiler/ownership/overlay/ownership-event-overlay.h"

#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/driver/core/marker-authority.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/crypto/sha256.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/ownership/admission/surface-admission.h"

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

namespace {

namespace signature = checker::signature;

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;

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

zc::Maybe<zc::Array<uint8_t>> encodeMarkerUse(const MarkerUse& use,
                                              const checker::CheckerIdentityAuthority& identities,
                                              const type::SemanticTypeStore& semanticTypes) {
  auto key = encodeMarkerUseKey(use.key, identities, semanticTypes);
  if (key == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  ZC_IF_SOME(value, key) { encoder.encodeByteString(value.asPtr()); }
  if (use.decision.is<MarkerDecisionPositive>()) {
    const auto& proof = use.decision.get<MarkerDecisionPositive>().proof;
    if (proof.key.marker != use.key.marker || proof.key.subject != use.key.subject ||
        proof.polarity != checker::signature::Polarity::Positive) {
      return zc::none;
    }
    auto record = checker::signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
        proof, identities, semanticTypes);
    if (record == zc::none) return zc::none;
    encoder.encodeUint8(0x01);
    ZC_IF_SOME(value, record) { encoder.encodeByteString(value.asPtr()); }
    return encoder.finish();
  }
  if (use.decision.is<MarkerDecisionExplicitNegative>()) {
    const auto& fact = use.decision.get<MarkerDecisionExplicitNegative>().explicitFact;
    if (fact.key.marker != use.key.marker || fact.key.subject != use.key.subject ||
        fact.polarity != checker::signature::Polarity::Negative) {
      return zc::none;
    }
    auto record = checker::signature::SignatureFactsCanonicalCodec::encodeMarkerFact(
        fact, identities, semanticTypes);
    if (record == zc::none) return zc::none;
    encoder.encodeUint8(0x02);
    ZC_IF_SOME(value, record) { encoder.encodeByteString(value.asPtr()); }
    return encoder.finish();
  }
  encoder.encodeUint8(0x03);
  return encoder.finish();
}

bool encodeSemanticType(identity::CanonicalEncoder& encoder, identity::SemanticTypeId type,
                        const type::SemanticTypeStore& semanticTypes) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  encoder.encodeByteString(lookup.get<type::SemanticTypeLookup>().key().bytes());
  return true;
}

zc::Maybe<zc::Array<uint8_t>> encodeDeferredActivation(
    const DeferredActivationFact& fact, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  if (fact.loan.issue.location.owner != fact.receiverSource.location.owner ||
      fact.loan.issue.location.owner != fact.activation.location.owner ||
      fact.receiverMode != checker::checked::ReceiverMode::Mutable ||
      fact.adjustmentSteps.size() != 1 ||
      fact.adjustmentSteps[0] != checker::checked::ReceiverAdjustmentStep::BorrowMutable) {
    return zc::none;
  }
  auto loan = encodeEventKey(fact.loan.issue, identities);
  auto receiver = encodeEventKey(fact.receiverSource, identities);
  auto activation = encodeEventKey(fact.activation, identities);
  if (loan == zc::none || receiver == zc::none || activation == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  ZC_IF_SOME(value, loan) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, receiver) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, activation) { encoder.encodeByteString(value.asPtr()); }
  encoder.encodeUint8(static_cast<uint8_t>(fact.receiverMode));
  if (!encodeSemanticType(encoder, fact.adjustmentSource, semanticTypes) ||
      !encodeSemanticType(encoder, fact.adjustmentDestination, semanticTypes)) {
    return zc::none;
  }
  encoder.encodeSequenceSize(fact.adjustmentSteps.size());
  for (const auto step : fact.adjustmentSteps) { encoder.encodeUint8(static_cast<uint8_t>(step)); }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodePlace(const mir::MirPlace& place,
                                          const checker::CheckerIdentityAuthority& identities,
                                          const type::SemanticTypeStore& semanticTypes) {
  if (!place.local().isValid() || !place.hasConsistentTypeChain()) return zc::none;
  identity::CanonicalEncoder encoder;
  encoder.encodeUint32(place.local().ordinal());
  if (!encodeSemanticType(encoder, place.rootType(), semanticTypes)) return zc::none;
  encoder.encodeSequenceSize(place.projections().size());
  for (const auto& projection : place.projections()) {
    identity::CanonicalEncoder item;
    item.encodeUint8(static_cast<uint8_t>(projection.kind()));
    if (!encodeSemanticType(item, projection.inputType(), semanticTypes) ||
        !encodeSemanticType(item, projection.resultType(), semanticTypes)) {
      return zc::none;
    }
    switch (projection.kind()) {
      case mir::MirProjectionKind::Field: {
        auto field = identities.definition(projection.fieldValue().field);
        if (field == zc::none) return zc::none;
        ZC_IF_SOME(value, field) {
          auto bytes = value.key().encode();
          item.encodeByteString(bytes.asPtr());
        }
        break;
      }
      case mir::MirProjectionKind::Index:
        if (!projection.indexValue().index.isValid()) return zc::none;
        item.encodeUint32(projection.indexValue().index.ordinal());
        break;
      case mir::MirProjectionKind::Dereference:
        break;
      case mir::MirProjectionKind::Downcast: {
        auto variant = identities.definition(projection.downcastValue().variant);
        if (variant == zc::none) return zc::none;
        ZC_IF_SOME(value, variant) {
          auto bytes = value.key().encode();
          item.encodeByteString(bytes.asPtr());
        }
        break;
      }
      case mir::MirProjectionKind::Subslice:
        item.encodeUint32(projection.subsliceValue().first);
        item.encodeUint32(projection.subsliceValue().pastLast);
        break;
    }
    auto bytes = item.finish();
    encoder.encodeByteString(bytes.asPtr());
  }
  if (!encodeSemanticType(encoder, place.resultType(), semanticTypes)) return zc::none;
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeLogicalDropPlan(
    const LogicalDropPlan& plan, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  auto initialization = encodeEventKey(plan.initialization, identities);
  auto root = encodePlace(plan.root, identities, semanticTypes);
  if (initialization == zc::none || root == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  ZC_IF_SOME(value, initialization) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, root) { encoder.encodeByteString(value.asPtr()); }
  encoder.encodeSequenceSize(plan.components.size());
  zc::Array<uint8_t> previousPlace;
  bool hasPreviousPlace = false;
  for (const auto& component : plan.components) {
    auto place = encodePlace(component.place, identities, semanticTypes);
    auto copy = encodeMarkerUseKey(component.copyDecision, identities, semanticTypes);
    auto linear = encodeMarkerUseKey(component.linearDecision, identities, semanticTypes);
    if (place == zc::none || copy == zc::none || linear == zc::none ||
        !encodeSemanticType(encoder, component.valueType, semanticTypes)) {
      return zc::none;
    }
    ZC_IF_SOME(placeBytes, place) {
      if (hasPreviousPlace && !lessBytes(previousPlace.asPtr(), placeBytes.asPtr()))
        return zc::none;
      encoder.encodeByteString(placeBytes.asPtr());
      previousPlace = zc::heapArray(placeBytes.asPtr());
      hasPreviousPlace = true;
    }
    if (component.dropAction == zc::none) {
      encoder.encodeUint8(0x00);
    } else {
      ZC_IF_SOME(action, component.dropAction) {
        if (action.is<LogicalDropDeclaredAction>()) {
          auto definition =
              identities.definition(action.get<LogicalDropDeclaredAction>().deinitializer);
          if (definition == zc::none) return zc::none;
          encoder.encodeUint8(0x01);
          ZC_IF_SOME(value, definition) {
            auto bytes = value.key().encode();
            encoder.encodeByteString(bytes.asPtr());
          }
        } else if (action.is<LogicalDropBuiltinAction>()) {
          encoder.encodeUint8(0x02);
          if (!encodeSemanticType(encoder, action.get<LogicalDropBuiltinAction>().ownerType,
                                  semanticTypes)) {
            return zc::none;
          }
        } else {
          encoder.encodeUint8(0x03);
          if (!encodeSemanticType(encoder, action.get<LogicalDropDynamicAction>().existentialType,
                                  semanticTypes)) {
            return zc::none;
          }
        }
      }
    }
    ZC_IF_SOME(value, copy) { encoder.encodeByteString(value.asPtr()); }
    ZC_IF_SOME(value, linear) { encoder.encodeByteString(value.asPtr()); }
    encoder.encodeUint32(component.declarationOrdinal);
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeUnsafeBoundaryKey(
    const UnsafeBoundaryKey& key, const checker::CheckerIdentityAuthority& identities) {
  auto event = encodeEventKey(key.event, identities);
  if (event == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  ZC_IF_SOME(value, event) { encoder.encodeByteString(value.asPtr()); }
  encoder.encodeUint32(key.unsafeOrdinal);
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeUnsafeOccurrence(
    const MirUnsafeOccurrence& occurrence, const checker::CheckerIdentityAuthority& identities) {
  identity::CanonicalEncoder encoder;
  encoder.encodeUint8(static_cast<uint8_t>(occurrence.operation));
  encoder.encodeUint8(static_cast<uint8_t>(occurrence.requirement));
  if (occurrence.acknowledgement == zc::none) {
    encoder.encodeUint8(0x00);
  } else {
    encoder.encodeUint8(0x01);
    zc::Maybe<zc::Array<uint8_t>> ack;
    ZC_IF_SOME(ackEvent, occurrence.acknowledgement) { ack = encodeEventKey(ackEvent, identities); }
    if (ack == zc::none) return zc::none;
    ZC_IF_SOME(value, ack) { encoder.encodeByteString(value.asPtr()); }
  }
  occurrence.sourceSpan.encode(encoder);
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeRouteProof(const CastResourceRouteProof& proof,
                                               const checker::CheckerIdentityAuthority& identities,
                                               const type::SemanticTypeStore& semanticTypes) {
  identity::CanonicalEncoder encoder;
  if (proof.is<CastResourceRouteIdentity>()) {
    encoder.encodeUint8(0x01);
  } else if (proof.is<CastResourceRouteUnionInject>()) {
    encoder.encodeUint8(0x02);
    if (!encodeSemanticType(encoder, proof.get<CastResourceRouteUnionInject>().alternative,
                            semanticTypes)) {
      return zc::none;
    }
  } else if (proof.is<CastResourceRouteDynErase>()) {
    encoder.encodeUint8(0x03);
    const auto& erase = proof.get<CastResourceRouteDynErase>();
    auto interfaceDef = identities.definition(erase.interface.interface);
    if (interfaceDef == zc::none) return zc::none;
    ZC_IF_SOME(value, interfaceDef) {
      auto bytes = value.key().encode();
      encoder.encodeByteString(bytes.asPtr());
    }
    encoder.encodeSequenceSize(erase.interface.arguments.size());
    for (const auto arg : erase.interface.arguments) {
      if (!encodeSemanticType(encoder, arg, semanticTypes)) return zc::none;
    }
    auto impl = identities.implementation(erase.impl);
    if (impl == zc::none) return zc::none;
    ZC_IF_SOME(value, impl) {
      auto bytes = value.key().encode();
      encoder.encodeByteString(bytes.asPtr());
    }
    // WitnessArgumentsId is a StoreHandle whose slot is private to its tag.
    // Encode validity only; the body checker emits empty cast maps today, so
    // this branch is groundwork for future RFC 0005 cast lowering.
    encoder.encodeUint8(erase.witnesses.isValid() ? 0x01 : 0x00);
  } else if (proof.is<CastResourceRouteDynUpcast>()) {
    encoder.encodeUint8(0x04);
    const auto& upcast = proof.get<CastResourceRouteDynUpcast>();
    encoder.encodeSequenceSize(upcast.path.size());
    for (const auto def : upcast.path) {
      auto entry = identities.definition(def);
      if (entry == zc::none) return zc::none;
      ZC_IF_SOME(value, entry) {
        auto bytes = value.key().encode();
        encoder.encodeByteString(bytes.asPtr());
      }
    }
  } else if (proof.is<CastResourceRouteCheckedPayload>()) {
    encoder.encodeUint8(0x05);
    encoder.encodeUint8(static_cast<uint8_t>(proof.get<CastResourceRouteCheckedPayload>().kind));
  } else {
    return zc::none;
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeCastResourceRoute(
    const CastResourceRoute& route, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  auto carrier = encodePlace(route.carrier, identities, semanticTypes);
  auto result = encodePlace(route.result, identities, semanticTypes);
  auto proof = encodeRouteProof(route.proof, identities, semanticTypes);
  if (carrier == zc::none || result == zc::none || proof == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  ZC_IF_SOME(value, carrier) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, result) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, proof) { encoder.encodeByteString(value.asPtr()); }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeCastResourcePlan(
    const VerifiedCastResourcePlanFact& plan, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  auto carrierPlan = encodeEventKey(plan.carrierPlan, identities);
  auto successPlan = encodeEventKey(plan.successPlan, identities);
  if (carrierPlan == zc::none || successPlan == zc::none) return zc::none;
  identity::CanonicalEncoder encoder;
  encoder.encodeUint8(static_cast<uint8_t>(plan.mode));
  encoder.encodeUint8(static_cast<uint8_t>(plan.kind));
  if (!encodeSemanticType(encoder, plan.carrierType, semanticTypes) ||
      !encodeSemanticType(encoder, plan.targetType, semanticTypes) ||
      !encodeSemanticType(encoder, plan.resultType, semanticTypes)) {
    return zc::none;
  }
  ZC_IF_SOME(value, carrierPlan) { encoder.encodeByteString(value.asPtr()); }
  ZC_IF_SOME(value, successPlan) { encoder.encodeByteString(value.asPtr()); }
  encoder.encodeSequenceSize(plan.routes.size());
  for (const auto& route : plan.routes) {
    auto record = encodeCastResourceRoute(route, identities, semanticTypes);
    if (record == zc::none) return zc::none;
    ZC_IF_SOME(value, record) { encoder.encodeByteString(value.asPtr()); }
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> encodeFunctionOverlay(
    const FunctionEventOverlay& overlay, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& semanticTypes) {
  identity::CanonicalEncoder encoder;
  auto owner = identities.definition(overlay.owner);
  if (owner == zc::none) return zc::none;
  ZC_IF_SOME(key, owner) {
    auto bytes = key.key().encode();
    encoder.encodeByteString(bytes.asPtr());
  }
  encoder.encodeSequenceSize(overlay.slots.size());
  zc::Array<uint8_t> previousKey;
  bool hasPreviousKey = false;
  for (const auto& slot : overlay.slots) {
    if (slot.key.location.owner != overlay.owner) return zc::none;
    auto encodedKey = encodeEventKey(slot.key, identities);
    if (encodedKey == zc::none) return zc::none;
    zc::Array<uint8_t> keyBytes;
    ZC_IF_SOME(bytes, encodedKey) { keyBytes = zc::mv(bytes); }
    if (hasPreviousKey && !lessBytes(previousKey.asPtr(), keyBytes.asPtr())) return zc::none;
    encoder.encodeByteString(keyBytes.asPtr());

    const uint8_t stage = static_cast<uint8_t>(slot.stage);
    if (stage < static_cast<uint8_t>(EventStage::Source) ||
        stage > static_cast<uint8_t>(EventStage::Commit) || slot.roles.size() == 0) {
      return zc::none;
    }
    identity::CanonicalEncoder slotEncoder;
    for (uint8_t byte : keyBytes) { slotEncoder.encodeUint8(byte); }
    slotEncoder.encodeUint8(stage);
    slotEncoder.encodeSequenceSize(slot.roles.size());
    uint8_t previousRole = 0;
    for (auto role : slot.roles) {
      const uint8_t roleTag = static_cast<uint8_t>(role);
      if (roleTag <= previousRole || roleTag > static_cast<uint8_t>(EventRole::CastCarrierDrop)) {
        return zc::none;
      }
      const uint8_t encodedRole[] = {roleTag};
      slotEncoder.encodeByteString(zc::arrayPtr(encodedRole));
      previousRole = roleTag;
    }
    auto slotBytes = slotEncoder.finish();
    encoder.encodeByteString(slotBytes.asPtr());
    previousKey = zc::mv(keyBytes);
    hasPreviousKey = true;
  }
  encoder.encodeSequenceSize(overlay.deferredActivations.size());
  zc::Array<uint8_t> previousDeferredLoan;
  bool hasPreviousDeferredLoan = false;
  for (const auto& activation : overlay.deferredActivations) {
    if (activation.loan.issue.location.owner != overlay.owner) return zc::none;
    auto key = encodeEventKey(activation.loan.issue, identities);
    auto record = encodeDeferredActivation(activation, identities, semanticTypes);
    if (key == zc::none || record == zc::none) return zc::none;
    ZC_IF_SOME(keyBytes, key) {
      if (hasPreviousDeferredLoan && !lessBytes(previousDeferredLoan.asPtr(), keyBytes.asPtr())) {
        return zc::none;
      }
      encoder.encodeByteString(keyBytes.asPtr());
      previousDeferredLoan = zc::heapArray(keyBytes.asPtr());
      hasPreviousDeferredLoan = true;
    }
    ZC_IF_SOME(recordBytes, record) { encoder.encodeByteString(recordBytes.asPtr()); }
  }
  encoder.encodeSequenceSize(overlay.unsafeOccurrences.size());
  zc::Array<uint8_t> previousUnsafeKey;
  bool hasPreviousUnsafeKey = false;
  for (const auto& occurrence : overlay.unsafeOccurrences) {
    if (occurrence.key.event.location.owner != overlay.owner) return zc::none;
    auto key = encodeUnsafeBoundaryKey(occurrence.key, identities);
    auto record = encodeUnsafeOccurrence(occurrence, identities);
    if (key == zc::none || record == zc::none) return zc::none;
    ZC_IF_SOME(keyBytes, key) {
      if (hasPreviousUnsafeKey && !lessBytes(previousUnsafeKey.asPtr(), keyBytes.asPtr())) {
        return zc::none;
      }
      encoder.encodeByteString(keyBytes.asPtr());
      previousUnsafeKey = zc::heapArray(keyBytes.asPtr());
      hasPreviousUnsafeKey = true;
    }
    ZC_IF_SOME(recordBytes, record) { encoder.encodeByteString(recordBytes.asPtr()); }
  }
  encoder.encodeSequenceSize(overlay.markerUses.size());
  zc::Array<uint8_t> previousMarkerKey;
  bool hasPreviousMarkerKey = false;
  for (const auto& use : overlay.markerUses) {
    if (use.key.event.location.owner != overlay.owner) return zc::none;
    auto key = encodeMarkerUseKey(use.key, identities, semanticTypes);
    auto record = encodeMarkerUse(use, identities, semanticTypes);
    if (key == zc::none || record == zc::none) return zc::none;
    ZC_IF_SOME(keyBytes, key) {
      if (hasPreviousMarkerKey && !lessBytes(previousMarkerKey.asPtr(), keyBytes.asPtr())) {
        return zc::none;
      }
      encoder.encodeByteString(keyBytes.asPtr());
      previousMarkerKey = zc::heapArray(keyBytes.asPtr());
      hasPreviousMarkerKey = true;
    }
    ZC_IF_SOME(recordBytes, record) { encoder.encodeByteString(recordBytes.asPtr()); }
  }
  encoder.encodeSequenceSize(overlay.logicalDropPlans.size());
  zc::Array<uint8_t> previousInitialization;
  bool hasPreviousInitialization = false;
  for (const auto& plan : overlay.logicalDropPlans) {
    if (plan.initialization.location.owner != overlay.owner) return zc::none;
    auto key = encodeEventKey(plan.initialization, identities);
    auto record = encodeLogicalDropPlan(plan, identities, semanticTypes);
    if (key == zc::none || record == zc::none) return zc::none;
    ZC_IF_SOME(keyBytes, key) {
      if (hasPreviousInitialization &&
          !lessBytes(previousInitialization.asPtr(), keyBytes.asPtr())) {
        return zc::none;
      }
      encoder.encodeByteString(keyBytes.asPtr());
      previousInitialization = zc::heapArray(keyBytes.asPtr());
      hasPreviousInitialization = true;
    }
    ZC_IF_SOME(recordBytes, record) { encoder.encodeByteString(recordBytes.asPtr()); }
  }
  encoder.encodeSequenceSize(overlay.castResourcePlans.size());
  zc::Array<uint8_t> previousCastKey;
  bool hasPreviousCastKey = false;
  for (const auto& plan : overlay.castResourcePlans) {
    if (plan.key.check.location.owner != overlay.owner) return zc::none;
    auto key = encodeEventKey(plan.key.check, identities);
    auto record = encodeCastResourcePlan(plan, identities, semanticTypes);
    if (key == zc::none || record == zc::none) return zc::none;
    ZC_IF_SOME(keyBytes, key) {
      if (hasPreviousCastKey && !lessBytes(previousCastKey.asPtr(), keyBytes.asPtr())) {
        return zc::none;
      }
      encoder.encodeByteString(keyBytes.asPtr());
      previousCastKey = zc::heapArray(keyBytes.asPtr());
      hasPreviousCastKey = true;
    }
    ZC_IF_SOME(recordBytes, record) { encoder.encodeByteString(recordBytes.asPtr()); }
  }
  return encoder.finish();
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
ir::IrOperationResult<VerifiedValue> rejectOwnership(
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
  ZC_IREQUIRE(fallback != zc::none, "Ownership event overlay failure fallback must be legal");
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

zc::Maybe<identity::DefId> firstFunctionDefinition(const mir::VerifiedBuiltMir& builtMir) {
  if (builtMir.functions().size() != 0) return builtMir.functions()[0].owner;
  return zc::none;
}

bool hasExactOverlayInput(const EventOverlayInput& input) {
  const auto& admitted = input.admitted;
  const auto& checked = input.checked;
  const auto& hir = input.hir;
  const auto& built = input.built;
  const auto& body = input.body;
  const auto& bound = body.boundModule;
  const auto& admittedBound = admitted.boundModule();
  const auto& requirements = body.requirements;

  return admitted.semanticContext() == bound.semanticContext() &&
         admitted.semanticContext() == admittedBound.semanticContext() &&
         admitted.compilationUnit() == admittedBound.compilationUnit() &&
         admitted.crate() == admittedBound.crate() && admitted.module() == admittedBound.module() &&
         admitted.sourceFile() == admittedBound.sourceFile() &&
         admitted.semanticFingerprint().digest() == admittedBound.semanticFingerprint().digest() &&
         admitted.parsedModule().contentDigest() == admittedBound.parsedModule().contentDigest() &&
         admitted.parsedModule().receipt().digest() ==
             admittedBound.parsedModule().receipt().digest() &&
         admitted.module() == bound.module() && admitted.crate() == bound.crate() &&
         admitted.compilationUnit() == bound.compilationUnit() &&
         admitted.sourceFile() == bound.sourceFile() &&
         admitted.semanticFingerprint().digest() == bound.semanticFingerprint().digest() &&
         admitted.parsedModule().contentDigest() == bound.parsedModule().contentDigest() &&
         admitted.parsedModule().receipt().digest() == bound.parsedModule().receipt().digest() &&
         checked.semanticContext() == hir.semanticContext() &&
         checked.semanticContext() == built.semanticContext() &&
         checked.semanticContext() == bound.semanticContext() &&
         checked.contextFingerprint().digest() == hir.contextFingerprint().digest() &&
         checked.contextFingerprint().digest() == built.contextFingerprint().digest() &&
         checked.contextFingerprint().digest() == bound.semanticFingerprint().digest() &&
         checked.compilationUnit() == hir.compilationUnit() &&
         checked.compilationUnit() == built.compilationUnit() && checked.crate() == hir.crate() &&
         checked.crate() == built.crate() && checked.module() == hir.module() &&
         checked.module() == built.module() && checked.module() == bound.module() &&
         checked.sourceContentDigest() == hir.sourceContentDigest() &&
         checked.sourceContentDigest() == bound.parsedModule().contentDigest() &&
         checked.parsedModuleReceipt().digest() == hir.parsedModuleReceiptDigest() &&
         checked.parsedModuleReceipt().digest() == bound.parsedModule().receipt().digest() &&
         checked.checkedFactsRevision().digest() == hir.checkedFactsRevision().digest() &&
         checked.checkedFactsRevision().digest() == built.checkedFactsRevision().digest() &&
         checked.dispatchFactsRevision().digest() == hir.dispatchFactsRevision().digest() &&
         checked.dispatchFactsRevision().digest() == built.dispatchFactsRevision().digest() &&
         checked.borrowEvidenceRevision().digest() == hir.borrowEvidenceRevision().digest() &&
         checked.borrowEvidenceRevision().digest() == built.borrowEvidenceRevision().digest() &&
         body.identities.semanticContext() == checked.semanticContext() &&
         body.identities.fingerprint().digest() == checked.contextFingerprint().digest() &&
         body.signatureFacts.semanticContext() == checked.semanticContext() &&
         body.signatureFacts.contextFingerprint().digest() ==
             checked.contextFingerprint().digest() &&
         body.signatureFacts.module() == checked.module() &&
         body.signatureFacts.sourceContentDigest() == checked.sourceContentDigest() &&
         body.signatureFacts.parsedModuleReceipt().digest() ==
             checked.parsedModuleReceipt().digest() &&
         body.importedSignatures.semanticContext() == checked.semanticContext() &&
         body.importedSignatures.contextFingerprint().digest() ==
             checked.contextFingerprint().digest() &&
         body.importedSignatures.requester() == checked.module() &&
         body.coherence.semanticContext() == checked.semanticContext() &&
         body.coherence.contextFingerprint().digest() == checked.contextFingerprint().digest() &&
         body.signatureFacts.markerPolicyRegistryRevision().digest() ==
             body.coherence.markerPolicyRegistryRevision().digest() &&
         body.standardMarkers.context() == checked.semanticContext() &&
         body.standardMarkers.fingerprint().digest() == checked.contextFingerprint().digest() &&
         body.semanticTypes.context() == checked.semanticContext() &&
         requirements.semanticContext() == checked.semanticContext() &&
         requirements.module() == checked.module() &&
         requirements.sourceContentDigest() == checked.sourceContentDigest() &&
         requirements.parsedModuleReceipt().digest() == checked.parsedModuleReceipt().digest();
}

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

bool lessEventKey(const MirEventKey& left, const MirEventKey& right) noexcept {
  if (left.location.point < right.location.point) return true;
  if (right.location.point < left.location.point) return false;
  return left.operandOrdinal < right.operandOrdinal;
}

bool sameSpan(const identity::SourceSpan& left, const identity::SourceSpan& right) {
  return left.belongsTo(right.source()) && left.byteStart() == right.byteStart() &&
         left.byteEnd() == right.byteEnd();
}

void sortRoles(zc::Vector<EventRole>& roles) {
  for (size_t index = 1; index < roles.size(); ++index) {
    auto current = roles[index];
    size_t insertion = index;
    while (insertion > 0 &&
           static_cast<uint8_t>(current) < static_cast<uint8_t>(roles[insertion - 1])) {
      roles[insertion] = roles[insertion - 1];
      --insertion;
    }
    roles[insertion] = current;
  }
}

void sortSlots(zc::Vector<MirEventSlot>& slots) {
  for (auto& slot : slots) { sortRoles(slot.roles); }
  for (size_t index = 1; index < slots.size(); ++index) {
    auto current = zc::mv(slots[index]);
    size_t insertion = index;
    while (insertion > 0 && lessEventKey(current.key, slots[insertion - 1].key)) {
      slots[insertion] = zc::mv(slots[insertion - 1]);
      --insertion;
    }
    slots[insertion] = zc::mv(current);
  }
}

void sortDeferredActivations(zc::Vector<DeferredActivationFact>& activations) {
  for (size_t index = 1; index < activations.size(); ++index) {
    auto current = zc::mv(activations[index]);
    size_t insertion = index;
    while (insertion > 0 &&
           lessEventKey(current.loan.issue, activations[insertion - 1].loan.issue)) {
      activations[insertion] = zc::mv(activations[insertion - 1]);
      --insertion;
    }
    activations[insertion] = zc::mv(current);
  }
}

void sortSources(zc::Vector<MirEventSource>& sources) {
  for (size_t index = 1; index < sources.size(); ++index) {
    auto current = zc::mv(sources[index]);
    size_t insertion = index;
    while (insertion > 0 && lessEventKey(current.key, sources[insertion - 1].key)) {
      sources[insertion] = zc::mv(sources[insertion - 1]);
      --insertion;
    }
    sources[insertion] = zc::mv(current);
  }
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
// collapsed to one use; equal keys carrying different decisions are an invariant
// violation and fail closed.
bool sortMarkerUses(zc::Vector<MarkerUse>& uses,
                    const checker::CheckerIdentityAuthority& identities,
                    const type::SemanticTypeStore& semanticTypes) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& use : uses) {
    auto key = encodeMarkerUseKey(use.key, identities, semanticTypes);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(zc::mv(value)); }
  }
  for (size_t index = 1; index < uses.size(); ++index) {
    auto currentUse = zc::mv(uses[index]);
    auto currentKey = zc::mv(keys[index]);
    size_t insertion = index;
    while (insertion > 0 && lessBytes(currentKey.asPtr(), keys[insertion - 1].asPtr())) {
      uses[insertion] = zc::mv(uses[insertion - 1]);
      keys[insertion] = zc::mv(keys[insertion - 1]);
      --insertion;
    }
    uses[insertion] = zc::mv(currentUse);
    keys[insertion] = zc::mv(currentKey);
  }
  zc::Vector<MarkerUse> uniqueUses;
  for (size_t index = 0; index < uses.size(); ++index) {
    if (index + 1 < uses.size() && !lessBytes(keys[index].asPtr(), keys[index + 1].asPtr())) {
      auto currentRecord = encodeMarkerUse(uses[index], identities, semanticTypes);
      auto nextRecord = encodeMarkerUse(uses[index + 1], identities, semanticTypes);
      if (currentRecord == zc::none || nextRecord == zc::none) { return false; }
      const auto& currentBytes = ZC_ASSERT_NONNULL(currentRecord);
      const auto& nextBytes = ZC_ASSERT_NONNULL(nextRecord);
      if (currentBytes.size() != nextBytes.size()) { return false; }
      bool recordsEqual = true;
      for (size_t byte = 0; byte < currentBytes.size(); ++byte) {
        if (currentBytes[byte] != nextBytes[byte]) {
          recordsEqual = false;
          break;
        }
      }
      if (!recordsEqual) return false;
      continue;
    }
    uniqueUses.add(zc::mv(uses[index]));
  }
  uses = zc::mv(uniqueUses);
  return true;
}

constexpr uint32_t kMaximumRebuildDepth = 256;
constexpr uint32_t kMaximumRebuildNodes = 65536;

/// \brief Rebuilds closed component types with generic-parameter substitution.
///
/// Replicates the marker-proof ComponentTypeRebuilder against the session-owned
/// semantic type store, which exposes canonicalizeClosed and intern publicly.
class ComponentTypeRebuilder final {
public:
  ComponentTypeRebuilder(
      type::SemanticTypeStore& semanticTypes,
      zc::ArrayPtr<const type::semantic::TypeSubstitution> substitutions) noexcept
      : semanticTypes(semanticTypes), substitutions(substitutions) {}

  zc::Maybe<identity::SemanticTypeId> rebuild(identity::SemanticTypeId source) {
    uint32_t nodes = 0;
    return rebuild(source, 0, nodes);
  }

private:
  zc::Maybe<identity::SemanticTypeId> publish(type::semantic::TypeData&& data) {
    auto admitted = semanticTypes.canonicalizeClosed(zc::mv(data));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned = semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    return interned.get<type::SemanticTypeInterned>().id;
  }

  zc::Maybe<identity::SemanticTypeId> rebuild(identity::SemanticTypeId source, uint32_t depth,
                                              uint32_t& nodes) {
    if (depth > kMaximumRebuildDepth || nodes == kMaximumRebuildNodes) return zc::none;
    ++nodes;
    auto lookup = semanticTypes.get(source);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::PrimitiveTypeData>()) return source;
    if (data.is<type::semantic::TypeParameterTypeData>()) {
      const auto& parameter = data.get<type::semantic::TypeParameterTypeData>().parameter;
      for (const auto& substitution : substitutions) {
        if (substitution.parameter == parameter) return substitution.argument;
      }
      return zc::none;
    }
    if (data.is<type::semantic::InterfaceSelfTypeData>()) return zc::none;

    const auto rebuildSequence = [&](zc::ArrayPtr<const identity::SemanticTypeId> values)
        -> zc::Maybe<zc::Vector<identity::SemanticTypeId>> {
      zc::Vector<identity::SemanticTypeId> rebuilt(values.size());
      for (const auto value : values) {
        auto item = rebuild(value, depth + 1, nodes);
        if (item == zc::none) return zc::none;
        ZC_IF_SOME(id, item) { rebuilt.add(id); }
      }
      return rebuilt;
    };

    if (data.is<type::semantic::TupleTypeData>()) {
      auto elements = rebuildSequence(data.get<type::semantic::TupleTypeData>().elements.asPtr());
      if (elements == zc::none) return zc::none;
      ZC_IF_SOME(value, elements) {
        return publish(type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::ObjectTypeData>()) {
      zc::Vector<type::semantic::ObjectFieldData> fields;
      for (const auto& field : data.get<type::semantic::ObjectTypeData>().fields) {
        auto fieldType = rebuild(field.type, depth + 1, nodes);
        if (fieldType == zc::none) return zc::none;
        ZC_IF_SOME(value, fieldType) {
          fields.add(type::semantic::ObjectFieldData{field.name.clone(), value, field.mutability,
                                                     field.presence});
        }
      }
      return publish(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(fields)}));
    }
    if (data.is<type::semantic::DynamicArrayTypeData>()) {
      auto element =
          rebuild(data.get<type::semantic::DynamicArrayTypeData>().element, depth + 1, nodes);
      if (element == zc::none) return zc::none;
      ZC_IF_SOME(value, element) {
        return publish(type::semantic::TypeData(type::semantic::DynamicArrayTypeData{value}));
      }
    }
    if (data.is<type::semantic::SliceTypeData>()) {
      auto element = rebuild(data.get<type::semantic::SliceTypeData>().element, depth + 1, nodes);
      if (element == zc::none) return zc::none;
      ZC_IF_SOME(value, element) {
        return publish(type::semantic::TypeData(type::semantic::SliceTypeData{value}));
      }
    }
    if (data.is<type::semantic::FixedArrayTypeData>()) {
      const auto& array = data.get<type::semantic::FixedArrayTypeData>();
      auto element = rebuild(array.element, depth + 1, nodes);
      if (element == zc::none) return zc::none;
      ZC_IF_SOME(value, element) {
        return publish(
            type::semantic::TypeData(type::semantic::FixedArrayTypeData{value, array.length}));
      }
    }
    if (data.is<type::semantic::FunctionTypeData>()) {
      const auto& function = data.get<type::semantic::FunctionTypeData>();
      auto parameters = rebuildSequence(function.parameters.asPtr());
      auto success = rebuild(function.success, depth + 1, nodes);
      if (parameters == zc::none || success == zc::none) return zc::none;
      zc::Maybe<identity::SemanticTypeId> raises;
      ZC_IF_SOME(value, function.raises) {
        auto rebuilt = rebuild(value, depth + 1, nodes);
        if (rebuilt == zc::none) return zc::none;
        ZC_IF_SOME(id, rebuilt) { raises = id; }
      }
      ZC_IF_SOME(parameterValues, parameters) {
        ZC_IF_SOME(successValue, success) {
          return publish(type::semantic::TypeData(type::semantic::FunctionTypeData{
              zc::mv(parameterValues), successValue, zc::mv(raises)}));
        }
      }
    }
    if (data.is<type::semantic::NominalTypeData>()) {
      const auto& nominal = data.get<type::semantic::NominalTypeData>();
      auto arguments = rebuildSequence(nominal.arguments.asPtr());
      if (arguments == zc::none) return zc::none;
      ZC_IF_SOME(value, arguments) {
        return publish(type::semantic::TypeData(
            type::semantic::NominalTypeData{nominal.definition, zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::UnionTypeData>()) {
      auto alternatives =
          rebuildSequence(data.get<type::semantic::UnionTypeData>().alternatives.asPtr());
      if (alternatives == zc::none) return zc::none;
      ZC_IF_SOME(value, alternatives) {
        return publish(type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::IntersectionTypeData>()) {
      auto conjuncts =
          rebuildSequence(data.get<type::semantic::IntersectionTypeData>().conjuncts.asPtr());
      if (conjuncts == zc::none) return zc::none;
      ZC_IF_SOME(value, conjuncts) {
        return publish(
            type::semantic::TypeData(type::semantic::IntersectionTypeData{zc::mv(value)}));
      }
    }
    if (data.is<type::semantic::ReferenceTypeData>()) {
      const auto& reference = data.get<type::semantic::ReferenceTypeData>();
      auto referent = rebuild(reference.referent, depth + 1, nodes);
      if (referent == zc::none) return zc::none;
      ZC_IF_SOME(value, referent) {
        return publish(type::semantic::TypeData(
            type::semantic::ReferenceTypeData{reference.mutability, value}));
      }
    }
    if (data.is<type::semantic::RawPointerTypeData>()) {
      const auto& pointer = data.get<type::semantic::RawPointerTypeData>();
      auto pointee = rebuild(pointer.pointee, depth + 1, nodes);
      if (pointee == zc::none) return zc::none;
      ZC_IF_SOME(value, pointee) {
        return publish(type::semantic::TypeData(
            type::semantic::RawPointerTypeData{pointer.mutability, value}));
      }
    }
    if (data.is<type::semantic::ExistentialTypeData>()) {
      const auto& existential = data.get<type::semantic::ExistentialTypeData>();
      auto rebuildInterface = [&](const type::semantic::ExistentialInterfaceData& interface)
          -> zc::Maybe<type::semantic::ExistentialInterfaceData> {
        auto arguments = rebuildSequence(interface.arguments.asPtr());
        if (arguments == zc::none) return zc::none;
        ZC_IF_SOME(value, arguments) {
          return type::semantic::ExistentialInterfaceData{interface.definition, zc::mv(value)};
        }
        return zc::none;
      };
      auto principal = rebuildInterface(existential.principal);
      if (principal == zc::none) return zc::none;
      zc::Vector<type::semantic::ExistentialInterfaceData> additional;
      for (const auto& interface : existential.additionalInterfaces) {
        auto rebuilt = rebuildInterface(interface);
        if (rebuilt == zc::none) return zc::none;
        ZC_IF_SOME(value, rebuilt) { additional.add(zc::mv(value)); }
      }
      zc::Vector<identity::DefId> markers(existential.markers.size());
      for (const auto marker : existential.markers) { markers.add(marker); }
      zc::Vector<type::semantic::AssociatedTypeBindingData> bindings;
      for (const auto& binding : existential.associatedBindings) {
        auto bindingType = rebuild(binding.type, depth + 1, nodes);
        if (bindingType == zc::none) return zc::none;
        ZC_IF_SOME(value, bindingType) {
          bindings.add(type::semantic::AssociatedTypeBindingData{binding.associated, value});
        }
      }
      ZC_IF_SOME(principalValue, principal) {
        return publish(type::semantic::TypeData(type::semantic::ExistentialTypeData{
            zc::mv(principalValue), zc::mv(additional), zc::mv(markers), zc::mv(bindings)}));
      }
    }
    if (data.is<type::semantic::InterfaceBoundTypeData>()) {
      const auto& interface = data.get<type::semantic::InterfaceBoundTypeData>().interface;
      auto arguments = rebuildSequence(interface.arguments.asPtr());
      if (arguments == zc::none) return zc::none;
      ZC_IF_SOME(value, arguments) {
        return publish(type::semantic::TypeData(type::semantic::InterfaceBoundTypeData{
            type::semantic::InterfaceInstantiation{interface.interface, zc::mv(value)}}));
      }
    }
    return zc::none;
  }

  type::SemanticTypeStore& semanticTypes;
  zc::ArrayPtr<const type::semantic::TypeSubstitution> substitutions;
};

const signature::SemanticSignature* resolveSignaturePointer(const EventOverlayInput& input,
                                                            identity::DefId definition) {
  const signature::SemanticSignature* local = nullptr;
  for (const auto& value : input.body.signatureFacts.signatures()) {
    if (value.definition == definition) {
      local = &value;
      break;
    }
  }
  const signature::SemanticSignature* imported = nullptr;
  auto importedMaybe = input.body.importedSignatures.supportDefinition(definition);
  ZC_IF_SOME(value, importedMaybe) { imported = &value; }
  if (local != nullptr && imported != nullptr) return nullptr;
  if (local != nullptr) return local;
  return imported;
}

zc::Maybe<identity::DefId> materializedDefinitionForType(const EventOverlayInput& input,
                                                         identity::DefId definition) {
  auto entry = input.body.identities.definition(definition);
  ZC_IF_SOME(value, entry) { return value.handle(); }
  return zc::none;
}

struct StoredField final {
  identity::DefId field;
  identity::SemanticTypeId type;
};

/// \brief Enumerates the stored fields of one closed nominal struct type in declaration order.
///
/// Returns none for types with no projectable stored fields (primitives, tuples, objects,
/// enums, or any type whose signature cannot be resolved).
zc::Maybe<zc::Vector<StoredField>> enumerateStoredFields(const EventOverlayInput& input,
                                                         identity::SemanticTypeId typeId) {
  auto lookup = input.body.semanticTypes.get(typeId);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominal = data.get<type::semantic::NominalTypeData>();
  auto materialized = materializedDefinitionForType(input, nominal.definition);
  if (materialized == zc::none) return zc::none;
  identity::DefId definition;
  ZC_IF_SOME(value, materialized) { definition = value; }
  const auto* selected = resolveSignaturePointer(input, definition);
  if (selected == nullptr) return zc::none;
  if (selected->definitionKind != identity::DefinitionKind::Struct) return zc::none;
  if (!selected->payload.variant().is<signature::NominalSignature>()) return zc::none;
  const auto& nominalSignature = selected->payload.variant().get<signature::NominalSignature>();
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!signature::nominalTypeSubstitutions(input.body.identities, definition, nominalSignature,
                                           nominal, substitutions)) {
    return zc::none;
  }
  ComponentTypeRebuilder rebuilder(input.body.semanticTypes, substitutions.asPtr());
  zc::Vector<StoredField> fields;
  for (const auto field : nominalSignature.fields) {
    const auto* fieldSignature = resolveSignaturePointer(input, field);
    if (fieldSignature == nullptr) return zc::none;
    if (fieldSignature->definitionKind != identity::DefinitionKind::Field ||
        !fieldSignature->payload.variant().is<signature::ValueSignature>() ||
        !fieldSignature->scope.variant().is<signature::MemberSignatureScope>() ||
        fieldSignature->scope.variant().get<signature::MemberSignatureScope>().owner !=
            definition) {
      return zc::none;
    }
    auto component =
        rebuilder.rebuild(fieldSignature->payload.variant().get<signature::ValueSignature>().type);
    if (component == zc::none) return zc::none;
    ZC_IF_SOME(value, component) { fields.add(StoredField{field, value}); }
  }
  return fields;
}

/// \brief Resolves the declared deinitializer of one closed nominal struct type.
///
/// Returns the deinitializer definition for struct nominals that declare one,
/// and none for primitives, tuples, objects, enums, or structs without a deinitializer.
zc::Maybe<identity::DefId> directDeinitializerForType(const EventOverlayInput& input,
                                                      identity::SemanticTypeId typeId) {
  auto lookup = input.body.semanticTypes.get(typeId);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominal = data.get<type::semantic::NominalTypeData>();
  auto materialized = materializedDefinitionForType(input, nominal.definition);
  if (materialized == zc::none) return zc::none;
  identity::DefId definition;
  ZC_IF_SOME(value, materialized) { definition = value; }
  const auto* selected = resolveSignaturePointer(input, definition);
  if (selected == nullptr) return zc::none;
  if (selected->definitionKind != identity::DefinitionKind::Struct) return zc::none;
  if (!selected->payload.variant().is<signature::NominalSignature>()) return zc::none;
  const auto& nominalSignature = selected->payload.variant().get<signature::NominalSignature>();
  for (const auto member : nominalSignature.members) {
    auto memberEntry = input.body.identities.definition(member);
    if (memberEntry == zc::none) return zc::none;
    ZC_IF_SOME(value, memberEntry) {
      if (value.record().kind() == identity::DefinitionKind::Destructor) { return member; }
    }
  }
  return zc::none;
}

struct ProjectionQueryNode final {
  mir::MirPlace place;
  identity::SemanticTypeId valueType;
  MarkerUseKey copyKey;
  MarkerUseKey linearKey;
  bool copyPositive;
  bool linearPositive;
  zc::Maybe<identity::DefId> directDeinitializer;
  zc::Vector<ProjectionQueryNode> children;
};

/// \brief Phase one: query Copy and Linear at one place and recursively discover descendants.
zc::Maybe<ProjectionQueryNode> discoverProjectionNode(zc::Vector<MarkerUse>& markerUses,
                                                      checker::marker::MarkerProofEngine& proofs,
                                                      const EventOverlayInput& input,
                                                      const MirEventKey& initialization,
                                                      mir::MirPlace&& place, identity::DefId copy,
                                                      identity::DefId linear) {
  const auto valueType = place.resultType();
  const auto local = place.local();
  const auto rootType = place.rootType();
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
  auto directDeinitializer = directDeinitializerForType(input, valueType);
  zc::Vector<ProjectionQueryNode> children;
  if (directDeinitializer == zc::none) {
    auto fields = enumerateStoredFields(input, valueType);
    ZC_IF_SOME(fieldList, fields) {
      for (const auto& field : fieldList) {
        zc::Vector<mir::MirProjection> projections;
        for (const auto& proj : place.projections()) { projections.add(proj.clone()); }
        projections.add(mir::MirProjection::field(field.field, valueType, field.type));
        mir::MirPlace childPlace(local, rootType, zc::mv(projections), field.type);
        auto child = discoverProjectionNode(markerUses, proofs, input, initialization,
                                            zc::mv(childPlace), copy, linear);
        if (child == zc::none) return zc::none;
        ZC_IF_SOME(value, child) { children.add(zc::mv(value)); }
      }
    }
  }
  return ProjectionQueryNode{zc::mv(place),
                             valueType,
                             copyKey,
                             linearKey,
                             copyPositive,
                             linearPositive,
                             zc::mv(directDeinitializer),
                             zc::mv(children)};
}

/// \brief Phase two: postorder fold of one projection query node into drop-plan components.
zc::Maybe<zc::Vector<LogicalDropPlanComponent>> foldProjectionTree(ProjectionQueryNode&& node) {
  if (node.directDeinitializer != zc::none) {
    // Case 1: direct deinitializer action; emit maximal component, suppress descendants.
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
    // Case 2: Linear+ Copy+; require every immediate child Copy+; emit root only.
    for (const auto& child : node.children) {
      if (!child.copyPositive) return zc::none;
    }
    zc::Vector<LogicalDropPlanComponent> result;
    zc::Maybe<LogicalDropAction> noAction;
    result.add(LogicalDropPlanComponent{zc::mv(node.place), node.valueType, zc::mv(noAction),
                                        node.copyKey, node.linearKey, 0});
    return result;
  }
  // Fold children in reverse declaration order (cleanup order: last-declared field first).
  zc::Vector<LogicalDropPlanComponent> childComponents;
  for (size_t i = node.children.size(); i > 0; --i) {
    auto folded = foldProjectionTree(zc::mv(node.children[i - 1]));
    if (folded == zc::none) return zc::none;
    ZC_IF_SOME(value, folded) {
      for (auto& comp : value) { childComponents.add(zc::mv(comp)); }
    }
  }
  if (node.linearPositive) {
    // Case 3: Linear+ Copy-; emit root; Builtin action when child fold is non-empty.
    zc::Vector<LogicalDropPlanComponent> result;
    zc::Maybe<LogicalDropAction> action;
    if (!childComponents.empty()) {
      action = LogicalDropAction(LogicalDropBuiltinAction{node.valueType});
    }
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

bool appendLogicalDropPlan(zc::Vector<LogicalDropPlan>& plans, zc::Vector<MarkerUse>& markerUses,
                           checker::marker::MarkerProofEngine& proofs,
                           const EventOverlayInput& input, const MirEventKey& initialization,
                           const mir::MirPlace& root, const MarkerUse& copyUse,
                           const MarkerUse& linearUse, identity::DefId copy,
                           identity::DefId linear) {
  // Capture root decisions before descendant discovery appends to markerUses and invalidates refs.
  const bool copyPositive = copyUse.decision.is<MarkerDecisionPositive>();
  const bool linearPositive = linearUse.decision.is<MarkerDecisionPositive>();
  const MarkerUseKey copyKey = copyUse.key;
  const MarkerUseKey linearKey = linearUse.key;
  auto directDeinitializer = directDeinitializerForType(input, root.resultType());
  zc::Vector<ProjectionQueryNode> children;
  if (directDeinitializer == zc::none) {
    auto fields = enumerateStoredFields(input, root.resultType());
    ZC_IF_SOME(fieldList, fields) {
      for (const auto& field : fieldList) {
        zc::Vector<mir::MirProjection> projections;
        for (const auto& proj : root.projections()) { projections.add(proj.clone()); }
        projections.add(mir::MirProjection::field(field.field, root.resultType(), field.type));
        mir::MirPlace childPlace(root.local(), root.rootType(), zc::mv(projections), field.type);
        auto child = discoverProjectionNode(markerUses, proofs, input, initialization,
                                            zc::mv(childPlace), copy, linear);
        if (child == zc::none) return false;
        ZC_IF_SOME(value, child) { children.add(zc::mv(value)); }
      }
    }
  }
  ProjectionQueryNode rootNode{
      root.clone(),   root.resultType(),           copyKey,         linearKey, copyPositive,
      linearPositive, zc::mv(directDeinitializer), zc::mv(children)};
  auto components = foldProjectionTree(zc::mv(rootNode));
  if (components == zc::none) return false;
  ZC_IF_SOME(value, components) {
    for (uint32_t ordinal = 0; ordinal < value.size(); ++ordinal) {
      value[ordinal].declarationOrdinal = ordinal;
    }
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
  for (size_t index = 1; index < plans.size(); ++index) {
    auto currentPlan = zc::mv(plans[index]);
    auto currentKey = zc::mv(keys[index]);
    size_t insertion = index;
    while (insertion > 0 && lessBytes(currentKey.asPtr(), keys[insertion - 1].asPtr())) {
      plans[insertion] = zc::mv(plans[insertion - 1]);
      keys[insertion] = zc::mv(keys[insertion - 1]);
      --insertion;
    }
    plans[insertion] = zc::mv(currentPlan);
    keys[insertion] = zc::mv(currentKey);
  }
  for (size_t index = 1; index < keys.size(); ++index) {
    if (!lessBytes(keys[index - 1].asPtr(), keys[index].asPtr())) return false;
  }
  return true;
}

zc::Maybe<DeferredActivationFact> projectDeferredActivation(const EventOverlayInput& input,
                                                            const mir::MirFunction& function,
                                                            const mir::MirBasicBlock& block,
                                                            const mir::MirCallTerminator& call) {
  if (call.effect.kind() != mir::MirCallEffectKind::ActivateMutableReceiver) { return zc::none; }
  const auto activated = call.effect.activatedMutableReceiver();
  if (activated == zc::none) return zc::none;
  zc::Maybe<const hir::HirReceiverCallExpression&> receiverCall;
  for (const auto& candidate : input.hir.receiverCalls()) {
    if (!call.callee.isSourceFor(candidate.callee) ||
        !sameSpan(candidate.sourceSpan, block.terminator.sourceSpan())) {
      continue;
    }
    if (receiverCall != zc::none) return zc::none;
    receiverCall = candidate;
  }
  if (receiverCall == zc::none) return zc::none;

  zc::Maybe<uint32_t> issueOrdinal;
  for (uint32_t ordinal = 0; ordinal < block.statements.size(); ++ordinal) {
    const auto& statement = block.statements[ordinal];
    if (statement.kind() != mir::MirStatementKind::BorrowCreation) continue;
    const auto& borrow = statement.borrowCreationValue();
    if (borrow.kind != mir::MirBorrowKind::Mutable ||
        borrow.destination.local() != ZC_ASSERT_NONNULL(activated)) {
      continue;
    }
    if (issueOrdinal != zc::none) return zc::none;
    issueOrdinal = ordinal;
  }
  if (issueOrdinal == zc::none) return zc::none;

  ZC_IF_SOME(hirCall, receiverCall) {
    zc::Vector<checker::checked::ReceiverAdjustmentStep> steps;
    for (const auto step : hirCall.receiverAdjustments) { steps.add(step); }
    const MirEventKey issue{
        MirLocation{function.owner,
                    MirPoint::beforeStatement(block.id, ZC_ASSERT_NONNULL(issueOrdinal))},
        1};
    const MirEventKey receiverSource{
        MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
    const MirEventKey activation{
        MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 1};
    return DeferredActivationFact{LoanKey{issue},
                                  receiverSource,
                                  activation,
                                  hirCall.receiverMode,
                                  hirCall.receiverSourceType,
                                  hirCall.receiverType,
                                  zc::mv(steps)};
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::SourceSpan> sourceForEvent(const mir::MirFunction& function,
                                               const MirEventKey& event) {
  if (event.location.owner != function.owner) return zc::none;
  const auto& point = event.location.point;
  if (point.kind() == MirPointKind::Entry) {
    if (event.operandOrdinal >= function.locals.size()) return zc::none;
    return function.locals[event.operandOrdinal].sourceSpan.clone();
  }

  mir::MirBlockId block;
  switch (point.kind()) {
    case MirPointKind::BeforeStatement:
      block = point.beforeStatementValue().block;
      break;
    case MirPointKind::AfterStatement:
      block = point.afterStatementValue().block;
      break;
    case MirPointKind::BeforeTerminator:
      block = point.beforeTerminatorValue().block;
      break;
    case MirPointKind::Edge:
      block = point.edgeValue().from;
      break;
    case MirPointKind::Exit:
      block = point.exitValue().block;
      break;
    case MirPointKind::Entry:
      ZC_UNREACHABLE
  }
  for (const auto& candidate : function.blocks) {
    if (candidate.id != block) continue;
    if (point.kind() == MirPointKind::BeforeStatement) {
      const auto ordinal = point.beforeStatementValue().ordinal;
      if (ordinal >= candidate.statements.size()) return zc::none;
      return candidate.statements[ordinal].sourceSpan().clone();
    }
    if (point.kind() == MirPointKind::AfterStatement) {
      const auto ordinal = point.afterStatementValue().ordinal;
      if (ordinal >= candidate.statements.size()) return zc::none;
      return candidate.statements[ordinal].sourceSpan().clone();
    }
    return candidate.terminator.sourceSpan().clone();
  }
  return zc::none;
}

zc::Maybe<zc::Vector<MirEventSource>> projectSourceMap(const mir::MirFunction& function,
                                                       const zc::Vector<MirEventSlot>& slots) {
  zc::Vector<MirEventSource> sources;
  for (const auto& slot : slots) {
    auto span = sourceForEvent(function, slot.key);
    if (span == zc::none) return zc::none;
    ZC_IF_SOME(value, span) { sources.add(MirEventSource{slot.key, zc::mv(value)}); }
  }
  sortSources(sources);
  for (size_t index = 1; index < sources.size(); ++index) {
    if (sources[index - 1].key == sources[index].key) return zc::none;
  }
  return sources;
}

bool sortFunctions(zc::Vector<FunctionEventOverlay>& functions,
                   const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& function : functions) {
    auto key = identities.definition(function.owner);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(value.key().encode()); }
  }
  for (size_t index = 1; index < functions.size(); ++index) {
    auto currentFunction = zc::mv(functions[index]);
    auto currentKey = zc::mv(keys[index]);
    size_t insertion = index;
    while (insertion > 0 && lessBytes(currentKey.asPtr(), keys[insertion - 1].asPtr())) {
      functions[insertion] = zc::mv(functions[insertion - 1]);
      keys[insertion] = zc::mv(keys[insertion - 1]);
      --insertion;
    }
    functions[insertion] = zc::mv(currentFunction);
    keys[insertion] = zc::mv(currentKey);
  }
  return true;
}

bool sameMirPlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  if (left.local() != right.local() || left.rootType() != right.rootType() ||
      left.resultType() != right.resultType() ||
      left.projections().size() != right.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < left.projections().size(); ++index) {
    const auto& lp = left.projections()[index];
    const auto& rp = right.projections()[index];
    if (lp.kind() != rp.kind() || lp.inputType() != rp.inputType() ||
        lp.resultType() != rp.resultType()) {
      return false;
    }
    switch (lp.kind()) {
      case mir::MirProjectionKind::Field:
        if (lp.fieldValue().field != rp.fieldValue().field) return false;
        break;
      case mir::MirProjectionKind::Index:
        if (lp.indexValue().index != rp.indexValue().index) return false;
        break;
      case mir::MirProjectionKind::Dereference:
        break;
      case mir::MirProjectionKind::Downcast:
        if (lp.downcastValue().variant != rp.downcastValue().variant) return false;
        break;
      case mir::MirProjectionKind::Subslice:
        if (lp.subsliceValue().first != rp.subsliceValue().first ||
            lp.subsliceValue().pastLast != rp.subsliceValue().pastLast) {
          return false;
        }
        break;
    }
  }
  return true;
}

/// \brief Reports whether one statement constructs a closure value.
///
/// Closure construction is not yet admitted by surface admission, so no MIR
/// statement can construct a closure today and this reports false for every
/// statement. This is the single capture-boundary hook shared by the builder
/// and the verifier: when closures are admitted, the predicate gains the
/// closure check and both paths start emitting EventRole::Capture on
/// the construction commit event.
bool isClosureConstruction(const mir::MirStatement& statement) noexcept {
  switch (statement.kind()) {
    case mir::MirStatementKind::Assign:
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead:
    case mir::MirStatementKind::BorrowCreation:
    case mir::MirStatementKind::SetDiscriminant:
    case mir::MirStatementKind::Deinitialize:
    case mir::MirStatementKind::UnsafeScopeBoundary:
      return false;
  }
  return false;
}

/// \brief Returns true when a move assignment reinterprets a value to a different type.
///
/// A type-changing move is the MIR projection of a checked-cast transmute: the
/// operand's bits are preserved but its result type differs from the destination.
/// The overlay emits cast-carrier roles and a resource plan for each such move.
bool isTypeChangingMove(const mir::MirAssignmentStatement& assignment) {
  if (assignment.value.kind() != mir::MirRvalueKind::Use) return false;
  const auto& operand = assignment.value.useValue().operand;
  if (operand.kind() != mir::MirOperandKind::Move) return false;
  return operand.place().resultType() != assignment.destination.resultType();
}

/// \brief Builds one verified cast-resource plan for a type-changing move assignment.
///
/// The carrier is initialized at the source event and transferred at the commit
/// event. A type-changing move has no failure edge, so the mode is Guaranteed and
/// the route proof is Identity (the resource subject is preserved unchanged).
zc::Maybe<VerifiedCastResourcePlanFact> buildCastResourcePlan(
    const mir::MirFunction& function, const mir::MirBasicBlock& block, uint32_t statementOrdinal,
    const mir::MirAssignmentStatement& assignment) {
  const auto& operand = assignment.value.useValue().operand;
  const MirEventKey carrierEvent{
      MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)}, 0};
  const MirEventKey successEvent{
      MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)}, 2};
  zc::Vector<CastResourceRoute> routes;
  routes.add(CastResourceRoute{operand.place().clone(), assignment.destination.clone(),
                               CastResourceRouteProof(CastResourceRouteIdentity{})});
  return VerifiedCastResourcePlanFact{CastCarrierKey{carrierEvent},
                                      checker::checked::CastMode::Guaranteed,
                                      checker::checked::CastKind::RawPointerReinterpret,
                                      operand.place().resultType(),
                                      assignment.destination.resultType(),
                                      assignment.destination.resultType(),
                                      carrierEvent,
                                      successEvent,
                                      zc::mv(routes)};
}

bool sortCastResourcePlans(zc::Vector<VerifiedCastResourcePlanFact>& plans,
                           const checker::CheckerIdentityAuthority& identities) {
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto& plan : plans) {
    auto key = encodeEventKey(plan.key.check, identities);
    if (key == zc::none) return false;
    ZC_IF_SOME(value, key) { keys.add(zc::mv(value)); }
  }
  for (size_t index = 1; index < plans.size(); ++index) {
    auto currentPlan = zc::mv(plans[index]);
    auto currentKey = zc::mv(keys[index]);
    size_t insertion = index;
    while (insertion > 0 && lessBytes(currentKey.asPtr(), keys[insertion - 1].asPtr())) {
      plans[insertion] = zc::mv(plans[insertion - 1]);
      keys[insertion] = zc::mv(keys[insertion - 1]);
      --insertion;
    }
    plans[insertion] = zc::mv(currentPlan);
    keys[insertion] = zc::mv(currentKey);
  }
  for (size_t index = 1; index < keys.size(); ++index) {
    if (!lessBytes(keys[index - 1].asPtr(), keys[index].asPtr())) return false;
  }
  return true;
}

/// \brief Returns true when the semantic type is a raw pointer.
bool isRawPointerType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::RawPointerTypeData>();
}

/// \brief Returns true when a place's projection chain dereferences a raw pointer.
///
/// A raw-pointer dereference is an unsafe operation: the MIR builder wraps it in
/// Enter/Exit unsafe-scope boundary statements, and the overlay projects one
/// MirUnsafeOccurrence per detected dereference so the init-fact source verifier
/// can enforce that every raw-pointer boundary is acknowledged.
bool placeHasRawPointerDereference(const mir::MirPlace& place,
                                   const type::SemanticTypeStore& semanticTypes) {
  for (const auto& projection : place.projections()) {
    if (projection.kind() != mir::MirProjectionKind::Dereference) continue;
    if (isRawPointerType(semanticTypes, projection.inputType())) return true;
  }
  return false;
}

bool operandHasRawPointerDereference(const mir::MirOperand& operand,
                                     const type::SemanticTypeStore& semanticTypes) {
  if (operand.kind() == mir::MirOperandKind::Constant) return false;
  return placeHasRawPointerDereference(operand.place(), semanticTypes);
}

bool rvalueHasRawPointerDereference(const mir::MirRvalue& rvalue,
                                    const type::SemanticTypeStore& semanticTypes) {
  switch (rvalue.kind()) {
    case mir::MirRvalueKind::Use:
      return operandHasRawPointerDereference(rvalue.useValue().operand, semanticTypes);
    case mir::MirRvalueKind::NominalAggregate:
      for (const auto& element : rvalue.nominalAggregateValue().elements) {
        if (operandHasRawPointerDereference(element.operand, semanticTypes)) return true;
      }
      return false;
    case mir::MirRvalueKind::Comparison:
      return operandHasRawPointerDereference(rvalue.comparisonValue().left, semanticTypes) ||
             operandHasRawPointerDereference(rvalue.comparisonValue().right, semanticTypes);
    case mir::MirRvalueKind::Arithmetic:
      return operandHasRawPointerDereference(rvalue.arithmeticValue().left, semanticTypes) ||
             operandHasRawPointerDereference(rvalue.arithmeticValue().right, semanticTypes);
    case mir::MirRvalueKind::Erase:
      return operandHasRawPointerDereference(rvalue.eraseValue().source, semanticTypes);
    case mir::MirRvalueKind::ErrorUnion:
      return operandHasRawPointerDereference(rvalue.errorUnionValue().payload, semanticTypes);
    case mir::MirRvalueKind::ExtractField:
      return operandHasRawPointerDereference(rvalue.extractFieldValue().source, semanticTypes);
    case mir::MirRvalueKind::FunctionAddress:
      return false;
  }
  return false;
}

bool statementHasRawPointerDereference(const mir::MirStatement& statement,
                                       const type::SemanticTypeStore& semanticTypes) {
  switch (statement.kind()) {
    case mir::MirStatementKind::Assign: {
      const auto& assign = statement.assignmentValue();
      return placeHasRawPointerDereference(assign.destination, semanticTypes) ||
             rvalueHasRawPointerDereference(assign.value, semanticTypes);
    }
    case mir::MirStatementKind::BorrowCreation: {
      const auto& borrow = statement.borrowCreationValue();
      return placeHasRawPointerDereference(borrow.destination, semanticTypes) ||
             placeHasRawPointerDereference(borrow.source, semanticTypes);
    }
    case mir::MirStatementKind::SetDiscriminant:
      return placeHasRawPointerDereference(statement.setDiscriminantValue().destination,
                                           semanticTypes);
    case mir::MirStatementKind::Deinitialize:
      return placeHasRawPointerDereference(statement.deinitializeValue().destination,
                                           semanticTypes);
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead:
    case mir::MirStatementKind::UnsafeScopeBoundary:
      return false;
  }
  return false;
}

bool terminatorHasRawPointerDereference(const mir::MirTerminator& terminator,
                                        const type::SemanticTypeStore& semanticTypes) {
  switch (terminator.kind()) {
    case mir::MirTerminatorKind::Return: {
      bool found = false;
      ZC_IF_SOME(value, terminator.returnValue().value) {
        found = operandHasRawPointerDereference(value, semanticTypes);
      }
      return found;
    }
    case mir::MirTerminatorKind::Call: {
      const auto& call = terminator.callValue();
      if (placeHasRawPointerDereference(call.destination, semanticTypes)) return true;
      for (const auto& argument : call.arguments) {
        if (operandHasRawPointerDereference(argument, semanticTypes)) return true;
      }
      return false;
    }
    case mir::MirTerminatorKind::IndirectCall: {
      const auto& call = terminator.indirectCallValue();
      if (placeHasRawPointerDereference(call.destination, semanticTypes)) return true;
      if (operandHasRawPointerDereference(call.receiver, semanticTypes)) return true;
      for (const auto& argument : call.arguments) {
        if (operandHasRawPointerDereference(argument, semanticTypes)) return true;
      }
      return false;
    }
    case mir::MirTerminatorKind::CodePointerCall: {
      const auto& call = terminator.codePointerCallValue();
      if (placeHasRawPointerDereference(call.destination, semanticTypes)) return true;
      if (operandHasRawPointerDereference(call.function, semanticTypes)) return true;
      for (const auto& argument : call.arguments) {
        if (operandHasRawPointerDereference(argument, semanticTypes)) return true;
      }
      return false;
    }
    case mir::MirTerminatorKind::SwitchInt:
      return operandHasRawPointerDereference(terminator.switchIntValue().discriminant,
                                             semanticTypes);
    case mir::MirTerminatorKind::TaskSpawn: {
      const auto& spawn = terminator.taskSpawnValue();
      return operandHasRawPointerDereference(spawn.argument, semanticTypes) ||
             placeHasRawPointerDereference(spawn.destination, semanticTypes);
    }
    case mir::MirTerminatorKind::TaskJoin: {
      const auto& join = terminator.taskJoinValue();
      return operandHasRawPointerDereference(join.handle, semanticTypes) ||
             placeHasRawPointerDereference(join.destination, semanticTypes);
    }
    case mir::MirTerminatorKind::Goto:
    case mir::MirTerminatorKind::Unreachable:
      return false;
  }
  return false;
}

/// \brief Appends the overlay Source/Commit slots, marker uses, and logical
/// drop plan for one RFC 0060 task terminator. This mirrors the direct-call
/// terminator projection minus receiver activation, which freestanding task
/// calls never carry. Shared by the candidate builder and the expected-overlay
/// reconstructor so both rails emit identical task events.
bool appendTaskTerminatorOverlay(const mir::MirFunction& function, const mir::MirBasicBlock& block,
                                 const EventOverlayInput& input,
                                 checker::marker::MarkerProofEngine& proofs, identity::DefId copy,
                                 identity::DefId linear, zc::Vector<MirEventSlot>& slots,
                                 zc::Vector<MarkerUse>& markerUses,
                                 zc::Vector<LogicalDropPlan>& logicalDropPlans,
                                 uint32_t& terminatorOrdinal) {
  const auto operandRoles = [](mir::MirOperandKind kind) -> zc::Vector<EventRole> {
    zc::Vector<EventRole> roles;
    switch (kind) {
      case mir::MirOperandKind::Copy:
        roles.add(EventRole::OperandRead);
        roles.add(EventRole::OperandCopy);
        return roles;
      case mir::MirOperandKind::Move:
        roles.add(EventRole::OperandRead);
        roles.add(EventRole::OperandMove);
        return roles;
      case mir::MirOperandKind::Constant:
        roles.add(EventRole::ConstantOperand);
        return roles;
    }
    return roles;
  };
  const mir::MirOperand* operand;
  const mir::MirPlace* destination;
  mir::MirBlockId normalTarget;
  if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn) {
    const auto& spawn = block.terminator.taskSpawnValue();
    operand = &spawn.argument;
    destination = &spawn.destination;
    normalTarget = spawn.normalTarget;
  } else {
    const auto& join = block.terminator.taskJoinValue();
    operand = &join.handle;
    destination = &join.destination;
    normalTarget = join.normalTarget;
  }
  const MirEventKey sourceEvent{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                terminatorOrdinal++};
  slots.add(MirEventSlot{sourceEvent, EventStage::Source, operandRoles(operand->kind())});
  if (operand->kind() == mir::MirOperandKind::Copy &&
      !appendMarkerUse(markerUses, proofs, input, sourceEvent, copy,
                       operand->place().resultType())) {
    return false;
  }
  zc::Vector<EventRole> commitRoles;
  commitRoles.add(EventRole::DestinationWrite);
  slots.add(MirEventSlot{
      MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, normalTarget)}, 0},
      EventStage::Commit, zc::mv(commitRoles)});
  const MirEventKey initialization{
      MirLocation{function.owner, MirPoint::edge(block.id, 0, normalTarget)}, 0};
  if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                       destination->resultType()) ||
      !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                       destination->resultType())) {
    return false;
  }
  if (markerUses.size() < 2 ||
      !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                             *destination, markerUses[markerUses.size() - 2],
                             markerUses[markerUses.size() - 1], copy, linear)) {
    return false;
  }
  return true;
}

/// \brief Appends one unsafe occurrence for a raw-pointer dereference at the
/// given event, with acknowledgement set to the dominating unsafe-enter event
/// (or none when the dereference is outside every unsafe scope).
void appendUnsafeOccurrence(zc::Vector<MirUnsafeOccurrence>& occurrences, const MirEventKey& event,
                            const zc::Vector<MirEventKey>& unsafeEnterStack,
                            const identity::SourceSpan& sourceSpan) {
  zc::Maybe<MirEventKey> acknowledgement = zc::none;
  if (!unsafeEnterStack.empty()) { acknowledgement = unsafeEnterStack.back(); }
  occurrences.add(MirUnsafeOccurrence{UnsafeBoundaryKey{event, 0},
                                      checker::checked::UnsafeOperation::RawDereference,
                                      checker::checked::UnsafeRequirement::RawPointerBoundary,
                                      zc::mv(acknowledgement), sourceSpan.clone()});
}

zc::Maybe<zc::Vector<FunctionEventOverlay>> projectCandidateFunctions(
    const EventOverlayInput& input, const checker::CheckerIdentityAuthority& identities) {
  const auto& builtMir = input.built;
  auto proofInput = checker::marker::MarkerProofInput::from(input.body);
  if (proofInput == zc::none) return zc::none;
  checker::marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
  const auto copy = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  const auto linear = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Linear);
  if (!copy.isValid() || !linear.isValid() || copy == linear) return zc::none;
  zc::Vector<FunctionEventOverlay> functions;
  for (const auto& function : builtMir.functions()) {
    // Destructor bodies are not analyzed as standalone overlay functions:
    // their cleanup is referenced declaratively through the drop plan's
    // declared deinitializer action and discharged by drop elaboration. An
    // empty or void-let deinit therefore contributes zero overlay functions.
    if (function.sourceDefinitionKind == identity::DefinitionKind::Destructor) continue;
    zc::Vector<MirEventSlot> slots;
    zc::Vector<DeferredActivationFact> deferredActivations;
    zc::Vector<MarkerUse> markerUses;
    zc::Vector<LogicalDropPlan> logicalDropPlans;
    zc::Vector<VerifiedCastResourcePlanFact> castResourcePlans;
    zc::Vector<mir::MirPlace> castDestinations;
    zc::Vector<MirUnsafeOccurrence> unsafeOccurrences;
    zc::Vector<MirEventKey> unsafeEnterStack;
    for (uint32_t ordinal = 0; ordinal < function.locals.size(); ++ordinal) {
      zc::Vector<EventRole> roles;
      const MirEventKey event{MirLocation{function.owner, MirPoint::entry()}, ordinal};
      roles.add(EventRole::EntryRoot);
      slots.add(MirEventSlot{event, EventStage::Commit, zc::mv(roles)});
    }
    for (const auto& block : function.blocks) {
      uint32_t statementOrdinal = 0;
      for (const auto& statement : block.statements) {
        auto emit = [&](uint32_t eventOrdinal, EventStage stage, zc::Vector<EventRole>&& roles) {
          slots.add(MirEventSlot{
              MirEventKey{MirLocation{function.owner,
                                      MirPoint::beforeStatement(block.id, statementOrdinal)},
                          eventOrdinal},
              stage, zc::mv(roles)});
        };
        switch (statement.kind()) {
          case mir::MirStatementKind::Assign: {
            zc::Vector<EventRole> operandRoles;
            const auto& rvalue = statement.assignmentValue().value;
            const bool typeChangingCast = isTypeChangingMove(statement.assignmentValue());
            if (rvalue.kind() == mir::MirRvalueKind::Use) {
              const auto& operand = rvalue.useValue().operand;
              switch (operand.kind()) {
                case mir::MirOperandKind::Copy:
                  operandRoles.add(EventRole::OperandRead);
                  operandRoles.add(EventRole::OperandCopy);
                  break;
                case mir::MirOperandKind::Move:
                  operandRoles.add(EventRole::OperandRead);
                  operandRoles.add(EventRole::OperandMove);
                  if (typeChangingCast) { operandRoles.add(EventRole::CastCarrierInitialize); }
                  break;
                case mir::MirOperandKind::Constant:
                  operandRoles.add(EventRole::ConstantOperand);
                  break;
              }
            } else {
              operandRoles.add(EventRole::ConstantOperand);
            }
            emit(0, EventStage::Source, zc::mv(operandRoles));
            if (rvalue.kind() == mir::MirRvalueKind::Use &&
                rvalue.useValue().operand.kind() == mir::MirOperandKind::Copy) {
              const auto& operand = rvalue.useValue().operand;
              const MirEventKey event{MirLocation{function.owner, MirPoint::beforeStatement(
                                                                      block.id, statementOrdinal)},
                                      0};
              if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                                   operand.place().resultType())) {
                return zc::none;
              }
            }
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            emit(1, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            if (typeChangingCast) { commitRoles.add(EventRole::CastCarrierTransfer); }
            if (isClosureConstruction(statement)) { commitRoles.add(EventRole::Capture); }
            emit(2, EventStage::Commit, zc::mv(commitRoles));
            if (typeChangingCast) {
              auto plan = buildCastResourcePlan(function, block, statementOrdinal,
                                                statement.assignmentValue());
              if (plan == zc::none) return zc::none;
              ZC_IF_SOME(value, plan) { castResourcePlans.add(zc::mv(value)); }
              castDestinations.add(statement.assignmentValue().destination.clone());
            }
            const MirEventKey initialization{
                MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)},
                2};
            if (rvalue.kind() == mir::MirRvalueKind::Use ||
                rvalue.kind() == mir::MirRvalueKind::NominalAggregate ||
                rvalue.kind() == mir::MirRvalueKind::Comparison ||
                rvalue.kind() == mir::MirRvalueKind::Arithmetic ||
                rvalue.kind() == mir::MirRvalueKind::FunctionAddress) {
              if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                                   statement.assignmentValue().destination.resultType()) ||
                  !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                                   statement.assignmentValue().destination.resultType())) {
                return zc::none;
              }
              if (markerUses.size() < 2 ||
                  !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input,
                                         initialization, statement.assignmentValue().destination,
                                         markerUses[markerUses.size() - 2],
                                         markerUses[markerUses.size() - 1], copy, linear)) {
                return zc::none;
              }
            }
            break;
          }
          case mir::MirStatementKind::StorageLive: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::StorageLive);
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
          case mir::MirStatementKind::StorageDead: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::StorageDead);
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
          case mir::MirStatementKind::BorrowCreation: {
            zc::Vector<EventRole> sourceRoles;
            sourceRoles.add(EventRole::OperandRead);
            emit(0, EventStage::Source, zc::mv(sourceRoles));
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::BorrowIssue);
            emit(1, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            emit(2, EventStage::Commit, zc::mv(commitRoles));
            break;
          }
          case mir::MirStatementKind::SetDiscriminant: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            zc::Vector<EventRole> commitRoles;
            commitRoles.add(EventRole::DestinationWrite);
            commitRoles.add(EventRole::SetDiscriminant);
            emit(1, EventStage::Commit, zc::mv(commitRoles));
            break;
          }
          case mir::MirStatementKind::Deinitialize: {
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            effectRoles.add(EventRole::Deinitialize);
            const auto& deinitPlace = statement.deinitializeValue().destination;
            for (const auto& castDestination : castDestinations) {
              if (sameMirPlace(deinitPlace, castDestination)) {
                effectRoles.add(EventRole::CastCarrierDrop);
                break;
              }
            }
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
          case mir::MirStatementKind::UnsafeScopeBoundary: {
            const auto& boundary = statement.unsafeScopeBoundaryValue();
            zc::Vector<EventRole> effectRoles;
            effectRoles.add(EventRole::Operation);
            if (boundary.kind == mir::MirUnsafeScopeBoundaryKind::Enter) {
              effectRoles.add(EventRole::UnsafeAcknowledgement);
              unsafeEnterStack.add(
                  MirEventKey{MirLocation{function.owner,
                                          MirPoint::beforeStatement(block.id, statementOrdinal)},
                              0});
            } else {
              if (!unsafeEnterStack.empty()) unsafeEnterStack.removeLast();
            }
            emit(0, EventStage::Effect, zc::mv(effectRoles));
            break;
          }
        }
        if (statementHasRawPointerDereference(statement, input.body.semanticTypes)) {
          appendUnsafeOccurrence(
              unsafeOccurrences,
              MirEventKey{MirLocation{function.owner,
                                      MirPoint::beforeStatement(block.id, statementOrdinal)},
                          0},
              unsafeEnterStack, statement.sourceSpan());
        }
        ++statementOrdinal;
      }
      uint32_t terminatorOrdinal = 0;
      if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
        ZC_IF_SOME(value, block.terminator.returnValue().value) {
          zc::Vector<EventRole> operandRoles;
          switch (value.kind()) {
            case mir::MirOperandKind::Copy:
              operandRoles.add(EventRole::OperandRead);
              operandRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              operandRoles.add(EventRole::OperandRead);
              operandRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              operandRoles.add(EventRole::ConstantOperand);
              break;
          }
          slots.add(MirEventSlot{
              MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                          terminatorOrdinal++},
              EventStage::Source, zc::mv(operandRoles)});
          if (value.kind() == mir::MirOperandKind::Copy) {
            const MirEventKey event{
                MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
            if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                                 value.place().resultType())) {
              return zc::none;
            }
          }
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
        const auto& call = block.terminator.indirectCallValue();
        if (call.unwindTarget != zc::none) return zc::none;
        if (call.effect.kind() != mir::MirCallEffectKind::NoActivation) return zc::none;
        // Receiver operand at ordinal 0.
        {
          zc::Vector<EventRole> receiverRoles;
          switch (call.receiver.kind()) {
            case mir::MirOperandKind::Copy:
              receiverRoles.add(EventRole::OperandRead);
              receiverRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              receiverRoles.add(EventRole::OperandRead);
              receiverRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              receiverRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(receiverRoles)});
          if (call.receiver.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               call.receiver.place().resultType())) {
            return zc::none;
          }
        }
        // Arguments at ordinal 1+.
        for (const auto& argument : call.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)},
                        0},
            EventStage::Commit, zc::mv(commitRoles)});
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             call.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             call.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   call.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
        const auto& pointerCall = block.terminator.codePointerCallValue();
        if (pointerCall.unwindTarget != zc::none) return zc::none;
        if (pointerCall.effect.kind() != mir::MirCallEffectKind::NoActivation) return zc::none;
        // Function pointer operand at ordinal 0.
        {
          zc::Vector<EventRole> pointerRoles;
          switch (pointerCall.function.kind()) {
            case mir::MirOperandKind::Copy:
              pointerRoles.add(EventRole::OperandRead);
              pointerRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              pointerRoles.add(EventRole::OperandRead);
              pointerRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              pointerRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(pointerRoles)});
          if (pointerCall.function.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               pointerCall.function.place().resultType())) {
            return zc::none;
          }
        }
        // Arguments at ordinal 1+.
        for (const auto& argument : pointerCall.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{
                MirLocation{function.owner, MirPoint::edge(block.id, 0, pointerCall.normalTarget)},
                0},
            EventStage::Commit, zc::mv(commitRoles)});
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, pointerCall.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             pointerCall.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             pointerCall.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   pointerCall.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
        const auto& call = block.terminator.callValue();
        if (call.unwindTarget != zc::none) return zc::none;
        for (const auto& argument : call.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)},
                        0},
            EventStage::Commit, zc::mv(commitRoles)});
        if (call.effect.commitsOnNormalEdge()) {
          if (call.effect.activatedMutableReceiver() == zc::none) return zc::none;
          zc::Vector<EventRole> activationRoles;
          activationRoles.add(EventRole::BorrowActivation);
          slots.add(MirEventSlot{
              MirEventKey{
                  MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 1},
              EventStage::Commit, zc::mv(activationRoles)});
          auto deferred = projectDeferredActivation(input, function, block, call);
          if (deferred == zc::none) return zc::none;
          ZC_IF_SOME(value, deferred) { deferredActivations.add(zc::mv(value)); }
        }
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             call.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             call.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   call.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
        const auto& discriminant = block.terminator.switchIntValue().discriminant;
        zc::Vector<EventRole> operandRoles;
        switch (discriminant.kind()) {
          case mir::MirOperandKind::Copy:
            operandRoles.add(EventRole::OperandRead);
            operandRoles.add(EventRole::OperandCopy);
            break;
          case mir::MirOperandKind::Move:
            operandRoles.add(EventRole::OperandRead);
            operandRoles.add(EventRole::OperandMove);
            break;
          case mir::MirOperandKind::Constant:
            operandRoles.add(EventRole::ConstantOperand);
            break;
        }
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                        terminatorOrdinal++},
            EventStage::Source, zc::mv(operandRoles)});
        if (discriminant.kind() == mir::MirOperandKind::Copy) {
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  0};
          if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                               discriminant.place().resultType())) {
            return zc::none;
          }
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn ||
                 block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
        if (!appendTaskTerminatorOverlay(function, block, input, proofs, copy, linear, slots,
                                         markerUses, logicalDropPlans, terminatorOrdinal)) {
          return zc::none;
        }
      } else if (block.terminator.kind() != mir::MirTerminatorKind::Goto &&
                 block.terminator.kind() != mir::MirTerminatorKind::Unreachable) {
        // Goto and Unreachable carry no operands and emit only the Effect slot.
        // Any other terminator kind is outside the overlay's closed algebra.
        return zc::none;
      }
      zc::Vector<EventRole> effectRoles;
      effectRoles.add(EventRole::Operation);
      slots.add(MirEventSlot{
          MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                      terminatorOrdinal},
          EventStage::Effect, zc::mv(effectRoles)});
      if (terminatorHasRawPointerDereference(block.terminator, input.body.semanticTypes)) {
        appendUnsafeOccurrence(
            unsafeOccurrences,
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0},
            unsafeEnterStack, block.terminator.sourceSpan());
      }
    }
    sortSlots(slots);
    sortDeferredActivations(deferredActivations);
    if (!sortMarkerUses(markerUses, identities, input.body.semanticTypes)) return zc::none;
    if (!sortLogicalDropPlans(logicalDropPlans, identities)) return zc::none;
    if (!sortCastResourcePlans(castResourcePlans, identities)) return zc::none;
    auto sourceMap = projectSourceMap(function, slots);
    if (sourceMap == zc::none) return zc::none;
    ZC_IF_SOME(value, sourceMap) {
      functions.add(FunctionEventOverlay{function.owner, zc::mv(slots), zc::mv(value),
                                         zc::mv(deferredActivations), zc::mv(markerUses),
                                         zc::mv(logicalDropPlans), zc::mv(unsafeOccurrences),
                                         zc::mv(castResourcePlans)});
    }
  }
  if (!sortFunctions(functions, identities)) return zc::none;
  return functions;
}

zc::Maybe<zc::Vector<FunctionEventOverlay>> reconstructExpectedFunctions(
    const EventOverlayInput& input, const checker::CheckerIdentityAuthority& identities) {
  const auto& builtMir = input.built;
  auto proofInput = checker::marker::MarkerProofInput::from(input.body);
  if (proofInput == zc::none) return zc::none;
  checker::marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
  const auto copy = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  const auto linear = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Linear);
  if (!copy.isValid() || !linear.isValid() || copy == linear) return zc::none;
  zc::Vector<FunctionEventOverlay> functions;
  for (const auto& function : builtMir.functions()) {
    // Destructor bodies are not analyzed as standalone overlay functions:
    // their cleanup is referenced declaratively through the drop plan's
    // declared deinitializer action and discharged by drop elaboration. An
    // empty or void-let deinit therefore contributes zero overlay functions.
    if (function.sourceDefinitionKind == identity::DefinitionKind::Destructor) continue;
    zc::Vector<MirEventSlot> slots;
    zc::Vector<DeferredActivationFact> deferredActivations;
    zc::Vector<MarkerUse> markerUses;
    zc::Vector<LogicalDropPlan> logicalDropPlans;
    zc::Vector<VerifiedCastResourcePlanFact> castResourcePlans;
    zc::Vector<mir::MirPlace> castDestinations;
    zc::Vector<MirUnsafeOccurrence> unsafeOccurrences;
    zc::Vector<MirEventKey> unsafeEnterStack;
    for (uint32_t ordinal = 0; ordinal < function.locals.size(); ++ordinal) {
      zc::Vector<EventRole> roles;
      const MirEventKey event{MirLocation{function.owner, MirPoint::entry()}, ordinal};
      roles.add(EventRole::EntryRoot);
      slots.add(MirEventSlot{event, EventStage::Commit, zc::mv(roles)});
    }
    for (const auto& block : function.blocks) {
      uint32_t statementOrdinal = 0;
      for (const auto& statement : block.statements) {
        auto record = [&](uint32_t eventOrdinal, EventStage stage, zc::Vector<EventRole>&& roles) {
          slots.add(MirEventSlot{
              MirEventKey{MirLocation{function.owner,
                                      MirPoint::beforeStatement(block.id, statementOrdinal)},
                          eventOrdinal},
              stage, zc::mv(roles)});
        };
        switch (statement.kind()) {
          case mir::MirStatementKind::Assign: {
            zc::Vector<EventRole> source;
            const auto& rvalue = statement.assignmentValue().value;
            const bool typeChangingCast = isTypeChangingMove(statement.assignmentValue());
            if (rvalue.kind() == mir::MirRvalueKind::Use) {
              switch (rvalue.useValue().operand.kind()) {
                case mir::MirOperandKind::Copy:
                  source.add(EventRole::OperandRead);
                  source.add(EventRole::OperandCopy);
                  break;
                case mir::MirOperandKind::Move:
                  source.add(EventRole::OperandRead);
                  source.add(EventRole::OperandMove);
                  if (typeChangingCast) { source.add(EventRole::CastCarrierInitialize); }
                  break;
                case mir::MirOperandKind::Constant:
                  source.add(EventRole::ConstantOperand);
                  break;
              }
            } else {
              source.add(EventRole::ConstantOperand);
            }
            record(0, EventStage::Source, zc::mv(source));
            if (rvalue.kind() == mir::MirRvalueKind::Use &&
                rvalue.useValue().operand.kind() == mir::MirOperandKind::Copy) {
              const auto& operand = rvalue.useValue().operand;
              const MirEventKey event{MirLocation{function.owner, MirPoint::beforeStatement(
                                                                      block.id, statementOrdinal)},
                                      0};
              if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                                   operand.place().resultType())) {
                return zc::none;
              }
            }
            zc::Vector<EventRole> effect;
            effect.add(EventRole::Operation);
            record(1, EventStage::Effect, zc::mv(effect));
            zc::Vector<EventRole> commit;
            commit.add(EventRole::DestinationWrite);
            if (typeChangingCast) { commit.add(EventRole::CastCarrierTransfer); }
            if (isClosureConstruction(statement)) { commit.add(EventRole::Capture); }
            record(2, EventStage::Commit, zc::mv(commit));
            if (typeChangingCast) {
              auto plan = buildCastResourcePlan(function, block, statementOrdinal,
                                                statement.assignmentValue());
              if (plan == zc::none) return zc::none;
              ZC_IF_SOME(value, plan) { castResourcePlans.add(zc::mv(value)); }
              castDestinations.add(statement.assignmentValue().destination.clone());
            }
            const MirEventKey initialization{
                MirLocation{function.owner, MirPoint::beforeStatement(block.id, statementOrdinal)},
                2};
            if (rvalue.kind() == mir::MirRvalueKind::Use ||
                rvalue.kind() == mir::MirRvalueKind::NominalAggregate ||
                rvalue.kind() == mir::MirRvalueKind::Comparison ||
                rvalue.kind() == mir::MirRvalueKind::Arithmetic ||
                rvalue.kind() == mir::MirRvalueKind::FunctionAddress) {
              if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                                   statement.assignmentValue().destination.resultType()) ||
                  !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                                   statement.assignmentValue().destination.resultType())) {
                return zc::none;
              }
              if (markerUses.size() < 2 ||
                  !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input,
                                         initialization, statement.assignmentValue().destination,
                                         markerUses[markerUses.size() - 2],
                                         markerUses[markerUses.size() - 1], copy, linear)) {
                return zc::none;
              }
            }
            break;
          }
          case mir::MirStatementKind::StorageLive: {
            zc::Vector<EventRole> roles;
            roles.add(EventRole::Operation);
            roles.add(EventRole::StorageLive);
            record(0, EventStage::Effect, zc::mv(roles));
            break;
          }
          case mir::MirStatementKind::StorageDead: {
            zc::Vector<EventRole> roles;
            roles.add(EventRole::Operation);
            roles.add(EventRole::StorageDead);
            record(0, EventStage::Effect, zc::mv(roles));
            break;
          }
          case mir::MirStatementKind::BorrowCreation: {
            zc::Vector<EventRole> source;
            source.add(EventRole::OperandRead);
            record(0, EventStage::Source, zc::mv(source));
            zc::Vector<EventRole> effect;
            effect.add(EventRole::Operation);
            effect.add(EventRole::BorrowIssue);
            record(1, EventStage::Effect, zc::mv(effect));
            zc::Vector<EventRole> commit;
            commit.add(EventRole::DestinationWrite);
            record(2, EventStage::Commit, zc::mv(commit));
            break;
          }
          case mir::MirStatementKind::SetDiscriminant: {
            zc::Vector<EventRole> effect;
            effect.add(EventRole::Operation);
            record(0, EventStage::Effect, zc::mv(effect));
            zc::Vector<EventRole> commit;
            commit.add(EventRole::DestinationWrite);
            commit.add(EventRole::SetDiscriminant);
            record(1, EventStage::Commit, zc::mv(commit));
            break;
          }
          case mir::MirStatementKind::Deinitialize: {
            zc::Vector<EventRole> roles;
            roles.add(EventRole::Operation);
            roles.add(EventRole::Deinitialize);
            const auto& deinitPlace = statement.deinitializeValue().destination;
            for (const auto& castDestination : castDestinations) {
              if (sameMirPlace(deinitPlace, castDestination)) {
                roles.add(EventRole::CastCarrierDrop);
                break;
              }
            }
            record(0, EventStage::Effect, zc::mv(roles));
            break;
          }
          case mir::MirStatementKind::UnsafeScopeBoundary: {
            const auto& boundary = statement.unsafeScopeBoundaryValue();
            zc::Vector<EventRole> roles;
            roles.add(EventRole::Operation);
            if (boundary.kind == mir::MirUnsafeScopeBoundaryKind::Enter) {
              roles.add(EventRole::UnsafeAcknowledgement);
              unsafeEnterStack.add(
                  MirEventKey{MirLocation{function.owner,
                                          MirPoint::beforeStatement(block.id, statementOrdinal)},
                              0});
            } else {
              if (!unsafeEnterStack.empty()) unsafeEnterStack.removeLast();
            }
            record(0, EventStage::Effect, zc::mv(roles));
            break;
          }
        }
        if (statementHasRawPointerDereference(statement, input.body.semanticTypes)) {
          appendUnsafeOccurrence(
              unsafeOccurrences,
              MirEventKey{MirLocation{function.owner,
                                      MirPoint::beforeStatement(block.id, statementOrdinal)},
                          0},
              unsafeEnterStack, statement.sourceSpan());
        }
        ++statementOrdinal;
      }
      uint32_t terminatorOrdinal = 0;
      if (block.terminator.kind() == mir::MirTerminatorKind::Return) {
        ZC_IF_SOME(operand, block.terminator.returnValue().value) {
          zc::Vector<EventRole> source;
          switch (operand.kind()) {
            case mir::MirOperandKind::Copy:
              source.add(EventRole::OperandRead);
              source.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              source.add(EventRole::OperandRead);
              source.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              source.add(EventRole::ConstantOperand);
              break;
          }
          slots.add(MirEventSlot{
              MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                          terminatorOrdinal++},
              EventStage::Source, zc::mv(source)});
          if (operand.kind() == mir::MirOperandKind::Copy) {
            const MirEventKey event{
                MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0};
            if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                                 operand.place().resultType())) {
              return zc::none;
            }
          }
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::IndirectCall) {
        const auto& call = block.terminator.indirectCallValue();
        if (call.unwindTarget != zc::none) return zc::none;
        if (call.effect.kind() != mir::MirCallEffectKind::NoActivation) return zc::none;
        // Receiver operand at ordinal 0.
        {
          zc::Vector<EventRole> receiverRoles;
          switch (call.receiver.kind()) {
            case mir::MirOperandKind::Copy:
              receiverRoles.add(EventRole::OperandRead);
              receiverRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              receiverRoles.add(EventRole::OperandRead);
              receiverRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              receiverRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(receiverRoles)});
          if (call.receiver.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               call.receiver.place().resultType())) {
            return zc::none;
          }
        }
        // Arguments at ordinal 1+.
        for (const auto& argument : call.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)},
                        0},
            EventStage::Commit, zc::mv(commitRoles)});
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             call.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             call.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   call.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
        const auto& pointerCall = block.terminator.codePointerCallValue();
        if (pointerCall.unwindTarget != zc::none) return zc::none;
        if (pointerCall.effect.kind() != mir::MirCallEffectKind::NoActivation) return zc::none;
        // Function pointer operand at ordinal 0.
        {
          zc::Vector<EventRole> pointerRoles;
          switch (pointerCall.function.kind()) {
            case mir::MirOperandKind::Copy:
              pointerRoles.add(EventRole::OperandRead);
              pointerRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              pointerRoles.add(EventRole::OperandRead);
              pointerRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              pointerRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(pointerRoles)});
          if (pointerCall.function.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               pointerCall.function.place().resultType())) {
            return zc::none;
          }
        }
        // Arguments at ordinal 1+.
        for (const auto& argument : pointerCall.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commitRoles;
        commitRoles.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{
                MirLocation{function.owner, MirPoint::edge(block.id, 0, pointerCall.normalTarget)},
                0},
            EventStage::Commit, zc::mv(commitRoles)});
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, pointerCall.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             pointerCall.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             pointerCall.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   pointerCall.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::Call) {
        const auto& call = block.terminator.callValue();
        if (call.unwindTarget != zc::none) return zc::none;
        for (const auto& argument : call.arguments) {
          zc::Vector<EventRole> argumentRoles;
          switch (argument.kind()) {
            case mir::MirOperandKind::Copy:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandCopy);
              break;
            case mir::MirOperandKind::Move:
              argumentRoles.add(EventRole::OperandRead);
              argumentRoles.add(EventRole::OperandMove);
              break;
            case mir::MirOperandKind::Constant:
              argumentRoles.add(EventRole::ConstantOperand);
              break;
          }
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  terminatorOrdinal++};
          slots.add(MirEventSlot{event, EventStage::Source, zc::mv(argumentRoles)});
          if (argument.kind() == mir::MirOperandKind::Copy &&
              !appendMarkerUse(markerUses, proofs, input, event, copy,
                               argument.place().resultType())) {
            return zc::none;
          }
        }
        zc::Vector<EventRole> commit;
        commit.add(EventRole::DestinationWrite);
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)},
                        0},
            EventStage::Commit, zc::mv(commit)});
        if (call.effect.commitsOnNormalEdge()) {
          if (call.effect.activatedMutableReceiver() == zc::none) return zc::none;
          zc::Vector<EventRole> activationRoles;
          activationRoles.add(EventRole::BorrowActivation);
          slots.add(MirEventSlot{
              MirEventKey{
                  MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 1},
              EventStage::Commit, zc::mv(activationRoles)});
          auto deferred = projectDeferredActivation(input, function, block, call);
          if (deferred == zc::none) return zc::none;
          ZC_IF_SOME(value, deferred) { deferredActivations.add(zc::mv(value)); }
        }
        const MirEventKey initialization{
            MirLocation{function.owner, MirPoint::edge(block.id, 0, call.normalTarget)}, 0};
        if (!appendMarkerUse(markerUses, proofs, input, initialization, copy,
                             call.destination.resultType()) ||
            !appendMarkerUse(markerUses, proofs, input, initialization, linear,
                             call.destination.resultType())) {
          return zc::none;
        }
        if (markerUses.size() < 2 ||
            !appendLogicalDropPlan(logicalDropPlans, markerUses, proofs, input, initialization,
                                   call.destination, markerUses[markerUses.size() - 2],
                                   markerUses[markerUses.size() - 1], copy, linear)) {
          return zc::none;
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
        const auto& discriminant = block.terminator.switchIntValue().discriminant;
        zc::Vector<EventRole> operandRoles;
        switch (discriminant.kind()) {
          case mir::MirOperandKind::Copy:
            operandRoles.add(EventRole::OperandRead);
            operandRoles.add(EventRole::OperandCopy);
            break;
          case mir::MirOperandKind::Move:
            operandRoles.add(EventRole::OperandRead);
            operandRoles.add(EventRole::OperandMove);
            break;
          case mir::MirOperandKind::Constant:
            operandRoles.add(EventRole::ConstantOperand);
            break;
        }
        slots.add(MirEventSlot{
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                        terminatorOrdinal++},
            EventStage::Source, zc::mv(operandRoles)});
        if (discriminant.kind() == mir::MirOperandKind::Copy) {
          const MirEventKey event{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                                  0};
          if (!appendMarkerUse(markerUses, proofs, input, event, copy,
                               discriminant.place().resultType())) {
            return zc::none;
          }
        }
      } else if (block.terminator.kind() == mir::MirTerminatorKind::TaskSpawn ||
                 block.terminator.kind() == mir::MirTerminatorKind::TaskJoin) {
        if (!appendTaskTerminatorOverlay(function, block, input, proofs, copy, linear, slots,
                                         markerUses, logicalDropPlans, terminatorOrdinal)) {
          return zc::none;
        }
      } else if (block.terminator.kind() != mir::MirTerminatorKind::Goto &&
                 block.terminator.kind() != mir::MirTerminatorKind::Unreachable) {
        // Goto and Unreachable carry no operands and emit only the Effect slot.
        // Any other terminator kind is outside the overlay's closed algebra.
        return zc::none;
      }
      zc::Vector<EventRole> effect;
      effect.add(EventRole::Operation);
      slots.add(MirEventSlot{
          MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)},
                      terminatorOrdinal},
          EventStage::Effect, zc::mv(effect)});
      if (terminatorHasRawPointerDereference(block.terminator, input.body.semanticTypes)) {
        appendUnsafeOccurrence(
            unsafeOccurrences,
            MirEventKey{MirLocation{function.owner, MirPoint::beforeTerminator(block.id)}, 0},
            unsafeEnterStack, block.terminator.sourceSpan());
      }
    }
    sortSlots(slots);
    sortDeferredActivations(deferredActivations);
    if (!sortMarkerUses(markerUses, identities, input.body.semanticTypes)) return zc::none;
    if (!sortLogicalDropPlans(logicalDropPlans, identities)) return zc::none;
    if (!sortCastResourcePlans(castResourcePlans, identities)) return zc::none;
    auto sourceMap = projectSourceMap(function, slots);
    if (sourceMap == zc::none) return zc::none;
    ZC_IF_SOME(value, sourceMap) {
      functions.add(FunctionEventOverlay{function.owner, zc::mv(slots), zc::mv(value),
                                         zc::mv(deferredActivations), zc::mv(markerUses),
                                         zc::mv(logicalDropPlans), zc::mv(unsafeOccurrences),
                                         zc::mv(castResourcePlans)});
    }
  }
  if (!sortFunctions(functions, identities)) return zc::none;
  return functions;
}

// --- Strict raw-to-reference rejection ---

bool isReferenceType(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>();
}

bool hasRawToReferenceCast(const VerifiedCastResourcePlanFact& plan,
                           const type::SemanticTypeStore& semanticTypes) {
  if (!isRawPointerType(semanticTypes, plan.carrierType)) return false;
  return isReferenceType(semanticTypes, plan.targetType) ||
         isReferenceType(semanticTypes, plan.resultType);
}

}  // namespace

zc::Maybe<zc::Array<uint8_t>> EventOverlayCodec::encodeFramed(
    const identity::Sha256Digest& contextFingerprint, zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const identity::Sha256Digest& checkedFactsRevision,
    const identity::Sha256Digest& builtRevisionDigest,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions) {
  if (expandedModuleKey.size() == 0) return zc::none;
  identity::CanonicalEncoder encoder;
  constexpr char domain[] = "zom.ownership-event-overlay";
  for (size_t index = 0; index + 1 < sizeof(domain); ++index) {
    encoder.encodeUint8(static_cast<uint8_t>(domain[index]));
  }
  encoder.encodeUint8(0x00);
  encoder.encodeDigest(contextFingerprint);
  encoder.encodeByteString(expandedModuleKey);
  encoder.encodeDigest(checkedFactsRevision);
  encoder.encodeDigest(builtRevisionDigest);
  encoder.encodeSequenceSize(canonicalFunctions.size());
  for (const auto& function : canonicalFunctions) {
    if (function.size() == 0) return zc::none;
    encoder.encodeByteString(function.asPtr());
  }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> EventOverlayCodec::encode(
    const identity::ContextFingerprint& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checker::checked::CheckedFactsRevision& checkedFactsRevision,
    const mir::MirRevisionId& builtRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions) {
  return encodeFramed(contextFingerprint.digest(), expandedModuleKey, checkedFactsRevision.digest(),
                      builtRevision.digest(), canonicalFunctions);
}

zc::Maybe<EventOverlayRevision> EventOverlayCodec::compute(
    const identity::ContextFingerprint& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checker::checked::CheckedFactsRevision& checkedFactsRevision,
    const mir::MirRevisionId& builtRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions) {
  auto bytes = encode(contextFingerprint, expandedModuleKey, checkedFactsRevision, builtRevision,
                      canonicalFunctions);
  if (bytes == zc::none) return zc::none;
  ZC_IF_SOME(value, bytes) {
    auto digest = identity::sha256(value.asPtr());
    ZC_IF_SOME(hash, digest) { return EventOverlayRevision::fromDigest(hash); }
  }
  return zc::none;
}

ir::IrOperationResult<EventOverlayCandidate> EventOverlayBuilder::build(
    const EventOverlayInput& input) {
  const auto& builtMir = input.built;
  const auto identities = builtMir.retainIdentityAuthority();
  const auto module = builtMir.module();
  if (!hasExactOverlayInput(input)) {
    return rejectOwnership<EventOverlayCandidate>(ir::IrFailurePhase::ProofValidation,
                                                  ir::IrFailureKind::InputRevisionMismatch, module,
                                                  firstFunctionDefinition(builtMir), identities, 0);
  }
  auto functions = projectCandidateFunctions(input, identities);
  if (functions == zc::none) {
    return rejectOwnership<EventOverlayCandidate>(ir::IrFailurePhase::ProofValidation,
                                                  ir::IrFailureKind::InvalidOwnershipProof, module,
                                                  firstFunctionDefinition(builtMir), identities, 0);
  }
  ZC_IF_SOME(value, functions) {
    return ir::IrOperationResult<EventOverlayCandidate>::verified(EventOverlayCandidate(
        builtMir.semanticContext(), builtMir.contextFingerprint().clone(), builtMir.module(),
        builtMir.checkedFactsRevision(), builtMir.revision(), zc::mv(value)));
  }
  ZC_UNREACHABLE
}

ir::IrOperationResult<VerifiedOwnershipEventOverlay> EventOverlayVerifier::verify(
    EventOverlayCandidate&& candidate, const EventOverlayInput& input) {
  const auto& builtMir = input.built;
  const auto identities = builtMir.retainIdentityAuthority();
  const auto module = builtMir.module();
  // Destructor bodies are referenced via drop plans, not analyzed as overlay
  // functions; candidate and Built MIR compare on the analyzed subset.
  size_t analyzedBuiltFunctions = 0;
  for (const auto& function : builtMir.functions()) {
    if (mir::isOwnershipAnalyzedFunction(function)) ++analyzedBuiltFunctions;
  }
  if (!hasExactOverlayInput(input) || candidate.semanticContext != builtMir.semanticContext() ||
      candidate.contextFingerprint.digest() != builtMir.contextFingerprint().digest() ||
      candidate.module != builtMir.module() ||
      candidate.checkedFactsRevision.digest() != builtMir.checkedFactsRevision().digest() ||
      candidate.builtRevision.digest() != builtMir.revision().digest() ||
      candidate.functions.size() != analyzedBuiltFunctions) {
    return rejectOwnership<VerifiedOwnershipEventOverlay>(
        ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InputRevisionMismatch, module,
        firstFunctionDefinition(builtMir), identities, 0);
  }
  // Strict raw-to-reference rejection: a cast whose checked source semantic type
  // is a raw pointer and whose target or result type is a safe reference is
  // never admitted, including inside unsafe. A forged overlay route selecting
  // raw-to-reference is InvalidFact before ownership analysis.
  for (const auto& function : candidate.functions) {
    for (const auto& plan : function.castResourcePlans) {
      if (hasRawToReferenceCast(plan, input.body.semanticTypes)) {
        return rejectOwnership<VerifiedOwnershipEventOverlay>(
            ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidFact, module,
            function.owner, identities, 0);
      }
    }
  }
  auto expectedFunctions = reconstructExpectedFunctions(input, identities);
  if (expectedFunctions == zc::none) {
    return rejectOwnership<VerifiedOwnershipEventOverlay>(
        ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidOwnershipProof, module,
        firstFunctionDefinition(builtMir), identities, 0);
  }
  zc::Vector<zc::Array<uint8_t>> recomputedRecords;
  ZC_IF_SOME(expected, expectedFunctions) {
    if (expected.size() != candidate.functions.size()) {
      return rejectOwnership<VerifiedOwnershipEventOverlay>(
          ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::AdditionalFact, module,
          firstFunctionDefinition(builtMir), identities, 0);
    }
    for (size_t index = 0; index < expected.size(); ++index) {
      const auto& expectedFunction = expected[index];
      const auto& candidateFunction = candidate.functions[index];
      if (expectedFunction.owner != candidateFunction.owner) {
        return rejectOwnership<VerifiedOwnershipEventOverlay>(
            ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidFact, module,
            expectedFunction.owner, identities, static_cast<uint32_t>(index + 1));
      }
      if (expectedFunction.sourceMap.size() != candidateFunction.sourceMap.size()) {
        return rejectOwnership<VerifiedOwnershipEventOverlay>(
            ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::AdditionalFact, module,
            expectedFunction.owner, identities, static_cast<uint32_t>(index + 1));
      }
      for (size_t sourceIndex = 0; sourceIndex < expectedFunction.sourceMap.size(); ++sourceIndex) {
        const auto& expectedSource = expectedFunction.sourceMap[sourceIndex];
        const auto& candidateSource = candidateFunction.sourceMap[sourceIndex];
        if (expectedSource.key != candidateSource.key ||
            !sameSpan(expectedSource.span, candidateSource.span)) {
          return rejectOwnership<VerifiedOwnershipEventOverlay>(
              ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidFact, module,
              expectedFunction.owner, identities, static_cast<uint32_t>(sourceIndex + 1));
        }
      }
      for (const auto& slot : candidateFunction.slots) {
        if (slot.key.location.owner != candidateFunction.owner) {
          return rejectOwnership<VerifiedOwnershipEventOverlay>(
              ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::InvalidFact, module,
              expectedFunction.owner, identities, static_cast<uint32_t>(index + 1));
        }
      }
      auto expectedEncoded =
          encodeFunctionOverlay(expectedFunction, identities, input.body.semanticTypes);
      auto candidateEncoded =
          encodeFunctionOverlay(candidateFunction, identities, input.body.semanticTypes);
      if (expectedEncoded == zc::none || candidateEncoded == zc::none) {
        return rejectOwnership<VerifiedOwnershipEventOverlay>(
            ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::CanonicalCodecMismatch, module,
            expectedFunction.owner, identities, static_cast<uint32_t>(index + 1));
      }
      zc::Array<uint8_t> expectedBytes;
      zc::Array<uint8_t> candidateBytes;
      ZC_IF_SOME(value, expectedEncoded) { expectedBytes = zc::mv(value); }
      ZC_IF_SOME(value, candidateEncoded) { candidateBytes = zc::mv(value); }
      if (expectedBytes.asPtr() != candidateBytes.asPtr()) {
        return rejectOwnership<VerifiedOwnershipEventOverlay>(
            ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::CanonicalCodecMismatch, module,
            expectedFunction.owner, identities, static_cast<uint32_t>(index + 1));
      }
      recomputedRecords.add(zc::mv(expectedBytes));
    }
  }
  auto moduleKey = identities.module(builtMir.module());
  if (moduleKey == zc::none) {
    return rejectOwnership<VerifiedOwnershipEventOverlay>(
        ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::MissingRequiredFact, module,
        firstFunctionDefinition(builtMir), identities, 0);
  }
  zc::Array<uint8_t> expandedModuleKey;
  ZC_IF_SOME(key, moduleKey) { expandedModuleKey = key.key().encode(); }
  zc::Maybe<EventOverlayRevision> revision = EventOverlayCodec::compute(
      candidate.contextFingerprint, expandedModuleKey.asPtr(), candidate.checkedFactsRevision,
      candidate.builtRevision, recomputedRecords.asPtr());
  if (revision == zc::none) {
    return rejectOwnership<VerifiedOwnershipEventOverlay>(
        ir::IrFailurePhase::ProofValidation, ir::IrFailureKind::CanonicalCodecMismatch, module,
        firstFunctionDefinition(builtMir), identities, 0);
  }
  ZC_IF_SOME(value, revision) {
    auto impl = zc::heap<VerifiedOwnershipEventOverlay::Impl>(
        candidate.semanticContext, candidate.contextFingerprint.clone(), candidate.module,
        candidate.checkedFactsRevision, candidate.builtRevision, zc::mv(candidate.functions), value,
        builtMir.retainAdmittedBoundModule());
    return ir::IrOperationResult<VerifiedOwnershipEventOverlay>::verified(
        VerifiedOwnershipEventOverlay(zc::mv(impl)));
  }
  ZC_UNREACHABLE
}

struct VerifiedOwnershipEventOverlay::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint, identity::ModuleId module,
       checker::checked::CheckedFactsRevision checkedFactsRevision,
       mir::MirRevisionId builtRevision, zc::Vector<FunctionEventOverlay>&& functions,
       EventOverlayRevision revision, AdmittedBoundModule&& boundModule) noexcept
      : boundModule(zc::mv(boundModule)),
        semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        module(module),
        checkedFactsRevision(checkedFactsRevision),
        builtRevision(builtRevision),
        functions(zc::mv(functions)),
        revision(revision) {}

  AdmittedBoundModule boundModule;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::ModuleId module;
  checker::checked::CheckedFactsRevision checkedFactsRevision;
  mir::MirRevisionId builtRevision;
  zc::Vector<FunctionEventOverlay> functions;
  EventOverlayRevision revision;
};

VerifiedOwnershipEventOverlay::VerifiedOwnershipEventOverlay(zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedOwnershipEventOverlay::~VerifiedOwnershipEventOverlay() noexcept(false) = default;
VerifiedOwnershipEventOverlay::VerifiedOwnershipEventOverlay(
    VerifiedOwnershipEventOverlay&&) noexcept = default;
VerifiedOwnershipEventOverlay& VerifiedOwnershipEventOverlay::operator=(
    VerifiedOwnershipEventOverlay&&) noexcept = default;

identity::SemanticContextBrand VerifiedOwnershipEventOverlay::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedOwnershipEventOverlay::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
identity::ModuleId VerifiedOwnershipEventOverlay::module() const noexcept { return impl->module; }
const checker::checked::CheckedFactsRevision& VerifiedOwnershipEventOverlay::checkedFactsRevision()
    const noexcept {
  return impl->checkedFactsRevision;
}
const mir::MirRevisionId& VerifiedOwnershipEventOverlay::builtRevision() const noexcept {
  return impl->builtRevision;
}
zc::ArrayPtr<const FunctionEventOverlay> VerifiedOwnershipEventOverlay::functions() const noexcept {
  return impl->functions.asPtr();
}
const EventOverlayRevision& VerifiedOwnershipEventOverlay::revision() const noexcept {
  return impl->revision;
}

}  // namespace zomlang::compiler::ownership
