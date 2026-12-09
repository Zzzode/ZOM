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
#include "compiler/checker/facts/nominal-substitution.h"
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

namespace signature = checker::signature;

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
  sortByEncodedKey(plans, keys);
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
