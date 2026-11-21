// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/ast/tree.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/definition-site.h"
#include "compiler/binder/metadata/immutable-binding-metadata.h"
#include "compiler/binder/metadata/immutable-definition-inventory.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/hir-module.h"
#include "compiler/identity/brand.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/type/semantic-type-store.h"

namespace zomlang::compiler::hir {
namespace detail {

inline identity::IdentityInvariant invalidIdentity(identity::IdentityAllocationPhase phase,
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
ir::IrOperationResult<VerifiedValue> rejectHir(
    ir::IrFailurePhase phase, ir::IrFailureKind kind, identity::ModuleId module,
    const checker::CheckerIdentityAuthority& identities, uint32_t ordinal,
    zc::Vector<uint32_t>&& fieldPath = zc::Vector<uint32_t>()) {
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(phase, ir::IrFailureOwner::module(module));
  ZC_IREQUIRE(fallback != zc::none, "HIR failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, phase, kind, ir::IrFailureOwner::module(module),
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

// Fails HIR construction as a *capability* rejection (a source-level
// unsupported construct projected to a user diagnostic such as ZOM4099),
// scoped to one executable definition, rather than as an internal invariant.
// Used for constructs the checker now accepts and verifies but the HIR/MIR
// lowering carrier does not implement yet (concrete-to-dyn erasure).
template <typename VerifiedValue>
ir::IrOperationResult<VerifiedValue> rejectHirCapability(
    identity::DefId definition, const checker::CheckerIdentityAuthority& identities,
    ir::IrFailureKind kind, identity::SourceSpan span) {
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::HirConstruction,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "HIR capability fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::CapabilityRejected, ir::IrFailurePhase::HirConstruction, kind,
      ir::IrFailureOwner::definition(definition), zc::mv(noSite), ir::IrFailureDetail::none(),
      zc::mv(span), zc::Vector<uint32_t>(), 0);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    ZC_IREQUIRE(admitted.is<ir::AcceptedIrFailureDescriptor>(),
                "Definition-scoped HIR capability rejection must admit without identity expansion");
    zc::Vector<ir::IrFailureFact> facts;
    facts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto sorted = ir::SortedCapabilityFailureFacts::from(zc::mv(facts));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::capabilityRejected(zc::mv(values));
    }
    ZC_UNREACHABLE
  }
  ZC_UNREACHABLE
}

template <typename Map, typename Key>
zc::Maybe<size_t> factIndex(const Map& map, const Key& key) {
  const auto entries = map.entries();
  for (size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].key == key) return index;
  }
  return zc::none;
}

bool sameSpan(const identity::SourceSpan& left, const identity::SourceSpan& right);

bool isScalarLiteral(ast::SyntaxKind kind) noexcept;

/// \brief Returns true when the syntactic assignment operator is a compound
/// assignment that desugars to a primitive binary write (`x += 1` ->
/// `x = x + 1`). The ten arithmetic, remainder, bitwise, and shift compound
/// operators are admitted; power, unsigned-shift, logical, and null-coalescing
/// compound operators stay unsupported.
bool isCompoundAssignment(ast::AssignmentOperatorKind op) noexcept;

/// \brief Returns true when the syntactic unary operator is a prefix
/// increment (`++x`) or decrement (`--x`) that desugars to a primitive binary
/// write (`x = x + 1` / `x = x - 1`).
bool isPrefixIncrementOrDecrement(ast::UnaryOperatorKind op) noexcept;

/// \brief Maps a syntactic compound assignment operator to the primitive
/// binary operation its desugared write applies. Returns none for an operator
/// that is not an admitted compound assignment.
zc::Maybe<checker::PrimitiveOperation> compoundAssignmentBinaryOperation(
    ast::AssignmentOperatorKind op) noexcept;

zc::Maybe<size_t> definitionIndex(const binder::ImmutableDefinitionInventory& definitions,
                                  identity::DefId definition);

/// \brief Finds a closure definition's slot on the separate closureDefinitions
/// rail. Closures are not skeleton definitions, so definitionIndex never sees
/// them.
zc::Maybe<size_t> closureDefinitionIndex(const binder::ImmutableDefinitionInventory& definitions,
                                         identity::DefId definition);

zc::Maybe<const binder::PatternBindingSite&> patternBindingSite(
    const binder::DefinitionInventory& inventory,
    const binder::MaterializedDefinitionInventoryEntry& definition);

bool hasExecutableBody(const binder::MaterializedDefinitionInventoryEntry& definition,
                       const binder::ImmutableDefinitionInventory& definitions);

bool sameConstant(const checker::checked::CanonicalConstValue& left,
                  const checker::checked::CanonicalConstValue& right, identity::ModuleId module,
                  const checker::CheckerIdentityAuthority& identities,
                  const type::SemanticTypeStore& semanticTypes);

zc::Maybe<HirLinkage> linkage(const checker::signature::ValueSignature& signature);

zc::Maybe<HirLinkage> linkage(const checker::signature::CallableSignature& signature);

zc::Maybe<HirVisibility> visibility(const binder::VisibilityEnvelope& source);

// Maps an inherent member's declared visibility to HIR visibility. A public
// member is externally visible; protected and private members are confined to
// the defining module. The owner's own export status is reconciled at link
// time, which stays Internal in this method slice.
HirVisibility memberVisibility(checker::signature::MemberVisibility source,
                               identity::ModuleId module);

bool sameVisibility(const HirVisibility& left, const HirVisibility& right);

HirNodeId hirId(uint32_t ordinal);

HirLocalId hirLocalId(uint32_t ordinal);

// Returns true for the six relational comparison operators of same-typed
// scalars that the conditional-condition lowering supports.
bool isScalarComparisonOperation(checker::PrimitiveOperation operation);

// Returns true for the twelve arithmetic and bitwise binary operators of
// same-typed scalars, plus the two logical short-circuit operators on bool
// operands. Unlike a comparison, the result is the operand type, not bool;
// for the logical operators the operand type is bool so the same contract
// holds.
bool isScalarArithmeticOperation(checker::PrimitiveOperation operation);

// Returns true for the four primitive unary operators (`+` `-` `~` `!`) that
// the unary-return lowering supports. Each is desugared to an equivalent binary
// operation in the HIR builder, so no new MIR/LIR carrier is needed.
bool isScalarUnaryOperation(checker::PrimitiveOperation operation);

bool unsupportedNonErasureFacts(const checker::checked::VerifiedCheckedFacts& facts);

bool isSingleDynEraseAdjustment(const checker::checked::CoercionAdjustment& adjustment);

/// Returns true when the owner local whose initializer is `initializerNode` is
/// never read in its enclosing function body. The local's own initializer and
/// pattern declaration are not reads; every other IdentExpr in the body that
/// matches the binding's identifier name is a read. Used to admit a
/// concrete-to-dyn erasure whose erased value is dead (never observed), so the
/// erasure can be skipped during lowering without building an existential
/// carrier.
bool isDeadErasedInitializer(const ast::Tree& tree,
                             const binder::ImmutableDefinitionInventory& definitions,
                             ast::NodeId initializerNode);

/// \brief The verified self type of an impl method, resolved from the impl head
/// whose impl authority encloses the method.
struct ImplMethodSelf final {
  identity::SemanticTypeId type;
  /// Set only when the impl head's self type is nominal. A primitive self type
  /// has no defining definition, so every nominal-only check must skip instead
  /// of treating the absence as an invalid fact.
  zc::Maybe<identity::DefId> nominalDefinition;
};

/// \brief Resolves the concrete self type of an impl method by matching the
/// method's enclosing impl authority against the verified impl heads. Returns
/// none when the method is not enclosed by an impl or the impl authority cannot
/// be resolved.
zc::Maybe<ImplMethodSelf> implMethodSelf(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const checker::CheckerIdentityAuthority& identities,
    zc::ArrayPtr<const checker::signature::ImplHead> implHeads);

/// \brief Reports whether an annotated-initializer erasure is admitted because
/// every read of the erased local is a receiver of a devirtualized method call
/// (an ImplMethodCallable). The devirtualized call resolves to a direct impl
/// method, so no existential carrier is needed. A read in any other position
/// (return, argument, field access, standalone expression) rejects the
/// erasure.
bool isDevirtualizedEraseInitializer(const ast::Tree& tree,
                                     const binder::ImmutableDefinitionInventory& definitions,
                                     const checker::checked::VerifiedCheckedFacts& facts,
                                     ast::NodeId initializerNode);

/// \brief Reports whether an annotated-initializer erasure is admitted because
/// every read of the erased local is a plain argument of a direct call (a
/// CallExpression whose callee is an IdentExpr). The erased local carries the
/// existential type and the call passes it to a dyn-parameter callee, so the
/// MIR builder emits an Erase rvalue to construct the existential carrier. A
/// read in any other position (receiver, return, field access, standalone
/// expression) rejects the erasure.
bool isCallArgumentEraseInitializer(const ast::Tree& tree,
                                    const binder::ImmutableDefinitionInventory& definitions,
                                    ast::NodeId initializerNode);

/// Collects the initializer nodes of admitted dead-erase coercions:
/// AnnotatedInitializer, single-step DynErase sites whose erased local is never
/// read in its enclosing body. The builder drains these coercions instead of
/// rejecting them; the sequential-local dead-binding filter may remove a dead
/// binding only when its initializer is in this set (or it is referenced only
/// by bindings that are themselves removed). The builder and the verifier both
/// derive the set from the same checked facts, guaranteeing one identical
/// filtered shape.
zc::Vector<ast::NodeId> deadEraseInitializerNodes(
    const ast::Tree& tree, const binder::ImmutableDefinitionInventory& definitions,
    const checker::checked::VerifiedCheckedFacts& facts);

/// Collects the initializer nodes of enum tuple-variant construction calls
/// (`Enum::Variant(args)`). The builder and the verifier both derive the set
/// from the same AST, then filter to bindings that are never read so only
/// dead constructions are erased; a live construction lowers to a nominal
/// aggregate.
zc::Vector<ast::NodeId> enumConstructionInitializerNodes(const ast::Tree& tree);

/// True when `node` is a call expression whose callee is a qualified member
/// access naming an enum variant (`Enum::Variant(args)`).
bool isEnumConstructionCall(const ast::Tree& tree, ast::NodeId node);

zc::Maybe<identity::DefId> enclosingExecutableDefinition(
    const ast::Tree& tree, const binder::ImmutableDefinitionInventory& definitions,
    ast::NodeId node);

/// \brief Finds the single identifier pattern of the `let` whose initializer
/// is exactly `initializerNode` inside `blockNode`. Used by the RFC 0066 task
/// lowering, which detects a task call from the checker facts rather than the
/// generic shape probe and therefore must recover the binding pattern directly
/// from the AST. Returns none when the block holds no such single-declarator
/// let statement.
zc::Maybe<ast::NodeId> letPatternForInitializer(const ast::Tree& tree, ast::NodeId blockNode,
                                                ast::NodeId initializerNode);

/// \brief Returns the node of the task intrinsic call whose checker fact is
/// owned by `owner`, preferring a task join and then a task spawn. This is the
/// single definition-level detection point shared by the HIR builder and the
/// HIR verifier: because the sequential classifier strips the local-initializer
/// fields from the spawn shape, both rails must establish task ownership from
/// the frozen checker facts rather than the generic shape probe. Returns an
/// invalid node when the owner has no task fact.
ast::NodeId ownedTaskCallNode(const ast::Tree& tree,
                              const binder::ImmutableDefinitionInventory& definitions,
                              const checker::checked::VerifiedCheckedFacts& facts,
                              identity::DefId owner);

/// \brief The two task nodes of the RFC 0060 R2 combined spawn-join caller:
/// one keyword TaskSpawn fact and one method-form TaskJoin fact owned by the
/// same executable definition. Both ids are invalid when the owner is not a
/// combined caller; a single-task owner still routes through
/// ownedTaskCallNode. Detection is fact-driven and shared by the builder and
/// verifier so neither rail re-derives the shape from the generic classifier.
struct CombinedTaskCallNodes final {
  ast::NodeId spawn;
  ast::NodeId join;
};
zc::Maybe<CombinedTaskCallNodes> ownedCombinedTaskCallNodes(
    const ast::Tree& tree, const binder::ImmutableDefinitionInventory& definitions,
    const checker::checked::VerifiedCheckedFacts& facts, identity::DefId owner);

zc::Maybe<identity::DefId> resolvedDefinition(const binder::ImmutableBindingMetadata& bindings,
                                              ast::NodeId node);

zc::Maybe<binder::OwnerLocalBindingId> resolvedOwnerLocal(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node);

zc::Maybe<identity::CallableParameterId> resolvedCallableParameter(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node);

bool ownerLocalMatches(const binder::ImmutableDefinitionInventory& definitions,
                       binder::OwnerLocalBindingId binding, ast::NodeId pattern,
                       const ast::Tree& tree);

zc::Maybe<binder::OwnerLocalBindingId> ownerLocalBindingForPattern(
    const binder::ImmutableDefinitionInventory& definitions, ast::NodeId pattern,
    const ast::Tree& tree);

/// \brief Collects the verified capture facts of one closure in canonical
/// environment order (enclosing owner-local declaration preorder).
///
/// RFC 0058 B1/B2: returns pointers to every capture fact whose closure key
/// matches, sorted by owner-local binding index. Facts naming a non-owner-local
/// target are excluded so callers fail closed. The slice bounds the result to
/// one or two entries.
zc::Vector<const checker::checked::CheckedCaptureFact*> sortedClosureCaptureFacts(
    const checker::checked::CaptureFactMap& captures,
    const binder::AnonymousOwnerLocalKey& closureKey);

/// \brief Resolves a call callee identifier that names an owner local whose
/// initializer is a closure literal to the anonymous closure definition.
///
/// RFC 0057 slice 1: the local is a read-only alias for the closure, and the
/// call emits a normal direct edge to the returned definition. Returns none
/// when the local is absent, its initializer is not a closure expression, or
/// the binder inventory maps the initializer node to no unique closure.
zc::Maybe<identity::DefId> resolveClosureAliasCallee(
    const ast::Tree& tree, const binder::ImmutableDefinitionInventory& definitions,
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId calleeNode);

/// \brief Returns true when the semantic type is the primitive bool type.
bool isBoolSemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id);

/// \brief Returns true when the semantic type is the primitive i32 type.
bool isI32SemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id);

/// \brief Returns true when the semantic type is the primitive i64 type.
bool isI64SemanticType(const type::SemanticTypeStore& store, identity::SemanticTypeId id);

zc::Maybe<checker::checked::CheckedNodeKey> checkedNodeKey(
    const ast::Tree& tree, const binder::CanonicalParsedModule& parsedModule, ast::NodeId target);

bool sameNodeKey(const checker::checked::CheckedNodeKey& left,
                 const checker::checked::CheckedNodeKey& right);

/// Returns true when the identifier pattern and the identifier expression name
/// the same source identifier.
inline bool matchesLocalReference(const ast::Tree& tree, ast::NodeId pattern,
                                  ast::NodeId reference) {
  if (!tree.contains(pattern) || !tree.contains(reference) ||
      tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
      tree.node(reference).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  return tree.node(pattern).payload.words[ast::kIdentifierPatternNameWord] ==
         tree.node(reference).payload.words[ast::kIdentExprNameWord];
}

zc::Maybe<size_t> dispatchFactIndex(
    zc::ArrayPtr<const checker::dispatch::VerifiedDispatchFact> facts,
    const checker::checked::CheckedNodeKey& node);

zc::Maybe<size_t> signatureIndex(
    zc::ArrayPtr<const checker::signature::SemanticSignature> signatures,
    identity::DefId definition);

zc::Maybe<size_t> signatureRootIndex(
    zc::ArrayPtr<const module_interface::SignatureRootAuthorization> roots,
    identity::DefId definition);

bool definitionBelongsToModule(const binder::MaterializedDefinitionInventoryEntry& definition,
                               const binder::ImmutableDefinitionInventory& definitions);

bool typeExists(identity::SemanticTypeId semanticType,
                const type::SemanticTypeStore& semanticTypes);

}  // namespace detail
}  // namespace zomlang::compiler::hir
