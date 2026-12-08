// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/definition-site.h"
#include "compiler/binder/metadata/immutable-binding-metadata.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/hir/build/hir-pending.h"
#include "compiler/hir/build/lower-expr-aggregate.h"
#include "compiler/hir/build/lower-expr-binary.h"
#include "compiler/hir/build/lower-expr-borrow.h"
#include "compiler/hir/build/lower-expr-call.h"
#include "compiler/hir/build/lower-expr-field-arithmetic.h"
#include "compiler/hir/build/lower-generic.h"
#include "compiler/hir/build/lower-stmt-control.h"
#include "compiler/hir/build/lower-stmt-discarded-call.h"
#include "compiler/hir/build/lower-stmt-write.h"
#include "compiler/hir/hir-call-arithmetic.h"
#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-shape.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

namespace {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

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

template <typename Declaration>
void sortPending(zc::Vector<Declaration>& values) {
  basic::stableSort(values.asPtr(), [](const auto& left, const auto& right) {
    return left.declarationSpan.byteStart < right.declarationSpan.byteStart ||
           (left.declarationSpan.byteStart == right.declarationSpan.byteStart &&
            lessBytes(left.orderingKey.asPtr(), right.orderingKey.asPtr()));
  });
}

// Interns a primitive type and returns its semantic id, or none when
// canonicalization or interning fails.  Used to resolve the i32 tag and bool
// comparison-result types for the forced-unwrap (`!!`) CFG.
zc::Maybe<identity::SemanticTypeId> internPrimitiveType(type::SemanticTypeStore& store,
                                                        type::semantic::PrimitiveKind kind) {
  auto canonical =
      store.canonicalizeClosed(type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = store.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

bool supportsNativeDynDispatch(const checker::checked::CheckedCallEnvelope& invocation,
                               const checker::checked::DynMethodCallable& method,
                               const type::SemanticTypeStore& semanticTypes,
                               const binder::ImmutableDefinitionInventory& definitions) {
  using type::semantic::ExistentialTypeData;
  if (invocation.receiver == zc::none) { return false; }
  const auto lookup = semanticTypes.get(ZC_ASSERT_NONNULL(invocation.receiver).sourceType);
  if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<ExistentialTypeData>()) { return false; }
  const auto& receiver = data.get<ExistentialTypeData>();
  return receiver.principal.arguments.empty() && receiver.markers.empty() &&
         receiver.additionalInterfaces.empty() && receiver.associatedBindings.empty() &&
         method.interface == receiver.principal.definition &&
         definitions.indexOf(method.interface) != zc::none &&
         definitions.indexOf(method.method) != zc::none;
}

bool supportsNativeDynErase(const checker::checked::CoercionAdjustment& adjustment,
                            const type::SemanticTypeStore& semanticTypes,
                            const binder::ImmutableDefinitionInventory& definitions) {
  using checker::checked::DynEraseStep;
  using type::semantic::ExistentialTypeData;
  if (adjustment.site == checker::checked::CoercionSite::AssignmentRhs) { return false; }
  const auto lookup = semanticTypes.get(adjustment.destination);
  if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<ExistentialTypeData>()) { return false; }
  const auto& target = data.get<ExistentialTypeData>();
  const auto& step = adjustment.steps[0].variant().get<DynEraseStep>();
  return target.principal.arguments.empty() && target.markers.empty() &&
         target.additionalInterfaces.empty() && step.interface.arguments.empty() &&
         step.interface.interface == target.principal.definition &&
         definitions.indexOf(target.principal.definition) != zc::none &&
         definitions.implementation(step.impl) != zc::none;
}
}  // namespace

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

// Returns true when the interned semantic type is an existential (dyn) type.
// The HIR/MIR erasure carrier (existential locals, vtable construction) is not
// built yet, so a function whose return type is existential is rejected as an
// unsupported construct (ZOM4099), never silently scalar-lowered.
bool isExistentialSemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id) {
  auto lookup = store.get(id);
  return lookup.is<type::SemanticTypeLookup>() &&
         lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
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
  return zc::none;
}

HirFactCollection HirBuildContext::collect() {
  // A verified dyn upcast requires vtable adjustment. Reject its owning
  // definition before any expression shape can select a scalar lowering.
  for (const auto& entry : facts.casts().entries()) {
    if (entry.value.kind != checker::checked::CastKind::DynUpcast) { continue; }
    const auto owner = enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.key);
    ZC_IF_SOME(definition, owner) {
      return rejectHirCapability<HirModuleCandidate>(definition, registries,
                                                     ir::IrFailureKind::UnsupportedSourceConstruct,
                                                     entry.value.sourceSpan.clone());
    }
    return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                         ir::IrFailureKind::InvalidFact, module, registries, 10);
  }

  // Native vtable slots belong to a local, unqualified principal interface.
  for (const auto& entry : facts.calls().entries()) {
    const auto& invocation = entry.value.invocation;
    const auto& selected = invocation.selected.variant();
    using checker::checked::DynMethodCallable;
    if (!selected.is<DynMethodCallable>() ||
        supportsNativeDynDispatch(invocation, selected.get<DynMethodCallable>(), checkedTypes,
                                  bound.definitions())) {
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

  // Native erasure can elide dead locals, devirtualize receiver-only locals,
  // and materialize carriers for direct-call argument locals and aggregate
  // construction returns. These paths require a local principal and impl.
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
      if (!supportsNativeDynErase(entry.value, checkedTypes, bound.definitions())) {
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
          isCallArgumentEraseInitializer(bound.tree(), bound.definitions(), entry.key)) {
        callArgumentEraseInitializers.add(entry.key);
        continue;
      }
      if (entry.value.site == checker::checked::CoercionSite::Return &&
          bound.tree().contains(entry.key) &&
          bound.tree().node(entry.key).kind == ast::SyntaxKind::StructLiteralExpr) {
        continue;
      }
      return rejectDynErase(entry.key, entry.value.sourceSpan);
    }
  }
  // Enum tuple-variant construction calls (`Result::Ok(41)`) produce no
  // coercion fact; their dead-erase seeds are identified directly from the
  // AST. A construction whose binding is never read is filtered before MIR;
  // a live construction lowers to a nominal aggregate.
  for (const auto node : enumConstructionInitializerNodes(bound.tree())) {
    if (isDeadErasedInitializer(bound.tree(), bound.definitions(), node)) {
      deadEraseInitializers.add(node);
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
      if (!supportsNativeDynErase(adjustment, checkedTypes, bound.definitions())) {
        return rejectDynErase(callEntry.key, adjustment.sourceSpan);
      }
    }
  }
  for (const auto& aggregate : facts.aggregates().entries()) {
    for (const auto& element : aggregate.value.elements) {
      ZC_IF_SOME(adjustment, element.adjustment) {
        if (isSingleDynEraseAdjustment(adjustment) &&
            !supportsNativeDynErase(adjustment, checkedTypes, bound.definitions())) {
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
  // A bodied inherent method is admitted through semantic HIR only when it is a
  // shared/mutable-receiver method whose body is the single flat scalar-literal
  // return; that body never observes `this`. Every other method body shape
  // (`this` reads, parameters, calls, locals, control flow, move/static
  // receivers) stays a per-definition capability rejection (ZOM4099). Receiver
  // calls from a caller keep their more specific drains, so only bodies the
  // checker accepts reach this rail.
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
  // A Move-receiver method is consumed by value rather than borrowed, so it is
  // admitted through a separate predicate; its body must still match one of the
  // recognized return shapes. Sharing the raises/ABI gates keeps the admission
  // surface identical apart from the receiver passing mode.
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
    // A bodied method (inherent or impl-supplied) is admitted through semantic
    // HIR only when it is a shared/mutable-receiver method whose body is a
    // recognized return shape. The signature is published upstream so
    // coherence observes the complete impl; only the body is capability-gated
    // here. Every other method body shape stays a per-definition capability
    // rejection (ZOM4099). A destructor is admitted when its body is the
    // canonical empty shape (`deinit() { }`); it has no receiver and no
    // ordinary parameters, so the receiver-borrowed gate does not apply.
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
                          methodShape != zc::none &&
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
      // Destructor body shapes: `deinit() { }` (zero statements) or
      // `deinit() { let x: T = <scalar-literal>; }` (one let statement). The
      // callable result is Unit; there is no receiver, no ordinary parameters,
      // no return statement, and no return value. The function exists in the
      // binary for future drop elaboration but is not called until the
      // discharge inventory gains a backend consumer.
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
      pendingFunctions.add(PendingFunctionDeclaration{definition.definition,
                                                      definition.node,
                                                      callable.success,
                                                      {},
                                                      zc::none,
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
                                                      zc::mv(destructorShape)});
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
      auto bodyShape = functionReturnShape(tree, tree.node(definition.node));
      auto rootPosition = uniquePosition(signatureRoots, definition.definition);
      // An inherent member has no module-scope signature root (its root
      // authorization belongs to the enclosing nominal), so only an ordinary
      // function requires one.
      // A body the checker accepted but no lowering shape recognizes is an
      // admission/lowering drift: drain it as a user capability rejection
      // (ZOM4099) instead of an internal missing-fact incident. A missing
      // signature or root remains an internal invariant.
      if (bodyShape == zc::none) {
        // No expression has been established as the unsupported construct.
        return rejectHirCapability<HirModuleCandidate>(
            definition.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            definition.source.clone());
      }
      const auto signaturePtr = lookupSignature(definition.definition);
      if (signaturePtr == zc::none || (!isMethod && rootPosition == zc::none)) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::MissingRequiredFact, module,
                                             registries, ordinal + 2);
      }
      size_t rootSlot = 0;
      FunctionReturnShape shape = zc::mv(bodyShape).orDefault(FunctionReturnShape{});
      ZC_IF_SOME(index, rootPosition) { rootSlot = index; }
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
      auto collected = collectCallable(callableSite);
      if (collected.is<HirBuildResult>()) return zc::mv(collected).get<HirBuildResult>();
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

HirFactCollection HirBuildContext::materialize(HirNodeBuilder& nodes) {
  sortPending(pending);
  sortPending(pendingFunctions);
  for (auto& value : pending) {
    const auto declarationId = nodes.allocateNode(value.declarationNode);
    const auto patternId = nodes.allocateNode(value.patternNode);
    const auto initializerId = nodes.allocateNode(value.initializerNode);
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
    ZC_IF_SOME(constantValue, value.constant) { constant = constantValue.clone(); }
    nodes.table.add(HirValueDeclaration{
        declarationId, value.definition, value.definitionKind, value.declaredType,
        value.inferredType, value.mutability, value.visibility.clone(), value.linkage,
        value.declarationSpan, patternId, initializerId, zc::mv(constant)});
    nodes.table.add(HirBindingPattern{patternId, value.definition, value.inferredType,
                                      value.inferredType, true, value.patternSpan});
    nodes.table.add(HirScalarLiteralExpression{initializerId, value.inferredType,
                                               value.literal.clone(), HirValueCategory::Value,
                                               value.initializerSpan});
  }
  for (auto& value : pendingFunctions) {
    // Each pending body variant maps to exactly one lowering
    // helper. The variant type is the discriminant; no field-presence checks.
    HirFnCtx fnCtx(nodes);
    if (value.shape.is<ByValueParameterFieldReturn>()) {
      lowerReceiverFieldReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverFieldWriteReturn>()) {
      lowerReceiverFieldWriteReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverFieldReturn>()) {
      lowerReceiverFieldReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<VoidLetBody>()) {
      lowerVoidLetBodyFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<EmptyVoidBody>() || value.shape.is<DestructorFieldWriteBody>() ||
        value.shape.is<DestructorMethodCallBody>()) {
      lowerEmptyBodyVoidFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<VoidMutatingMethod>()) {
      lowerVoidReceiverFieldWriteFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ScalarLiteralReturn>() || value.shape.is<ParameterReferenceReturn>()) {
      lowerScalarReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<FixedArrayBody>()) {
      auto lowered = lowerFixedArrayBody(value, fnCtx);
      if (lowered.is<HirBuildResult>()) return zc::mv(lowered).get<HirBuildResult>();
      continue;
    }
    if (value.shape.is<LocalReturn>() || value.shape.is<StaticLengthReturn>()) {
      lowerLocalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<UninitializedLocalReturn>()) {
      lowerUninitializedLocalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<SequentialLocalReturn>()) {
      lowerSequentialLocalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DynFieldAccessReturn>()) {
      lowerDynFieldAccessReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ComparisonReturn>()) {
      lowerComparisonReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<PrimitiveBinaryReturn>()) {
      lowerPrimitiveBinaryReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<PrimitiveUnaryReturn>()) {
      lowerPrimitiveUnaryReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverFieldArithmeticReturn>()) {
      lowerReceiverFieldArithmeticFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<EnumConstructionReturn>() || value.shape.is<AggregateReturn>()) {
      lowerEnumConstructionReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ExistentialReturn>()) {
      lowerExistentialReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<AggregateFieldProjectionReturn>()) {
      lowerAggregateFieldProjectionFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalFieldBinaryReturn>()) {
      lowerLocalFieldBinaryFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<UninitializedFieldProjectionReturn>()) {
      lowerUninitializedFieldProjectionReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalWriteReturn>()) {
      lowerLocalWriteFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalFieldProjectionReturn>()) {
      lowerLocalFieldWriteFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectScalarLocalCallReturn>()) {
      lowerDirectScalarLocalCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<CapturingClosureAliasCallReturn>()) {
      lowerCapturingClosureAliasCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ClosureValueCallReturn>()) {
      lowerClosureValueCallReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectAggregateCallReturn>()) {
      lowerDirectAggregateCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectExistentialCallReturn>()) {
      lowerDirectExistentialCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectCallReturn>() || value.shape.is<ErrorPropagateCallReturn>()) {
      lowerDirectCallReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ErrorUnwrapCallReturn>()) {
      // Compute the error-unwrap tag and bool types on the variant before
      // lowering, mirroring the old guard-side computation.
      auto& unwrap = value.shape.get<ErrorUnwrapCallReturn>();
      auto tagType = internPrimitiveType(semanticTypes, type::semantic::PrimitiveKind::I32);
      if (tagType == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             9001);
      }
      auto boolType = internPrimitiveType(semanticTypes, type::semantic::PrimitiveKind::Bool);
      if (boolType == zc::none) {
        return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                             ir::IrFailureKind::InvalidFact, module, registries,
                                             9002);
      }
      unwrap.errorUnwrapTagType = zc::mv(tagType);
      unwrap.errorUnwrapBoolType = zc::mv(boolType);
      lowerDirectCallReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<DirectCallInitializerReturn>()) {
      lowerDirectCallInitializerFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<TaskJoinInitializerReturn>()) {
      lowerTaskJoinInitializerFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<TaskSpawnInitializerReturn>()) {
      if (value.shape.get<TaskSpawnInitializerReturn>().joinPart != zc::none) {
        lowerCombinedTaskSpawnJoinFunction(zc::mv(value), fnCtx);
      } else {
        lowerTaskSpawnInitializerFunction(zc::mv(value), fnCtx);
      }
      continue;
    }
    if (value.shape.is<DiscardedReceiverCall>()) {
      lowerDiscardedReceiverCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverCallReturn>()) {
      lowerReceiverCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ReceiverSelfCallReturn>()) {
      lowerReceiverSelfCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ParameterReceiverCallReturn>()) {
      lowerParameterReceiverCallFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ConditionalReturn>()) {
      lowerConditionalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ChainedConditionalReturn>()) {
      lowerChainedConditionalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LeadingLocalConditionalReturn>()) {
      lowerLeadingLocalConditionalReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LoopBodyReturn>()) {
      lowerLoopBodyReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ComparisonLoopBodyReturn>()) {
      lowerComparisonLoopBodyReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ConditionalLocalWriteReturn>()) {
      lowerConditionalLocalWriteReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ForLoopReturn>()) {
      lowerForLoopReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ForLoopAccumulatorReturn>()) {
      lowerForLoopAccumulatorReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<NestedForLoopAccumulatorReturn>()) {
      lowerNestedForLoopAccumulatorReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ForInLoopAccumulatorReturn>()) {
      lowerForInLoopAccumulatorReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<ParameterReborrowReturn>()) {
      lowerParameterReborrowReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<UnsafeScalarReturn>()) {
      lowerUnsafeScalarReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<RawPointerWriteReturn>()) {
      lowerRawPointerWriteReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<RawDereferenceReturn>()) {
      lowerRawDereferenceReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalAliasReborrowReturn>()) {
      lowerLocalAliasReborrowReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    if (value.shape.is<LocalBorrowReturn>()) {
      lowerLocalBorrowReturnFunction(zc::mv(value), fnCtx);
      continue;
    }
    // Fail-closed net for residual parameter-initialized write shapes the
    // dedicated LocalWriteReturn arm does not claim (an unsafe block, a call
    // or aggregate in the body, a field projection, or a non-plain write).
    // The plain literal/parameter scalar families are intercepted above and
    // never reach GenericShape; only the unclaimed residuals drain as the
    // expression-statement capability code ZOM4098 rather than reaching the
    // generic materializer and failing downstream as an internal error.
    if (value.shape.is<GenericShape>()) {
      const auto& generic = value.shape.get<GenericShape>();
      if (generic.local != zc::none && ZC_ASSERT_NONNULL(generic.local).initializer != zc::none &&
          generic.parameterReference != zc::none && generic.localWrites.size() != 0 &&
          generic.localReference != zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            value.definition, registries, ir::IrFailureKind::UnsupportedExpressionStatement,
            sourceFiles.expand(generic.localWrites[0].sourceSpan));
      }
      // The generic materializer emits an initializer node only for a scalar
      // literal, a nominal aggregate, or a parameter reference. Every other
      // initializer form (`let p: P = make();`) leaves the declared
      // initializer node unclaimed, which the verifier reports as a missing
      // fact and turns an ordinary body into an internal error. Drain it as
      // the function-body capability code instead.
      if (generic.local != zc::none && ZC_ASSERT_NONNULL(generic.local).initializer != zc::none &&
          generic.literal == zc::none && generic.aggregate == zc::none &&
          generic.parameterReference == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            value.definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(
                ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(generic.local).initializerSpan)));
      }
    }
    // Generic catch-all: shapes no specialized guard claims land here.
    { lowerGenericFunction(zc::mv(value), fnCtx); }
  }
  // Whole-body admission for call-initialized sequential bodies.
  //
  // The per-binding loop above could only decide whether a checked call can be
  // represented as one HIR record. It cannot decide whether the enclosing body
  // is one the MIR and LIR lowerings emit, because it runs before any HIR
  // record exists. That decision is made here, on exactly the records the
  // lowering will read, by the same function the MIR strategy and the HIR
  // verifier call. A body outside the predicate drains as a capability
  // rejection (ZOM4099) instead of reaching a lowering that cannot emit it.
  zc::HashMap<identity::DefId, HirNodeId> callFunctions;
  if (!sequentialCallDefinitions.empty()) {
    for (const auto& function : nodes.table.functions()) {
      // An invalid ID marks an ambiguous definition, rejected by validation.
      if (callFunctions.find(function.definition) == zc::none) {
        callFunctions.insert(function.definition, function.node);
      } else {
        callFunctions.upsert(function.definition, HirNodeId{});
      }
    }
    for (const auto definition : sequentialCallDefinitions) {
      const auto functionNode = callFunctions.find(definition);
      if (functionNode == zc::none) continue;
      const auto function = nodes.table.functions(ZC_ASSERT_NONNULL(functionNode));
      if (function == zc::none) continue;
      const auto block = nodes.table.blocks(ZC_ASSERT_NONNULL(function).body);
      if (block == zc::none) continue;
      if (detail::matchCallThenLocalArithmetic(nodes.table, semanticTypes,
                                               ZC_ASSERT_NONNULL(function),
                                               ZC_ASSERT_NONNULL(block)) == zc::none) {
        return rejectHirCapability<HirModuleCandidate>(
            definition, registries, ir::IrFailureKind::UnsupportedSourceConstruct,
            sourceFiles.expand(ZC_ASSERT_NONNULL(function).sourceSpan));
      }
    }
  }
  // RFC 0066 R7 residual guard: every checker task fact must have been lowered
  // into a task HIR pool. A fact whose call sits outside the supported
  // single-local initializer position was never classified, so reject its owner
  // as a capability drain (ZOM4099) rather than letting it pool as an ordinary
  // direct call or reach an internal invariant.
  const auto taskFactLowered = [&](ast::NodeId node) {
    for (const auto& lowered : loweredTaskCalls) {
      if (lowered == node) return true;
    }
    return false;
  };
  for (const auto& entry : facts.taskSpawns().entries()) {
    if (taskFactLowered(entry.value.node)) continue;
    const auto owner =
        enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.value.node);
    if (owner == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries, 8);
    }
    return rejectHirCapability<HirModuleCandidate>(ZC_ASSERT_NONNULL(owner), registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   entry.value.sourceSpan.clone());
  }
  for (const auto& entry : facts.taskJoins().entries()) {
    if (taskFactLowered(entry.value.node)) continue;
    const auto owner =
        enclosingExecutableDefinition(bound.tree(), bound.definitions(), entry.value.node);
    if (owner == zc::none) {
      return rejectHir<HirModuleCandidate>(ir::IrFailurePhase::HirConstruction,
                                           ir::IrFailureKind::InvalidFact, module, registries, 9);
    }
    return rejectHirCapability<HirModuleCandidate>(ZC_ASSERT_NONNULL(owner), registries,
                                                   ir::IrFailureKind::UnsupportedSourceConstruct,
                                                   entry.value.sourceSpan.clone());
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
