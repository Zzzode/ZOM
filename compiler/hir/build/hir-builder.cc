// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/definition-site.h"
#include "compiler/binder/metadata/immutable-binding-metadata.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/facts/closed-interface-hierarchy.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-pending.h"
#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

bool isUnsupportedBody(const HirBuildResult& result) {
  if (!result.isCapabilityRejected()) return false;
  const auto failures = result.capabilityFailures().facts();
  return failures.size() == 1 &&
         failures[0].kind() == ir::IrFailureKind::UnsupportedSourceConstruct;
}

namespace {

template <typename Records, typename Key>
auto indexDefinitions(const Records& records, Key key) {
  zc::HashMap<identity::DefId, DefinitionPosition> positions;
  positions.reserve(records.size());
  for (size_t index = 0; index < records.size(); ++index) {
    const auto definition = key(records[index]);
    ZC_IF_SOME(position, positions.find(definition)) {
      position.unique = false;
    } else {
      positions.insert(definition, DefinitionPosition{index});
    }
  }
  return positions;
}

zc::Maybe<size_t> uniquePosition(const zc::HashMap<identity::DefId, DefinitionPosition>& positions,
                                 identity::DefId def) {
  ZC_IF_SOME(position, positions.find(def)) {
    if (position.unique) return position.first;
  }
  return zc::none;
}

zc::Maybe<const type::semantic::ExistentialTypeData&> dynType(const type::SemanticTypeStore& types,
                                                              identity::SemanticTypeId type,
                                                              bool lookThroughReference = false) {
  using type::semantic::ExistentialTypeData;
  using type::semantic::ReferenceTypeData;
  const auto lookup = types.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (data.is<ExistentialTypeData>()) return data.get<ExistentialTypeData>();
  if (lookThroughReference && data.is<ReferenceTypeData>()) {
    return dynType(types, data.get<ReferenceTypeData>().referent);
  }
  return zc::none;
}

bool supportsDynAggregateSource(const checker::checked::VerifiedCheckedFacts& facts,
                                const checker::checked::AggregateElementFact& element) {
  const auto inner = facts.aggregates().entryFor(element.sourceNode);
  if (inner == zc::none ||
      !ZC_ASSERT_NONNULL(inner).value.kind.variant().is<checker::checked::NominalAggregate>()) {
    return false;
  }
  for (const auto& field : ZC_ASSERT_NONNULL(inner).value.elements) {
    if (field.sourceType != field.destinationType ||
        facts.literals().indexOf(field.sourceNode) == zc::none) {
      return false;
    }
  }
  return true;
}
}  // namespace

zc::Maybe<const checker::signature::InterfaceSignature&> HirBuildContext::localInterface(
    identity::DefId definition) const {
  if (bound.definitions().indexOf(definition) == zc::none) return zc::none;
  ZC_IF_SOME(position, uniquePosition(localSignaturePositions, definition)) {
    const auto& value = localSignatures[position].payload.variant();
    if (value.is<checker::signature::InterfaceSignature>()) {
      return value.get<checker::signature::InterfaceSignature>();
    }
  }
  return zc::none;
}

bool HirBuildContext::isExtendedDynType(identity::SemanticTypeId type) const {
  ZC_IF_SOME(existential, dynType(checkedTypes, type)) {
    if (!existential.markers.empty() || !existential.associatedBindings.empty() ||
        !existential.principal.arguments.empty()) {
      return true;
    }
    ZC_IF_SOME(signature, localInterface(existential.principal.definition)) {
      return !signature.parents.empty();
    }
  }
  return false;
}

bool HirBuildContext::supportsNativeDynDispatch(
    const checker::checked::CheckedCallEnvelope& invocation,
    const checker::checked::DynMethodCallable& method) const {
  if (invocation.receiver == zc::none || bound.definitions().indexOf(method.method) == zc::none) {
    return false;
  }
  const auto source = ZC_ASSERT_NONNULL(invocation.receiver).sourceType;
  const auto receiver = dynType(checkedTypes, source, /*lookThroughReference=*/true);
  if (receiver == zc::none || !ZC_ASSERT_NONNULL(receiver).additionalInterfaces.empty() ||
      type::semantic::containsOpenType(semanticTypes, source) ||
      type::semantic::containsOpenType(semanticTypes, invocation.calleeType)) {
    return false;
  }
  const auto declaration = localInterface(method.interface);
  if (declaration == zc::none || !ZC_ASSERT_NONNULL(declaration).members.contains(method.method)) {
    return false;
  }
  const auto hierarchy = checker::signature::closedInterfaceHierarchy(
      semanticTypes, ZC_ASSERT_NONNULL(receiver).principal,
      [&](identity::DefId definition) { return localInterface(definition); });
  if (hierarchy == zc::none) return false;
  size_t candidates = 0;
  for (const auto& interface : ZC_ASSERT_NONNULL(hierarchy)) {
    if (interface.interface == method.interface) ++candidates;
  }
  return candidates == 1;
}

bool HirBuildContext::supportsNativeDynErase(
    const checker::checked::CoercionAdjustment& adjustment) const {
  using checker::checked::CoercionSite;
  switch (adjustment.site) {
    case CoercionSite::AnnotatedInitializer:
    case CoercionSite::Return:
    case CoercionSite::AssignmentRhs:
    case CoercionSite::Argument:
    case CoercionSite::AggregateField:
      break;
    default:
      return false;
  }
  const auto source = checkedTypes.get(adjustment.source);
  const bool needsNominalSource =
      adjustment.site == CoercionSite::AssignmentRhs || adjustment.site == CoercionSite::Return;
  if (!source.is<type::SemanticTypeLookup>() ||
      (needsNominalSource &&
       !source.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>()) ||
      type::semantic::containsOpenType(checkedTypes, adjustment.source)) {
    return false;
  }
  const auto target = dynType(checkedTypes, adjustment.destination);
  if (target == zc::none || !ZC_ASSERT_NONNULL(target).additionalInterfaces.empty() ||
      type::semantic::containsOpenType(semanticTypes, adjustment.destination)) {
    return false;
  }
  const auto& principal = ZC_ASSERT_NONNULL(target).principal;
  const auto& step = adjustment.steps[0].variant().get<checker::checked::DynEraseStep>();
  if (step.interface.interface != principal.definition ||
      step.interface.arguments.asPtr() != principal.arguments.asPtr() ||
      bound.definitions().implementation(step.impl) == zc::none) {
    return false;
  }
  const auto hierarchy = checker::signature::closedInterfaceHierarchy(
      semanticTypes, principal,
      [&](identity::DefId definition) { return localInterface(definition); });
  if (hierarchy == zc::none) return false;
  for (const auto& interface : ZC_ASSERT_NONNULL(hierarchy)) {
    const bool isPrincipal = interface.interface == principal.definition;
    if (!isPrincipal && ZC_ASSERT_NONNULL(localInterface(interface.interface)).markerOnly) {
      continue;
    }
    const auto impl = checker::signature::findClosedImpl(
        semanticTypes, registries, signatureFacts.implHeads(), adjustment.source, interface);
    if (impl == zc::none || (isPrincipal && impl != step.impl) ||
        bound.definitions().implementation(ZC_ASSERT_NONNULL(impl)) == zc::none) {
      return false;
    }
  }
  return true;
}

bool HirBuildContext::supportsNativeDynType(identity::SemanticTypeId type) const {
  const auto target = dynType(checkedTypes, type);
  return target != zc::none && ZC_ASSERT_NONNULL(target).additionalInterfaces.empty() &&
         !type::semantic::containsOpenType(checkedTypes, type) &&
         checker::signature::closedInterfaceHierarchy(
             semanticTypes, ZC_ASSERT_NONNULL(target).principal,
             [&](identity::DefId definition) { return localInterface(definition); }) != zc::none;
}

bool HirBuildContext::supportsNativeDynUpcast(const checker::checked::CheckedCastFact& cast) const {
  const auto source = dynType(checkedTypes, cast.source);
  const auto target = dynType(checkedTypes, cast.target);
  if (source == zc::none || target == zc::none ||
      !ZC_ASSERT_NONNULL(source).additionalInterfaces.empty() ||
      !ZC_ASSERT_NONNULL(target).additionalInterfaces.empty() ||
      type::semantic::containsOpenType(checkedTypes, cast.source) ||
      type::semantic::containsOpenType(checkedTypes, cast.target)) {
    return false;
  }
  const auto hierarchy = checker::signature::closedInterfaceHierarchy(
      semanticTypes, ZC_ASSERT_NONNULL(source).principal,
      [&](identity::DefId definition) { return localInterface(definition); });
  if (hierarchy == zc::none) return false;
  const auto& principal = ZC_ASSERT_NONNULL(target).principal;
  size_t candidates = 0;
  for (const auto& interface : ZC_ASSERT_NONNULL(hierarchy)) {
    if (interface.interface == principal.definition &&
        interface.arguments.asPtr() == principal.arguments.asPtr()) {
      ++candidates;
    }
  }
  return candidates == 1;
}

// Returns the primitive kind of an interned semantic type, or none when the
// type is not a primitive. Used by the unary-return desugaring to pick the
// synthetic constant operand that matches the operand type.
zc::Maybe<type::semantic::PrimitiveKind> primitiveKindOf(const type::SemanticTypeStore& store,
                                                         identity::SemanticTypeId id) {
  auto lookup = store.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  return data.get<type::semantic::PrimitiveTypeData>().kind;
}

// Tests the semantic type of an existential value.
bool isExistentialSemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id) {
  return dynType(store, id) != zc::none;
}

zc::Maybe<PrimitiveUnaryDesugar> desugarPrimitiveUnary(checker::PrimitiveOperation unaryOperation,
                                                       type::semantic::PrimitiveKind kind) {
  checker::PrimitiveOperation binaryOperation;
  bool syntheticOnLeft = false;
  switch (unaryOperation) {
    case checker::PrimitiveOperation::Neg:
      // -x == 0 - x: synthetic zero on the left.
      binaryOperation = checker::PrimitiveOperation::Sub;
      syntheticOnLeft = true;
      break;
    case checker::PrimitiveOperation::UnaryPlus:
      // +x == x + 0: synthetic zero on the right.
      binaryOperation = checker::PrimitiveOperation::Add;
      break;
    case checker::PrimitiveOperation::BitNot:
      // ~x == x ^ -1: synthetic -1 on the right.
      binaryOperation = checker::PrimitiveOperation::BitXor;
      break;
    case checker::PrimitiveOperation::LogicalNot:
      // !x == x == false: synthetic false on the right.
      binaryOperation = checker::PrimitiveOperation::Eq;
      break;
    default:
      return zc::none;
  }
  zc::Maybe<checker::checked::CanonicalConstValue> syntheticValue;
  switch (unaryOperation) {
    case checker::PrimitiveOperation::Neg:
    case checker::PrimitiveOperation::UnaryPlus: {
      // Zero of the operand type: integer zero or float zero.
      if (kind == type::semantic::PrimitiveKind::F32) {
        syntheticValue = checker::checked::CanonicalConstValue::float32(0);
      } else if (kind == type::semantic::PrimitiveKind::F64) {
        syntheticValue = checker::checked::CanonicalConstValue::float64(0);
      } else {
        syntheticValue =
            checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
                checker::signature::IntegerSign::NonNegative, zc::Array<uint8_t>{}});
      }
      break;
    }
    case checker::PrimitiveOperation::BitNot: {
      // -1: Negative sign with magnitude {1}.
      auto magnitude = zc::heapArray<uint8_t>(1);
      magnitude[0] = 1;
      syntheticValue =
          checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
              checker::signature::IntegerSign::Negative, zc::mv(magnitude)});
      break;
    }
    case checker::PrimitiveOperation::LogicalNot:
      syntheticValue = checker::checked::CanonicalConstValue::boolean(false);
      break;
    default:
      break;
  }
  if (syntheticValue == zc::none) return zc::none;
  return PrimitiveUnaryDesugar{binaryOperation, syntheticOnLeft,
                               zc::mv(ZC_ASSERT_NONNULL(syntheticValue))};
}

// Interns the parametric self type of a method owner: one `TypeParameter`
// argument per declared generic parameter, in declaration order. A method body
// reasons over these open type variables; a closed owner has no parameters and
// collapses to the zero-argument nominal, so the result is identical for every
// closed nominal.
zc::Maybe<identity::SemanticTypeId> parametricSelfType(
    identity::DefId owner, type::SemanticTypeStore& semanticTypes,
    zc::ArrayPtr<const checker::signature::SemanticSignature> signatures) {
  const checker::signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : signatures) {
    if (signature.definition != owner ||
        !signature.payload.variant().is<checker::signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) { return zc::none; }
    nominalSignature = &signature.payload.variant().get<checker::signature::NominalSignature>();
  }
  if (nominalSignature == nullptr) { return zc::none; }
  zc::Vector<identity::SemanticTypeId> arguments;
  for (const auto& generic : nominalSignature->genericParameters) {
    auto admitted = semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::TypeParameterTypeData{generic.parameter.clone()}));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
    auto interned = semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
    arguments.add(interned.get<type::SemanticTypeInterned>().id);
  }
  auto selfAdmitted = semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{owner, zc::mv(arguments)}));
  if (!selfAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto selfInterned =
      semanticTypes.intern(zc::mv(selfAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!selfInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return selfInterned.get<type::SemanticTypeInterned>().id;
}

// Builds the implicit `this` receiver parameter of an admitted method. The
// receiver is a borrow of the method's self type (`&Self` shared, `&mut Self`
// mutable). The self type arrives already canonicalized because it has two
// authorities: an inherent method's member scope names a nominal owner, while
// an interface impl method's verified impl head names whatever the impl
// targets, nominal or primitive. Returns none for every shape outside the
// admitted slice (missing binder fact, failed canonicalization), keeping the
// method on the capability drain.
zc::Maybe<HirParameter> buildMethodReceiverParameter(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    identity::SemanticTypeId selfType, const checker::signature::ReceiverSignature& receiver,
    const ownership::AdmittedBoundModule& bound, const ir::SourceFileTable& sources,
    const checker::CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes) {
  const auto& tree = bound.tree();
  const binder::MaterializedCallableParameterInventoryEntry* receiverEntry = nullptr;
  for (const auto& entry : bound.definitions().callableParameters()) {
    if (entry.record.owner() != definition.key ||
        entry.record.position().kind() != identity::CallableParameterPositionKind::Receiver) {
      continue;
    }
    if (receiverEntry != nullptr) return zc::none;
    receiverEntry = &entry;
  }
  if (receiverEntry == nullptr) return zc::none;
  const auto span = sources.compact(receiverEntry->source);
  if (span == zc::none) return zc::none;
  auto authority = identities.callableParameter(receiverEntry->parameter);
  if (authority == zc::none) return zc::none;
  if (ZC_ASSERT_NONNULL(authority).key() != receiver.parameter) return zc::none;
  if (!tree.contains(receiverEntry->node) ||
      tree.node(receiverEntry->node).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return zc::none;
  }
  if (receiver.mode != checker::signature::ReceiverMode::Shared &&
      receiver.mode != checker::signature::ReceiverMode::Mutable &&
      receiver.mode != checker::signature::ReceiverMode::Move) {
    return zc::none;
  }
  if (receiver.mode == checker::signature::ReceiverMode::Move) {
    // A Move receiver is consumed by value, so its parameter carries the self
    // nominal directly rather than a reference wrapping it.
    return HirParameter{receiver.parameter.clone(), selfType, ZC_ASSERT_NONNULL(span)};
  }
  const auto mutability = receiver.mode == checker::signature::ReceiverMode::Mutable
                              ? type::semantic::Mutability::Mutable
                              : type::semantic::Mutability::Const;
  auto admittedReference = semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::ReferenceTypeData{mutability, selfType}));
  if (!admittedReference.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto internedReference =
      semanticTypes.intern(zc::mv(admittedReference).get<type::semantic::CanonicalTypeData>());
  if (!internedReference.is<type::SemanticTypeInterned>()) return zc::none;
  return HirParameter{receiver.parameter.clone(),
                      internedReference.get<type::SemanticTypeInterned>().id,
                      ZC_ASSERT_NONNULL(span)};
}

HirBuildContext::HirBuildContext(
    const ownership::AdmittedBoundModule& bound,
    const checker::CheckerIdentityAuthority& registries,
    const checker::checked::VerifiedCheckedFacts& facts,
    const checker::module_interface::AuthorizedSignatureBundle& signatures,
    const checker::signature::VerifiedSignatureFacts& signatureFacts,
    zc::ArrayPtr<const checker::dispatch::VerifiedDispatchFact> dispatchRows,
    const type::SemanticTypeStore& checkedTypes, type::SemanticTypeStore& semanticTypes,
    ir::SourceFileTable& sourceFiles, identity::ModuleId module,
    const checker::signature::IntrinsicRoleRegistry* intrinsicRoleRegistry)
    : bound(bound),
      registries(registries),
      facts(facts),
      signatures(signatures),
      signatureFacts(signatureFacts),
      localSignatures(signatureFacts.signatures()),
      dispatchRows(dispatchRows),
      checkedTypes(checkedTypes),
      semanticTypes(semanticTypes),
      sourceFiles(sourceFiles),
      module(module),
      intrinsicRoleRegistry(intrinsicRoleRegistry),
      interfaceSignatures(indexDefinitions(
          signatures.definitions, [](const auto& signature) { return signature.definition; })),
      interfaceSupportSignatures(
          indexDefinitions(signatures.supportDefinitions,
                           [](const auto& signature) { return signature.definition; })),
      localSignaturePositions(indexDefinitions(
          localSignatures, [](const auto& signature) { return signature.definition; })),
      signatureRoots(indexDefinitions(signatures.roots,
                                      [](const auto& root) { return root.canonicalDefinition; })) {}

zc::Maybe<ir::CompactSpan> HirBuildContext::compactRange(source::SourceRange range) const {
  const auto& parsed = bound.parsedModule();
  ZC_IF_SOME(start, parsed.byteOffsetFor(range.getStart())) {
    ZC_IF_SOME(end, parsed.byteOffsetFor(range.getEnd())) { return sourceFiles.span(start, end); }
  }
  return zc::none;
}

ir::CompactSpan HirBuildContext::compactSpan(const identity::SourceSpan& span) const {
  return ZC_ASSERT_NONNULL(sourceFiles.compact(span));
}

bool HirBuildContext::spanMatches(const identity::SourceSpan& full, ir::CompactSpan compact) const {
  ZC_IF_SOME(value, sourceFiles.compact(full)) { return value == compact; }
  return false;
}

zc::Maybe<DispatchNodeKey> HirBuildContext::compactNode(
    const checker::checked::CheckedNodeKey& key) const {
  ZC_IF_SOME(span, sourceFiles.compact(key.sourceSpan)) {
    return DispatchNodeKey{key.syntaxKind, key.schemaPreorder, span};
  }
  return zc::none;
}

zc::Maybe<DispatchNodeKey> HirBuildContext::checkedNodeKey(const ast::Tree& tree,
                                                           ast::NodeId id) const {
  ZC_IF_SOME(preorder, tree.schemaPreorder(id)) {
    const auto& syntax = tree.node(id);
    ZC_IF_SOME(span, compactRange(syntax.range)) {
      return DispatchNodeKey{static_cast<uint32_t>(syntax.kind), preorder, span};
    }
  }
  return zc::none;
}

bool HirBuildContext::sameNodeKey(const checker::checked::CheckedNodeKey& full,
                                  const DispatchNodeKey& compact) const {
  ZC_IF_SOME(key, compactNode(full)) { return key == compact; }
  return false;
}

zc::Maybe<size_t> HirBuildContext::findDispatchFact(const DispatchNodeKey& key) const {
  ZC_IF_SOME(position, dispatchPositions.find(key)) {
    if (position != dispatchRows.size()) return position;
  }
  return zc::none;
}

// Prefer the first interface signature. Local facts supply implementation
// methods that do not belong to the interface signature bundle.
zc::Maybe<const checker::signature::SemanticSignature&> HirBuildContext::lookupSignature(
    identity::DefId defId) const {
  ZC_IF_SOME(position, interfaceSignatures.find(defId)) {
    return signatures.definitions[position.first];
  }
  ZC_IF_SOME(position, localSignaturePositions.find(defId)) {
    return localSignatures[position.first];
  }
  ZC_IF_SOME(position, interfaceSupportSignatures.find(defId)) {
    return signatures.supportDefinitions[position.first];
  }
  return zc::none;
}

HirFactCollection HirBuildContext::collect() {
  using checker::checked::CoercionSite;
  const auto& sourceTree = bound.tree();
  const auto& boundInventory = bound.definitions();
  const auto isPlaceReturnErasure = [&](const auto& entry) {
    return entry.value.site == CoercionSite::Return && sourceTree.contains(entry.key) &&
           sourceTree.node(entry.key).kind == ast::SyntaxKind::IdentExpr;
  };
  zc::HashSet<identity::DefId> dynCarrierOwners;
  zc::HashSet<identity::DefId> dynCarrierCallees;
  for (const auto& entry : facts.casts().entries()) {
    if (entry.value.kind != checker::checked::CastKind::DynUpcast) { continue; }
    const auto owner = enclosingExecutableDefinition(sourceTree, boundInventory, entry.key);
    ZC_IF_SOME(definition, owner) {
      if (supportsNativeDynUpcast(entry.value)) {
        const auto& record =
            boundInventory.definitions()[ZC_ASSERT_NONNULL(boundInventory.indexOf(definition))];
        if (record.record.kind() == identity::DefinitionKind::Function ||
            record.record.kind() == identity::DefinitionKind::Method) {
          dynCarrierOwners.findOrCreate(definition, [&] { return definition; });
          dynCarrierCallees.findOrCreate(definition, [&] { return definition; });
          continue;
        }
      }
      return rejectHirCapability<HirModuleCandidate>(definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     entry.value.sourceSpan.clone());
    }
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries, 10);
  }
  for (const auto& entry : facts.coercions().entries()) {
    if (entry.value.site != CoercionSite::AssignmentRhs && !isPlaceReturnErasure(entry)) continue;
    ZC_IF_SOME(owner, enclosingExecutableDefinition(sourceTree, boundInventory, entry.key)) {
      dynCarrierOwners.findOrCreate(owner, [&] { return owner; });
      dynCarrierCallees.findOrCreate(owner, [&] { return owner; });
    }
  }
  for (const auto& signature : localSignatures) {
    if (!signature.payload.variant().is<checker::signature::CallableSignature>()) continue;
    const auto& callable = signature.payload.variant().get<checker::signature::CallableSignature>();
    if (dynType(checkedTypes, callable.success) == zc::none) continue;
    const auto position = boundInventory.indexOf(signature.definition);
    if (position == zc::none) continue;
    const auto& definition = boundInventory.definitions()[ZC_ASSERT_NONNULL(position)];
    const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method;
    ZC_IF_SOME(shape, dynCarrierReturnShape(definition.node, isMethod)) {
      if (sourceTree.node(shape.value).kind != ast::SyntaxKind::IdentExpr) continue;
      ZC_IF_SOME(type, facts.nodeTypes().entryFor(shape.value)) {
        if (type.value == callable.success) {
          dynCarrierOwners.findOrCreate(signature.definition, [&] { return signature.definition; });
          dynCarrierCallees.findOrCreate(signature.definition,
                                         [&] { return signature.definition; });
        }
      }
    }
  }
  // Callers can carry the erased value through their own locals before and after
  // the call. Use the same checked expression collector for this flow.
  if (dynCarrierCallees.size() != 0) {
    for (const auto& entry : facts.calls().entries()) {
      const auto& target = entry.value.invocation.selected.variant();
      if (!target.is<checker::checked::DirectCallable>() ||
          !dynCarrierCallees.contains(target.get<checker::checked::DirectCallable>().callee)) {
        continue;
      }
      ZC_IF_SOME(owner, enclosingExecutableDefinition(sourceTree, boundInventory, entry.key)) {
        dynCarrierOwners.findOrCreate(owner, [&] { return owner; });
      }
    }
  }

  // Every declaring interface in a native receiver's hierarchy must be local.
  for (const auto& entry : facts.calls().entries()) {
    const auto& invocation = entry.value.invocation;
    const auto& selected = invocation.selected.variant();
    using checker::checked::DynMethodCallable;
    if (!selected.is<DynMethodCallable>() ||
        supportsNativeDynDispatch(invocation, selected.get<DynMethodCallable>())) {
      continue;
    }
    const auto owner = enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.key);
    ZC_IF_SOME(definition, owner) {
      return rejectHirCapability<HirModuleCandidate>(definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     entry.value.sourceSpan.clone());
    }
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries, 11);
  }

  dispatchPositions.reserve(dispatchRows.size());
  for (size_t index = 0; index < dispatchRows.size(); ++index) {
    ZC_IF_SOME(key, compactNode(dispatchRows[index].checkedNode)) {
      ZC_IF_SOME(position, dispatchPositions.find(key)) {
        // A key with several records cannot resolve a unique dispatch fact.
        position = dispatchRows.size();
      } else {
        dispatchPositions.insert(key, index);
      }
    }
  }

  const auto rejectDynErase = [&](ast::NodeId node, const identity::SourceSpan& span) {
    ZC_IF_SOME(owner, enclosingExecutableDefinition(bound.tree(), bound.definitions(), node)) {
      return rejectHirCapability<HirModuleCandidate>(
          owner, registries, ir::IrFailureKind::UnsupportedSourceConstruct, span.clone());
    }
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries, 3);
  };

  // Validate top-level erasure facts before collecting callable bodies.
  if (facts.coercions().size() != 0) {
    // Validate every coercion before admitting any capability failure, so a
    // malformed entry can never be masked by an earlier well-formed one.
    for (const auto& entry : facts.coercions().entries()) {
      if (!isSingleDynEraseAdjustment(entry.value)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::AdditionalFact, module, registries,
                                             2);
      }
      if (enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.key) == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries, 3);
      }
    }
    for (const auto& entry : facts.coercions().entries()) {
      if (!supportsNativeDynErase(entry.value)) {
        return rejectDynErase(entry.key, entry.value.sourceSpan);
      }
      if (entry.value.site == checker::checked::CoercionSite::AnnotatedInitializer &&
          isDeadErasedInitializer(bound.tree(), bound.definitions(), entry.key)) {
        deadEraseInitializers.add(entry.key);
        continue;
      }
      if (entry.value.site == checker::checked::CoercionSite::AnnotatedInitializer &&
          isDevirtualizedEraseInitializer(bound.tree(), bound.definitions(), facts, entry.key)) {
        devirtualizedEraseInitializers.add(entry.key);
        continue;
      }
      if (entry.value.site == checker::checked::CoercionSite::AnnotatedInitializer &&
          isMaterializedEraseInitializer(bound.tree(), bound.definitions(), facts, entry.key)) {
        materializedEraseInitializers.add(entry.key);
        continue;
      }
      if (entry.value.site == CoercionSite::AnnotatedInitializer ||
          entry.value.site == CoercionSite::AssignmentRhs || isPlaceReturnErasure(entry)) {
        ZC_IF_SOME(owner, enclosingExecutableDefinition(sourceTree, boundInventory, entry.key)) {
          if (dynCarrierOwners.contains(owner)) continue;
        }
      }
      if (entry.value.site == checker::checked::CoercionSite::Return &&
          bound.tree().contains(entry.key) &&
          bound.tree().node(entry.key).kind == ast::SyntaxKind::StructLiteralExpr) {
        continue;
      }
      return rejectDynErase(entry.key, entry.value.sourceSpan);
    }
  }
  const auto compositeBodyOwners = collectCompositeBodyOwners();
  const auto capturedDestructors = capturedDropTypes();
  zc::HashSet<identity::DefId> closureOwners;
  for (const auto& closure : boundInventory.closureDefinitions()) {
    ZC_IF_SOME(key, closure.closureKey.owner().definitionKey()) {
      ZC_IF_SOME(owner, boundInventory.namedDefinition(key)) {
        closureOwners.findOrCreate(owner, [&] { return owner; });
      }
    }
  }
  zc::HashSet<identity::DefId> capturingClosureOwners;
  for (const auto& entry : facts.captures().entries()) {
    ZC_IF_SOME(key, entry.value.closure.owner().definitionKey()) {
      ZC_IF_SOME(owner, boundInventory.namedDefinition(key)) {
        capturingClosureOwners.findOrCreate(owner, [&] { return owner; });
      }
    }
  }
  const auto& controlTree = bound.tree();
  zc::HashSet<identity::DefId> recursiveControlCandidates;
  zc::HashMap<identity::DefId, ast::NodeId> statementMatches;
  zc::HashSet<identity::DefId> selectMatches;
  for (const auto& entry : facts.exhaustiveness().entries()) {
    const auto node = entry.key;
    if (!controlTree.contains(node) || controlTree.node(node).kind != ast::SyntaxKind::MatchStmt) {
      continue;
    }
    ZC_IF_SOME(owner, enclosingExecutableDefinition(controlTree, bound.definitions(), node)) {
      recursiveControlCandidates.findOrCreate(owner, [&] { return owner; });
      statementMatches.upsert(owner, node,
                              [](ast::NodeId& previous, ast::NodeId) { previous = {}; });
    }
  }
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (!controlTree.contains(entry.key)) continue;
    auto node = entry.key;
    const auto parent = controlTree.parentOf(node);
    if (controlTree.contains(parent) &&
        controlTree.node(parent).kind == ast::SyntaxKind::ForInStatement) {
      node = parent;
    }
    const auto kind = controlTree.node(node).kind;
    if (kind == ast::SyntaxKind::MatchStmt || kind == ast::SyntaxKind::MatchExpr ||
        kind == ast::SyntaxKind::ForInStatement) {
      ZC_IF_SOME(owner, enclosingExecutableDefinition(controlTree, bound.definitions(), node)) {
        recursiveControlCandidates.findOrCreate(owner, [&] { return owner; });
        if (kind == ast::SyntaxKind::MatchExpr) {
          selectMatches.findOrCreate(owner, [&] { return owner; });
        }
      }
    }
  }
  // Call arguments and aggregate fields carry embedded erasure adjustments.
  for (const auto& callEntry : facts.calls().entries()) {
    for (const auto& argument : callEntry.value.invocation.arguments) {
      if (argument.adjustment == zc::none) { continue; }
      const auto& adjustment = ZC_ASSERT_NONNULL(argument.adjustment);
      if (!isSingleDynEraseAdjustment(adjustment)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::AdditionalFact, module, registries,
                                             4);
      }
      if (!supportsNativeDynErase(adjustment)) {
        return rejectDynErase(callEntry.key, adjustment.sourceSpan);
      }
    }
  }
  for (const auto& aggregate : facts.aggregates().entries()) {
    for (const auto& element : aggregate.value.elements) {
      ZC_IF_SOME(adjustment, element.adjustment) {
        if (isSingleDynEraseAdjustment(adjustment) &&
            (!supportsNativeDynErase(adjustment) || !supportsDynAggregateSource(facts, element))) {
          return rejectDynErase(aggregate.key, adjustment.sourceSpan);
        }
      }
    }
  }
  // Error operators (`?!`, `!!`) are validated and verified by the checker.
  // The `?!` (error-propagate) operator is admitted: it is a codegen no-op
  // when the enclosing raises clause accepts the residual (the error-union
  // aggregate passes through unchanged), so the builder lowers the operand
  // call through the direct-call return carrier. The `!!` (forced-unwrap)
  // operator in a return position lowers through a multi-block CFG with a
  // trap block. The ErrorUnionShapeFact alone (a raising call with no
  // operator) is admitted: the union type is a closed scalar type that flows
  // through the existing lowering paths.
  for (const auto& entry : facts.errorOperators().entries()) {
    if (entry.value.kind == checker::checked::ErrorOperatorKind::Propagate) { continue; }
    if (entry.value.kind == checker::checked::ErrorOperatorKind::ForcedUnwrap) { continue; }
    const auto owner = enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.key);
    if (owner == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries, 6);
    }
    return rejectHirCapability<HirModuleCandidate>(ZC_ASSERT_NONNULL(owner), registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   entry.value.sourceSpan.clone());
  }

  const auto definitions = bound.definitions().definitions();
  if (definitions.size() > UINT32_MAX / 4) {
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries, 1);
  }

  const auto definitionInventory = binder::DefinitionInventory::collect(bound.tree());
  // Admit method headers with supported receiver passing modes. Body lowering
  // uses the verified signature and the checked facts for each statement.
  const auto methodReceiverIsBorrowed = [&](identity::DefId method) -> bool {
    const auto signature = lookupSignature(method);
    if (signature == zc::none) return false;
    if (!ZC_ASSERT_NONNULL(signature).payload.variant().is<checker::signature::CallableSignature>())
      return false;
    const auto& callable =
        ZC_ASSERT_NONNULL(signature).payload.variant().get<checker::signature::CallableSignature>();
    if (callable.receiver == zc::none || callable.raises != zc::none || callable.abi != zc::none) {
      return false;
    }
    const auto mode = ZC_ASSERT_NONNULL(callable.receiver).mode;
    return mode == checker::signature::ReceiverMode::Shared ||
           mode == checker::signature::ReceiverMode::Mutable;
  };
  // A Move receiver is consumed by value and uses the same raises and ABI
  // restrictions as borrowed receivers.
  const auto methodReceiverIsMove = [&](identity::DefId method) -> bool {
    const auto signature = lookupSignature(method);
    if (signature == zc::none) return false;
    if (!ZC_ASSERT_NONNULL(signature).payload.variant().is<checker::signature::CallableSignature>())
      return false;
    const auto& callable =
        ZC_ASSERT_NONNULL(signature).payload.variant().get<checker::signature::CallableSignature>();
    if (callable.receiver == zc::none || callable.raises != zc::none || callable.abi != zc::none) {
      return false;
    }
    return ZC_ASSERT_NONNULL(callable.receiver).mode == checker::signature::ReceiverMode::Move;
  };
  // An impl method's signature is published in the signature facts (checked by
  // the body checker's impl-method gate) but not in the module interface, so the
  // signature lookup above cannot find it. The body checker gate already
  // verified the receiver is borrowed, so the HIR builder admits impl methods
  // by owner kind instead.
  const auto isImplMethod = [](const binder::MaterializedDefinitionInventoryEntry& definition) {
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) { return true; }
    }
    return false;
  };
  for (const auto& definition : definitions) {
    const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method;
    const bool isDestructor = definition.record.kind() == identity::DefinitionKind::Destructor;
    if (!isMethod && !isDestructor) { continue; }
    if (!hasExecutableBody(definition, bound.definitions())) { continue; }
    const auto& tree = bound.tree();
    // Executable methods use the receiver modes admitted by the checker.
    const auto expectedNodeKind =
        isDestructor ? ast::SyntaxKind::DestructorDecl : ast::SyntaxKind::MethodDecl;
    auto methodShape = tree.contains(definition.node)
                           ? functionReturnShape(tree, tree.node(definition.node))
                           : zc::Maybe<FunctionReturnShape>{};
    // A receiverless method whose body is the combined spawn-join shape is
    // admitted here: the task fact branch owns its lowering and rejects a
    // non-receiverless method itself, so this gate only needs to stop draining
    // it before that branch runs.
    bool isCombinedTaskBody = false;
    ZC_IF_SOME(shape, methodShape) { isCombinedTaskBody = shape.isCombinedTaskSpawnJoin; }
    const bool admitted = tree.contains(definition.node) &&
                          tree.node(definition.node).kind == expectedNodeKind &&
                          definition.site.value().is<binder::DeclarationDefinitionSite>() &&
                          (isDestructor || methodReceiverIsBorrowed(definition.definition) ||
                           methodReceiverIsMove(definition.definition) ||
                           isImplMethod(definition) || isCombinedTaskBody);
    if (!admitted) {
      return rejectHirCapability<HirModuleCandidate>(definition.definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     definition.source.clone());
    }
  }
  for (size_t definitionIndex = 0; definitionIndex < definitions.size(); ++definitionIndex) {
    const auto ordinal = static_cast<uint32_t>(definitionIndex);
    const auto& definition = definitions[ordinal];
    if (!hasExecutableBody(definition, bound.definitions())) { continue; }
    // RFC 0066: a body-less task intrinsic has no lowered HIR/MIR function. It
    // exists only as an extern symbol reached through the task terminators, so
    // it never enters the function pools; skipping it here keeps it out of the
    // generic shape classifier, which would otherwise drain its empty body as
    // an unsupported construct. Role id, not the name, is the marker.
    {
      const auto intrinsicSignature = lookupSignature(definition.definition);
      if (intrinsicSignature != zc::none &&
          ZC_ASSERT_NONNULL(intrinsicSignature)
              .payload.variant()
              .is<checker::signature::CallableSignature>() &&
          ZC_ASSERT_NONNULL(intrinsicSignature)
                  .payload.variant()
                  .get<checker::signature::CallableSignature>()
                  .intrinsic != zc::none) {
        continue;
      }
    }
    if (definition.record.kind() != identity::DefinitionKind::Function &&
        definition.record.kind() != identity::DefinitionKind::Method &&
        definition.record.kind() != identity::DefinitionKind::Static &&
        definition.record.kind() != identity::DefinitionKind::Constant &&
        definition.record.kind() != identity::DefinitionKind::Closure &&
        definition.record.kind() != identity::DefinitionKind::Destructor) {
      continue;
    }
    if (definition.record.kind() == identity::DefinitionKind::Destructor) {
      // Destructors return Unit and declare no ordinary parameters. Cleanup
      // for owned closure environments passes a synthetic mutable receiver.
      const auto& tree = bound.tree();
      if (!tree.contains(definition.node) ||
          tree.node(definition.node).kind != ast::SyntaxKind::DestructorDecl ||
          !definition.site.value().is<binder::DeclarationDefinitionSite>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto bodyShape = functionReturnShape(tree, tree.node(definition.node));
      if (bodyShape == zc::none || (!ZC_ASSERT_NONNULL(bodyShape).isEmptyBody &&
                                    !ZC_ASSERT_NONNULL(bodyShape).isVoidLetBody &&
                                    !ZC_ASSERT_NONNULL(bodyShape).isDestructorFieldWriteBody &&
                                    !ZC_ASSERT_NONNULL(bodyShape).isDestructorMethodCallBody)) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      const auto signaturePtr = lookupSignature(definition.definition);
      if (signaturePtr == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      if (!ZC_ASSERT_NONNULL(signaturePtr)
               .payload.variant()
               .is<checker::signature::CallableSignature>() ||
          (!ZC_ASSERT_NONNULL(signaturePtr)
                .scope.variant()
                .is<checker::signature::EnclosedSignatureScope>() &&
           !ZC_ASSERT_NONNULL(signaturePtr)
                .scope.variant()
                .is<checker::signature::MemberSignatureScope>() &&
           !ZC_ASSERT_NONNULL(signaturePtr)
                .scope.variant()
                .is<checker::signature::ModuleDefinitionSignatureScope>())) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const auto& callable = ZC_ASSERT_NONNULL(signaturePtr)
                                 .payload.variant()
                                 .get<checker::signature::CallableSignature>();
      // A raises clause on a destructor is well-formed source the current
      // lowering does not emit; drain the owning definition with the
      // capability code rather than an invariant.
      if (callable.raises != zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      if (ZC_ASSERT_NONNULL(signaturePtr).definitionKind != identity::DefinitionKind::Destructor ||
          callable.receiver != zc::none || callable.parameters.size() != 0 ||
          !(ZC_ASSERT_NONNULL(signaturePtr).declarationSpan == definition.source)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      if (!typeExists(callable.success, checkedTypes)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      // A destructor is an enclosed member of its nominal owner; it has no
      // module-scope signature root, so the visibility is the enclosed-member
      // default (external) rather than a root visibility.
      HirVisibility visibilityValue = HirVisibility::external();
      auto functionLinkage = linkage(callable);
      if (functionLinkage == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      const ast::NodeId bodyNode(
          tree.node(definition.node).payload.words[ast::kDestructorDeclBodyWord]);
      auto bodySpan = compactRange(tree.node(bodyNode).range);
      if (bodySpan == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      HirLinkage linkageValue = HirLinkage::Internal;
      ir::CompactSpan bodySpanValue = compactSpan(definition.source);
      ZC_IF_SOME(value, functionLinkage) { linkageValue = value; }
      ZC_IF_SOME(value, bodySpan) { bodySpanValue = value; }
      zc::Array<uint8_t> orderingKey = definition.key.encode();
      FunctionReturnShape shape = zc::mv(bodyShape).orDefault(FunctionReturnShape{});
      zc::Maybe<HirParameter> destructorReceiver;
      ZC_IF_SOME(selfType, capturedDropSelf(definition, capturedDestructors)) {
        destructorReceiver = capturedDestructorReceiver(definition, selfType);
        if (destructorReceiver == zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
      }
      // For the void-let-body shape, resolve each binding's pattern type,
      // spans, and literal fact so the materialization pass can lower the
      // bindings.
      zc::Vector<PendingVoidLetBinding> voidLetBindings;
      if (shape.isVoidLetBody) {
        for (const auto& binding : shape.voidLetBindings) {
          auto patternSpan = compactRange(tree.node(binding.pattern).range);
          auto initializerSpan = compactRange(tree.node(binding.initializer).range);
          auto literalIndex = facts.literals().indexOf(binding.initializer);
          if (patternSpan == zc::none || initializerSpan == zc::none || literalIndex == zc::none) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::MissingRequiredFact, module,
                                                 registries, ordinal + 2);
          }
          size_t literalSlot = 0;
          ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
          const auto& literalFact = facts.literals().entries()[literalSlot].value;
          if (!spanMatches(literalFact.sourceSpan, ZC_ASSERT_NONNULL(initializerSpan))) {
            return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::InvalidFact, module, registries,
                                                 ordinal + 2);
          }
          // The body checker produces no NodeType fact for an owner-local
          // IdentifierPattern; the literal fact's type is the binding's type
          // because the checker verified the declared/initializer match.
          const identity::SemanticTypeId patternType = literalFact.type;
          voidLetBindings.add(PendingVoidLetBinding{
              HirLocalBinding{HirNodeId(), HirLocalId(), patternType, HirNodeId(),
                              ZC_ASSERT_NONNULL(patternSpan), ZC_ASSERT_NONNULL(initializerSpan)},
              literalFact.literal.clone()});
        }
      }
      PendingFunctionShape destructorShape;
      if (shape.isDestructorFieldWriteBody) {
        destructorShape = DestructorFieldWriteBody{};
      } else if (shape.isDestructorMethodCallBody) {
        destructorShape = DestructorMethodCallBody{};
      } else if (voidLetBindings.size() != 0) {
        destructorShape = VoidLetBody{zc::mv(voidLetBindings)};
      } else {
        destructorShape = EmptyVoidBody{};
      }
      const bool recursiveBody = destructorReceiver != zc::none;
      pendingFunctions.add(PendingFunctionDeclaration{definition.definition,
                                                      definition.node,
                                                      callable.success,
                                                      {},
                                                      zc::mv(destructorReceiver),
                                                      zc::mv(visibilityValue),
                                                      linkageValue,
                                                      compactSpan(definition.source),
                                                      bodySpanValue,
                                                      compactSpan(definition.source),
                                                      compactSpan(definition.source),
                                                      zc::mv(orderingKey),
                                                      shape.body,
                                                      ast::NodeId(),
                                                      ast::NodeId(),
                                                      zc::none,
                                                      zc::mv(destructorShape),
                                                      recursiveBody});
      continue;
    }
    if (definition.record.kind() == identity::DefinitionKind::Function ||
        definition.record.kind() == identity::DefinitionKind::Method) {
      const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method;
      const auto& tree = bound.tree();
      const auto expectedNodeKind =
          isMethod ? ast::SyntaxKind::MethodDecl : ast::SyntaxKind::FunctionDecl;
      if (!tree.contains(definition.node) || tree.node(definition.node).kind != expectedNodeKind ||
          !definition.site.value().is<binder::DeclarationDefinitionSite>()) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      auto rootPosition = uniquePosition(signatureRoots, definition.definition);
      const auto signaturePtr = lookupSignature(definition.definition);
      size_t rootSlot = 0;
      ZC_IF_SOME(index, rootPosition) { rootSlot = index; }
      if (dynCarrierOwners.contains(definition.definition)) {
        if (signaturePtr == zc::none || (!isMethod && rootPosition == zc::none)) {
          return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                               ir::IrFailureKind::MissingRequiredFact, module,
                                               registries, ordinal + 2);
        }
        auto collected =
            collectDynCarrierBody(definition, signaturePtr, ordinal, rootSlot, isMethod);
        if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
        continue;
      }
      const auto collectRecursive = [&] {
        FunctionReturnShape sourceBody;
        sourceBody.body = ast::NodeId(
            tree.node(definition.node)
                .payload.words[isMethod ? ast::kMethodDeclBodyWord : ast::kFunctionDeclBodyWord]);
        return collectRecursiveBody(
            {definition, sourceBody, signaturePtr, ordinal, rootSlot, isMethod});
      };
      if (compositeBodyOwners.contains(definition.definition) ||
          capturingClosureOwners.contains(definition.definition)) {
        auto collected = collectRecursive();
        if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
        continue;
      }
      auto bodyShape = functionReturnShape(tree, tree.node(definition.node));
      // An inherent member has no module-scope signature root (its root
      // authorization belongs to the enclosing nominal), so only an ordinary
      // function requires one.
      if (bodyShape == zc::none) {
        if (!isMethod && rootPosition == zc::none) {
          return rejectHirCapability<HirModuleCandidate>(
              definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
              definition.source.clone());
        }
        auto collected = collectRecursive();
        if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
        continue;
      }
      if (signaturePtr == zc::none || (!isMethod && rootPosition == zc::none)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      FunctionReturnShape shape = zc::mv(bodyShape).orDefault(FunctionReturnShape{});
      if (closureOwners.contains(definition.definition) && !shape.returnsClosureAliasCall &&
          !shape.returnsClosureValueCall) {
        auto collected = collectRecursive();
        if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
        continue;
      }
      if (selectMatches.contains(definition.definition) && !shape.isSequentialLocalReturn) {
        auto collected = collectRecursive();
        if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
        continue;
      }
      ZC_IF_SOME(statement, statementMatches.find(definition.definition)) {
        if (!statement || shape.matchStatement != statement) {
          auto collected = collectRecursive();
          if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
          continue;
        }
      }
      // A tuple-variant initializer has a verified aggregate fact for its
      // payload rather than a call fact. Its local passes through the
      // by-value aggregate argument path.
      if (shape.returnsDirectExistentialCall) {
        ZC_IF_SOME(initializer, shape.localInitializer) {
          ZC_IF_SOME(aggregate, facts.aggregates().entryFor(initializer)) {
            if (aggregate.value.kind.variant().is<checker::checked::NominalAggregate>() &&
                isEnumConstructionCall(tree, initializer)) {
              shape.returnsDirectAggregateCall = true;
              shape.returnsDirectExistentialCall = false;
            }
          }
        }
      }
      const CallableSite callableSite{definition, shape, signaturePtr, ordinal, rootSlot, isMethod};
      const auto taskCount = loweredTaskCalls.size();
      const auto functionCount = pendingFunctions.size();
      const auto sequentialCount = sequentialCallDefinitions.size();
      auto collected = collectCallable(callableSite);
      if (collected.is<HirBuildResult>()) {
        auto rejection = zc::mv(collected).get<HirBuildResult>();
        // A syntactic match can still decline a body with unsupported operand
        // placement. Preserve its diagnostic if recursive lowering also fails.
        if ((!isUnsupportedBody(rejection) &&
             !recursiveControlCandidates.contains(definition.definition)) ||
            taskCount != loweredTaskCalls.size() || functionCount != pendingFunctions.size() ||
            sequentialCount != sequentialCallDefinitions.size()) {
          return rejection;
        }
        auto recursive = collectRecursive();
        if (recursive.is<HirBuildResult>()) return rejection;
        pendingFunctions.back().priorBodyRejection = zc::mv(rejection).takeCapabilityFailures();
      }
      continue;
    }
    if (definition.record.kind() != identity::DefinitionKind::Static &&
        definition.record.kind() != identity::DefinitionKind::Constant) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }
    auto patternSite = patternBindingSite(definitionInventory, definition);
    if (patternSite == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& bindingSite = ZC_ASSERT_NONNULL(patternSite);
    const auto& tree = bound.tree();
    if (bindingSite.patternPath.size() != 0 || !tree.contains(bindingSite.introducer) ||
        tree.node(bindingSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& declarator = tree.node(bindingSite.introducer);
    const ast::NodeId patternNode(declarator.payload.words[ast::kVariableDeclaratorPatternWord]);
    const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(patternNode) ||
        tree.node(patternNode).kind != ast::SyntaxKind::IdentifierPattern ||
        !tree.contains(initializer) || !isScalarLiteral(tree.node(initializer).kind)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }

    auto definitionTypeIndex = facts.definitionTypes().indexOf(definition.definition);
    auto patternIndex = facts.patterns().indexOf(patternNode);
    auto nodeTypeIndex = facts.nodeTypes().indexOf(initializer);
    auto literalIndex = facts.literals().indexOf(initializer);
    auto signaturePosition = uniquePosition(interfaceSignatures, definition.definition);
    auto rootPosition = uniquePosition(signatureRoots, definition.definition);
    auto declarationSpan = compactRange(declarator.range);
    auto initializerSpan = compactRange(tree.node(initializer).range);
    if (definitionTypeIndex == zc::none || patternIndex == zc::none || nodeTypeIndex == zc::none ||
        literalIndex == zc::none || signaturePosition == zc::none || rootPosition == zc::none ||
        declarationSpan == zc::none || initializerSpan == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::MissingRequiredFact, module,
                                           registries, ordinal + 2);
    }

    size_t definitionTypeSlot = 0;
    size_t patternSlot = 0;
    size_t nodeTypeSlot = 0;
    size_t literalSlot = 0;
    size_t signatureSlot = 0;
    size_t rootSlot = 0;
    ZC_IF_SOME(value, definitionTypeIndex) { definitionTypeSlot = value; }
    ZC_IF_SOME(value, patternIndex) { patternSlot = value; }
    ZC_IF_SOME(value, nodeTypeIndex) { nodeTypeSlot = value; }
    ZC_IF_SOME(value, literalIndex) { literalSlot = value; }
    ZC_IF_SOME(value, signaturePosition) { signatureSlot = value; }
    ZC_IF_SOME(value, rootPosition) { rootSlot = value; }
    const auto& definitionType = facts.definitionTypes().entries()[definitionTypeSlot];
    const auto& pattern = facts.patterns().entries()[patternSlot].value;
    const auto& nodeType = facts.nodeTypes().entries()[nodeTypeSlot];
    const auto& literal = facts.literals().entries()[literalSlot].value;
    const auto& signature = signatures.definitions[signatureSlot];
    const auto& root = signatures.roots[rootSlot];
    if (!signature.payload.variant().is<checker::signature::ValueSignature>() ||
        !signature.scope.variant().is<checker::signature::ModuleDefinitionSignatureScope>()) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    const auto& valueSignature =
        signature.payload.variant().get<checker::signature::ValueSignature>();
    auto declarationLinkage = linkage(valueSignature);
    auto declarationVisibility = visibility(root.visibility);
    if (declarationLinkage == zc::none || declarationVisibility == zc::none ||
        signature.definitionKind != definition.record.kind() || root.sourceModule != module ||
        root.canonicalDefinition != definition.definition || !valueSignature.hasInitializer ||
        valueSignature.type != definitionType.value || definitionType.value != nodeType.value ||
        literal.type != nodeType.value || pattern.scrutineeType != definitionType.value ||
        pattern.bindings.size() != 1 || pattern.bindings[0].binding != definition.definition ||
        pattern.bindings[0].type != definitionType.value || pattern.refinements.size() != 0 ||
        !pattern.constructor.variant().is<checker::checked::WildcardPattern>() ||
        !pattern.reachable || pattern.guardMayRaise != zc::none ||
        !(signature.declarationSpan == definition.source)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }

    auto constantIndex = facts.constants().indexOf(definition.definition);
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
    if (definition.record.kind() == identity::DefinitionKind::Constant) {
      if (constantIndex == zc::none || valueSignature.constantValue == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t constantSlot = 0;
      ZC_IF_SOME(value, constantIndex) { constantSlot = value; }
      const auto& evaluated = facts.constants().entries()[constantSlot].value;
      bool signatureMatches = false;
      ZC_IF_SOME(signatureValue, valueSignature.constantValue) {
        signatureMatches =
            sameConstant(signatureValue, evaluated.value, module, registries, checkedTypes);
      }
      if (evaluated.expression != initializer || evaluated.type != definitionType.value ||
          evaluated.dependencies.size() != 0 ||
          !sameConstant(evaluated.value, literal.literal, module, registries, checkedTypes) ||
          !signatureMatches) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             ordinal + 2);
      }
      constant = evaluated.value.clone();
    } else if (constantIndex != zc::none || valueSignature.constantValue != zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::AdditionalFact, module, registries,
                                           ordinal + 2);
    }

    if (!typeExists(definitionType.value, checkedTypes)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    zc::Array<uint8_t> orderingKey;
    orderingKey = definition.key.encode();
    HirVisibility visibilityValue = HirVisibility::external();
    HirLinkage linkageValue = HirLinkage::Internal;
    ir::CompactSpan declarationSpanValue = compactSpan(definition.source);
    ir::CompactSpan initializerSpanValue = compactSpan(literal.sourceSpan);
    ZC_IF_SOME(value, declarationVisibility) { visibilityValue = zc::mv(value); }
    ZC_IF_SOME(value, declarationLinkage) { linkageValue = value; }
    ZC_IF_SOME(value, declarationSpan) { declarationSpanValue = value; }
    ZC_IF_SOME(value, initializerSpan) { initializerSpanValue = value; }
    if (!spanMatches(literal.sourceSpan, initializerSpanValue)) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries,
                                           ordinal + 2);
    }
    pending.add(PendingValueDeclaration{
        definition.definition, definition.record.kind(), valueSignature.type, definitionType.value,
        valueSignature.mutability, zc::mv(visibilityValue), linkageValue, declarationSpanValue,
        compactSpan(definition.source), compactSpan(literal.sourceSpan), literal.literal.clone(),
        zc::mv(constant), zc::mv(orderingKey), bindingSite.introducer, patternNode, initializer});
  }
  return CollectedHirFacts{};
}

}  // namespace zomlang::compiler::hir::detail

namespace zomlang::compiler::hir {

HirModuleCandidate::HirModuleCandidate(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
HirModuleCandidate::~HirModuleCandidate() noexcept(false) = default;
HirModuleCandidate::HirModuleCandidate(HirModuleCandidate&&) noexcept = default;
HirModuleCandidate& HirModuleCandidate::operator=(HirModuleCandidate&&) noexcept = default;

ir::IrOperationResult<HirModuleCandidate> HirBuilder::build(
    VerifiedCheckedModule&& checkedModule, type::SemanticTypeStore& semanticTypes,
    const checker::signature::IntrinsicRoleRegistry* intrinsicRoleRegistry) {
  const auto module = checkedModule.module();
  const auto registries = checkedModule.retainIdentityAuthority();
  const auto& facts = checkedModule.checkedFacts();
  const auto bound = checkedModule.retainAdmittedBoundModule();
  const auto& parsed = bound.parsedModule();
  ir::SourceFileTable sourceFiles(parsed.source(), parsed.byteLength());
  const auto borrowCapability = checkedModule.borrowEvidenceCapability();
  const auto borrowEvidence = borrowCapability.lookup(checkedModule.borrowEvidenceLease());
  if (registries.semanticContext() != checkedModule.semanticContext() ||
      registries.fingerprint().digest() != checkedModule.contextFingerprint().digest() ||
      registries.boundModule(module) == zc::none ||
      checkedModule.checkedRepository().lookup(checkedModule.checkedEvidenceLease()) == zc::none ||
      !borrowEvidence.isResolved() ||
      borrowEvidence.evidence().revision().digest() !=
          checkedModule.borrowEvidenceRevision().digest() ||
      checkedModule.borrowEvidenceLease().key().revision.digest() !=
          checkedModule.borrowEvidenceRevision().digest() ||
      checkedModule.dispatchFacts().facts().size() != facts.calls().size()) {
    return detail::rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                                 ir::IrFailureKind::AdditionalFact, module,
                                                 registries, 0);
  }
  detail::HirBuildContext context(
      bound, registries, facts, checkedModule.ownModuleInterface().signatures(),
      checkedModule.localSignatureFacts(), checkedModule.dispatchFacts().facts(),
      checkedModule.semanticTypes(), semanticTypes, sourceFiles, module, intrinsicRoleRegistry);
  auto collect = context.collect();
  if (collect.is<detail::HirBuildResult>()) return zc::mv(collect).get<detail::HirBuildResult>();
  auto closures = context.collectClosureBodies();
  if (closures.is<detail::HirBuildResult>()) return zc::mv(closures).get<detail::HirBuildResult>();
  detail::HirNodeBuilder nodes;
  auto materialize = context.materialize(nodes);
  if (materialize.is<detail::HirBuildResult>()) {
    return zc::mv(materialize).get<detail::HirBuildResult>();
  }
  auto impl =
      zc::heap<HirModuleCandidate::Impl>(zc::mv(checkedModule), zc::mv(nodes), zc::mv(sourceFiles));
  return ir::IrOperationResult<HirModuleCandidate>::verified(HirModuleCandidate(zc::mv(impl)));
}

}  // namespace zomlang::compiler::hir
