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
// See the License for the specific language governing permissions and limitations under
// the License.

#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {

zc::Maybe<InterfaceInstanceId> ModuleLowerer::interfaceInstance(
    const type::semantic::ExistentialTypeData& existential) const {
  if (!existential.principal.definition.isValid() || !existential.additionalInterfaces.empty()) {
    return zc::none;
  }
  return InterfaceInstanceId(
      existential.principal.definition,
      zc::heapArray<SemanticTypeId>(existential.principal.arguments.asPtr()));
}

zc::Maybe<InterfaceInstanceId> ModuleLowerer::interfaceInstance(
    SemanticTypeId existentialId) const {
  ZC_IF_SOME(existentialType, existential(existentialId)) {
    return interfaceInstance(existentialType);
  }
  return zc::none;
}

uint32_t ModuleLowerer::internInterfaceId(const InterfaceInstanceId& interfaceId) {
  for (uint32_t index = 0; index < interfaceIds.size(); ++index) {
    if (interfaceIds[index] == interfaceId) return index;
  }
  interfaceIds.add(interfaceId.clone());
  return static_cast<uint32_t>(interfaceIds.size() - 1);
}

zc::Maybe<const InterfaceVtableLayout&> ModuleLowerer::ensureInterfaceLayout(
    const InterfaceInstanceId& interfaceId) {
  for (const auto& layout : interfaceLayouts) {
    if (layout.interfaceId == interfaceId) return layout;
  }
  const uint32_t idIndex = internInterfaceId(interfaceId);
  const InterfaceInstanceId stored = interfaceIds[idIndex].clone();
  // The principal key borrows arguments owned by the interning table; moving
  // table elements preserves their heap buffer, while the local clone above
  // keeps the interface itself alive across recursive layout discovery.
  PrincipalKey principal{stored.interfaceDefId(), interfaceIds[idIndex].arguments()};
  auto layoutResult = vtableLayout(principal);
  if (layoutResult == zc::none) {
    if (metadata.signatures.size() == 0) {
      interfaceLayouts.add(
          InterfaceVtableLayout(stored.clone(), 0, 0, zc::Vector<InterfaceInstanceId>(), 1));
      return interfaceLayouts.back();
    }
    return zc::none;
  }
  uint32_t methods = 0;
  zc::Vector<InterfaceInstanceId> ancestors;
  for (size_t groupIndex = 0; groupIndex < ZC_ASSERT_NONNULL(layoutResult).size(); ++groupIndex) {
    const auto& group = ZC_ASSERT_NONNULL(layoutResult)[groupIndex];
    if (group.methods.size() > UINT32_MAX - methods) return zc::none;
    methods += static_cast<uint32_t>(group.methods.size());
    if (groupIndex == 0) continue;
    ancestors.add(InterfaceInstanceId(
        group.instance.interface, zc::heapArray<SemanticTypeId>(group.instance.arguments.asPtr())));
  }
  const uint32_t ancestorCount = static_cast<uint32_t>(ancestors.size());
  const uint64_t total64 = static_cast<uint64_t>(methods) + ancestorCount + 1;
  if (total64 > UINT32_MAX) return zc::none;
  zc::Vector<InterfaceInstanceId> ancestorIds;
  for (auto& ancestor : ancestors) {
    if (ensureInterfaceLayout(ancestor) == zc::none) return zc::none;
    ancestorIds.add(zc::mv(ancestor));
  }
  interfaceLayouts.add(InterfaceVtableLayout(stored.clone(), methods, ancestorCount,
                                             zc::mv(ancestorIds), static_cast<uint32_t>(total64)));
  return interfaceLayouts.back();
}

zc::Maybe<const InterfaceVtableLayout&> ModuleLowerer::interfaceLayout(
    const InterfaceInstanceId& interfaceId) {
  return ensureInterfaceLayout(interfaceId);
}

zc::Maybe<uint32_t> ModuleLowerer::interfaceDropSlot(const InterfaceInstanceId& interfaceId) {
  const auto layout = ensureInterfaceLayout(interfaceId);
  if (layout == zc::none) return zc::none;
  const auto& expected = ZC_ASSERT_NONNULL(layout);
  if (expected.totalSlotCount == 0 ||
      expected.totalSlotCount != expected.methodSlotCount + expected.ancestorSlotCount + 1) {
    return zc::none;
  }
  return expected.totalSlotCount - 1;
}

zc::Maybe<MachineLayout> ModuleLowerer::semanticLayout(SemanticTypeId type) {
  const auto value = carrier(type);
  if (value == zc::none) return zc::none;
  return layout(ZC_ASSERT_NONNULL(value));
}

uint32_t ModuleLowerer::semanticAlignment(SemanticTypeId type) {
  zc::Vector<SemanticTypeId> pending;
  zc::HashSet<SemanticTypeId> visited;
  pending.add(type);
  uint32_t alignment = 1;
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.removeLast();
    if (visited.contains(current)) continue;
    visited.insert(current);
    if (carrier(current) != zc::none) {
      const auto carrierLayout = layout(ZC_ASSERT_NONNULL(carrier(current)));
      if (carrierLayout.alignment > alignment) alignment = carrierLayout.alignment;
    }
    ZC_IF_SOME(stored, typeData(current)) {
      using namespace type::semantic;
      const auto& data = stored;
      if (data.is<TupleTypeData>()) {
        pending.addAll(data.get<TupleTypeData>().elements.asPtr());
      } else if (data.is<ObjectTypeData>()) {
        for (const auto& field : data.get<ObjectTypeData>().fields) { pending.add(field.type); }
      } else if (data.is<FixedArrayTypeData>()) {
        pending.add(data.get<FixedArrayTypeData>().element);
      } else if (data.is<UnionTypeData>()) {
        pending.addAll(data.get<UnionTypeData>().alternatives.asPtr());
        if (4 > alignment) alignment = 4;
      } else if (data.is<NominalTypeData>()) {
        const auto definition = data.get<NominalTypeData>().definition;
        ZC_IF_SOME(declaration, signature(definition)) {
          const auto& payload = declaration.payload.variant();
          if (payload.is<checker::signature::NominalSignature>()) {
            const auto& nominal = payload.get<checker::signature::NominalSignature>();
            if (declaration.definitionKind == identity::DefinitionKind::Enum) {
              if (4 > alignment) alignment = 4;
              for (const auto variant : nominal.variants) {
                ZC_IF_SOME(variantSignature, signature(variant)) {
                  ZC_IF_SOME(variantPayload,
                             variantSignature.payload.variant()
                                 .tryGet<checker::signature::EnumVariantSignature>()) {
                    for (const auto field : variantPayload.payload) {
                      if (carrier(field) != zc::none) {
                        const auto member = layout(ZC_ASSERT_NONNULL(carrier(field)));
                        if (member.alignment > alignment) alignment = member.alignment;
                      }
                    }
                  }
                }
              }
            } else if (declaration.definitionKind == identity::DefinitionKind::Struct) {
              const auto declared = nominal.declaredFields.empty() ? nominal.fields.asPtr()
                                                                   : nominal.declaredFields.asPtr();
              for (const auto field : declared) {
                ZC_IF_SOME(member, signature(field)) {
                  ZC_IF_SOME(valueSignature, member.payload.variant()
                                                 .tryGet<checker::signature::ValueSignature>()) {
                    if (carrier(valueSignature.type) != zc::none) {
                      const auto memberLayout =
                          layout(ZC_ASSERT_NONNULL(carrier(valueSignature.type)));
                      if (memberLayout.alignment > alignment) {
                        alignment = memberLayout.alignment;
                      }
                    }
                  }
                }
              }
            }
          }
        }
      } else if (data.is<ExistentialTypeData>() || data.is<SliceTypeData>()) {
        if (pointerBytes > alignment) alignment = pointerBytes;
      }
    }
  }
  return alignment;
}

zc::Maybe<zc::Maybe<DefId>> ModuleLowerer::authoritativeDeinitializer(SemanticTypeId nominalType) {
  ZC_IF_SOME(stored, typeData(nominalType)) {
    using namespace type::semantic;
    const auto& data = stored;
    if (!data.is<NominalTypeData>()) return zc::Maybe<DefId>(zc::none);
    const auto& nominal = data.get<NominalTypeData>();
    ZC_IF_SOME(declaration, signature(nominal.definition)) {
      const auto& payload = declaration.payload.variant();
      if (!payload.is<checker::signature::NominalSignature>()) return zc::none;
      const auto& structure = payload.get<checker::signature::NominalSignature>();
      zc::Maybe<DefId> destructor = zc::none;
      for (const auto member : structure.members) {
        ZC_IF_SOME(entry, signature(member)) {
          if (entry.definitionKind != identity::DefinitionKind::Destructor) { continue; }
          if (destructor != zc::none) return zc::none;
          destructor = member;
        }
      }
      return destructor;
    }
  }
  return zc::none;
}

zc::Maybe<bool> ModuleLowerer::dropTrivial(SemanticTypeId type) {
  const bool authenticated = metadata.authority.markers != nullptr;
  zc::HashSet<SemanticTypeId> visited;
  zc::Vector<SemanticTypeId> pending;
  pending.add(type);
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.removeLast();
    if (visited.contains(current)) continue;
    visited.insert(current);
    if (authenticated) {
      const auto linear = metadata.authority.markers->prove(CoreMarkerRole::Linear, current);
      if (linear == zc::none) return zc::none;
      if (ZC_ASSERT_NONNULL(linear).decision == CoreMarkerDecision::Positive) return false;
    }
    ZC_IF_SOME(stored, typeData(current)) {
      using namespace type::semantic;
      const auto& data = stored;
      if (data.is<PrimitiveTypeData>() || data.is<ReferenceTypeData>() ||
          data.is<RawPointerTypeData>() || data.is<FunctionTypeData>() ||
          data.is<SliceTypeData>()) {
        continue;
      }
      if (data.is<TupleTypeData>()) {
        pending.addAll(data.get<TupleTypeData>().elements.asPtr());
      } else if (data.is<ObjectTypeData>()) {
        for (const auto& field : data.get<ObjectTypeData>().fields) {
          if (field.presence != FieldPresence::Required) return zc::none;
          pending.add(field.type);
        }
      } else if (data.is<FixedArrayTypeData>()) {
        if (data.get<FixedArrayTypeData>().length != 0) {
          pending.add(data.get<FixedArrayTypeData>().element);
        }
      } else if (data.is<UnionTypeData>()) {
        pending.addAll(data.get<UnionTypeData>().alternatives.asPtr());
      } else if (data.is<NominalTypeData>()) {
        if (carrier(current) == zc::none) return zc::none;
        const auto destructor = authoritativeDeinitializer(current);
        if (destructor == zc::none) return zc::none;
        if (ZC_ASSERT_NONNULL(destructor) != zc::none) return false;
        ZC_IF_SOME(declaration, signature(data.get<NominalTypeData>().definition)) {
          if (declaration.definitionKind == identity::DefinitionKind::Class) { continue; }
        }
        ZC_IF_SOME(recipe, recipes.find(current)) {
          for (const auto& field : recipe.fields) { pending.add(field.type); }
        }
      } else if (data.is<ExistentialTypeData>()) {
        return false;
      } else {
        return zc::none;
      }
    }
  }
  return true;
}

bool ModuleLowerer::encodePlanBytes(SemanticTypeId type, zc::Vector<uint8_t>& out,
                                    zc::HashSet<SemanticTypeId>& visiting) {
  if (visiting.contains(type)) return false;
  visiting.insert(type);
  const auto stored = typeData(type);
  if (stored == zc::none) return false;
  using namespace type::semantic;
  const auto& data = ZC_ASSERT_NONNULL(stored);
  const auto appendU32 = [&](uint32_t value) {
    for (uint32_t shift = 0; shift < 32; shift += 8) {
      out.add(static_cast<uint8_t>((value >> shift) & 0xffu));
    }
  };
  const auto finish = [&](bool ok) {
    visiting.erase(ZC_ASSERT_NONNULL(visiting.find(type)));
    return ok;
  };
  if (data.is<PrimitiveTypeData>()) {
    out.add(0x01);
    appendU32(static_cast<uint32_t>(data.get<PrimitiveTypeData>().kind));
    return finish(true);
  }
  if (data.is<ReferenceTypeData>()) {
    out.add(0x02);
    return finish(true);
  }
  if (data.is<RawPointerTypeData>()) {
    out.add(0x03);
    return finish(true);
  }
  if (data.is<FunctionTypeData>()) {
    out.add(0x04);
    return finish(true);
  }
  if (data.is<SliceTypeData>()) {
    out.add(0x0b);
    return finish(true);
  }
  if (data.is<TupleTypeData>()) {
    out.add(0x05);
    const auto& elements = data.get<TupleTypeData>().elements;
    appendU32(static_cast<uint32_t>(elements.size()));
    for (size_t index = elements.size(); index > 0; --index) {
      if (!encodePlanBytes(elements[index - 1], out, visiting)) return finish(false);
    }
    return finish(true);
  }
  if (data.is<ObjectTypeData>()) {
    out.add(0x06);
    const auto& fields = data.get<ObjectTypeData>().fields;
    appendU32(static_cast<uint32_t>(fields.size()));
    for (size_t index = fields.size(); index > 0; --index) {
      if (fields[index - 1].presence != FieldPresence::Required) return finish(false);
      if (!encodePlanBytes(fields[index - 1].type, out, visiting)) return finish(false);
    }
    return finish(true);
  }
  if (data.is<FixedArrayTypeData>()) {
    const auto& array = data.get<FixedArrayTypeData>();
    if (array.length > kMaxNativeFixedArrayLength) return finish(false);
    out.add(0x07);
    appendU32(static_cast<uint32_t>(array.length));
    if (array.length != 0 && !encodePlanBytes(array.element, out, visiting)) {
      return finish(false);
    }
    return finish(true);
  }
  if (data.is<UnionTypeData>()) {
    const auto& alternatives = data.get<UnionTypeData>().alternatives;
    out.add(0x08);
    appendU32(static_cast<uint32_t>(alternatives.size()));
    for (const auto alternative : alternatives) {
      if (unionAlternativeTag(type, alternative) == zc::none) return finish(false);
      if (!encodePlanBytes(alternative, out, visiting)) return finish(false);
    }
    return finish(true);
  }
  if (data.is<NominalTypeData>()) {
    if (carrier(type) == zc::none) return finish(false);
    const auto destructor = authoritativeDeinitializer(type);
    if (destructor == zc::none) return finish(false);
    const auto& innerDestructor = ZC_ASSERT_NONNULL(destructor);
    if (innerDestructor != zc::none) {
      out.add(0x0d);
      appendU32(ZC_ASSERT_NONNULL(innerDestructor).hashCode());
      return finish(true);
    }
    ZC_IF_SOME(declaration, signature(data.get<NominalTypeData>().definition)) {
      if (declaration.definitionKind == identity::DefinitionKind::Class) {
        out.add(0x0c);
        return finish(true);
      }
    }
    ZC_IF_SOME(recipe, recipes.find(type)) {
      const auto& storedRecipe = recipe;
      if (storedRecipe.tagged) {
        out.add(0x09);
        const auto& variants = storedRecipe.variantFields;
        appendU32(static_cast<uint32_t>(variants.size()));
        for (size_t index = variants.size(); index > 0; --index) {
          if (!encodePlanBytes(variants[index - 1].type, out, visiting)) { return finish(false); }
        }
        return finish(true);
      }
      out.add(0x0a);
      appendU32(static_cast<uint32_t>(storedRecipe.fields.size()));
      for (size_t index = storedRecipe.fields.size(); index > 0; --index) {
        if (!encodePlanBytes(storedRecipe.fields[index - 1].type, out, visiting)) {
          return finish(false);
        }
      }
      return finish(true);
    }
    return finish(false);
  }
  if (data.is<ExistentialTypeData>()) {
    out.add(0x0e);
    return finish(true);
  }
  return finish(false);
}

zc::Vector<uint8_t> ModuleLowerer::encodeDropPlan(SemanticTypeId type) {
  zc::Vector<uint8_t> bytes;
  zc::HashSet<SemanticTypeId> visiting;
  if (!encodePlanBytes(type, bytes, visiting)) { return zc::Vector<uint8_t>(); }
  return bytes;
}

zc::Maybe<DropRecipeSummary> ModuleLowerer::dropRecipe(SemanticTypeId type) {
  DropRecipeSummary summary;
  const auto trivial = dropTrivial(type);
  if (trivial == zc::none) return zc::none;
  summary.trivial = ZC_ASSERT_NONNULL(trivial);
  ZC_IF_SOME(stored, typeData(type)) {
    using namespace type::semantic;
    if (stored.is<NominalTypeData>()) {
      const auto destructor = authoritativeDeinitializer(type);
      if (destructor == zc::none) return zc::none;
      ZC_IF_SOME(value, destructor) { summary.declaredDeinitTarget = value; }
    }
  }
  if (summary.declaredDeinitTarget == zc::none) {
    summary.structuralPlan = encodeDropPlan(type);
    if (summary.structuralPlan.empty()) {
      summary.supported = false;
      return summary;
    }
  }
  return summary;
}

zc::Maybe<uint32_t> ModuleLowerer::nominalDeinitCallable(DefId deinitializer,
                                                         SemanticTypeId ownerType) const {
  const auto index = callable(deinitializer);
  if (index == zc::none) return zc::none;
  const uint32_t resolved = ZC_ASSERT_NONNULL(index);
  const auto& callee = callables[resolved];
  if (callee.body.sourceDefinitionKind != identity::DefinitionKind::Destructor ||
      callee.resultCarrier != ValueType::unit()) {
    return zc::none;
  }
  if (!callee.body.locals.empty() && callee.body.locals[0].kind == mir::MirLocalKind::Parameter) {
    const auto data = typeData(callee.body.locals[0].type);
    if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::ReferenceTypeData>() ||
        ZC_ASSERT_NONNULL(data).get<type::semantic::ReferenceTypeData>().referent != ownerType) {
      return zc::none;
    }
  }
  return resolved;
}

zc::Maybe<bool> ModuleLowerer::receiverUnionWritableFor(
    DefId deinitializer, const zc::Vector<uint32_t>& methodCallables) const {
  const auto checkReceiver = [&](uint32_t callableIndex) -> zc::Maybe<bool> {
    if (callableIndex >= callables.size()) return zc::none;
    const auto& body = callables[callableIndex].body;
    if (body.locals.empty() || body.locals[0].kind != mir::MirLocalKind::Parameter) {
      return false;
    }
    const auto data = typeData(body.locals[0].type);
    if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::ReferenceTypeData>()) {
      return zc::none;
    }
    return ZC_ASSERT_NONNULL(data).get<type::semantic::ReferenceTypeData>().mutability ==
           type::semantic::Mutability::Mutable;
  };
  if (deinitializer.isValid()) {
    const auto index = callable(deinitializer);
    if (index == zc::none) return zc::none;
    const auto writable = checkReceiver(ZC_ASSERT_NONNULL(index));
    if (writable == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(writable)) return true;
  }
  for (const auto functionIndex : methodCallables) {
    const auto writable = checkReceiver(functionIndex);
    if (writable == zc::none) return zc::none;
    if (ZC_ASSERT_NONNULL(writable)) return true;
  }
  return false;
}

zc::Maybe<bool> ModuleLowerer::receiverUnionWritable(SemanticTypeId concreteType,
                                                     uint32_t vtableOrdinal) {
  if (vtableOrdinal == 0 || vtableOrdinal > vtables.size()) return zc::none;
  const auto& vtable = vtables[vtableOrdinal - 1];
  zc::Vector<uint32_t> methods;
  for (const auto value : vtable.functionIndices()) {
    if (value != kNullVtableFunctionIndex) methods.add(value);
  }
  DefId deinitializer;
  ZC_IF_SOME(stored, typeData(concreteType)) {
    using namespace type::semantic;
    if (stored.is<NominalTypeData>()) {
      const auto destructor = authoritativeDeinitializer(concreteType);
      if (destructor == zc::none) return zc::none;
      ZC_IF_SOME(inner, destructor) {
        ZC_IF_SOME(value, inner) { deinitializer = value; }
      }
    }
  }
  return receiverUnionWritableFor(deinitializer, methods);
}

zc::Maybe<MarkerBitmapProof> ModuleLowerer::buildMarkerBitmapProof(SemanticTypeId concreteType) {
  const auto& authority = metadata.authority;
  if (!concreteType.isValid()) return zc::none;
  MarkerBitmapProof proof;
  proof.concreteType = concreteType;
  proof.requester = authority.requester;
  proof.signatureFactsRevision = zc::heapArray<uint8_t>(authority.signatureFactsRevision);
  proof.markerPolicyRevision = zc::heapArray<uint8_t>(authority.markerPolicyRevision);
  proof.coherenceRevision = zc::heapArray<uint8_t>(authority.coherenceRevision);
  proof.checkedFactsRevision = zc::heapArray<uint8_t>(authority.checkedFactsRevision);
  proof.targetLayoutIdentity = zc::heapArray<uint8_t>(authority.targetLayoutIdentity);
  const auto lookup = types.get(concreteType);
  if (lookup.is<type::SemanticTypeLookup>()) {
    const auto keyBytes = lookup.get<type::SemanticTypeLookup>().key().bytes();
    proof.concreteTypeDigest = zc::heapArray<uint8_t>(keyBytes);
  } else {
    return zc::none;
  }
  if (proof.concreteTypeDigest.size() == 0) return zc::none;
  constexpr CoreMarkerRole kRoles[4] = {CoreMarkerRole::Copy, CoreMarkerRole::Linear,
                                        CoreMarkerRole::Send, CoreMarkerRole::Sync};
  const auto concreteLayout = semanticLayout(concreteType);
  if (concreteLayout == zc::none) return zc::none;
  const auto& geometry = ZC_ASSERT_NONNULL(concreteLayout);
  if (geometry.alignment == 0 || (geometry.alignment & (geometry.alignment - 1)) != 0 ||
      geometry.bytes % geometry.alignment != 0) {
    return zc::none;
  }
  proof.concreteSizeBytes = geometry.bytes;
  proof.concreteAlignment = geometry.alignment;
  if (authority.markers == nullptr) {
    for (uint32_t index = 0; index < 4; ++index) {
      proof.decisions.add(MarkerDecisionBinding(DefId{}, MarkerDecisionState::Unsatisfied,
                                                zc::heapArray<uint8_t>(0)));
    }
    return proof;
  }
  if (!authority.requester.isValid() || authority.signatureFactsRevision.size() == 0 ||
      authority.markerPolicyRevision.size() == 0 || authority.coherenceRevision.size() == 0 ||
      authority.checkedFactsRevision.size() == 0 || authority.targetLayoutIdentity.size() == 0) {
    return zc::none;
  }
  struct MarkerResult final {
    DefId marker;
    MarkerDecisionState state = MarkerDecisionState::Unsatisfied;
    zc::Array<uint8_t> digest;
    zc::Array<uint8_t> key;
  };
  zc::Vector<MarkerResult> results;
  for (uint32_t index = 0; index < 4; ++index) {
    const auto result = authority.markers->prove(kRoles[index], concreteType);
    if (result == zc::none) return zc::none;
    const auto& value = ZC_ASSERT_NONNULL(result);
    if (!value.marker.isValid() || value.markerKey.size() == 0) return zc::none;
    MarkerDecisionState state = MarkerDecisionState::Unsatisfied;
    if (value.decision == CoreMarkerDecision::Positive) {
      state = MarkerDecisionState::Positive;
    } else if (value.decision == CoreMarkerDecision::Negative) {
      state = MarkerDecisionState::Negative;
    } else if (value.decision != CoreMarkerDecision::Unsatisfied) {
      return zc::none;
    }
    const bool hasFact = state != MarkerDecisionState::Unsatisfied;
    if (hasFact != (value.factDigest.size() != 0)) return zc::none;
    results.add(MarkerResult{value.marker, state, zc::heapArray<uint8_t>(value.factDigest),
                             zc::heapArray<uint8_t>(value.markerKey)});
  }
  const auto lessKey = [](zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
    const size_t shared = left.size() < right.size() ? left.size() : right.size();
    for (size_t index = 0; index < shared; ++index) {
      if (left[index] != right[index]) return left[index] < right[index];
    }
    return left.size() < right.size();
  };
  for (size_t left = 0; left < results.size(); ++left) {
    for (size_t right = left + 1; right < results.size(); ++right) {
      if (!lessKey(results[right].key.asPtr(), results[left].key.asPtr())) continue;
      auto moved = zc::mv(results[left]);
      results[left] = zc::mv(results[right]);
      results[right] = zc::mv(moved);
    }
  }
  for (size_t index = 0; index < results.size(); ++index) {
    if (index > 0 && !lessKey(results[index - 1].key.asPtr(), results[index].key.asPtr())) {
      return zc::none;
    }
    if (results[index].state == MarkerDecisionState::Positive) {
      proof.markerBitmap |= uint64_t{1} << index;
    }
    proof.decisions.add(MarkerDecisionBinding(results[index].marker, results[index].state,
                                              zc::mv(results[index].digest),
                                              zc::mv(results[index].key)));
  }
  return proof;
}
zc::Maybe<uint32_t> ModuleLowerer::thunkOrdinalFor(SemanticTypeId concreteType) {
  ZC_IF_SOME(found, thunkOrdinals.find(concreteType)) { return found; }
  const uint32_t ordinal = static_cast<uint32_t>(thunkConcreteTypes.size());
  thunkConcreteTypes.add(concreteType);
  thunkOrdinals.insert(concreteType, ordinal);
  return ordinal;
}

// Builds one internal-linkage drop thunk for a concrete type.
zc::Maybe<Function> ModuleLowerer::buildDropThunk(SemanticTypeId concreteType,
                                                  uint32_t thunkOrdinal) {
  using namespace type::semantic;
  auto symbol = zc::str("zom.drop.thunk.", thunkOrdinal);
  zc::Vector<Local> parameters;
  parameters.add(Local(1, ValueType::pointer(0)));
  zc::Vector<Local> locals;
  zc::Vector<FrameSentinelStorage> sentinels;
  const auto trivial = dropTrivial(concreteType);
  if (trivial == zc::none) return zc::none;
  const auto blockId = [](uint32_t ordinal) {
    return ZC_ASSERT_NONNULL(LirBlockId::fromOrdinal(ordinal));
  };
  if (ZC_ASSERT_NONNULL(trivial)) {
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(blockId(1), Terminator::returnVoid()));
    return Function(identity::DefId{}, zc::mv(symbol), ValueType::unit(), zc::mv(parameters),
                    zc::mv(locals), zc::mv(blocks), PointerAttributes{}, zc::mv(sentinels),
                    AbiSlotProvenance{})
        .withLinkage(FunctionLinkage::Internal);
  }
  zc::Vector<Statement> statements;
  zc::Vector<BasicBlock> finished;
  uint32_t currentBlock = 1;
  uint32_t nextBlockOrdinal = 2;
  bool failed = false;
  const auto pointer = ValueType::pointer(0);
  const auto i32 = integerType(IntegerBitWidth::Bit32);
  const auto newLocal = [&](ValueType carrier) -> uint32_t {
    const uint32_t ordinal = static_cast<uint32_t>(parameters.size() + locals.size() + 1);
    locals.add(Local(ordinal, carrier));
    return ordinal;
  };
  const auto newTypedLocal = [&](ValueType carrier, SemanticTypeId semanticType,
                                 AbiSlotProvenance&& provenance) -> uint32_t {
    const uint32_t ordinal = static_cast<uint32_t>(parameters.size() + locals.size() + 1);
    locals.add(Local(ordinal, carrier, PointerAttributes{}, semanticType, zc::mv(provenance)));
    return ordinal;
  };
  const auto allocateOrdinal = [&]() { return nextBlockOrdinal++; };
  const auto finishBlock = [&](Terminator&& terminator) {
    finished.add(BasicBlock(blockId(currentBlock), zc::mv(statements), zc::mv(terminator)));
    zc::Vector<Statement> fresh;
    statements = zc::mv(fresh);
  };
  const auto emitCallVoid = [&](uint32_t calleeIndex, zc::Vector<Operand>&& args) {
    const uint32_t next = allocateOrdinal();
    auto call = Terminator::callVoidFunction(calleeIndex, zc::mv(args), blockId(next));
    if (call == zc::none) {
      failed = true;
      return;
    }
    finishBlock(zc::mv(ZC_ASSERT_NONNULL(call)));
    currentBlock = next;
  };
  const auto emitGoto = [&](uint32_t target) {
    finishBlock(Terminator::gotoBlock(blockId(target)));
    currentBlock = 0;
  };
  const auto emitOffset = [&](uint32_t baseSlot, uint64_t offset) -> zc::Maybe<uint32_t> {
    if (offset == 0) return baseSlot;
    if (offset > UINT32_MAX) return zc::none;
    const uint32_t slot = newLocal(pointer);
    statements.add(Statement::offsetAddress(slot, baseSlot, integerOperand(i32, 1),
                                            static_cast<uint32_t>(offset)));
    return slot;
  };
  const auto emitSentinel = [&](SemanticTypeId type, bool writable) -> uint32_t {
    uint32_t alignment = semanticAlignment(type);
    if (alignment == 0) alignment = 1;
    const uint32_t ordinal = static_cast<uint32_t>(sentinels.size() + 1);
    sentinels.add(FrameSentinelStorage{
        ordinal, alignment, alignment,
        writable ? GlobalStorageClass::Writable : GlobalStorageClass::ReadOnly, type});
    const uint32_t slot = newLocal(pointer);
    statements.add(Statement::frameSentinelAddr(slot, ordinal));
    return slot;
  };
  const auto callDeinit = [&](DefId deinitializer, SemanticTypeId ownerType, uint32_t baseSlot,
                              uint64_t baseOffset, bool zeroSized) -> bool {
    const auto index = callable(deinitializer);
    if (index == zc::none) return false;
    const uint32_t calleeIndex = ZC_ASSERT_NONNULL(index);
    if (calleeIndex >= callables.size()) return false;
    const auto& callee = callables[calleeIndex];
    if (callee.body.sourceDefinitionKind != identity::DefinitionKind::Destructor ||
        callee.resultCarrier != ValueType::unit()) {
      return false;
    }
    bool hasReceiver = false;
    bool writable = false;
    if (!callee.body.locals.empty() && callee.body.locals[0].kind == mir::MirLocalKind::Parameter) {
      const auto data = typeData(callee.body.locals[0].type);
      if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<ReferenceTypeData>() ||
          ZC_ASSERT_NONNULL(data).get<ReferenceTypeData>().referent != ownerType) {
        return false;
      }
      hasReceiver = true;
      writable = ZC_ASSERT_NONNULL(data).get<ReferenceTypeData>().mutability == Mutability::Mutable;
    }
    zc::Vector<Operand> arguments;
    if (hasReceiver) {
      uint32_t receiver = 0;
      if (zeroSized) {
        receiver = emitSentinel(ownerType, writable);
      } else {
        const auto pointerSlot = emitOffset(baseSlot, baseOffset);
        if (pointerSlot == zc::none) return false;
        receiver = ZC_ASSERT_NONNULL(pointerSlot);
      }
      arguments.add(Operand::localUse(receiver));
    }
    emitCallVoid(calleeIndex, zc::mv(arguments));
    return !failed;
  };
  const auto needsCleanup = [&](SemanticTypeId type, bool& result) -> bool {
    const auto value = dropTrivial(type);
    if (value == zc::none) return false;
    result = !ZC_ASSERT_NONNULL(value);
    return true;
  };
  const auto appendTagLoad = [&](uint32_t pointerSlot) -> uint32_t {
    const uint32_t tagSlot = newLocal(i32);
    statements.add(Statement::loadField(tagSlot, pointerSlot, 0));
    return tagSlot;
  };

  auto emitCleanup = [&](auto& self, SemanticTypeId type, uint32_t baseSlot, uint64_t baseOffset,
                         bool zeroSized) -> bool {
    const auto stored = typeData(type);
    if (stored == zc::none) return false;
    const auto& data = ZC_ASSERT_NONNULL(stored);
    if (data.is<NominalTypeData>()) {
      const auto destructor = authoritativeDeinitializer(type);
      if (destructor == zc::none) return false;
      ZC_IF_SOME(innerDestructor, destructor) {
        ZC_IF_SOME(deinitializer, innerDestructor) {
          return callDeinit(deinitializer, type, baseSlot, baseOffset, zeroSized);
        }
      }
      ZC_IF_SOME(declaration, signature(data.get<NominalTypeData>().definition)) {
        if (declaration.definitionKind == identity::DefinitionKind::Class) { return true; }
      }
      if (carrier(type) == zc::none) return false;
      const auto recipe = recipes.find(type);
      if (recipe == zc::none) return false;
      const auto& layoutRecipe = ZC_ASSERT_NONNULL(recipe);
      if (layoutRecipe.tagged) {
        zc::Vector<uint32_t> armOrdinals;
        zc::Vector<uint64_t> armTags;
        uint32_t continuation = 0;
        uint32_t tagSlot = 0;
        // Collect variants that carry cleanup obligations in declaration order.
        struct ArmPlan final {
          uint32_t ordinal;
          uint64_t tag;
          DefId variant;
        };
        zc::Vector<ArmPlan> arms;
        const uint32_t pointerSlot =
            zeroSized ? 0 : ZC_ASSERT_NONNULL(emitOffset(baseSlot, baseOffset));
        if (pointerSlot == 0 && !zeroSized) return false;
        tagSlot = zeroSized ? newLocal(i32) : appendTagLoad(pointerSlot);
        if (zeroSized) statements.add(Statement::assign(tagSlot, integerOperand(i32, 0)));
        for (const auto variant : layoutRecipe.variants) {
          bool variantNeeds = false;
          for (const auto& field : layoutRecipe.variantFields) {
            if (field.name != variant) continue;
            bool fieldNeeds = false;
            if (!needsCleanup(field.type, fieldNeeds)) return false;
            if (fieldNeeds) variantNeeds = true;
          }
          if (!variantNeeds) continue;
          const auto tag = discriminant(variant);
          if (tag == zc::none) return false;
          arms.add(ArmPlan{allocateOrdinal(), ZC_ASSERT_NONNULL(tag), variant});
        }
        if (arms.empty()) return true;
        continuation = allocateOrdinal();
        zc::Vector<SwitchArm> switchArms;
        for (const auto& arm : arms) switchArms.add(SwitchArm{arm.tag, blockId(arm.ordinal)});
        finishBlock(Terminator::switchInt(tagSlot, blockId(continuation), zc::mv(switchArms)));
        for (const auto& arm : arms) {
          currentBlock = arm.ordinal;
          for (size_t index = layoutRecipe.variantFields.size(); index > 0; --index) {
            const auto& field = layoutRecipe.variantFields[index - 1];
            if (field.name != arm.variant) continue;
            bool fieldNeeds = false;
            if (!needsCleanup(field.type, fieldNeeds)) return false;
            if (!fieldNeeds) continue;
            const auto physical =
                extractionIndex(type, {}, field.logicalIndex + 1, field.type, arm.variant);
            if (physical == zc::none) return false;
            if (ZC_ASSERT_NONNULL(physical) == kZeroSizedFieldIndex) {
              if (!self(self, field.type, baseSlot, baseOffset, true)) return false;
            } else {
              const auto aggregate = carrier(type);
              if (aggregate == zc::none) return false;
              uint32_t offset =
                  fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(physical));
              if (baseOffset > UINT64_MAX - offset) return false;
              if (!self(self, field.type, baseSlot, baseOffset + offset, false)) return false;
            }
          }
          emitGoto(continuation);
        }
        currentBlock = continuation;
        return true;
      }
      for (size_t index = layoutRecipe.fields.size(); index > 0; --index) {
        const auto& field = layoutRecipe.fields[index - 1];
        bool fieldNeeds = false;
        if (!needsCleanup(field.type, fieldNeeds)) return false;
        if (!fieldNeeds) continue;
        const auto physical = fieldIndex(type, field.name);
        if (physical == zc::none) return false;
        if (ZC_ASSERT_NONNULL(physical) == kZeroSizedFieldIndex) {
          if (!self(self, field.type, baseSlot, baseOffset, true)) return false;
          continue;
        }
        const auto aggregate = carrier(type);
        if (aggregate == zc::none) return false;
        const uint32_t offset =
            fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(physical));
        if (baseOffset > UINT64_MAX - offset) return false;
        if (!self(self, field.type, baseSlot, baseOffset + offset, false)) return false;
      }
      return true;
    }
    if (data.is<UnionTypeData>()) {
      if (carrier(type) == zc::none) return false;
      const auto& alternatives = data.get<UnionTypeData>().alternatives;
      struct UnionArm final {
        uint32_t ordinal;
        uint64_t tag;
        SemanticTypeId alternative;
        uint32_t altIndex;
      };
      const uint32_t pointerSlot =
          zeroSized ? 0 : ZC_ASSERT_NONNULL(emitOffset(baseSlot, baseOffset));
      if (pointerSlot == 0 && !zeroSized) return false;
      zc::Vector<UnionArm> arms;
      for (uint32_t index = 0; index < alternatives.size(); ++index) {
        bool needs = false;
        if (!needsCleanup(alternatives[index], needs)) return false;
        if (!needs) continue;
        const auto tag = unionAlternativeTag(type, alternatives[index]);
        if (tag == zc::none) return false;
        arms.add(UnionArm{allocateOrdinal(), ZC_ASSERT_NONNULL(tag), alternatives[index], index});
      }
      if (arms.empty()) return true;
      const uint32_t tagSlot = zeroSized ? newLocal(i32) : appendTagLoad(pointerSlot);
      if (zeroSized) statements.add(Statement::assign(tagSlot, integerOperand(i32, 0)));
      const uint32_t continuation = allocateOrdinal();
      zc::Vector<SwitchArm> switchArms;
      for (const auto& arm : arms) switchArms.add(SwitchArm{arm.tag, blockId(arm.ordinal)});
      finishBlock(Terminator::switchInt(tagSlot, blockId(continuation), zc::mv(switchArms)));
      for (const auto& arm : arms) {
        currentBlock = arm.ordinal;
        const auto physical = extractionIndex(type, {}, arm.altIndex, arm.alternative, {});
        if (physical == zc::none) return false;
        if (ZC_ASSERT_NONNULL(physical) == kZeroSizedFieldIndex) {
          if (!self(self, arm.alternative, baseSlot, baseOffset, true)) return false;
        } else {
          const auto aggregate = carrier(type);
          if (aggregate == zc::none) return false;
          const uint32_t offset =
              fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(physical));
          if (baseOffset > UINT64_MAX - offset) return false;
          if (!self(self, arm.alternative, baseSlot, baseOffset + offset, false)) return false;
        }
        emitGoto(continuation);
      }
      currentBlock = continuation;
      return true;
    }
    if (data.is<ExistentialTypeData>()) {
      const auto interfaceId = interfaceInstance(type);
      if (interfaceId == zc::none) return false;
      const auto& resolvedInterface = ZC_ASSERT_NONNULL(interfaceId);
      const auto dropSlot = interfaceDropSlot(resolvedInterface);
      if (dropSlot == zc::none) return false;
      const auto aggregateCarrier = carrier(type);
      if (aggregateCarrier == zc::none) return false;
      const auto pointerSlotMaybe = emitOffset(baseSlot, baseOffset);
      if (pointerSlotMaybe == zc::none) return false;
      const uint32_t pointerSlot = ZC_ASSERT_NONNULL(pointerSlotMaybe);
      const uint32_t valueSlot = newTypedLocal(
          ZC_ASSERT_NONNULL(aggregateCarrier), type,
          AbiSlotProvenance(AbiProvenance::ownedDyn(resolvedInterface.clone()), zc::none));
      statements.add(Statement::loadField(valueSlot, pointerSlot, 0));
      const uint32_t dataSlot = newLocal(pointer);
      const uint32_t tableSlot = newLocal(pointer);
      const uint32_t functionSlot = newLocal(pointer);
      statements.add(Statement::extractField(dataSlot, valueSlot, 0));
      statements.add(Statement::extractField(tableSlot, valueSlot, 1));
      statements.add(Statement::vtableSlotLoad(functionSlot, tableSlot, resolvedInterface.clone(),
                                               VtableSlotRole::Drop, ZC_ASSERT_NONNULL(dropSlot)));
      const uint32_t next = allocateOrdinal();
      zc::Vector<Operand> args;
      args.add(Operand::localUse(dataSlot));
      zc::Vector<ValueType> parameterCarriers;
      parameterCarriers.add(pointer);
      auto call = Terminator::indirectCall(functionSlot, 0, zc::mv(args), ValueType::unit(),
                                           zc::mv(parameterCarriers), blockId(next));
      if (call == zc::none) return false;
      finishBlock(zc::mv(ZC_ASSERT_NONNULL(call)));
      currentBlock = next;
      return true;
    }
    if (data.is<TupleTypeData>() || data.is<ObjectTypeData>() || data.is<FixedArrayTypeData>()) {
      const auto count = orderedFieldCount(type);
      if (count == zc::none) return false;
      const size_t size = ZC_ASSERT_NONNULL(count);
      if (size > kMaxNativeFixedArrayLength && data.is<FixedArrayTypeData>()) return false;
      for (size_t index = size; index > 0; --index) {
        SemanticTypeId childType;
        if (data.is<TupleTypeData>()) {
          childType = data.get<TupleTypeData>().elements[index - 1];
        } else if (data.is<ObjectTypeData>()) {
          const auto& field = data.get<ObjectTypeData>().fields[index - 1];
          if (field.presence != FieldPresence::Required) return false;
          childType = field.type;
        } else {
          childType = data.get<FixedArrayTypeData>().element;
        }
        bool childNeeds = false;
        if (!needsCleanup(childType, childNeeds)) return false;
        if (!childNeeds) continue;
        const auto physical = orderedFieldIndex(type, static_cast<uint32_t>(index - 1));
        if (physical == zc::none) return false;
        if (ZC_ASSERT_NONNULL(physical) == kZeroSizedFieldIndex) {
          if (!self(self, childType, baseSlot, baseOffset, true)) return false;
          continue;
        }
        const auto aggregate = carrier(type);
        if (aggregate == zc::none) return false;
        const uint32_t offset =
            fieldOffset(ZC_ASSERT_NONNULL(aggregate), ZC_ASSERT_NONNULL(physical));
        if (baseOffset > UINT64_MAX - offset) return false;
        if (!self(self, childType, baseSlot, baseOffset + offset, false)) return false;
      }
      return true;
    }
    if (data.is<PrimitiveTypeData>() || data.is<ReferenceTypeData>() ||
        data.is<RawPointerTypeData>() || data.is<FunctionTypeData>() || data.is<SliceTypeData>()) {
      return true;
    }
    return false;
  };

  const auto concreteLayout = semanticLayout(concreteType);
  if (concreteLayout == zc::none) return zc::none;
  const bool rootZeroSized = ZC_ASSERT_NONNULL(concreteLayout).bytes == 0;
  if (!emitCleanup(emitCleanup, concreteType, 1, 0, rootZeroSized) || failed) return zc::none;
  finishBlock(Terminator::returnVoid());
  const uint32_t totalBlocks = nextBlockOrdinal - 1;
  zc::Vector<BasicBlock> blocks;
  for (uint32_t ordinal = 1; ordinal <= totalBlocks; ++ordinal) {
    zc::Maybe<BasicBlock> selected;
    for (auto& block : finished) {
      if (block.id().ordinal() == ordinal) {
        selected = zc::mv(block);
        break;
      }
    }
    if (selected == zc::none) return zc::none;
    blocks.add(zc::mv(ZC_ASSERT_NONNULL(selected)));
  }
  return Function(identity::DefId{}, zc::mv(symbol), ValueType::unit(), zc::mv(parameters),
                  zc::mv(locals), zc::mv(blocks), PointerAttributes{}, zc::mv(sentinels),
                  AbiSlotProvenance{})
      .withLinkage(FunctionLinkage::Internal);
}

}  // namespace zomlang::compiler::lir::detail
