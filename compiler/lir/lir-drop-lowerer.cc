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

#include "compiler/lir/lir-function-lowerer-internal.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::lir::detail {
namespace {

bool containsDropPlace(const mir::MirPlace& outer, const mir::MirPlace& inner) {
  if (outer.local() != inner.local() || outer.projections().size() > inner.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < outer.projections().size(); ++index) {
    const auto& left = outer.projections()[index];
    const auto& right = inner.projections()[index];
    if (left.kind() != right.kind()) return false;
    switch (left.kind()) {
      case mir::MirProjectionKind::Field:
        if (left.fieldValue().field != right.fieldValue().field) return false;
        break;
      case mir::MirProjectionKind::PositionalField:
        if (left.positionalFieldValue() != right.positionalFieldValue()) return false;
        break;
      case mir::MirProjectionKind::Downcast:
        if (left.downcastValue().variant != right.downcastValue().variant) return false;
        break;
      case mir::MirProjectionKind::Index:
      case mir::MirProjectionKind::Dereference:
      case mir::MirProjectionKind::Subslice:
        return false;
    }
  }
  return true;
}

bool sameDropPlace(const mir::MirPlace& left, const mir::MirPlace& right) {
  return left.projections().size() == right.projections().size() && containsDropPlace(left, right);
}

/// \brief Matches an overwrite destination against a drop place, allowing the
/// two paths to share identical Dereference prefix chains.
///
/// Drop-flag tracking intentionally never crosses a Dereference (a write
/// through a reference can alias the flag's storage), so `containsDropPlace`
/// keeps rejecting dereference steps. Overwrite-site validation is different:
/// the MIR drop action and the assignment destination must name the same
/// reference/raw-pointer chain, and every Dereference step must agree on its
/// input and result semantic types. Index and subslice paths stay rejected.
bool containsOverwritePlace(const mir::MirPlace& outer, const mir::MirPlace& inner) {
  if (outer.local() != inner.local() || outer.projections().size() > inner.projections().size()) {
    return false;
  }
  for (size_t index = 0; index < outer.projections().size(); ++index) {
    const auto& left = outer.projections()[index];
    const auto& right = inner.projections()[index];
    if (left.kind() != right.kind()) return false;
    switch (left.kind()) {
      case mir::MirProjectionKind::Field:
        if (left.fieldValue().field != right.fieldValue().field) return false;
        break;
      case mir::MirProjectionKind::PositionalField:
        if (left.positionalFieldValue() != right.positionalFieldValue()) return false;
        break;
      case mir::MirProjectionKind::Downcast:
        if (left.downcastValue().variant != right.downcastValue().variant) return false;
        break;
      case mir::MirProjectionKind::Dereference:
        if (left.inputType() != right.inputType() || left.resultType() != right.resultType()) {
          return false;
        }
        break;
      case mir::MirProjectionKind::Index:
      case mir::MirProjectionKind::Subslice:
        return false;
    }
  }
  return true;
}

zc::Maybe<const mir::MirPlace&> callDestination(const mir::MirTerminator& term) {
  switch (term.kind()) {
    case mir::MirTerminatorKind::Call:
      return term.callValue().destination;
    case mir::MirTerminatorKind::IndirectCall:
      return term.indirectCallValue().destination;
    case mir::MirTerminatorKind::CodePointerCall:
      return term.codePointerCallValue().destination;
    case mir::MirTerminatorKind::TaskSpawn:
      return term.taskSpawnValue().destination;
    case mir::MirTerminatorKind::TaskJoin:
      return term.taskJoinValue().destination;
    default:
      return zc::none;
  }
}

/// \brief Whether projection `index` introduces the first tag guard for one
/// enum variant carried by a drop place path.
bool variantGuardAt(zc::ArrayPtr<const mir::MirProjection> path, size_t index, DefId& variant) {
  const auto& step = path[index];
  if (step.kind() == mir::MirProjectionKind::Downcast) {
    variant = step.downcastValue().variant;
    return variant.isValid();
  }
  if (step.kind() != mir::MirProjectionKind::PositionalField) { return false; }
  variant = step.positionalFieldValue().variant;
  if (!variant.isValid()) { return false; }
  if (index > 0 && path[index - 1].kind() == mir::MirProjectionKind::Downcast &&
      path[index - 1].downcastValue().variant.isValid()) {
    return false;
  }
  return true;
}

bool isUnionAlternativeStep(const ModuleLowerer& module, const mir::MirProjection& step) {
  if (step.kind() != mir::MirProjectionKind::PositionalField) return false;
  const auto& field = step.positionalFieldValue();
  if (field.variant.isValid()) return false;
  const auto data = module.typeData(field.inputType);
  return data != zc::none && ZC_ASSERT_NONNULL(data).is<type::semantic::UnionTypeData>();
}

bool validDropSite(const mir::MirFunction& source, const NativeDropAction& drop) {
  const auto id = drop.place.local();
  if (!id.isValid() || id.ordinal() > source.locals.size() ||
      source.locals[id.ordinal() - 1].type != drop.place.rootType() ||
      !drop.place.hasConsistentTypeChain() || !drop.block.isValid() ||
      drop.block.ordinal() > source.blocks.size())
    return false;
  const auto& block = source.blocks[drop.block.ordinal() - 1];
  const auto overwrites = [&](const mir::MirPlace& destination) {
    return drop.kind == NativeDropKind::Overwrite &&
           containsOverwritePlace(destination, drop.place);
  };
  ZC_IF_SOME(index, drop.beforeStatement) {
    if (index >= block.statements.size()) return false;
    const auto& item = block.statements[index];
    switch (item.kind()) {
      case mir::MirStatementKind::Assign:
        return overwrites(item.assignmentValue().destination);
      case mir::MirStatementKind::StorageDead:
        return drop.kind == NativeDropKind::Logical && item.storageLocal() == id;
      case mir::MirStatementKind::Deinitialize:
        return drop.kind == NativeDropKind::Logical &&
               containsDropPlace(item.deinitializeValue().destination, drop.place);
      default:
        return false;
    }
  }
  ZC_IF_SOME(destination, callDestination(block.terminator)) { return overwrites(destination); }
  return block.terminator.kind() == mir::MirTerminatorKind::Return &&
         drop.kind == NativeDropKind::Logical;
}

}  // namespace

bool ModuleLowerer::resolveDrops() {
  for (const auto& drop : metadata.nativeDrops) {
    bool present = false;
    for (const auto& owner : callables) {
      if (owner.body.owner != drop.owner) continue;
      if (!validDropSite(owner.body, drop)) return false;
      present = true;
    }
    if (!present) return false;
    if (drop.target.is<NativeDeclaredDrop>()) {
      const auto destructor = drop.target.get<NativeDeclaredDrop>().deinitializer;
      if (!destructor.isValid()) return false;
      drops.add(ResolvedDrop{drop, drop.place.clone(), zc::Maybe<DefId>(destructor), zc::none, 0});
    } else if (drop.target.is<NativeBuiltinDrop>()) {
      if (drop.target.get<NativeBuiltinDrop>().ownerType != drop.place.resultType() ||
          !expandBuiltin(drop)) {
        return false;
      }
    } else if (drop.target.is<NativeDynamicDrop>()) {
      const auto existentialType = drop.target.get<NativeDynamicDrop>().existentialType;
      if (!existentialType.isValid() || existentialType != drop.place.resultType()) return false;
      const auto interfaceId = interfaceInstance(existentialType);
      if (interfaceId == zc::none) return false;
      const auto layout = interfaceLayout(ZC_ASSERT_NONNULL(interfaceId));
      if (layout == zc::none) return false;
      const auto layoutInterfaceId = ZC_ASSERT_NONNULL(layout).interfaceId.clone();
      const auto slot = interfaceDropSlot(layoutInterfaceId);
      if (slot == zc::none) return false;
      drops.add(ResolvedDrop{drop, drop.place.clone(), zc::none, layoutInterfaceId.clone(),
                             ZC_ASSERT_NONNULL(slot)});
    } else {
      return false;
    }
  }
  return true;
}

bool ModuleLowerer::expandBuiltin(const NativeDropAction& drop) {
  using namespace type::semantic;
  using checker::signature::CallableSignature;
  using checker::signature::NominalSignature;
  using identity::DefinitionKind;
  // Resolving the carrier first validates the complete finite layout, including
  // generic substitutions, before the walk borrows any recipe fields.
  if (carrier(drop.place.resultType()) == zc::none) return false;
  zc::Vector<mir::MirPlace> pending;
  pending.add(drop.place.clone());
  while (!pending.empty()) {
    auto place = zc::mv(pending.back());
    pending.removeLast();
    const auto id = place.resultType();
    const auto stored = typeData(id);
    if (stored == zc::none) return false;
    const auto& data = ZC_ASSERT_NONNULL(stored);
    // Push in declaration order. Popping in reverse gives each subtree its
    // complete cleanup before proceeding to the preceding field.
    const auto child = [&](mir::MirProjection projection) {
      zc::Vector<mir::MirProjection> path(place.projections().size() + 1);
      for (const auto& step : place.projections()) path.add(step.clone());
      const auto result = projection.resultType();
      path.add(zc::mv(projection));
      pending.add(mir::MirPlace(place.local(), place.rootType(), zc::mv(path), result));
    };
    if (data.is<TupleTypeData>()) {
      const auto& elements = data.get<TupleTypeData>().elements;
      for (uint32_t i = 0; i < elements.size(); ++i)
        child(mir::MirProjection::positionalField(i, id, elements[i]));
    } else if (data.is<FixedArrayTypeData>()) {
      const auto& array = data.get<FixedArrayTypeData>();
      auto element = carrier(array.element);
      if (element == zc::none) return false;
      if (ZC_ASSERT_NONNULL(element).kind() == ValueTypeKind::Unit) continue;
      if (array.length > kMaxNativeFixedArrayLength) return false;
      for (uint32_t i = 0; i < array.length; ++i)
        child(mir::MirProjection::positionalField(i, id, array.element));
    } else if (data.is<ObjectTypeData>()) {
      const auto& fields = data.get<ObjectTypeData>().fields;
      for (uint32_t i = 0; i < fields.size(); ++i) {
        if (fields[i].presence != FieldPresence::Required) return false;
        child(mir::MirProjection::positionalField(i, id, fields[i].type));
      }
    } else if (data.is<UnionTypeData>()) {
      if (carrier(id) == zc::none) return false;
      const auto& alternatives = data.get<UnionTypeData>().alternatives;
      for (uint32_t i = 0; i < alternatives.size(); ++i) {
        if (unionAlternativeTag(id, alternatives[i]) == zc::none) return false;
        child(mir::MirProjection::positionalField(i, id, alternatives[i]));
      }
    } else if (data.is<NominalTypeData>()) {
      const auto declaration = signature(data.get<NominalTypeData>().definition);
      if (declaration == zc::none) return false;
      const auto& owner = ZC_ASSERT_NONNULL(declaration);
      if (!owner.payload.variant().is<NominalSignature>()) return false;
      zc::Maybe<DefId> destructor;
      for (const auto member : owner.payload.variant().get<NominalSignature>().members) {
        const auto declared = signature(member);
        if (declared == zc::none) return false;
        const auto& item = ZC_ASSERT_NONNULL(declared);
        if (item.definitionKind != DefinitionKind::Destructor) continue;
        if (destructor != zc::none || !item.payload.variant().is<CallableSignature>()) return false;
        destructor = member;
      }
      ZC_IF_SOME(target, destructor) {
        drops.add(ResolvedDrop{drop, zc::mv(place), zc::Maybe<DefId>(target), zc::none, 0});
        continue;
      }
      // A class reference does not own its instance fields inline.
      if (owner.definitionKind == DefinitionKind::Class) continue;
      const auto recipe = recipes.find(id);
      if (recipe == zc::none) return false;
      const auto& layout = ZC_ASSERT_NONNULL(recipe);
      if (owner.definitionKind == DefinitionKind::Enum && layout.tagged) {
        for (const auto& field : layout.variantFields)
          child(mir::MirProjection::positionalField(field.logicalIndex + 1, id, field.type,
                                                    field.name));
      } else if (owner.definitionKind == DefinitionKind::Struct && !layout.tagged) {
        for (const auto& field : layout.fields)
          child(mir::MirProjection::field(field.name, id, field.type));
      } else {
        return false;
      }
    } else if (id == drop.place.resultType() ||
               (data.tag() != TypeDataTag::Primitive && data.tag() != TypeDataTag::Reference &&
                data.tag() != TypeDataTag::RawPointer && data.tag() != TypeDataTag::Function)) {
      return false;
    }
  }
  return true;
}

void FunctionLowerer::declareDropFlag(const mir::MirPlace& place) {
  for (const auto& flag : dropFlags) {
    if (sameDropPlace(flag.place, place)) return;
  }
  const auto carrier = integerType(IntegerBitWidth::Bit1);
  const auto slot = temporary(carrier);
  const bool parameter =
      source.locals[place.local().ordinal() - 1].kind == mir::MirLocalKind::Parameter;
  statements.add(Statement::assign(slot, integerOperand(carrier, parameter ? 1 : 0)));
  dropFlags.add(DropFlag{place, slot});
}

void FunctionLowerer::indexDrops() {
  for (size_t index = 0; index < module.drops.size(); ++index) {
    const auto& action = module.drops[index];
    const auto& drop = action.site;
    if (drop.owner != source.owner) continue;
    const DropSite site{drop.block, drop.beforeStatement};
    dropSites.findOrCreate(site, [&] { return decltype(dropSites)::Entry{site, {}}; }).add(index);
    if (drop.conditional) declareDropFlag(action.place);
  }
  // A maximal deinitializer may have several independently moved fields.
  // Track each descendant that a projected write can repair. An unavailable
  // whole value remains unavailable until a whole-value write.
  const size_t required = dropFlags.size();
  if (required == 0) return;
  const auto trackRepair = [&](const mir::MirPlace& place) {
    if (place.projections().size() == 0) return;
    for (const auto& step : place.projections()) {
      if (step.kind() == mir::MirProjectionKind::Dereference ||
          step.kind() == mir::MirProjectionKind::Index)
        return;
    }
    for (size_t i = 0; i < required; ++i) {
      if (containsDropPlace(dropFlags[i].place, place)) {
        declareDropFlag(place);
        return;
      }
    }
  };
  for (const auto& block : source.blocks) {
    for (const auto& item : block.statements) {
      if (item.kind() == mir::MirStatementKind::Assign) {
        trackRepair(item.assignmentValue().destination);
      }
    }
    ZC_IF_SOME(destination, callDestination(block.terminator)) { trackRepair(destination); }
  }
}

void FunctionLowerer::updateDropFlags(const mir::MirPlace& place, bool initialized) {
  if (dropFlags.empty()) return;
  const auto carrier = integerType(IntegerBitWidth::Bit1);
  for (const auto& flag : dropFlags) {
    if (containsDropPlace(place, flag.place)) {
      statements.add(Statement::assign(flag.slot, integerOperand(carrier, initialized ? 1 : 0)));
    }
  }
}

void FunctionLowerer::moveOut(const mir::MirPlace& place) {
  updateDropFlags(place, false);
  if (dropFlags.empty() || place.projections().size() == 0) return;
  // A move without its own bit can only be repaired by replacing the
  // nearest tracked ancestor. Dropping an overwritten child never moves it.
  size_t depth = 0;
  zc::Maybe<uint32_t> ancestor;
  for (const auto& flag : dropFlags) {
    if (flag.place.projections().size() < depth || !containsDropPlace(flag.place, place)) continue;
    depth = flag.place.projections().size();
    if (depth == place.projections().size()) return;
    ancestor = flag.slot;
  }
  ZC_IF_SOME(slot, ancestor) {
    statements.add(Statement::assign(slot, integerOperand(integerType(IntegerBitWidth::Bit1), 0)));
  }
}

zc::Maybe<uint32_t> FunctionLowerer::dropCondition(const mir::MirPlace& place) {
  zc::Maybe<uint32_t> condition;
  for (const auto& flag : dropFlags) {
    if (!containsDropPlace(place, flag.place)) continue;
    ZC_IF_SOME(previous, condition) {
      const auto both = temporary(integerType(IntegerBitWidth::Bit1));
      statements.add(Statement::arithmetic(both, ArithmeticOp::BitAnd, Operand::localUse(previous),
                                           Operand::localUse(flag.slot)));
      condition = both;
    } else {
      condition = flag.slot;
    }
  }
  return condition;
}

void FunctionLowerer::finishBlock(LirBlockId block, Terminator ending) {
  auto& list = block.ordinal() <= source.blocks.size() ? blocks : cleanupBlocks;
  list.add(BasicBlock(block, zc::mv(statements), zc::mv(ending)));
}

// MIR block ordinals remain the branch targets. A split appends its extra blocks
// in execution order, including the in-progress block if it is itself a split.
zc::Maybe<LirBlockId> FunctionLowerer::cleanupTarget(LirBlockId current, size_t distance) const {
  const size_t base = source.blocks.size() + cleanupBlocks.size() +
                      (current.ordinal() > source.blocks.size() ? 1 : 0);
  if (base > UINT32_MAX || distance > UINT32_MAX - base) return zc::none;
  return LirBlockId::fromOrdinal(static_cast<uint32_t>(base + distance));
}

bool FunctionLowerer::hasDropFlags(const mir::MirPlace& place) const {
  for (const auto& flag : dropFlags) {
    if (containsDropPlace(place, flag.place)) return true;
  }
  return false;
}

bool FunctionLowerer::hasDrops(mir::MirBlockId block, zc::Maybe<uint32_t> statement) const {
  return dropSites.size() != 0 && dropSites.find(DropSite{block, statement}) != zc::none;
}

// Read only the tag of a live enum or union. A failed outer guard skips all
// inner tag loads as well as the action, even when variants reuse a physical
// payload slot.
bool FunctionLowerer::guardVariants(const mir::MirPlace& place, LirBlockId skip,
                                    LirBlockId& current) {
  const auto path = place.projections();
  const auto emitGuard = [&](size_t index, SemanticTypeId inputType, uint64_t tag) -> bool {
    const auto action = cleanupTarget(current);
    if (action == zc::none) return false;
    zc::Vector<mir::MirProjection> prefix(index);
    for (size_t i = 0; i < index; ++i) prefix.add(path[i].clone());
    const auto addressOfTagged =
        address(mir::MirPlace(place.local(), place.rootType(), zc::mv(prefix), inputType));
    if (addressOfTagged == zc::none) return false;
    const auto [slot, offset] = ZC_ASSERT_NONNULL(addressOfTagged);
    const auto tagSlot = temporary(integerType(IntegerBitWidth::Bit32));
    statements.add(Statement::loadField(tagSlot, slot, offset));
    zc::Vector<SwitchArm> arms;
    arms.add(SwitchArm{tag, ZC_ASSERT_NONNULL(action)});
    finishBlock(current, Terminator::switchInt(tagSlot, skip, zc::mv(arms)));
    current = ZC_ASSERT_NONNULL(action);
    return true;
  };
  for (size_t index = 0; index < path.size(); ++index) {
    const auto& step = path[index];
    DefId variant;
    if (variantGuardAt(path, index, variant)) {
      const auto tag = module.discriminant(variant);
      const auto inputType = step.kind() == mir::MirProjectionKind::Downcast
                                 ? step.downcastValue().inputType
                                 : step.inputType();
      if (tag == zc::none || !module.isTagged(inputType) ||
          !emitGuard(index, inputType, ZC_ASSERT_NONNULL(tag))) {
        return false;
      }
      continue;
    }
    if (!isUnionAlternativeStep(module, step)) continue;
    const auto inputType = step.inputType();
    const auto tag = module.unionAlternativeTag(inputType, step.resultType());
    if (tag == zc::none || !module.isTagged(inputType) ||
        !emitGuard(index, inputType, ZC_ASSERT_NONNULL(tag))) {
      return false;
    }
  }
  return true;
}

bool FunctionLowerer::lowerDrop(const ResolvedDrop& drop, LirBlockId& current) {
  bool dynamic = drop.dynamicInterface != zc::none;
  if (!dynamic && drop.deinitializer == zc::none) return false;
  size_t guards = drop.site.conditional ? 1 : 0;
  const auto path = drop.place.projections();
  for (size_t index = 0; index < path.size(); ++index) {
    DefId variant;
    if (variantGuardAt(path, index, variant) || isUnionAlternativeStep(module, path[index])) {
      ++guards;
    }
  }
  const auto continuation = cleanupTarget(current, guards + 1);
  if (continuation == zc::none) return false;
  const auto skip = ZC_ASSERT_NONNULL(continuation);
  if (drop.site.conditional) {
    const auto condition = dropCondition(drop.place);
    const auto action = cleanupTarget(current);
    if (condition == zc::none || action == zc::none) return false;
    finishBlock(current, Terminator::condBranch(ZC_ASSERT_NONNULL(condition),
                                                ZC_ASSERT_NONNULL(action), skip));
    current = ZC_ASSERT_NONNULL(action);
  }
  if (!guardVariants(drop.place, skip, current)) return false;

  if (dynamic) {
    auto source = read(drop.place);
    if (source == zc::none) return false;
    const uint32_t value = materialize(zc::mv(ZC_ASSERT_NONNULL(source)));
    const auto pointer = ValueType::pointer(0);
    const uint32_t data = temporary(pointer);
    const uint32_t table = temporary(pointer);
    const uint32_t function = temporary(pointer);
    statements.add(Statement::extractField(data, value, 0));
    statements.add(Statement::extractField(table, value, 1));
    const auto& interfaceId = ZC_ASSERT_NONNULL(drop.dynamicInterface);
    statements.add(Statement::vtableSlotLoad(function, table, interfaceId.clone(),
                                             VtableSlotRole::Drop, drop.dynamicSlotIndex));
    updateDropFlags(drop.place, false);
    zc::Vector<Operand> arguments;
    arguments.add(Operand::localUse(data));
    zc::Vector<ValueType> parameterCarriers;
    parameterCarriers.add(pointer);
    auto call = Terminator::indirectCall(function, 0, zc::mv(arguments), ValueType::unit(),
                                         zc::mv(parameterCarriers), skip);
    if (call == zc::none) return false;
    finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(call)));
    current = skip;
    return true;
  }
  const auto index = module.callable(ZC_ASSERT_NONNULL(drop.deinitializer));
  if (index == zc::none) return false;
  const uint32_t calleeIndex = ZC_ASSERT_NONNULL(index);
  const auto& callee = module.callables[calleeIndex];
  const auto calleeResultCarrier = module.carrier(callee.result);
  if (callee.body.sourceDefinitionKind != identity::DefinitionKind::Destructor ||
      calleeResultCarrier == zc::none ||
      ZC_ASSERT_NONNULL(calleeResultCarrier) != ValueType::unit()) {
    return false;
  }
  zc::Vector<Operand> arguments;
  if (!callee.body.locals.empty() && callee.body.locals[0].kind == mir::MirLocalKind::Parameter) {
    const auto data = module.typeData(callee.body.locals[0].type);
    using type::semantic::ReferenceTypeData;
    if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<ReferenceTypeData>() ||
        ZC_ASSERT_NONNULL(data).get<ReferenceTypeData>().referent != drop.place.resultType()) {
      return false;
    }
    const bool writable = ZC_ASSERT_NONNULL(data).get<ReferenceTypeData>().mutability ==
                          type::semantic::Mutability::Mutable;
    const auto resultCarrier = module.carrier(drop.place.resultType());
    uint32_t receiver = 0;
    if (resultCarrier != zc::none &&
        ZC_ASSERT_NONNULL(resultCarrier).kind() == ValueTypeKind::Unit) {
      const uint32_t alignment = module.semanticAlignment(drop.place.resultType());
      const auto sentinel = ensureFrameSentinel(alignment, writable, drop.place.resultType());
      if (sentinel == zc::none) return false;
      receiver = ZC_ASSERT_NONNULL(sentinel);
    } else {
      const auto address = addressSlot(drop.place);
      if (address == zc::none) return false;
      receiver = ZC_ASSERT_NONNULL(address);
    }
    arguments.add(Operand::localUse(receiver));
  }
  updateDropFlags(drop.place, false);
  auto call = Terminator::callVoidFunction(calleeIndex, zc::mv(arguments), skip);
  if (call == zc::none) return false;
  finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(call)));
  current = skip;
  return true;
}
bool FunctionLowerer::lowerDrops(mir::MirBlockId block, zc::Maybe<uint32_t> beforeStatement,
                                 NativeDropKind kind, LirBlockId& current) {
  if (dropSites.size() == 0) return true;
  const auto site = dropSites.find(DropSite{block, beforeStatement});
  if (site == zc::none) return true;
  for (const auto index : ZC_ASSERT_NONNULL(site)) {
    const auto& drop = module.drops[index];
    if (drop.site.kind != kind || !lowerDrop(drop, current)) {
      note("drop action has no verified native representation at this point");
      return false;
    }
  }
  return true;
}

bool FunctionLowerer::lowerStatement(const mir::MirStatement& item, mir::MirBlockId block,
                                     uint32_t index, LirBlockId& current) {
  if (item.kind() == mir::MirStatementKind::Assign && hasDrops(block, index)) {
    // Finish the entire RHS, including moves out of the old value, before
    // consulting drop flags. The temporary survives every cleanup branch.
    note("overwrite has no native value or destination representation");
    const auto& assignment = item.assignmentValue();
    if (assignment.destination.projections().size() == 0 &&
        assignment.value.kind() == mir::MirRvalueKind::Erase &&
        module.existential(assignment.value.eraseValue().sourceType) == zc::none) {
      if (!lowerDrops(block, index, NativeDropKind::Overwrite, current) ||
          !rvalue(assignment.destination.local().ordinal(), assignment.value)) {
        return false;
      }
    } else {
      const auto result = temporaryForSemantic(assignment.destination.resultType());
      if (result == 0) { return false; }
      if (!rvalueStaged(result, assignment.value) ||
          !lowerDrops(block, index, NativeDropKind::Overwrite, current) ||
          !write(assignment.destination, Operand::localUse(result)))
        return false;
    }
  } else {
    if (!lowerDrops(block, index, NativeDropKind::Logical, current) || !statement(item)) {
      return false;
    }
  }
  if (dropFlags.empty()) return true;
  switch (item.kind()) {
    case mir::MirStatementKind::Assign:
      updateDropFlags(item.assignmentValue().destination, true);
      break;
    case mir::MirStatementKind::BorrowCreation:
      updateDropFlags(item.borrowCreationValue().destination, true);
      break;
    case mir::MirStatementKind::SetDiscriminant:
      updateDropFlags(item.setDiscriminantValue().destination, true);
      break;
    case mir::MirStatementKind::Deinitialize:
      moveOut(item.deinitializeValue().destination);
      break;
    case mir::MirStatementKind::StorageLive:
    case mir::MirStatementKind::StorageDead: {
      const auto local = item.storageLocal();
      const auto type = source.locals[local.ordinal() - 1].type;
      updateDropFlags(mir::MirPlace(local, type, {}, type), false);
      break;
    }
    case mir::MirStatementKind::UnsafeScopeBoundary:
      break;
  }
  return true;
}

bool FunctionLowerer::lowerTerminator(const mir::MirBasicBlock& block, LirBlockId current) {
  // Every call kind commits its result only on the normal edge. A split is
  // needed when the edge has to drop an old generation, write through a
  // projection, or mark a newly initialized component as live.
  const auto call = [&](const auto& value, auto emit) {
    const auto& destination = value.destination;
    const auto normal = target(value.normalTarget);
    const auto carrier = callResultCarrier(destination);
    if (normal == zc::none || carrier == zc::none) return false;
    const bool split = destination.projections().size() != 0 || hasDrops(block.id, zc::none) ||
                       hasDropFlags(destination);
    const auto next = split ? cleanupTarget(current) : normal;
    if (next == zc::none) return false;
    const auto result = ZC_ASSERT_NONNULL(carrier);
    const bool hasResult = result.kind() != ValueTypeKind::Unit;
    const auto slot = split && hasResult ? temporary(result) : destination.local().ordinal();
    auto ending = (this->*emit)(value, CallOutput{slot, ZC_ASSERT_NONNULL(next)});
    if (ending == zc::none) return false;
    finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(ending)));
    if (!split) return true;
    current = ZC_ASSERT_NONNULL(next);
    if (!lowerDrops(block.id, zc::none, NativeDropKind::Overwrite, current)) return false;
    if (hasResult && !write(destination, Operand::localUse(slot))) return false;
    updateDropFlags(destination, true);
    finishBlock(current, Terminator::gotoBlock(ZC_ASSERT_NONNULL(normal)));
    return true;
  };

  const auto& terminator = block.terminator;
  switch (terminator.kind()) {
    case mir::MirTerminatorKind::Return: {
      note("return value has no native representation");
      auto ending = returnValue(terminator.returnValue());
      if (ending == zc::none || !lowerDrops(block.id, zc::none, NativeDropKind::Logical, current)) {
        return false;
      }
      finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(ending)));
      return true;
    }
    case mir::MirTerminatorKind::Goto:
      ZC_IF_SOME(next, target(terminator.gotoValue().target)) {
        finishBlock(current, Terminator::gotoBlock(next));
        return true;
      }
      return false;
    case mir::MirTerminatorKind::SwitchInt: {
      note("switch discriminant or arm has no integer representation");
      auto ending = switchInt(terminator.switchIntValue());
      if (ending == zc::none) return false;
      finishBlock(current, zc::mv(ZC_ASSERT_NONNULL(ending)));
      return true;
    }
    case mir::MirTerminatorKind::Call:
      note("direct call has no native argument, destination, or continuation representation");
      return call(terminator.callValue(), &FunctionLowerer::directCall);
    case mir::MirTerminatorKind::IndirectCall:
      note("indirect call has no native signature or receiver representation");
      return call(terminator.indirectCallValue(), &FunctionLowerer::indirectCall);
    case mir::MirTerminatorKind::CodePointerCall:
      note("code pointer call has no native signature representation");
      return call(terminator.codePointerCallValue(), &FunctionLowerer::codePointerCall);
    case mir::MirTerminatorKind::TaskSpawn:
      note("task spawn has no freestanding runtime ABI representation");
      return call(terminator.taskSpawnValue(), &FunctionLowerer::taskSpawn);
    case mir::MirTerminatorKind::TaskJoin:
      note("task join has no freestanding runtime ABI representation");
      return call(terminator.taskJoinValue(), &FunctionLowerer::taskJoin);
    case mir::MirTerminatorKind::Unreachable:
      // RFC 0006: the `!!` error edge is a forced-unwrap panic boundary, not a
      // bare impossible edge. It calls the runtime entry; every other
      // unreachable edge stays a verified-impossible trap.
      if (terminator.unreachableValue().kind == mir::MirUnreachableKind::ForcedUnwrapPanic) {
        return lowerForcedUnwrapPanic(terminator.sourceSpan(), current);
      }
      finishBlock(current, Terminator::unreachable());
      return true;
  }
  ZC_UNREACHABLE;
}

}  // namespace zomlang::compiler::lir::detail
