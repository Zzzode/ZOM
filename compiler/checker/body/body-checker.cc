// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/body/body-checker.h"

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/driver/core/marker-authority.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body {
namespace {

using checked::CheckedFactGroup;

// Shape probes use the type when it is available. Local annotations are
// checked with their diagnostics before any body facts are produced.
zc::Maybe<identity::SemanticTypeId> probeSourceType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId syntax, const cross_module::ImportedSignatureView* importedSignatures) {
  return signature::resolveSourceType(boundModule, identities, semanticTypes, syntax,
                                      importedSignatures)
      .type;
}

enum class BodyProductionKind : uint8_t {
  NullLiteral = 0x01,
  BoolLiteral = 0x02,
  IntLiteral = 0x03,
  FloatLiteral = 0x04,
  BigIntLiteral = 0x05,
  StringLiteral = 0x06,
  UnitLiteral = 0x07,
  CharacterLiteral = 0x08,
  NoSubstitutionTemplateLiteral = 0x09,
  DirectCall = 0x0a,
  IdentifierReference = 0x0b,
  LocalWrite = 0x0c,
  OwnerLocalFieldReference = 0x0d,
  StructLiteral = 0x0e,
  OwnerLocalFieldWrite = 0x0f,
  ReferenceDereference = 0x10,
  ReferenceReborrow = 0x11,
  LocalBorrow = 0x12,
  ErrorOperator = 0x13,
  ConcreteMethodCall = 0x14,
  OwnerLocalMethodReference = 0x15,
  ReadIndex = 0x16,
  UnsafeBlock = 0x18,
  PrimitiveBinaryOperation = 0x19,
  ReceiverFieldWrite = 0x1a,
  PrimitiveUnaryOperation = 0x1b,
  IntegerCast = 0x1c,
  ConditionalExpression = 0x1d,
  PostfixIncrement = 0x1e,
  EnumVariantValue = 0x1f,
  EnumVariantConstruction = 0x20,
  MatchExpression = 0x21,
  StringLengthFold = 0x22,
  StringConcatFold = 0x23,
  FloatToIntCastFold = 0x24,
  RawPointerWrite = 0x25,
  ArrayLiteral = 0x26,
  ArrayIndexFold = 0x27,
  ArrayLengthFold = 0x28,
  TupleLiteral = 0x29,
  ArrayElementWrite = 0x2a,
  LiteralArithmeticFold = 0x2b,
  LiteralUnaryFold = 0x2c,
  ClosureValue = 0x2d,
  ScopeValue = 0x2e,
  Unsupported = 0x17
};

struct BodyProductionSite final {
  ast::NodeId node;
  checked::CheckedNodeKey key;
  CheckedFactGroup primaryGroup;
  BodyProductionKind production;
};

bool isScalarLiteralProduction(BodyProductionKind production) noexcept {
  switch (production) {
    case BodyProductionKind::NullLiteral:
    case BodyProductionKind::BoolLiteral:
    case BodyProductionKind::IntLiteral:
    case BodyProductionKind::FloatLiteral:
    case BodyProductionKind::BigIntLiteral:
    case BodyProductionKind::StringLiteral:
    case BodyProductionKind::UnitLiteral:
    case BodyProductionKind::CharacterLiteral:
    case BodyProductionKind::NoSubstitutionTemplateLiteral:
      return true;
    default:
      return false;
  }
}

checked::CheckedNodeKey cloneNodeKey(const checked::CheckedNodeKey& key) {
  return checked::CheckedNodeKey{key.syntaxKind, key.schemaPreorder, key.sourceSpan.clone()};
}

checked::CheckedFactsInvariantRejected rejectInvariant(
    signature::CheckerInvariantKind kind, identity::ModuleId module, uint32_t ordinal,
    zc::Maybe<identity::DefId>&& owner = zc::none, zc::Maybe<ast::NodeId>&& node = zc::none,
    zc::Maybe<identity::SourceSpan>&& span = zc::none,
    zc::Vector<uint32_t>&& structuralFieldPath = zc::Vector<uint32_t>()) {
  zc::Maybe<identity::Sha256Digest> noExpected;
  zc::Maybe<identity::Sha256Digest> noActual;
  zc::Vector<signature::CheckerVerificationFailure> failures;
  failures.add(signature::CheckerVerificationFailure(signature::CheckerInvariantFact{
      kind, signature::CheckerInvariantStage::Body, module, zc::mv(owner), zc::mv(node),
      zc::mv(span), zc::mv(structuralFieldPath), zc::mv(noExpected), zc::mv(noActual), ordinal}));
  return checked::CheckedFactsInvariantRejected{zc::mv(failures)};
}

checked::CheckedFactsInvariantRejected rejectRecoveryInvariant(
    inference::InferenceRecoveryRejected&& rejection) {
  zc::Vector<signature::CheckerVerificationFailure> failures;
  failures.add(zc::mv(rejection.failure));
  return checked::CheckedFactsInvariantRejected{zc::mv(failures)};
}

zc::Maybe<const binder::PatternBindingSite&> patternBindingSite(
    const binder::DefinitionInventory& inventory,
    const binder::MaterializedDefinitionInventoryEntry& definition) {
  const auto& materialized = definition.site.value();
  if (materialized.is<binder::PatternBindingSite>()) {
    return materialized.get<binder::PatternBindingSite>();
  }
  zc::Maybe<const binder::PatternBindingSite&> result;
  for (const auto& candidate : inventory.definitions()) {
    if (candidate.node != definition.node || candidate.kind != definition.record.kind()) {
      continue;
    }
    const auto& site = candidate.site.value();
    if (!site.is<binder::PatternBindingSite>() || result != zc::none) { return zc::none; }
    result = site.get<binder::PatternBindingSite>();
  }
  return result;
}

zc::Maybe<identity::DefId> initializerOwner(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    ast::NodeId initializer) {
  const auto& tree = boundModule.tree();
  const auto inventory = binder::DefinitionInventory::collect(tree);
  for (const auto& definition : boundModule.definitions().definitions()) {
    ZC_IF_SOME(binding, patternBindingSite(inventory, definition)) {
      if (!tree.contains(binding.introducer) ||
          tree.node(binding.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        continue;
      }
      const auto& declarator = tree.node(binding.introducer);
      if (ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]) == initializer) {
        return definition.definition;
      }
    }
  }
  return zc::none;
}

bool subtreeContains(const ast::Tree& tree, ast::NodeId root, ast::NodeId target) {
  bool contains = false;
  ast::visitTreePreOrder(tree, root, [&](ast::NodeId node, const ast::Node&) {
    if (node == target) contains = true;
  });
  return contains;
}

// RFC 0060 R2: the admitted keyword spawn is a zero-modifier, no-priority
// `spawn f(a)` whose body is an ExpressionStatement wrapping a single
// CallExpression. Returns that inner call node, or none for block/modifier
// spawns and any non-call body. Mirrors the surface-admission structural gate
// so the checker and ownership layer admit exactly the same shape.
zc::Maybe<ast::NodeId> callFormSpawnInnerCall(const ast::Tree& tree, ast::NodeId spawnNode) {
  if (!tree.contains(spawnNode) || tree.node(spawnNode).kind != ast::SyntaxKind::SpawnExpression) {
    return zc::none;
  }
  const auto& spawn = tree.node(spawnNode);
  if (spawn.payload.words[ast::kSpawnExpressionModFlagsWord] != 0 ||
      spawn.payload.words[ast::kSpawnExpressionPriorityWord] != 0) {
    return zc::none;
  }
  const ast::NodeId body(spawn.payload.words[ast::kSpawnExpressionBodyWord]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::ExpressionStatement) {
    return zc::none;
  }
  const ast::NodeId inner(tree.node(body).payload.words[ast::kExpressionStatementExpressionWord]);
  if (!tree.contains(inner) || tree.node(inner).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  // The admitted spawn form passes exactly one i64 argument. A zero- or
  // multi-argument call is not the admitted form; treating it as one would let
  // fact production reject a source the surface already admitted, so the
  // structural gate declines it here and the surface rejection stays in charge.
  const ast::NodeList innerArgs{tree.node(inner).payload.words[ast::kCallExpressionArgsFirstWord],
                                tree.node(inner).payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(innerArgs) || tree.list(innerArgs).size() != 1) { return zc::none; }
  return inner;
}

// True when `callNode` is the ordinary entry call nested inside an admitted
// zero-modifier keyword spawn (`spawn f(a)`). The task whitelist pre-pass and
// the TaskSpawnFact own entry/argument validation; this recognizes only the
// structural containment so the generic direct-call rail can widen exactly the
// spawn entry's i64 argument carrier without touching unrelated callers.
bool isCallFormSpawnInnerCall(const ast::Tree& tree, ast::NodeId callNode) {
  bool found = false;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    if (callFormSpawnInnerCall(tree, node) == callNode) { found = true; }
  });
  return found;
}

// A pattern inside a match arm is covered by the arm's exhaustiveness fact, not
// by a standalone pattern fact. The body-checker only produces pattern facts
// for identifier patterns in variable declarators, so match-arm patterns must
// not enter the requirement/production inventory at all. Sub-patterns of an
// EnumPattern (e.g. `v` in `Result::Ok(v)`) are also covered by the arm's
// exhaustiveness fact, so they are recognized here too.
bool isMatchArmPattern(const ast::Tree& tree, ast::NodeId node) {
  bool found = false;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if ((syntax.kind == ast::SyntaxKind::MatchArmStmt &&
         ast::NodeId(syntax.payload.words[ast::kMatchArmStmtPatternWord]) == node) ||
        (syntax.kind == ast::SyntaxKind::MatchArmExpr &&
         ast::NodeId(syntax.payload.words[ast::kMatchArmExprPatternWord]) == node)) {
      found = true;
    }
    if (syntax.kind == ast::SyntaxKind::EnumPattern) {
      const ast::NodeList args{syntax.payload.words[ast::kEnumPatternArgsFirstWord],
                               syntax.payload.words[ast::kEnumPatternArgsSizeWord]};
      if (tree.contains(args)) {
        for (size_t i = 0; i < args.size; ++i) {
          if (tree.list(args)[i] == node) { found = true; }
        }
      }
    }
  });
  return found;
}

bool isOwnerLocalPattern(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                         ast::NodeId node) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) continue;
    const auto& binding = site.get<binder::PatternBindingSite>();
    if (!tree.contains(binding.introducer)) { continue; }
    // A for-in pattern binding (`x` in `for (let x in [..])`) has the
    // ForInStatement as its introducer, not a VariableDeclarator. The pattern
    // is the ForInStatement's binding child.
    if (tree.node(binding.introducer).kind == ast::SyntaxKind::ForInStatement) {
      const auto& forIn = tree.node(binding.introducer);
      const ast::NodeId forInPattern(forIn.payload.words[ast::kForInStatementBindingWord]);
      if (forInPattern != node) continue;
    } else if (tree.node(binding.introducer).kind == ast::SyntaxKind::VariableDeclarator) {
      const auto& declarator = tree.node(binding.introducer);
      const ast::NodeId pattern(declarator.payload.words[ast::kVariableDeclaratorPatternWord]);
      if (pattern == node) {
        // Direct pattern match -- fall through to the body check.
      } else if (tree.contains(pattern) &&
                 tree.node(pattern).kind == ast::SyntaxKind::TuplePattern) {
        // A tuple-destructure sub-pattern (IdentifierPattern inside the
        // TuplePattern) is also an owner-local pattern.
        const auto& tuplePattern = tree.node(pattern);
        const ast::NodeList subPatterns{tuplePattern.payload.words[ast::kTuplePatternPatsFirstWord],
                                        tuplePattern.payload.words[ast::kTuplePatternPatsSizeWord]};
        if (!tree.contains(subPatterns)) continue;
        bool found = false;
        for (const auto sub : tree.list(subPatterns)) {
          if (sub == node) {
            found = true;
            break;
          }
        }
        if (!found) continue;
      } else {
        continue;
      }
    } else {
      continue;
    }
    for (const auto& definition : boundModule.definitions().definitions()) {
      // An owner local may be declared inside a function, method, constructor,
      // or destructor body. The later HIR gate drains every non-admitted body
      // per definition (ZOM4099), so accepting the pattern here only removes a
      // spurious fact requirement; it does not admit the body to lowering.
      const bool isFunction = definition.record.kind() == identity::DefinitionKind::Function &&
                              tree.contains(definition.node) &&
                              tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl;
      const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method &&
                            tree.contains(definition.node) &&
                            tree.node(definition.node).kind == ast::SyntaxKind::MethodDecl;
      const bool isConstructor =
          definition.record.kind() == identity::DefinitionKind::Constructor &&
          tree.contains(definition.node) &&
          tree.node(definition.node).kind == ast::SyntaxKind::ConstructorDecl;
      const bool isDestructor = definition.record.kind() == identity::DefinitionKind::Destructor &&
                                tree.contains(definition.node) &&
                                tree.node(definition.node).kind == ast::SyntaxKind::DestructorDecl;
      if (!isFunction && !isMethod && !isConstructor && !isDestructor) continue;
      const auto bodyWord = isFunction      ? ast::kFunctionDeclBodyWord
                            : isMethod      ? ast::kMethodDeclBodyWord
                            : isConstructor ? ast::kConstructorDeclBodyWord
                                            : ast::kDestructorDeclBodyWord;
      const ast::NodeId body(tree.node(definition.node).payload.words[bodyWord]);
      if (tree.contains(body) && subtreeContains(tree, body, node)) { return true; }
    }
  }
  return false;
}

/// \brief True for a definition kind that owns an executable body.
bool ownsExecutableBody(identity::DefinitionKind kind) noexcept {
  switch (kind) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
    case identity::DefinitionKind::Closure:
      return true;
    default:
      return false;
  }
}

/// \brief Returns the innermost body-owning definition whose subtree contains
/// `node`.
///
/// Depth is the definition's owner-chain length, so the deepest match wins. Two
/// distinct definitions at the same depth would make the owner ambiguous, which
/// fails closed with none rather than guessing.
///
/// This admits every kind that owns a body, not just `Function`. A source
/// diagnostic needs an owner to build its recovery root, so restricting this to
/// `Function` silently disabled every owner-scoped diagnostic inside a method,
/// constructor, or destructor -- the refusal fell through to the invariant rail
/// with a fully diagnosed user error already in hand.
zc::Maybe<identity::DefId> enclosingBodyOwner(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  zc::Maybe<identity::DefId> result;
  size_t bestDepth = 0;
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (!ownsExecutableBody(definition.record.kind()) ||
        !subtreeContains(tree, definition.node, node)) {
      continue;
    }
    const size_t depth = definition.record.owners().size();
    if (result == zc::none || depth > bestDepth) {
      result = definition.definition;
      bestDepth = depth;
    } else if (depth == bestDepth) {
      return zc::none;
    }
  }
  return result;
}

/// \brief True when the binder attached an executable owner body to the
/// definition. A bodyless interface requirement method has none.
///
/// Mirrors hir::detail::hasExecutableBody; the checker cannot depend on the HIR
/// internal header, so the owner-body walk is duplicated here.
bool hasExecutableOwnerBody(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                            const binder::MaterializedDefinitionInventoryEntry& definition) {
  for (const auto& body : boundModule.definitions().ownerBodies()) {
    const auto& owner = body.owner().owner();
    if (owner.kind() == binder::StableBodyOwnerKind::Definition) {
      ZC_IF_SOME(key, owner.definitionKey()) {
        if (key == definition.key) { return true; }
      }
      continue;
    }
    if (definition.record.owners().size() == 0) { return true; }
  }
  return false;
}

/// \brief True when a method definition is a concrete method with a body
/// supplied by a standalone `impl Interface for Type` block (an Implementation
/// stable owner). Interface requirement declarations are not impl-owned;
/// inherent struct/class methods are owned by their nominal, not by an impl.
bool providedByImplWithBody(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                            const binder::MaterializedDefinitionInventoryEntry& definition) {
  if (definition.record.kind() != identity::DefinitionKind::Method ||
      !hasExecutableOwnerBody(boundModule, definition)) {
    return false;
  }
  for (const auto& owner : definition.record.owners()) {
    if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) { return true; }
  }
  return false;
}

/// \brief True when an impl method's signature declares a shared or mutable
/// borrowed receiver with no raises or ABI suffix. Mirrors the HIR builder's
/// `methodReceiverIsBorrowed` admission predicate so the two gates agree.
bool implMethodReceiverIsBorrowed(const BodyCheckingInput& input, identity::DefId method) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != method) { continue; }
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) { return false; }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.receiver == zc::none || callable.raises != zc::none || callable.abi != zc::none) {
      return false;
    }
    const auto mode = ZC_ASSERT_NONNULL(callable.receiver).mode;
    return mode == signature::ReceiverMode::Shared || mode == signature::ReceiverMode::Mutable;
  }
  return false;
}

zc::Maybe<identity::DefId> returnValueOwner(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, ast::NodeId value) {
  const auto& tree = boundModule.tree();
  bool isReturnValue = false;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::ReturnStmt &&
        ast::NodeId(syntax.payload.words[ast::kReturnStmtValueWord]) == value) {
      isReturnValue = true;
    }
  });
  if (!isReturnValue) return zc::none;

  return enclosingBodyOwner(boundModule, value);
}

zc::Maybe<identity::SemanticTypeId> callableSuccess(const signature::VerifiedSignatureFacts& facts,
                                                    identity::DefId callable) {
  zc::Maybe<identity::SemanticTypeId> result;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != callable) continue;
    if (result != zc::none ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    result = semanticSignature.payload.variant().get<signature::CallableSignature>().success;
  }
  return result;
}

zc::Maybe<identity::SemanticTypeId> callableRaises(const signature::VerifiedSignatureFacts& facts,
                                                   identity::DefId callable) {
  zc::Maybe<identity::SemanticTypeId> result;
  bool found = false;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != callable) continue;
    if (found || !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    found = true;
    result = semanticSignature.payload.variant().get<signature::CallableSignature>().raises;
  }
  return result;
}

/// \brief Returns the intrinsic role declared on a callable definition, or
/// none when the definition is not an intrinsic or its signature is not
/// uniquely resolvable. Role identity, not spelling, selects task facts.
zc::Maybe<ast::CoreIntrinsicRole> callableIntrinsicRole(
    const signature::VerifiedSignatureFacts& facts, identity::DefId callable) {
  zc::Maybe<ast::CoreIntrinsicRole> result;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != callable) continue;
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) return zc::none;
    const auto& intrinsic =
        semanticSignature.payload.variant().get<signature::CallableSignature>().intrinsic;
    if (intrinsic == zc::none) return zc::none;
    if (result != zc::none) return zc::none;
    result = ZC_ASSERT_NONNULL(intrinsic).role;
  }
  return result;
}

/// \brief Resolves the canonical handle type returned by the session-registered
/// task_spawn intrinsic, or none when the role is unoccupied. An unannotated
/// keyword spawn binding (`let h = spawn f(a);`) has no declared annotation,
/// and the non-exported intrinsic is absent from the importer's signature
/// view, so the ground success type (`Task<i64>` under the current role
/// contract) recorded on the registry at occupation time is the only
/// canonical source for the handle node type.
zc::Maybe<identity::SemanticTypeId> taskSpawnIntrinsicHandleType(const BodyCheckingInput& input) {
  if (input.intrinsicRoleRegistry == nullptr) { return zc::none; }
  return input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
}

/// \brief Constructs the canonical error-union type `success | raises` for a
/// raising call. Flattens nested unions, sorts alternatives by their canonical
/// key encoding, and deduplicates. Returns none when canonicalization fails.
zc::Maybe<identity::SemanticTypeId> canonicalErrorUnionType(const BodyCheckingInput& input,
                                                            identity::SemanticTypeId success,
                                                            identity::SemanticTypeId raises) {
  zc::Vector<identity::SemanticTypeId> flat;
  auto appendFlat = [&](identity::SemanticTypeId id) {
    auto lookup = input.semanticTypes.get(id);
    if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (data.is<type::semantic::UnionTypeData>()) {
      for (const auto alternative : data.get<type::semantic::UnionTypeData>().alternatives) {
        flat.add(alternative);
      }
    } else {
      flat.add(id);
    }
    return true;
  };
  if (!appendFlat(success) || !appendFlat(raises)) return zc::none;
  // Deduplicate by semantic type id before sorting.
  zc::Vector<identity::SemanticTypeId> unique;
  for (const auto id : flat) {
    bool duplicate = false;
    for (const auto existing : unique) {
      if (existing == id) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) unique.add(id);
  }
  if (unique.size() < 2) return zc::none;
  // Sort by canonical key encoding so the union is in canonical order.
  zc::Vector<zc::Array<uint8_t>> keys;
  for (const auto id : unique) {
    auto lookup = input.semanticTypes.get(id);
    if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
    auto bytesPtr = lookup.get<type::SemanticTypeLookup>().key().bytes();
    auto bytes = zc::heapArray<uint8_t>(bytesPtr.size());
    for (size_t k = 0; k < bytesPtr.size(); ++k) bytes[k] = bytesPtr[k];
    keys.add(zc::mv(bytes));
  }
  // Insertion sort by key bytes in ascending order. The canonical union
  // encoding requires strictly ascending alternatives (encodeSet rejects
  // anything else), so the comparison must place the smaller key first.
  for (size_t i = 1; i < unique.size(); ++i) {
    for (size_t j = i; j > 0; --j) {
      const auto& prev = keys[j - 1];
      const auto& cur = keys[j];
      bool greater = false;
      const size_t minSize = prev.size() < cur.size() ? prev.size() : cur.size();
      for (size_t k = 0; k < minSize; ++k) {
        if (prev[k] > cur[k]) {
          greater = true;
          break;
        }
        if (prev[k] < cur[k]) break;
      }
      if (!greater && prev.size() > cur.size()) greater = true;
      if (!greater && prev.size() < cur.size()) greater = false;
      if (!greater && prev.size() == cur.size()) {
        bool equal = true;
        for (size_t k = 0; k < minSize; ++k) {
          if (prev[k] != cur[k]) {
            equal = false;
            break;
          }
        }
        if (equal) greater = false;
      }
      if (!greater) break;
      auto tmpId = unique[j - 1];
      unique[j - 1] = unique[j];
      unique[j] = tmpId;
      auto tmpKey = zc::mv(keys[j - 1]);
      keys[j - 1] = zc::mv(keys[j]);
      keys[j] = zc::mv(tmpKey);
    }
  }
  zc::Vector<identity::SemanticTypeId> sortedAlternatives;
  for (const auto id : unique) sortedAlternatives.add(id);
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(sortedAlternatives)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief True when the residual type is accepted by the enclosing raises
/// type: either identical, or the enclosing raises is a union containing the
/// residual as an alternative.
bool residualAcceptedByRaises(const BodyCheckingInput& input, identity::SemanticTypeId residual,
                              identity::SemanticTypeId enclosingRaises) {
  if (residual == enclosingRaises) return true;
  auto lookup = input.semanticTypes.get(enclosingRaises);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::UnionTypeData>()) return false;
  for (const auto alternative : data.get<type::semantic::UnionTypeData>().alternatives) {
    if (alternative == residual) return true;
  }
  return false;
}

zc::Maybe<identity::SemanticTypeId> valueType(const signature::VerifiedSignatureFacts& facts,
                                              identity::DefId definition) {
  zc::Maybe<identity::SemanticTypeId> result;
  for (const auto& semanticSignature : facts.signatures()) {
    if (semanticSignature.definition != definition) continue;
    if (result != zc::none ||
        !semanticSignature.payload.variant().is<signature::ValueSignature>()) {
      return zc::none;
    }
    result = semanticSignature.payload.variant().get<signature::ValueSignature>().type;
  }
  return result;
}

zc::Maybe<identity::DefId> resolvedDefinition(const binder::ImmutableBindingMetadata& bindings,
                                              ast::NodeId node) {
  zc::Maybe<identity::DefId> result;
  for (const auto& resolution : bindings.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::DefinitionBindingTarget>() || result != zc::none) { return zc::none; }
    result = target.get<binder::DefinitionBindingTarget>().definition;
  }
  return result;
}

zc::Maybe<binder::OwnerLocalBindingId> resolvedOwnerLocal(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node) {
  zc::Maybe<binder::OwnerLocalBindingId> result;
  for (const auto& resolution : bindings.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::OwnerLocalBindingTarget>() || result != zc::none) { return zc::none; }
    result = target.get<binder::OwnerLocalBindingTarget>().binding;
  }
  return result;
}

zc::Maybe<identity::CallableParameterId> resolvedCallableParameter(
    const binder::ImmutableBindingMetadata& bindings, ast::NodeId node) {
  zc::Maybe<identity::CallableParameterId> result;
  for (const auto& resolution : bindings.nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (!target.is<binder::CallableParameterBindingTarget>() || result != zc::none) {
      return zc::none;
    }
    result = target.get<binder::CallableParameterBindingTarget>().parameter;
  }
  return result;
}

zc::Maybe<ast::NodeId> ownerLocalInitializer(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    binder::OwnerLocalBindingId binding) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding) continue;
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) { return zc::none; }
    const auto& pattern = site.get<binder::PatternBindingSite>();
    if (!tree.contains(pattern.introducer) ||
        tree.node(pattern.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return zc::none;
    }
    const ast::NodeId initializer(
        tree.node(pattern.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
    if (!tree.contains(initializer)) return zc::none;
    return initializer;
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> ownerLocalInitializerDeclaredType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId initializer, const cross_module::ImportedSignatureView* importedSignatures);

/// \brief Structurally derives the result type of a primitive-binary
/// initializer for an unannotated local, without reading any node-type fact.
///
/// A reference operand contributes its parameter annotation or earlier-local
/// type (which recursively follows another unannotated initializer chain); a
/// comparison yields bool and an arithmetic or bitwise operation yields the
/// operand type. Defined after the operator and primitive-kind helpers below.
zc::Maybe<identity::SemanticTypeId> unannotatedBinaryInitializerType(
    const BodyCheckingInput& input, ast::NodeId binary,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes, unsigned depth);

/// \brief Resolves the success type of a role-registered task-join method-call
/// initializer without reading any node-type fact. Defined after
/// concreteMethodCallShape; the method-call production arm recomputes and
/// verifies the same success type independently. Every other method-call
/// initializer returns none, preserving its existing capability-drain stage.
zc::Maybe<identity::SemanticTypeId> taskJoinInitializerType(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

/// \brief Resolves the type a scope expression produces without reading the
/// scope's own node-type fact. Defined after ownerLocalReferenceType because it
/// recurses through it for an identifier-valued scope.
zc::Maybe<identity::SemanticTypeId> scopeValueType(
    const BodyCheckingInput& input, ast::NodeId scopeNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes);

zc::Maybe<identity::SemanticTypeId> ownerLocalReferenceType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), node);
  if (binding == zc::none) return zc::none;
  ZC_IF_SOME(value, binding) {
    const auto initializer = ownerLocalInitializer(input.boundModule, value);
    const auto& tree = input.boundModule.tree();
    ZC_IF_SOME(initializerNode, initializer) {
      // An annotated owner local binds to its declared annotation type. The
      // definition-type production independently verifies the initializer
      // meets that annotation (a concrete-to-dyn erasure coerces at the
      // initializer site), so every later reference must see the bound
      // annotation rather than the initializer's raw type. Reading the
      // initializer node type here would let a reference to an erased
      // `let a: dyn I = c` flow as the concrete type, fabricating a second
      // erasure or accepting an unsound dyn-to-concrete move.
      auto declared = ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                        input.semanticTypes, initializerNode,
                                                        &input.importedSignatures);
      if (declared != zc::none) { return declared; }
      // A tuple-destructure sub-binding (`let (a, b) = (e0, e1);`) has the
      // tuple literal as its initializer, but the sub-binding's type is the
      // element type at the corresponding index, not the tuple type. The
      // pattern path `[0, index]` (0 = tuple element domain) carries the
      // element index.
      if (tree.contains(initializerNode) &&
          tree.node(initializerNode).kind == ast::SyntaxKind::TupleLiteral) {
        for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
          if (local.binding != value || !local.site.value().is<binder::PatternBindingSite>()) {
            continue;
          }
          const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
          if (patternSite.patternPath.size() >= 2 && patternSite.patternPath[0] == 0) {
            const uint32_t elementIndex = patternSite.patternPath[1];
            const auto& tupleLiteral = tree.node(initializerNode);
            const ast::NodeList elems{tupleLiteral.payload.words[ast::kTupleLiteralElemsFirstWord],
                                      tupleLiteral.payload.words[ast::kTupleLiteralElemsSizeWord]};
            if (tree.contains(elems) && elementIndex < elems.size) {
              const auto element = tree.list(elems)[elementIndex];
              for (const auto& entry : nodeTypes) {
                if (entry.key == element) return entry.value;
              }
            }
          }
        }
      }
      for (const auto& entry : nodeTypes) {
        if (entry.key == initializerNode) { return entry.value; }
      }
      // The initializer's node type is not yet produced. A primitive-binary
      // initializer is typed one stage after a bare identifier reference. An
      // annotated binding was resolved from its annotation above; for an
      // unannotated binding derive the binary's result structurally from its
      // operand leaves, so an earlier reference resolves before the binary's own
      // node-type fact exists. The binary production independently recomputes
      // and verifies the same result type, so the two agree.
      if (tree.contains(initializerNode) &&
          tree.node(initializerNode).kind == ast::SyntaxKind::BinaryExpr) {
        return unannotatedBinaryInitializerType(input, initializerNode, nodeTypes, 0);
      }
      // A scope initializer's local has the type the scope produces, which the
      // scope's own production arm resolves the same way.
      if (tree.contains(initializerNode) &&
          tree.node(initializerNode).kind == ast::SyntaxKind::ScopeExpression) {
        return scopeValueType(input, initializerNode, nodeTypes);
      }
      // A concrete method-call initializer (`let a = receiver.method(..)`)
      // produces its NodeType fact at the method-call production stage, which
      // runs after the deferred identifier-reference stage. The role-registered
      // task-join method needs the structural fallback because its answer local
      // is read by the trailing return before that stage; the method-call
      // production arm independently recomputes and verifies the same success
      // type. Ordinary method-call initializers deliberately keep the existing
      // stage ordering so their capability drain stays projected at the call
      // expression rather than moving to the function definition.
      if (tree.contains(initializerNode) &&
          tree.node(initializerNode).kind == ast::SyntaxKind::CallExpression) {
        auto joinType = taskJoinInitializerType(input, initializerNode, nodeTypes);
        if (joinType != zc::none) { return joinType; }
      }
      return zc::none;
    }
    // RFC 0057 slice 1b: a closure parameter has no initializer; the binder
    // materializes it on the owner-local rail with a DeclarationDefinitionSite
    // at the FunctionParameterDecl. Its reference type is the parameter's
    // closed source annotation.
    for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != value || !local.site.value().is<binder::DeclarationDefinitionSite>()) {
        continue;
      }
      const auto parameterNode = local.site.value().get<binder::DeclarationDefinitionSite>().node;
      if (!tree.contains(parameterNode) ||
          tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
        continue;
      }
      const ast::NodeId annotation(
          tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclTyWord]);
      if (!tree.contains(annotation)) return zc::none;
      return probeSourceType(input.boundModule, input.identities, input.semanticTypes, annotation,
                             &input.importedSignatures);
    }
    for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != value || !local.site.value().is<binder::PatternBindingSite>()) {
        continue;
      }
      const auto& site = local.site.value().get<binder::PatternBindingSite>();
      if (!tree.contains(site.introducer)) { return zc::none; }
      // A match-arm pattern binding (e.g., `v` in `when Result::Ok(v)`) has no
      // initializer or annotation; its type is the variant payload type
      // produced as a NodeType fact on the IdentifierPattern node by the
      // exhaustiveness pass.
      if (tree.node(site.introducer).kind == ast::SyntaxKind::MatchArmStmt ||
          tree.node(site.introducer).kind == ast::SyntaxKind::MatchArmExpr) {
        for (const auto& entry : nodeTypes) {
          if (entry.key == local.node) return entry.value;
        }
        return zc::none;
      }
      // A for-in pattern binding (`x` in `for (let x in [..])`) has no
      // initializer; its type is the array element type. The first element's
      // NodeType fact is produced by the IntLiteral production site before
      // the body references are resolved (schema preorder).
      if (tree.node(site.introducer).kind == ast::SyntaxKind::ForInStatement) {
        const auto& forIn = tree.node(site.introducer);
        const ast::NodeId collection(forIn.payload.words[ast::kForInStatementExpressionWord]);
        if (tree.contains(collection) &&
            tree.node(collection).kind == ast::SyntaxKind::ArrayLiteral) {
          const auto& arrayLit = tree.node(collection);
          const ast::NodeList elems{arrayLit.payload.words[ast::kArrayLiteralElemsFirstWord],
                                    arrayLit.payload.words[ast::kArrayLiteralElemsSizeWord]};
          if (tree.contains(elems) && elems.size > 0) {
            const auto firstElem = tree.list(elems)[0];
            for (const auto& entry : nodeTypes) {
              if (entry.key == firstElem) return entry.value;
            }
          }
        }
        return zc::none;
      }
      if (tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        return zc::none;
      }
      const ast::NodeId annotation(
          tree.node(site.introducer).payload.words[ast::kVariableDeclaratorTyWord]);
      if (!tree.contains(annotation)) return zc::none;
      return probeSourceType(input.boundModule, input.identities, input.semanticTypes, annotation,
                             &input.importedSignatures);
    }
  }
  return zc::none;
}

/// \brief Resolves the type a scope expression produces without reading the
/// scope's own node-type fact: unit when the block has no trailing expression,
/// otherwise the trailing expression's type. The tail's own site may run after
/// the scope, so a missing fact is resolved structurally from the same leaves
/// the reference and binary productions use; those productions independently
/// recompute and verify the same type, so the two agree. Returns none when the
/// trailing expression's type cannot be resolved at all, which leaves the
/// consumer unproduced and drains at the capability boundary rather than
/// silently typing the scope as unit.
zc::Maybe<identity::SemanticTypeId> scopeValueType(
    const BodyCheckingInput& input, ast::NodeId scopeNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(scopeNode) || tree.node(scopeNode).kind != ast::SyntaxKind::ScopeExpression) {
    return zc::none;
  }
  const ast::NodeId body(tree.node(scopeNode).payload.words[ast::kScopeExpressionBodyWord]);
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::BlockStmt) return zc::none;
  const auto& block = tree.node(body);
  const ast::NodeList statements{block.payload.words[ast::kBlockStmtStmtsFirstWord],
                                 block.payload.words[ast::kBlockStmtStmtsSizeWord]};
  ast::NodeId tailExpression;
  if (tree.contains(statements) && statements.size != 0) {
    ast::NodeId tailItem = tree.list(statements)[statements.size - 1];
    if (tree.contains(tailItem) && tree.node(tailItem).kind == ast::SyntaxKind::StatementListItem) {
      tailItem = ast::NodeId(tree.node(tailItem).payload.words[ast::kStatementListItemItemWord]);
    }
    if (tree.contains(tailItem) &&
        tree.node(tailItem).kind == ast::SyntaxKind::ExpressionStatement) {
      tailExpression =
          ast::NodeId(tree.node(tailItem).payload.words[ast::kExpressionStatementExpressionWord]);
    }
  }
  // A trailing assignment (`scope { acc = 1; }`) is a statement whose value is
  // discarded, so the block produces unit rather than the assignment's type.
  if (tree.contains(tailExpression) &&
      tree.node(tailExpression).kind == ast::SyntaxKind::AssignmentExpr) {
    tailExpression = ast::NodeId();
  }
  if (!tree.contains(tailExpression)) {
    // A block with no trailing expression produces unit.
    auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Unit}));
    if (admitted.is<identity::IdentityInvariant>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(admitted.get<type::semantic::CanonicalTypeData>()));
    if (interned.is<identity::IdentityInvariant>()) { return zc::none; }
    return interned.get<type::SemanticTypeInterned>().id;
  }
  for (const auto& entry : nodeTypes) {
    if (entry.key == tailExpression) return entry.value;
  }
  if (tree.node(tailExpression).kind == ast::SyntaxKind::IdentExpr) {
    return ownerLocalReferenceType(input, tailExpression, nodeTypes);
  }
  if (tree.node(tailExpression).kind == ast::SyntaxKind::BinaryExpr) {
    return unannotatedBinaryInitializerType(input, tailExpression, nodeTypes, 0);
  }
  return zc::none;
}

bool dependsOnStructuredLocalInitializer(const BodyCheckingInput& input, ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  zc::Vector<ast::NodeId> visited;
  ast::NodeId current = node;
  while (true) {
    const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), current);
    if (binding == zc::none) return false;
    binder::OwnerLocalBindingId bindingValue;
    ZC_IF_SOME(value, binding) { bindingValue = value; }
    const auto initializer = ownerLocalInitializer(input.boundModule, bindingValue);
    if (initializer == zc::none) return false;
    ast::NodeId initializerNode;
    ZC_IF_SOME(value, initializer) { initializerNode = value; }
    if (!tree.contains(initializerNode)) return false;
    if (tree.node(initializerNode).kind == ast::SyntaxKind::StructLiteralExpr ||
        tree.node(initializerNode).kind == ast::SyntaxKind::ArrayLiteral ||
        tree.node(initializerNode).kind == ast::SyntaxKind::TupleLiteral) {
      return true;
    }
    if (tree.node(initializerNode).kind != ast::SyntaxKind::IdentExpr) return false;
    for (const auto seen : visited) {
      if (seen == initializerNode) return false;
    }
    visited.add(initializerNode);
    current = initializerNode;
  }
}

bool dependsOnDirectCallLocalInitializer(const BodyCheckingInput& input, ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  zc::Vector<ast::NodeId> visited;
  ast::NodeId current = node;
  while (true) {
    const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), current);
    if (binding == zc::none) return false;
    binder::OwnerLocalBindingId bindingValue;
    ZC_IF_SOME(value, binding) { bindingValue = value; }
    const auto initializer = ownerLocalInitializer(input.boundModule, bindingValue);
    if (initializer == zc::none) return false;
    ast::NodeId initializerNode;
    ZC_IF_SOME(value, initializer) { initializerNode = value; }
    if (!tree.contains(initializerNode)) return false;
    if (tree.node(initializerNode).kind == ast::SyntaxKind::CallExpression) { return true; }
    // A copy of a call-initialized local (`let x = f(); let v = x;`) depends on
    // the same later stage, so the chain is followed rather than stopping at the
    // first non-call initializer.
    if (tree.node(initializerNode).kind != ast::SyntaxKind::IdentExpr) return false;
    for (const auto seen : visited) {
      if (seen == initializerNode) return false;
    }
    visited.add(initializerNode);
    current = initializerNode;
  }
}

// Returns true when `node` is an IdentifierReference whose binding's
// initializer is a conditional or match expression.  These initializers
// produce their NodeType fact in stage 1, so the referencing site must be
// deferred to stage 2 alongside structured and call initializers.
bool dependsOnTernaryLocalInitializer(const BodyCheckingInput& input, ast::NodeId node) {
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), node);
  if (binding == zc::none) return false;
  ZC_IF_SOME(value, binding) {
    auto initializer = ownerLocalInitializer(input.boundModule, value);
    ZC_IF_SOME(initializerNode, initializer) {
      const auto& tree = input.boundModule.tree();
      if (!tree.contains(initializerNode)) return false;
      const auto kind = tree.node(initializerNode).kind;
      return kind == ast::SyntaxKind::ConditionalExpr || kind == ast::SyntaxKind::MatchExpr;
    }
  }
  return false;
}

// Returns the declared (annotation) type of the owner local whose declarator
// initializer is `initializer`, or none when the node is not an owner-local
// initializer or the declarator carries no closed type annotation. Used to
// enforce that a primitive-binary initializer's result type matches the local's
// annotation.
// Whether a node is the initializer of an owner-local binding that carries a
// closed type annotation (`let x: T = <expr>;`). That annotation anchors the
// operand type of a primitive binary, so the binary rail already emits it; an
// unannotated initializer has no anchor and a literal-vs-literal binary there
// must fold to a constant instead.
bool isAnnotatedOwnerLocalInitializer(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    ast::NodeId initializer) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (!local.site.value().is<binder::PatternBindingSite>()) continue;
    const auto& site = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer) ||
        tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const auto& declarator = tree.node(site.introducer);
    if (ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]) != initializer) {
      continue;
    }
    return tree.contains(ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorTyWord]));
  }
  return false;
}

zc::Maybe<identity::SemanticTypeId> ownerLocalInitializerDeclaredType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId initializer, const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (!local.site.value().is<binder::PatternBindingSite>()) continue;
    const auto& site = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer) ||
        tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const auto& declarator = tree.node(site.introducer);
    if (ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]) != initializer) {
      continue;
    }
    const ast::NodeId annotation(declarator.payload.words[ast::kVariableDeclaratorTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
  }
  return zc::none;
}

// A selected concrete-to-dyn erasure at one annotated initializer site. The
// slice admits only a non-generic nominal concrete type erased to a bare
// object-safe principal interface with matching associated bindings and no
// marker or additional-interface requirements.
struct DynErasePlan final {
  identity::DefId interface;
  identity::ImplId impl;
  zc::Vector<checked::AssociatedTypeBindingData> bindings;
};

// Reads the existential payload of `type` when it is in the erasable slice
// shape, or none for every other type form.
zc::Maybe<const type::semantic::ExistentialTypeData&> erasableExistentialType(
    type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::ExistentialTypeData>()) { return zc::none; }
  const auto& existential = data.get<type::semantic::ExistentialTypeData>();
  if (!existential.principal.arguments.empty() || existential.additionalInterfaces.size() != 0 ||
      existential.markers.size() != 0) {
    return zc::none;
  }
  return existential;
}

// Resolves the return type annotation of a function definition, or none when
// the definition is not a function declaration with a return annotation.
zc::Maybe<identity::SemanticTypeId> functionReturnType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    identity::DefId function, const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  zc::Maybe<ast::NodeId> functionNode;
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (definition.definition == function) {
      functionNode = definition.node;
      break;
    }
  }
  if (functionNode == zc::none || !tree.contains(ZC_ASSERT_NONNULL(functionNode)) ||
      tree.node(ZC_ASSERT_NONNULL(functionNode)).kind != ast::SyntaxKind::FunctionDecl) {
    return zc::none;
  }
  const ast::NodeId returnAnnotation(
      tree.node(ZC_ASSERT_NONNULL(functionNode)).payload.words[ast::kFunctionDeclRetTyWord]);
  if (!tree.contains(returnAnnotation)) { return zc::none; }
  return probeSourceType(boundModule, identities, semanticTypes, returnAnnotation,
                         importedSignatures);
}

// Resolves the return type of a direct call's callee, or none when the callee
// is not a resolvable function declaration.
zc::Maybe<identity::SemanticTypeId> directCallReturnType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId callNode, const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const ast::NodeId callee(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto callable = resolvedDefinition(boundModule.bindings(), callee);
  if (callable == zc::none) { return zc::none; }
  return functionReturnType(boundModule, identities, semanticTypes, ZC_ASSERT_NONNULL(callable),
                            importedSignatures);
}

// Statically decides whether an identifier initializer already carries the
// declared erasable existential, making the assignment an identity copy that
// needs no DynErase. It mirrors the producer's identifier type resolution
// without depending on facts produced later, reading every terminal type from
// its closed source annotation (the same resolver that produces `declared`,
// so equal annotations intern to equal type ids):
//   - a callable parameter contributes its parameter annotation;
//   - an annotated owner local contributes its annotation;
//   - an unannotated local transparently follows its initializer chain (a bare
//     reference or a direct call returning the declared type).
// Returns true only on a proven same-existential source; every unprovable
// shape is treated as a potential erasure so the requirement never under-counts
// a coercion the producer actually records.
bool isIdentityExistentialInitializer(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId node, identity::SemanticTypeId declared, unsigned depth,
    const cross_module::ImportedSignatureView* importedSignatures) {
  constexpr unsigned kMaxChainDepth = 64;
  if (depth > kMaxChainDepth) { return false; }
  const auto& tree = boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::IdentExpr) { return false; }

  // Callable parameter terminal: read the parameter declaration annotation.
  auto parameter = resolvedCallableParameter(boundModule.bindings(), node);
  if (parameter != zc::none) {
    ZC_IF_SOME(handle, parameter) {
      for (const auto& entry : boundModule.definitions().callableParameters()) {
        if (entry.parameter != handle) { continue; }
        if (!tree.contains(entry.node) ||
            tree.node(entry.node).kind != ast::SyntaxKind::FunctionParameterDecl) {
          return false;
        }
        const ast::NodeId annotation(
            tree.node(entry.node).payload.words[ast::kFunctionParameterDeclTyWord]);
        if (!tree.contains(annotation)) { return false; }
        auto parameterType =
            probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
        return parameterType != zc::none && ZC_ASSERT_NONNULL(parameterType) == declared;
      }
    }
    return false;
  }

  // Owner-local terminal: an annotated local contributes its annotation; an
  // unannotated one is transparent and the chain continues through its
  // initializer.
  auto binding = resolvedOwnerLocal(boundModule.bindings(), node);
  if (binding == zc::none) { return false; }
  ZC_IF_SOME(ownerLocal, binding) {
    const auto initializer = ownerLocalInitializer(boundModule, ownerLocal);
    if (initializer == zc::none) { return false; }
    const ast::NodeId initializerNode = ZC_ASSERT_NONNULL(initializer);
    auto annotated = ownerLocalInitializerDeclaredType(boundModule, identities, semanticTypes,
                                                       initializerNode, importedSignatures);
    if (annotated != zc::none) { return ZC_ASSERT_NONNULL(annotated) == declared; }
    if (!tree.contains(initializerNode)) { return false; }
    const auto& initializerSyntax = tree.node(initializerNode);
    if (initializerSyntax.kind == ast::SyntaxKind::IdentExpr) {
      return isIdentityExistentialInitializer(boundModule, identities, semanticTypes,
                                              initializerNode, declared, depth + 1,
                                              importedSignatures);
    }
    if (initializerSyntax.kind == ast::SyntaxKind::CallExpression) {
      auto returnType = directCallReturnType(boundModule, identities, semanticTypes,
                                             initializerNode, importedSignatures);
      return returnType != zc::none && ZC_ASSERT_NONNULL(returnType) == declared;
    }
  }
  return false;
}

// Statically decides whether a return expression already carries the enclosing
// function's erasable existential return type, making the return an identity
// copy that needs no DynErase. Reuses the identifier-chain identity test for
// identifier returns and extends it to direct call results.
bool isIdentityExistentialReturn(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    ast::NodeId node, identity::SemanticTypeId declared, unsigned depth,
    const cross_module::ImportedSignatureView* importedSignatures) {
  constexpr unsigned kMaxChainDepth = 64;
  if (depth > kMaxChainDepth) { return false; }
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) { return false; }
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::IdentExpr) {
    return isIdentityExistentialInitializer(boundModule, identities, semanticTypes, node, declared,
                                            depth, importedSignatures);
  }
  if (syntax.kind == ast::SyntaxKind::CallExpression) {
    auto returnType =
        directCallReturnType(boundModule, identities, semanticTypes, node, importedSignatures);
    return returnType != zc::none && ZC_ASSERT_NONNULL(returnType) == declared;
  }
  return false;
}

// Selects the unique non-generic impl that erases `concrete` to the
// existential's principal interface. Returns none when no impl applies; the
// frozen coherent view guarantees at most one impl for a concrete self type.
zc::Maybe<identity::ImplId> selectDynEraseImpl(
    const BodyCheckingInput& input, identity::SemanticTypeId concrete,
    const type::semantic::ExistentialTypeData& existential) {
  auto concreteLookup = input.semanticTypes.get(concrete);
  if (!concreteLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& concreteData = concreteLookup.get<type::SemanticTypeLookup>().data();
  // The concrete type must be a closed type, i.e. one with no type arguments to
  // substitute into the impl. A nominal with arguments is generic; a primitive
  // is closed by construction and reaches the impl-head match below like any
  // other closed self type.
  if (concreteData.is<type::semantic::NominalTypeData>()) {
    if (!concreteData.get<type::semantic::NominalTypeData>().arguments.empty()) return zc::none;
  } else if (!concreteData.is<type::semantic::PrimitiveTypeData>()) {
    return zc::none;
  }
  zc::Maybe<identity::ImplId> selected;
  for (const auto& head : input.coherence.implHeads()) {
    if (head.selfType != concrete) { continue; }
    if (head.genericParameters.size() != 0) { continue; }
    if (signature::SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) !=
        existential.principal.definition) {
      continue;
    }
    bool bindingsMatch = head.associatedBindings.size() == existential.associatedBindings.size();
    if (bindingsMatch) {
      for (const auto& required : existential.associatedBindings) {
        bool found = false;
        for (const auto& provided : head.associatedBindings) {
          if (provided.associated == required.associated && provided.type == required.type) {
            found = true;
            break;
          }
        }
        if (!found) {
          bindingsMatch = false;
          break;
        }
      }
    }
    if (!bindingsMatch) { continue; }
    if (selected != zc::none) { return zc::none; }
    selected = head.impl;
  }
  return selected;
}

// True when coherence already has an impl of the existential's principal
// interface for the concrete nominal's definition, regardless of whether the
// concrete type or impl is generic. Used to tell a genuine missing obligation
// (no impl exists -> ZOM4018) apart from an impl that the non-generic erasure
// slice cannot lower yet (-> a semantics-unavailable diagnostic).
bool hasImplForErasureOutsideSlice(const BodyCheckingInput& input,
                                   identity::SemanticTypeId concrete,
                                   const type::semantic::ExistentialTypeData& existential) {
  auto concreteLookup = input.semanticTypes.get(concrete);
  if (!concreteLookup.is<type::SemanticTypeLookup>()) { return false; }
  const auto& concreteData = concreteLookup.get<type::SemanticTypeLookup>().data();
  // A nominal concrete type matches an impl whose self type names the same
  // definition, so a generic impl head (`impl<T> I for Box<T>`) still counts.
  // A primitive carries no definition and no arguments, so its head matches
  // only by exact identity.
  const bool concreteIsNominal = concreteData.is<type::semantic::NominalTypeData>();
  if (!concreteIsNominal && !concreteData.is<type::semantic::PrimitiveTypeData>()) { return false; }
  if (!concreteIsNominal) {
    for (const auto& head : input.coherence.implHeads()) {
      if (signature::SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) !=
          existential.principal.definition) {
        continue;
      }
      if (head.selfType == concrete) { return true; }
    }
    return false;
  }
  const auto concreteDefinition = concreteData.get<type::semantic::NominalTypeData>().definition;
  for (const auto& head : input.coherence.implHeads()) {
    if (signature::SignatureFactsCanonicalCodec::implPatternInterface(head.pattern) !=
        existential.principal.definition) {
      continue;
    }
    auto selfLookup = input.semanticTypes.get(head.selfType);
    if (!selfLookup.is<type::SemanticTypeLookup>()) { continue; }
    const auto& selfData = selfLookup.get<type::SemanticTypeLookup>().data();
    if (!selfData.is<type::semantic::NominalTypeData>()) { continue; }
    if (selfData.get<type::semantic::NominalTypeData>().definition == concreteDefinition) {
      return true;
    }
  }
  return false;
}

bool isMutableOwnerLocal(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                         ast::NodeId reference) {
  const auto binding = resolvedOwnerLocal(boundModule.bindings(), reference);
  if (binding == zc::none) return false;
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding || !local.site.value().is<binder::PatternBindingSite>()) {
      continue;
    }
    const auto& site = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(site.introducer) ||
        tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return false;
    }
    // A for-loop init local is implicitly mutable because the update clause
    // writes to it. Check whether the binding's introducer is inside a
    // ForStmt init slot before falling back to the LetStmt mutability.
    bool forLoopInit = false;
    ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
      if (syntax.kind != ast::SyntaxKind::ForStmt) return;
      const ast::NodeId init(syntax.payload.words[ast::kForStmtInitWord]);
      if (!tree.contains(init) || tree.node(init).kind != ast::SyntaxKind::LetStmt) return;
      const ast::NodeId declarations(tree.node(init).payload.words[ast::kLetStmtDeclarationsWord]);
      if (tree.contains(declarations) && subtreeContains(tree, declarations, site.introducer)) {
        forLoopInit = true;
      }
    });
    if (forLoopInit) return true;
    bool mutableDeclaration = false;
    ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
      if (syntax.kind != ast::SyntaxKind::LetStmt) return;
      const ast::NodeId declarations(syntax.payload.words[ast::kLetStmtDeclarationsWord]);
      if (!tree.contains(declarations) || !subtreeContains(tree, declarations, site.introducer)) {
        return;
      }
      mutableDeclaration =
          static_cast<ast::BindingDeclarationKind>(syntax.payload.words[ast::kLetStmtKindWord]) ==
          ast::BindingDeclarationKind::Mut;
    });
    return mutableDeclaration;
  }
  return false;
}

bool isScalarLiteral(ast::SyntaxKind kind) noexcept;
zc::Maybe<PrimitiveOperation> scalarComparisonOperation(ast::BinaryOperatorKind syntax);
zc::Maybe<PrimitiveOperation> scalarArithmeticOperation(ast::BinaryOperatorKind syntax);
template <typename Entry, typename Key>
zc::Maybe<const Entry&> factEntry(zc::ArrayPtr<Entry> entries, const Key& key);

// A compound assignment operator that desugars to a primitive binary write
// (`x += 1` -> `x = x + 1`). The ten arithmetic, remainder, bitwise, and
// shift compound operators are admitted; power, unsigned-shift, logical, and
// null-coalescing compound operators stay unsupported in this slice.
bool isAdmittedCompoundAssignment(ast::AssignmentOperatorKind op) noexcept {
  switch (op) {
    case ast::AssignmentOperatorKind::AddAssign:
    case ast::AssignmentOperatorKind::SubAssign:
    case ast::AssignmentOperatorKind::MulAssign:
    case ast::AssignmentOperatorKind::DivAssign:
    case ast::AssignmentOperatorKind::ModAssign:
    case ast::AssignmentOperatorKind::BitAndAssign:
    case ast::AssignmentOperatorKind::BitOrAssign:
    case ast::AssignmentOperatorKind::BitXorAssign:
    case ast::AssignmentOperatorKind::ShlAssign:
    case ast::AssignmentOperatorKind::ShrAssign:
      return true;
    default:
      return false;
  }
}

// Structural predicate for a plain local write without the mutability conjunct:
// the operator, identifier LHS, and scalar/reference/binary RHS shape. An
// initializer-less immutable (let) binding shares this shape; whether such a
// write is a first initialization or a rejected re-write is decided by the
// LocalWriteRegistry, not by this predicate.
bool isSimpleLocalWriteShape(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                             ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(assignment)) return false;
  const auto& syntax = tree.node(assignment);
  if (syntax.kind != ast::SyntaxKind::AssignmentExpr) return false;
  const auto writeOp =
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]);
  // A compound assignment (`x += 1`) desugars to a binary write
  // (`x = x + 1`); the target and value structural checks below are the
  // same as a plain write.
  const bool compoundWrite = isAdmittedCompoundAssignment(writeOp);
  if (writeOp != ast::AssignmentOperatorKind::Assign && !compoundWrite) { return false; }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value) ||
      tree.node(target).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  const auto valueKind = tree.node(value).kind;
  const bool scalar =
      valueKind == ast::SyntaxKind::NullLiteral || valueKind == ast::SyntaxKind::BoolLiteral ||
      valueKind == ast::SyntaxKind::IntLiteral || valueKind == ast::SyntaxKind::FloatLiteralExpr ||
      valueKind == ast::SyntaxKind::BigIntLiteral ||
      valueKind == ast::SyntaxKind::StringLiteralExpr ||
      valueKind == ast::SyntaxKind::UnitLiteral ||
      valueKind == ast::SyntaxKind::CharacterLiteralExpr ||
      valueKind == ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr;
  // A write value is a scalar literal, an identifier reference (a parameter or
  // an earlier local, resolved downstream and lowered to a copy/move place-use),
  // or a primitive binary operation whose operands each follow the same rule
  // (each a scalar literal, an identifier reference, or a one-level nested
  // binary with leaf operands and at least one identifier, with at least one
  // reference). Every form keeps the write's target-type fact intact. Operator
  // support is decided at the RHS binary's own production site; this structural
  // check only admits the write shape.
  const bool reference = valueKind == ast::SyntaxKind::IdentExpr;
  bool binary = false;
  // A compound assignment's RHS is the binary's second operand, not a nested
  // binary, so binary values stay plain-assignment-only.
  if (!compoundWrite && valueKind == ast::SyntaxKind::BinaryExpr) {
    const auto operation = static_cast<ast::BinaryOperatorKind>(
        tree.node(value).payload.words[ast::kBinaryExprOpWord]);
    if (scalarComparisonOperation(operation) != zc::none ||
        scalarArithmeticOperation(operation) != zc::none) {
      const ast::NodeId binaryLeft(tree.node(value).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId binaryRight(tree.node(value).payload.words[ast::kBinaryExprRhsWord]);
      if (tree.contains(binaryLeft) && tree.contains(binaryRight)) {
        auto isLeaf = [&](ast::NodeId operand) {
          return tree.node(operand).kind == ast::SyntaxKind::IdentExpr ||
                 isScalarLiteral(tree.node(operand).kind);
        };
        auto isNested = [&](ast::NodeId operand) {
          if (tree.node(operand).kind != ast::SyntaxKind::BinaryExpr) return false;
          const ast::NodeId innerLeft(tree.node(operand).payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId innerRight(tree.node(operand).payload.words[ast::kBinaryExprRhsWord]);
          if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return false;
          const bool innerLeftIdent = tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr;
          const bool innerRightIdent = tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr;
          return isLeaf(innerLeft) && isLeaf(innerRight) && (innerLeftIdent || innerRightIdent);
        };
        const bool leftIdent = tree.node(binaryLeft).kind == ast::SyntaxKind::IdentExpr;
        const bool rightIdent = tree.node(binaryRight).kind == ast::SyntaxKind::IdentExpr;
        const bool leftNested = isNested(binaryLeft);
        const bool rightNested = isNested(binaryRight);
        if (leftNested && rightNested) {
          binary = false;
        } else {
          const bool leftOk =
              leftIdent || isScalarLiteral(tree.node(binaryLeft).kind) || leftNested;
          const bool rightOk =
              rightIdent || isScalarLiteral(tree.node(binaryRight).kind) || rightNested;
          binary = leftOk && rightOk && (leftIdent || rightIdent || leftNested || rightNested);
        }
      }
    }
  }
  return scalar || reference || binary;
}

// A plain local write to a mutable owner local: the structural shape plus the
// existing mutability requirement. All current scalar-write call sites keep
// this behavior; an initializer-less let write is recognized separately by the
// LocalWriteRegistry.
bool isSimpleLocalWrite(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                        ast::NodeId assignment) {
  if (!isSimpleLocalWriteShape(boundModule, assignment)) return false;
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(assignment);
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  return isMutableOwnerLocal(boundModule, target);
}

// RFC 0055 slice 2: straight-line classification of writes to immutable
// (let) owner locals. The body checker emits no initialization state and no
// ZOM4093; this registry is a pure AST-structural pre-pass that distinguishes:
//   - FirstInitialization: the first plain Assign to an initializer-less let
//     whose RHS is a Copy integer/bool literal or a parameter (a value that
//     cannot name the target, so the uninitialized slot is never read);
//   - ImmutableReinit: a write to an already-initialized let, or any later
//     write on the same straight-line path (the second write is ZOM4024);
//   - NotClassified: a compound/self-read/binary first write to an
//     initializer-less let, which stays Unsupported and drains ZOM4099.
// Only direct statements of a function/method/destructor body block are
// scanned; a write nested in an if/loop/match/inner block is slice 3 and stays
// fail-closed.
enum class LocalWriteClass : uint8_t { NotClassified, FirstInitialization, ImmutableReinit };

struct LocalWriteEntry {
  ast::NodeId assignment;
  LocalWriteClass classification;
};

// A plain write to the diamond target inside an arm after that arm's first
// initialization. The write is immutable re-mutation (ZOM4024).
struct DiamondExtraWrite {
  identity::DefId owner;
  ast::NodeId assignment;
};

// A trailing read of the target after a bounded diamond one arm leaves
// uninitialized. The read is rejected as ZOM4093 with a ZOM4094 note at the
// binding.
struct DiamondUninitRead {
  identity::DefId owner;
  ast::NodeId read;
  ast::NodeId bindingName;
};

struct LocalWriteRegistry {
  zc::Vector<LocalWriteEntry> entries;
  zc::Vector<DiamondExtraWrite> diamondExtraWrites;
  zc::Vector<DiamondUninitRead> diamondUninitReads;

  LocalWriteClass classify(ast::NodeId assignment) const noexcept {
    for (const auto& entry : entries) {
      if (entry.assignment == assignment) return entry.classification;
    }
    return LocalWriteClass::NotClassified;
  }

  bool recognizes(ast::NodeId assignment) const noexcept {
    return classify(assignment) != LocalWriteClass::NotClassified;
  }
};

// True when a first write value is a Copy scalar literal (integer or bool) or
// a reference to a callable parameter. A self reference resolves to an owner
// local, never a parameter, so `v = v` is excluded; a binary or compound RHS
// is not a literal/parameter, so `v = v + 1` and `v += 1` are excluded.
bool eligibleLateInitValue(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                           const ast::Node& assignment) {
  const auto& tree = boundModule.tree();
  const auto writeOp = static_cast<ast::AssignmentOperatorKind>(
      assignment.payload.words[ast::kAssignmentExprOpWord]);
  if (writeOp != ast::AssignmentOperatorKind::Assign) return false;
  const ast::NodeId value(assignment.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(value)) return false;
  const auto valueKind = tree.node(value).kind;
  if (valueKind == ast::SyntaxKind::IntLiteral || valueKind == ast::SyntaxKind::BoolLiteral) {
    return true;
  }
  if (valueKind == ast::SyntaxKind::IdentExpr) {
    // A parameter copy is a sound first initialization. A self reference
    // (`v = v`) resolves to an owner local rather than a parameter, so it is
    // excluded here and drains as an unsupported uninitialized read.
    return resolvedCallableParameter(boundModule.bindings(), value) != zc::none;
  }
  return false;
}

LocalWriteRegistry buildLocalWriteRegistry(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule) {
  LocalWriteRegistry registry;
  const auto& tree = boundModule.tree();
  // Unwraps a direct StatementListItem to its item node.
  auto statementItemFor = [&](ast::NodeId itemNode) -> zc::Maybe<ast::NodeId> {
    if (!tree.contains(itemNode) ||
        tree.node(itemNode).kind != ast::SyntaxKind::StatementListItem) {
      return zc::none;
    }
    return ast::NodeId(tree.node(itemNode).payload.words[ast::kStatementListItemItemWord]);
  };
  for (const auto& definition : boundModule.definitions().definitions()) {
    const bool isFunction = definition.record.kind() == identity::DefinitionKind::Function &&
                            tree.contains(definition.node) &&
                            tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl;
    const bool isMethod = definition.record.kind() == identity::DefinitionKind::Method &&
                          tree.contains(definition.node) &&
                          tree.node(definition.node).kind == ast::SyntaxKind::MethodDecl;
    const bool isDestructor = definition.record.kind() == identity::DefinitionKind::Destructor &&
                              tree.contains(definition.node) &&
                              tree.node(definition.node).kind == ast::SyntaxKind::DestructorDecl;
    if (!isFunction && !isMethod && !isDestructor) continue;
    const auto bodyWord = isFunction ? ast::kFunctionDeclBodyWord
                          : isMethod ? ast::kMethodDeclBodyWord
                                     : ast::kDestructorDeclBodyWord;
    const ast::NodeId bodyNode(tree.node(definition.node).payload.words[bodyWord]);
    if (!tree.contains(bodyNode) || tree.node(bodyNode).kind != ast::SyntaxKind::BlockStmt) {
      continue;
    }
    const ast::NodeList statements{tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsFirstWord],
                                   tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(statements)) continue;

    // Straight-line seen set of initializer-less immutable bindings already
    // initialized by an earlier direct statement on this path.
    zc::Vector<binder::OwnerLocalBindingId> initializedLets;
    for (ast::NodeId itemNode : tree.list(statements)) {
      if (!tree.contains(itemNode) ||
          tree.node(itemNode).kind != ast::SyntaxKind::StatementListItem) {
        continue;
      }
      const ast::NodeId statement(
          tree.node(itemNode).payload.words[ast::kStatementListItemItemWord]);
      if (!tree.contains(statement) ||
          tree.node(statement).kind != ast::SyntaxKind::ExpressionStatement) {
        continue;
      }
      const ast::NodeId writeNode(
          tree.node(statement).payload.words[ast::kExpressionStatementExpressionWord]);
      if (!tree.contains(writeNode) ||
          tree.node(writeNode).kind != ast::SyntaxKind::AssignmentExpr) {
        continue;
      }
      const auto& write = tree.node(writeNode);
      const ast::NodeId target(write.payload.words[ast::kAssignmentExprLhsWord]);
      if (!tree.contains(target) || tree.node(target).kind != ast::SyntaxKind::IdentExpr) continue;
      const auto binding = resolvedOwnerLocal(boundModule.bindings(), target);
      if (binding == zc::none) continue;
      // Mutable locals are owned by the existing isSimpleLocalWrite path.
      if (isMutableOwnerLocal(boundModule, target)) continue;

      const bool alreadyInitialized = [&] {
        for (const auto& seen : initializedLets) {
          if (seen == ZC_ASSERT_NONNULL(binding)) return true;
        }
        return false;
      }();
      const bool declaredWithInitializer =
          ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(binding)) != zc::none;

      if (alreadyInitialized || declaredWithInitializer) {
        if (isSimpleLocalWriteShape(boundModule, writeNode)) {
          registry.entries.add(LocalWriteEntry{writeNode, LocalWriteClass::ImmutableReinit});
        }
      } else if (eligibleLateInitValue(boundModule, write)) {
        registry.entries.add(LocalWriteEntry{writeNode, LocalWriteClass::FirstInitialization});
        initializedLets.add(ZC_ASSERT_NONNULL(binding));
      }
      // Otherwise NotClassified: the write stays Unsupported and drains ZOM4099.
    }

    // Bounded conditional-local-write diamond: an initializer-less immutable
    // binding followed by a statement-level if/else whose two arms each hold
    // exactly one plain assignment to that binding. Each arm write is that
    // path's first (and only admitted) initialization. A body that is not the
    // bounded shape contributes nothing and its nested writes stay
    // fail-closed; that is slice 3's one-write-per-arm bound.
    if (statements.size == 3) {
      auto letItem = statementItemFor(tree.list(statements)[0]);
      auto ifItem = statementItemFor(tree.list(statements)[1]);
      ast::NodeId letStmt;
      ast::NodeId ifStmt;
      ZC_IF_SOME(node, letItem) { letStmt = node; }
      ZC_IF_SOME(node, ifItem) { ifStmt = node; }
      if (letItem != zc::none && ifItem != zc::none &&
          tree.node(letStmt).kind == ast::SyntaxKind::LetStmt &&
          tree.node(ifStmt).kind == ast::SyntaxKind::IfStmt) {
        const auto& let = tree.node(letStmt);
        const ast::NodeId declarations(let.payload.words[ast::kLetStmtDeclarationsWord]);
        const ast::NodeId cond(tree.node(ifStmt).payload.words[ast::kIfStmtCondWord]);
        const ast::NodeId thenBlockId(tree.node(ifStmt).payload.words[ast::kIfStmtThenStmtWord]);
        const ast::NodeId elseBlockId(tree.node(ifStmt).payload.words[ast::kIfStmtElseStmtWord]);
        bool bounded = tree.contains(declarations) &&
                       tree.node(declarations).kind == ast::SyntaxKind::VariableDeclaratorList &&
                       tree.contains(cond) && tree.contains(thenBlockId) &&
                       tree.contains(elseBlockId) &&
                       tree.node(thenBlockId).kind == ast::SyntaxKind::BlockStmt &&
                       tree.node(elseBlockId).kind == ast::SyntaxKind::BlockStmt;
        ast::NodeId pattern;
        if (bounded) {
          const ast::NodeList declarators{
              tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsFirstWord],
              tree.node(declarations).payload.words[ast::kVariableDeclaratorListDeclsSizeWord]};
          bounded = tree.contains(declarators) && declarators.size == 1;
          if (bounded) {
            const auto declarator = tree.list(declarators)[0];
            const ast::NodeId init(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorInitWord]);
            const ast::NodeId ty(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorTyWord]);
            pattern = ast::NodeId(
                tree.node(declarator).payload.words[ast::kVariableDeclaratorPatternWord]);
            bounded = tree.contains(ty) && !tree.contains(init) && tree.contains(pattern) &&
                      tree.node(pattern).kind == ast::SyntaxKind::IdentifierPattern;
          }
        }
        // A body that does not match the bounded shape leaves `pattern` empty;
        // the nested writes stay fail-closed on the lowering drain, so there is
        // nothing to classify here.
        if (!bounded) continue;
        const auto targetName = tree.node(pattern).payload.words[ast::kIdentifierPatternNameWord];
        // Scan every statement of each arm in source order. The first plain
        // assignment to the target on a path is that path's Initialize; any
        // later plain assignment to the same immutable target is an immutable
        // re-write (ZOM4024). An arm with no target assignment is the
        // missing-branch case left to the ownership rail (ZOM4093). Statements
        // that are not target assignments leave the body on the fail-closed
        // lowering drain, but recorded writes are still classified.
        auto classifyArm = [&](ast::NodeId blockId) {
          const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                  tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
          if (!tree.contains(arm)) return;
          bool armSeen = false;
          for (ast::NodeId itemNode : tree.list(arm)) {
            auto item = statementItemFor(itemNode);
            ast::NodeId exprStmt;
            ZC_IF_SOME(node, item) { exprStmt = node; }
            if (item == zc::none ||
                tree.node(exprStmt).kind != ast::SyntaxKind::ExpressionStatement) {
              continue;
            }
            const ast::NodeId candidate(
                tree.node(exprStmt).payload.words[ast::kExpressionStatementExpressionWord]);
            if (!tree.contains(candidate) ||
                tree.node(candidate).kind != ast::SyntaxKind::AssignmentExpr) {
              continue;
            }
            const auto& assignmentNode = tree.node(candidate);
            const ast::NodeId lhs(assignmentNode.payload.words[ast::kAssignmentExprLhsWord]);
            const ast::NodeId rhs(assignmentNode.payload.words[ast::kAssignmentExprRhsWord]);
            const bool plainAssign =
                static_cast<ast::AssignmentOperatorKind>(
                    assignmentNode.payload.words[ast::kAssignmentExprOpWord]) ==
                ast::AssignmentOperatorKind::Assign;
            const auto binding = resolvedOwnerLocal(boundModule.bindings(), lhs);
            if (!plainAssign || !tree.contains(lhs) ||
                tree.node(lhs).kind != ast::SyntaxKind::IdentExpr ||
                tree.node(lhs).payload.words[ast::kIdentExprNameWord] != targetName ||
                binding == zc::none || isMutableOwnerLocal(boundModule, lhs)) {
              continue;
            }
            if (!armSeen && tree.contains(rhs) &&
                (eligibleLateInitValue(boundModule, assignmentNode) ||
                 (tree.node(rhs).kind == ast::SyntaxKind::IdentExpr &&
                  tree.node(rhs).payload.words[ast::kIdentExprNameWord] != targetName))) {
              registry.entries.add(
                  LocalWriteEntry{candidate, LocalWriteClass::FirstInitialization});
              armSeen = true;
            } else if (armSeen) {
              // A later plain write to the same immutable target on this path
              // is an immutable re-write regardless of its value.
              registry.entries.add(LocalWriteEntry{candidate, LocalWriteClass::ImmutableReinit});
              registry.diamondExtraWrites.add(DiamondExtraWrite{definition.definition, candidate});
            }
          }
        };
        if (bounded) {
          classifyArm(thenBlockId);
          classifyArm(elseBlockId);
          // A join read one empty arm leaves uninitialized. The checker reports
          // this itself (ZOM4093 + ZOM4094) so it lands in the same rejection
          // batch as a ZOM4024 an arm write produces; the structural predicate
          // mirrors the HIR bounded-diamond recognizer (bare parameter or
          // comparison condition, an initializing sibling arm, trailing read
          // of the target).
          const auto conditionKind =
              tree.contains(cond) ? tree.node(cond).kind : ast::SyntaxKind::Unknown;
          const bool diamondCondition = conditionKind == ast::SyntaxKind::IdentExpr ||
                                        conditionKind == ast::SyntaxKind::BinaryExpr;
          auto armStatementCount = [&](ast::NodeId blockId) -> size_t {
            const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                    tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
            return tree.contains(arm) ? arm.size : 0;
          };
          auto armInitializes = [&](ast::NodeId blockId) -> bool {
            const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                    tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (!tree.contains(arm) || arm.size == 0) return false;
            const auto first = statementItemFor(tree.list(arm)[0]);
            ast::NodeId firstStmt;
            ZC_IF_SOME(node, first) { firstStmt = node; }
            if (first == zc::none ||
                tree.node(firstStmt).kind != ast::SyntaxKind::ExpressionStatement) {
              return false;
            }
            const ast::NodeId firstWrite(
                tree.node(firstStmt).payload.words[ast::kExpressionStatementExpressionWord]);
            if (!tree.contains(firstWrite) ||
                tree.node(firstWrite).kind != ast::SyntaxKind::AssignmentExpr ||
                static_cast<ast::AssignmentOperatorKind>(
                    tree.node(firstWrite).payload.words[ast::kAssignmentExprOpWord]) !=
                    ast::AssignmentOperatorKind::Assign) {
              return false;
            }
            const ast::NodeId lhs(tree.node(firstWrite).payload.words[ast::kAssignmentExprLhsWord]);
            return tree.contains(lhs) && tree.node(lhs).kind == ast::SyntaxKind::IdentExpr &&
                   tree.node(lhs).payload.words[ast::kIdentExprNameWord] == targetName;
          };
          const bool thenEmpty = armStatementCount(thenBlockId) == 0;
          const bool elseEmpty = armStatementCount(elseBlockId) == 0;
          // The non-empty arm must be fully classified by this pass: every
          // statement a plain assignment to the target (the first is the
          // initialization, later ones are the ZOM4024 re-writes). An arm that
          // contains any other statement keeps its ordinary unsupported-
          // construct drain, so this pass reports only shapes the checker
          // wholly owns.
          auto armIsAllTargetWrites = [&](ast::NodeId blockId) -> bool {
            const ast::NodeList arm{tree.node(blockId).payload.words[ast::kBlockStmtStmtsFirstWord],
                                    tree.node(blockId).payload.words[ast::kBlockStmtStmtsSizeWord]};
            if (!tree.contains(arm) || arm.size == 0) return false;
            for (ast::NodeId armItemNode : tree.list(arm)) {
              const auto armItem = statementItemFor(armItemNode);
              ast::NodeId armStmt;
              ZC_IF_SOME(node, armItem) { armStmt = node; }
              if (armItem == zc::none ||
                  tree.node(armStmt).kind != ast::SyntaxKind::ExpressionStatement) {
                return false;
              }
              const ast::NodeId write(
                  tree.node(armStmt).payload.words[ast::kExpressionStatementExpressionWord]);
              if (!tree.contains(write) ||
                  tree.node(write).kind != ast::SyntaxKind::AssignmentExpr ||
                  static_cast<ast::AssignmentOperatorKind>(
                      tree.node(write).payload.words[ast::kAssignmentExprOpWord]) !=
                      ast::AssignmentOperatorKind::Assign) {
                return false;
              }
              const ast::NodeId lhs(tree.node(write).payload.words[ast::kAssignmentExprLhsWord]);
              if (!tree.contains(lhs) || tree.node(lhs).kind != ast::SyntaxKind::IdentExpr ||
                  tree.node(lhs).payload.words[ast::kIdentExprNameWord] != targetName) {
                return false;
              }
            }
            return true;
          };
          const bool thenClassified = thenEmpty || armIsAllTargetWrites(thenBlockId);
          const bool elseClassified = elseEmpty || armIsAllTargetWrites(elseBlockId);
          if (diamondCondition && (thenEmpty || elseEmpty) && thenClassified && elseClassified &&
              (armInitializes(thenBlockId) || armInitializes(elseBlockId))) {
            const auto trailing = statementItemFor(tree.list(statements)[2]);
            ast::NodeId trailingStmt;
            ZC_IF_SOME(node, trailing) { trailingStmt = node; }
            if (trailing != zc::none &&
                tree.node(trailingStmt).kind == ast::SyntaxKind::ReturnStmt) {
              const ast::NodeId retValue(
                  tree.node(trailingStmt).payload.words[ast::kReturnStmtValueWord]);
              if (tree.contains(retValue) &&
                  tree.node(retValue).kind == ast::SyntaxKind::IdentExpr &&
                  tree.node(retValue).payload.words[ast::kIdentExprNameWord] == targetName) {
                registry.diamondUninitReads.add(
                    DiamondUninitRead{definition.definition, trailingStmt, pattern});
              }
            }
          }
        }
      }
    }
  }
  return registry;
}

bool isSimpleOwnerLocalFieldWrite(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(assignment)) return false;
  const auto& syntax = tree.node(assignment);
  if (syntax.kind != ast::SyntaxKind::AssignmentExpr ||
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]) !=
          ast::AssignmentOperatorKind::Assign) {
    return false;
  }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value) ||
      tree.node(target).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(target);
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  const auto valueKind = tree.node(value).kind;
  const bool scalar =
      valueKind == ast::SyntaxKind::NullLiteral || valueKind == ast::SyntaxKind::BoolLiteral ||
      valueKind == ast::SyntaxKind::IntLiteral || valueKind == ast::SyntaxKind::FloatLiteralExpr ||
      valueKind == ast::SyntaxKind::BigIntLiteral ||
      valueKind == ast::SyntaxKind::StringLiteralExpr ||
      valueKind == ast::SyntaxKind::UnitLiteral ||
      valueKind == ast::SyntaxKind::CharacterLiteralExpr ||
      valueKind == ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr;
  return scalar && isMutableOwnerLocal(boundModule, object);
}

/// \brief Classifies `a[<const>] = <scalar literal>` on a mutable fixed-size
/// array local inside a function body.
///
/// Structural only: the base must name a mutable owner local whose initializer
/// is an array literal, the index must be an integer literal, and the written
/// value must be a scalar literal. The element type match and index bounds are
/// validated at fact production. The write is dead when the enclosing return
/// folds from the same array: the read folds to a constant and the write
/// elides at the HIR level.
bool isSimpleArrayElementWrite(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(assignment)) return false;
  const auto& syntax = tree.node(assignment);
  if (syntax.kind != ast::SyntaxKind::AssignmentExpr ||
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]) !=
          ast::AssignmentOperatorKind::Assign) {
    return false;
  }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value) ||
      tree.node(target).kind != ast::SyntaxKind::IndexExpression) {
    return false;
  }
  const auto& indexSyntax = tree.node(target);
  const ast::NodeId base(indexSyntax.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId index(indexSyntax.payload.words[ast::kIndexExpressionIndexWord]);
  if (!tree.contains(base) || tree.node(base).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(index) || tree.node(index).kind != ast::SyntaxKind::IntLiteral) {
    return false;
  }
  return isScalarLiteral(tree.node(value).kind) && isMutableOwnerLocal(boundModule, base);
}

/// \brief Classifies `this.<field> = <scalar literal>` inside a method body.
/// Structural only: whether the enclosing method's receiver is mutable is
/// authorized against the callable signature at fact production, so a write
/// through a shared receiver drains there instead of being admitted here.
bool isSimpleReceiverFieldWrite(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(assignment)) return false;
  const auto& syntax = tree.node(assignment);
  if (syntax.kind != ast::SyntaxKind::AssignmentExpr ||
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]) !=
          ast::AssignmentOperatorKind::Assign) {
    return false;
  }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value) ||
      tree.node(target).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(target);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return false;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return false;
  }
  // The written value is a scalar literal or an identifier reference (an
  // ordinary parameter or owner local, resolved and type-checked downstream at
  // the production site). Structure only; the checker decides whether the
  // reference is in scope and matches the field type.
  return isScalarLiteral(tree.node(value).kind) ||
         tree.node(value).kind == ast::SyntaxKind::IdentExpr;
}

bool isSimpleRawPointerWrite(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                             ast::NodeId assignment) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(assignment)) return false;
  const auto& syntax = tree.node(assignment);
  if (syntax.kind != ast::SyntaxKind::AssignmentExpr ||
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]) !=
          ast::AssignmentOperatorKind::Assign) {
    return false;
  }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  const ast::NodeId value(syntax.payload.words[ast::kAssignmentExprRhsWord]);
  if (!tree.contains(target) || !tree.contains(value) ||
      tree.node(target).kind != ast::SyntaxKind::UnaryExpression) {
    return false;
  }
  const auto derefOp = static_cast<ast::UnaryOperatorKind>(
      tree.node(target).payload.words[ast::kUnaryExpressionOpWord]);
  if (derefOp != ast::UnaryOperatorKind::Deref) return false;
  const ast::NodeId operand(tree.node(target).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  // The pointer operand must resolve to a callable parameter; the raw-pointer
  // type and mutability are validated downstream at the production site.
  if (resolvedCallableParameter(boundModule.bindings(), operand) == zc::none) return false;
  return isScalarLiteral(tree.node(value).kind);
}

struct OwnerLocalFieldShape final {
  binder::OwnerLocalBindingId binding;
  identity::SemanticTypeId receiverType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
  bool mutablePlace;
};

struct NominalFieldShape final {
  identity::DefId definition;
  identity::SemanticTypeId type;
  bool mutableField;
};

/// \brief Builds the zero-argument nominal data naming a closed nominal
/// definition. Used by the `this` and destructor field shapes, whose method
/// and destructor receivers stay on the closed-nominal capability rails.
type::semantic::NominalTypeData closedNominalData(identity::DefId definition) {
  return type::semantic::NominalTypeData{definition, zc::Vector<identity::SemanticTypeId>{}};
}

/// \brief Interns the parametric self type of a generic nominal: one
/// `TypeParameter` argument per declared generic parameter, in declaration
/// order. A method body reasons over these open type variables; a closed
/// nominal has no parameters and collapses to the zero-argument nominal.
zc::Maybe<identity::SemanticTypeId> parametricSelfType(const BodyCheckingInput& input,
                                                       identity::DefId ownerDefinition) {
  const signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ownerDefinition ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) { return zc::none; }
    nominalSignature = &signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == nullptr) { return zc::none; }
  zc::Vector<identity::SemanticTypeId> arguments;
  for (const auto& generic : nominalSignature->genericParameters) {
    auto admitted = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::TypeParameterTypeData{generic.parameter.clone()}));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
    arguments.add(interned.get<type::SemanticTypeInterned>().id);
  }
  auto selfAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ownerDefinition, zc::mv(arguments)}));
  if (!selfAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto selfInterned =
      input.semanticTypes.intern(zc::mv(selfAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!selfInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return selfInterned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<NominalFieldShape> nominalFieldShape(const BodyCheckingInput& input,
                                               const type::semantic::NominalTypeData& instantiated,
                                               zc::StringPtr propertyName) {
  zc::Maybe<identity::DefId> field;
  const signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != instantiated.definition ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) return zc::none;
    nominalSignature = &signature.payload.variant().get<signature::NominalSignature>();
    for (const auto candidate : nominalSignature->fields) {
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition != candidate || definition.record.name() != propertyName) {
          continue;
        }
        if (field != zc::none) return zc::none;
        field = candidate;
      }
    }
  }
  if (field == zc::none || nominalSignature == nullptr) return zc::none;

  zc::Maybe<identity::SemanticTypeId> fieldType;
  bool fieldMutable = false;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(field) ||
        !signature.payload.variant().is<signature::ValueSignature>() ||
        !signature.scope.variant().is<signature::MemberSignatureScope>()) {
      continue;
    }
    const auto& scope = signature.scope.variant().get<signature::MemberSignatureScope>();
    if (scope.owner != instantiated.definition || fieldType != zc::none) return zc::none;
    const auto& value = signature.payload.variant().get<signature::ValueSignature>();
    fieldType = value.type;
    fieldMutable = value.mutability == signature::Mutability::Mutable;
  }
  ZC_IF_SOME(definition, field) {
    ZC_IF_SOME(declaredType, fieldType) {
      // A closed nominal carries zero parameters and zero arguments, so the
      // substitution list is empty and substituteType re-interns the declared
      // field type to its original id. A ground generic instantiation maps each
      // parameter positionally to its argument and yields the substituted type.
      zc::Vector<type::semantic::TypeSubstitution> substitutions;
      if (!signature::nominalTypeSubstitutions(input.identities, instantiated.definition,
                                               *nominalSignature, instantiated, substitutions)) {
        return zc::none;
      }
      // A method body resolves `this.field` against the open parametric self,
      // whose argument at each position is that same declared type parameter;
      // that produces an identity binding (T -> T) which the substitution walker
      // would expand into itself forever. An identity binding changes nothing,
      // so drop it and let the open declared type stand. A ground instantiation
      // never has a type-parameter argument, so no ground binding is removed.
      zc::Vector<type::semantic::TypeSubstitution> effectiveSubstitutions;
      for (const auto& mapping : substitutions) {
        auto argumentLookup = input.semanticTypes.get(mapping.argument);
        if (argumentLookup.is<type::SemanticTypeLookup>()) {
          const auto& argumentData = argumentLookup.get<type::SemanticTypeLookup>().data();
          if (argumentData.is<type::semantic::TypeParameterTypeData>() &&
              argumentData.get<type::semantic::TypeParameterTypeData>().parameter ==
                  mapping.parameter) {
            continue;
          }
        }
        effectiveSubstitutions.add(
            type::semantic::TypeSubstitution{mapping.parameter.clone(), mapping.argument});
      }
      auto substituted = type::semantic::substituteType(input.semanticTypes, declaredType,
                                                        effectiveSubstitutions.asPtr());
      if (!substituted.template is<identity::SemanticTypeId>()) return zc::none;
      return NominalFieldShape{definition, substituted.template get<identity::SemanticTypeId>(),
                               fieldMutable};
    }
  }
  return zc::none;
}

/// \brief Reads a variant's resolved discriminant as the u64 this slice admits.
///
/// The declaring module resolved it: a written value for `A = 10`, the
/// zero-based source order otherwise. A value that is negative or wider than
/// u64 is outside the admitted slice and declines the shape.
zc::Maybe<uint64_t> resolvedVariantDiscriminant(
    const signature::EnumVariantDiscriminant& discriminant) {
  if (discriminant.value.magnitude.size() > 8 ||
      discriminant.value.sign != signature::IntegerSign::NonNegative) {
    return zc::none;
  }
  uint64_t value = 0;
  for (const uint8_t byte : discriminant.value.magnitude.asPtr()) { value = (value << 8) | byte; }
  return value;
}

/// \brief Resolves a definition's signature from the requester's imported view.
///
/// A definition the requester imported by name belongs to the module's lookup
/// surface; a definition reached only through another published signature (an
/// enum variant, a field) belongs to its support surface. Both are published
/// facts of the imported module, so a cross-module reference must consult both
/// before concluding the definition is unpublished.
zc::Maybe<const signature::SemanticSignature&> importedDefinitionSignature(
    const BodyCheckingInput& input, identity::DefId definition) {
  ZC_IF_SOME(value, input.importedSignatures.lookupDefinition(definition)) { return value; }
  return input.importedSignatures.supportDefinition(definition);
}

/// \brief Shape of a qualified enum variant access such as `Color::Red`. The
/// enum type is the nominal type of the enum definition; the variant is the
/// resolved enum variant definition; the discriminant is the variant's
/// explicit integer discriminant when the variant declares one (`Red = 10`),
/// otherwise its zero-based index within the enum's variant list; the payload
/// carries the variant's declared field types (empty for unit variants).
struct EnumVariantValueShape final {
  identity::SemanticTypeId enumType;
  identity::DefId variant;
  uint64_t discriminant;
  zc::Vector<identity::SemanticTypeId> payload;
};

/// \brief Interns the closed nominal type of a resolved enum definition.
///
/// Returns none when the semantic type store cannot canonicalize the nominal
/// type, which leaves every caller on the checker invariant.
zc::Maybe<identity::SemanticTypeId> internEnumNominalType(const BodyCheckingInput& input,
                                                          identity::DefId enumDefinition) {
  auto admitted = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{enumDefinition, {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return zc::Maybe<identity::SemanticTypeId>(interned.get<type::SemanticTypeInterned>().id);
}

/// \brief Finds a struct or class declaration this module that carries \p name.
///
/// Both kinds have members but no variants, so a variant path qualified by one
/// of them names a member that does not exist. Every other declaration kind is
/// left to the caller, because a type alias, a type parameter, or an interface
/// can carry a variant path a later slice will resolve.
zc::Maybe<identity::DefId> nonEnumMemberOwner(const BodyCheckingInput& input, zc::StringPtr name) {
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    const auto kind = definition.record.kind();
    if (kind != identity::DefinitionKind::Struct && kind != identity::DefinitionKind::Class) {
      continue;
    }
    if (definition.record.name() != name) continue;
    return zc::Maybe<identity::DefId>(definition.definition);
  }
  return zc::none;
}

/// \brief Resolves a qualified enum variant access `Enum::Variant`. The base
/// identifier must resolve to an enum definition and the member must name a
/// unit variant (empty payload) of that enum. The enum type is interned as a
/// closed nominal type.
zc::Maybe<EnumVariantValueShape> enumVariantValueShape(const BodyCheckingInput& input,
                                                       ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Qualified) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto baseDefinition = resolvedDefinition(input.boundModule.bindings(), object);
  if (baseDefinition == zc::none) return zc::none;
  const auto enumDefId = ZC_ASSERT_NONNULL(baseDefinition);
  // The enum may live in another module. Its kind, its variant identities, and
  // each variant's resolved discriminant come from the session-wide identity
  // authority and the requester's verified imported view, never from a local
  // declaration scan, which sees only this module's definitions.
  auto enumRecord = input.identities.definition(enumDefId);
  if (enumRecord == zc::none) return zc::none;
  bool baseIsEnum = false;
  ZC_IF_SOME(record, enumRecord) {
    baseIsEnum = record.record().kind() == identity::DefinitionKind::Enum;
  }
  if (!baseIsEnum) return zc::none;
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<const signature::NominalSignature&> nominalSignature;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != enumDefId ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != zc::none) return zc::none;
    nominalSignature = signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, enumDefId)) {
      if (!imported.payload.variant().is<signature::NominalSignature>()) return zc::none;
      nominalSignature = imported.payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalSignature == zc::none) return zc::none;
  zc::Maybe<identity::DefId> variant;
  ZC_IF_SOME(nominal, nominalSignature) {
    for (const auto candidate : nominal.variants) {
      auto candidateRecord = input.identities.definition(candidate);
      if (candidateRecord == zc::none) return zc::none;
      ZC_IF_SOME(entry, candidateRecord) {
        if (entry.record().name() != propertyName) continue;
        if (entry.record().kind() != identity::DefinitionKind::EnumVariant) return zc::none;
        if (variant != zc::none) return zc::none;
        variant = candidate;
      }
    }
  }
  if (variant == zc::none) return zc::none;
  // A unit variant (empty payload) is the only admitted shape in this slice,
  // and its discriminant is the value the declaring module resolved: the
  // written literal for `Red = 10`, the zero-based source order otherwise. The
  // canonical variant list is sorted by identity digest, so the source order is
  // not recoverable here and must not be guessed.
  zc::Maybe<uint64_t> discriminantValue;
  auto takeVariantSignature = [&](const signature::EnumVariantSignature& variantSignature) -> bool {
    if (variantSignature.payload.size() != 0) return false;
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return false;
    if (discriminantValue != zc::none) return false;
    discriminantValue = ZC_ASSERT_NONNULL(resolved);
    return true;
  };
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    if (!takeVariantSignature(signature.payload.variant().get<signature::EnumVariantSignature>())) {
      return zc::none;
    }
  }
  if (discriminantValue == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(variant))) {
      if (!imported.payload.variant().is<signature::EnumVariantSignature>()) return zc::none;
      if (!takeVariantSignature(
              imported.payload.variant().get<signature::EnumVariantSignature>())) {
        return zc::none;
      }
    }
  }
  if (discriminantValue == zc::none) return zc::none;
  uint64_t discriminant = 0;
  ZC_IF_SOME(value, discriminantValue) { discriminant = value; }
  ZC_IF_SOME(enumType, internEnumNominalType(input, enumDefId)) {
    return EnumVariantValueShape{enumType, ZC_ASSERT_NONNULL(variant), discriminant, {}};
  }
  return zc::none;
}

/// \brief Why an enum pattern did not resolve to a variant shape.
///
/// The resolver has many ways not to produce a shape. Three of them describe
/// the source and are reported, one is drained as a capability gap, and the
/// rest mean the resolved facts disagree with each other and stay on the
/// checker invariant.
enum class EnumPatternMiss : uint8_t {
  kContract = 0,
  /// Nothing in scope carries the qualifier's name.
  kUnknownQualifier = 1,
  /// The qualifier names a declaration with members but no variants, or names
  /// an enum that declares no such variant.
  kUnknownMember = 2,
  /// The qualifier names a declaration this slice cannot analyse - a type
  /// alias, a type parameter, an imported non-enum nominal. Neither "cannot
  /// find" nor "no such member" states anything true about it.
  kNonEnumQualifier = 3,
  /// The qualifier names more than one enum. The user fixes this by writing a
  /// qualified path, which the slice does not resolve yet, so it is a
  /// capability gap rather than an error the arm can describe.
  kAmbiguousQualifier = 4
};

/// \brief Outcome of resolving an enum variant pattern against checked facts.
///
/// `shape` is present exactly when the pattern names a variant the body slice
/// can lower. Otherwise `miss` says why. For the reported misses `name` carries
/// the offending source name and `enumType` the type it was looked up in: the
/// qualifier alone for `kUnknownQualifier`, the member plus the type for
/// `kUnknownMember`.
struct EnumPatternResolution final {
  zc::Maybe<EnumVariantValueShape> shape;
  EnumPatternMiss miss = EnumPatternMiss::kContract;
  zc::Maybe<identity::SemanticIdentifier> name;
  zc::Maybe<identity::SemanticTypeId> enumType;
};

/// \brief Resolves an enum variant pattern `Enum::Variant` in a match arm.
///
/// The ModulePath must have exactly two segments: the enum name and the
/// variant name. The binder produces no node binding for those segments, so the
/// enum is resolved by name: first among this module's declarations, then among
/// the published nominal signatures of the modules this one imported. The
/// variant is resolved through the enum's nominal signature, and its
/// discriminant is the value the declaring module published with that
/// variant's signature: the written literal when declared, otherwise its
/// zero-based source index.
EnumPatternResolution resolveEnumPatternVariant(const BodyCheckingInput& input,
                                                ast::NodeId patternNode) {
  EnumPatternResolution resolution;
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(patternNode) || tree.node(patternNode).kind != ast::SyntaxKind::EnumPattern) {
    return resolution;
  }
  const ast::NodeId path(tree.node(patternNode).payload.words[ast::kEnumPatternPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) {
    return resolution;
  }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 2) { return resolution; }
  const auto segmentIds = tree.identList(segments);
  const auto enumName = tree.ident(segmentIds[0]);
  const auto variantName = tree.ident(segmentIds[1]);
  zc::Maybe<identity::DefId> enumDefId;
  // Set when the qualifier names a declaration that is not an enum, which tells
  // the miss apart from a name that appears nowhere.
  bool qualifierNamedByOtherDeclaration = false;
  bool enumIsLocal = true;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.name() != enumName) continue;
    if (definition.record.kind() != identity::DefinitionKind::Enum) {
      qualifierNamedByOtherDeclaration = true;
      continue;
    }
    if (enumDefId != zc::none) {
      resolution.miss = EnumPatternMiss::kAmbiguousQualifier;
      return resolution;
    }
    enumDefId = definition.definition;
  }
  if (enumDefId == zc::none) {
    // The enum may live in another module. The binder binds no path segment of
    // a pattern, so the only authority for a foreign enum name is the
    // requester's verified imported surface: a published nominal signature of a
    // module this module imported. Two such modules make the name ambiguous.
    enumIsLocal = false;
    for (const auto& module : input.importedSignatures.modules()) {
      for (const auto& signature : module.lookupDefinitions()) {
        if (!signature.payload.variant().is<signature::NominalSignature>()) continue;
        auto record = input.identities.definition(signature.definition);
        if (record == zc::none) return resolution;
        bool matches = false;
        ZC_IF_SOME(entry, record) {
          matches = entry.record().name() == enumName;
          // Only an enum of that name is a candidate for the variant lookup; a
          // nominal of another kind only proves the name exists.
          qualifierNamedByOtherDeclaration =
              qualifierNamedByOtherDeclaration ||
              (matches && entry.record().kind() != identity::DefinitionKind::Enum);
        }
        if (!matches) continue;
        if (ZC_ASSERT_NONNULL(record).record().kind() != identity::DefinitionKind::Enum) continue;
        if (enumDefId != zc::none) {
          resolution.miss = EnumPatternMiss::kAmbiguousQualifier;
          return resolution;
        }
        enumDefId = signature.definition;
      }
    }
  }
  if (enumDefId == zc::none) {
    // A qualifier that names a struct or class has members but no variants, so
    // the arm names a member that does not exist and the diagnostic can state
    // that precisely. Any other declaration kind may legitimately carry the
    // variant path a later slice resolves, so it is a capability gap: claiming
    // the name is unknown would be false.
    if (qualifierNamedByOtherDeclaration) {
      ZC_IF_SOME(memberOwner, nonEnumMemberOwner(input, enumName)) {
        ZC_IF_SOME(enumType, internEnumNominalType(input, memberOwner)) {
          auto name = identity::SemanticIdentifier::fromSource(variantName);
          ZC_IF_SOME(offending, name) {
            resolution.miss = EnumPatternMiss::kUnknownMember;
            resolution.name = zc::Maybe<identity::SemanticIdentifier>(zc::mv(offending));
            resolution.enumType = zc::Maybe<identity::SemanticTypeId>(enumType);
            return resolution;
          }
        }
      }
      // Either the qualifier names a kind this slice cannot analyse, or the
      // member-owner type does not intern. Both are declined, not faulted.
      resolution.miss = EnumPatternMiss::kNonEnumQualifier;
      return resolution;
    }
    // Nothing in scope carries the name, so the qualifier is a source error the
    // user can fix rather than a disagreement between resolved facts.
    auto name = identity::SemanticIdentifier::fromSource(enumName);
    ZC_IF_SOME(offending, name) {
      resolution.miss = EnumPatternMiss::kUnknownQualifier;
      resolution.name = zc::Maybe<identity::SemanticIdentifier>(zc::mv(offending));
    }
    return resolution;
  }
  // Find the variant by name in the enum's nominal signature. The variants
  // list is sorted by canonical digest, so the discriminant for a unit
  // variant without an explicit discriminant is its source declaration order,
  // not its index in the sorted list.
  zc::Maybe<const signature::NominalSignature&> nominalSignature;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(enumDefId) ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != zc::none) return resolution;
    nominalSignature = signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(enumDefId))) {
      if (!imported.payload.variant().is<signature::NominalSignature>()) return resolution;
      nominalSignature = imported.payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalSignature == zc::none) return resolution;
  zc::Maybe<identity::DefId> variant;
  uint64_t discriminant = 0;
  ZC_IF_SOME(nominal, nominalSignature) {
    for (const auto candidate : nominal.variants) {
      auto record = input.identities.definition(candidate);
      if (record == zc::none) return resolution;
      bool matches = false;
      ZC_IF_SOME(entry, record) {
        matches = entry.record().kind() == identity::DefinitionKind::EnumVariant &&
                  entry.record().name() == variantName;
      }
      if (!matches) continue;
      if (variant != zc::none) return resolution;
      variant = candidate;
    }
  }
  if (variant == zc::none) {
    // The enum resolved and declares no such variant. Naming the member and the
    // enum needs the enum's closed nominal type, so the miss is only a source
    // error when that type interns; otherwise it stays on the invariant.
    ZC_IF_SOME(enumType, internEnumNominalType(input, ZC_ASSERT_NONNULL(enumDefId))) {
      auto name = identity::SemanticIdentifier::fromSource(variantName);
      ZC_IF_SOME(offending, name) {
        resolution.miss = EnumPatternMiss::kUnknownMember;
        resolution.name = zc::Maybe<identity::SemanticIdentifier>(zc::mv(offending));
        resolution.enumType = zc::Maybe<identity::SemanticTypeId>(enumType);
      }
    }
    return resolution;
  }
  // A local enum resolves the source-order discriminant from its AST node. A
  // foreign enum takes the value its declaring module published with the
  // variant's signature, which the tail below reads.
  if (enumIsLocal) {
    for (const auto& definition : input.boundModule.definitions().definitions()) {
      if (definition.definition != ZC_ASSERT_NONNULL(enumDefId)) continue;
      const auto& enumNode = tree.node(definition.node);
      if (enumNode.kind != ast::SyntaxKind::EnumDeclaration) return resolution;
      const ast::NodeId variantListId(enumNode.payload.words[ast::kEnumDeclarationVariantsIdWord]);
      if (!tree.contains(variantListId)) return resolution;
      const auto& variantList = tree.node(variantListId);
      if (variantList.kind != ast::SyntaxKind::EnumVariantList) return resolution;
      const ast::NodeList variantNodes{
          variantList.payload.words[ast::kEnumVariantListVariantsFirstWord],
          variantList.payload.words[ast::kEnumVariantListVariantsSizeWord]};
      if (!tree.contains(variantNodes)) return resolution;
      bool found = false;
      for (size_t sourceIndex = 0; sourceIndex < variantNodes.size; ++sourceIndex) {
        const ast::NodeId variantNodeId = tree.list(variantNodes)[sourceIndex];
        if (!tree.contains(variantNodeId)) continue;
        const auto& variantNode = tree.node(variantNodeId);
        if (variantNode.kind != ast::SyntaxKind::UnitVariant &&
            variantNode.kind != ast::SyntaxKind::TupleVariant) {
          continue;
        }
        const auto variantNodeDef = input.boundModule.definitions().definitionAt(variantNodeId);
        if (variantNodeDef == zc::none) continue;
        if (ZC_ASSERT_NONNULL(variantNodeDef) != ZC_ASSERT_NONNULL(variant)) continue;
        discriminant = static_cast<uint64_t>(sourceIndex);
        found = true;
        break;
      }
      if (!found) return resolution;
      break;
    }
  }
  // Resolve the variant's payload field types and its resolved discriminant. A
  // local variant publishes its own signature; a foreign variant carries the
  // one its declaring module published.
  zc::Vector<identity::SemanticTypeId> payload;
  bool discriminantResolved = false;
  auto takeVariantSignature = [&](const signature::EnumVariantSignature& variantSignature) {
    for (const auto field : variantSignature.payload.asPtr()) { payload.add(field); }
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return false;
    discriminant = ZC_ASSERT_NONNULL(resolved);
    return true;
  };
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    if (!takeVariantSignature(signature.payload.variant().get<signature::EnumVariantSignature>())) {
      return resolution;
    }
    discriminantResolved = true;
  }
  if (!discriminantResolved) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(variant))) {
      if (!imported.payload.variant().is<signature::EnumVariantSignature>()) return resolution;
      if (!takeVariantSignature(
              imported.payload.variant().get<signature::EnumVariantSignature>())) {
        return resolution;
      }
      discriminantResolved = true;
    }
  }
  if (!discriminantResolved) return resolution;
  ZC_IF_SOME(enumType, internEnumNominalType(input, ZC_ASSERT_NONNULL(enumDefId))) {
    resolution.shape =
        EnumVariantValueShape{enumType, ZC_ASSERT_NONNULL(variant), discriminant, zc::mv(payload)};
  }
  return resolution;
}

/// \brief True when an `EnumPattern` names its variant through a path longer
/// than the two segments (`Enum::Variant`) the variant resolver accepts.
///
/// The parser accepts any number of qualified segments, so `Inner::Color::Red`
/// is legal source the resolver cannot name. Separating that shape from a
/// two-segment path that failed to resolve keeps an unresolved or ambiguous
/// name on the missing-fact invariant while the over-qualified shape becomes a
/// capability gap.
bool enumPatternPathIsOverQualified(const ast::Tree& tree, ast::NodeId patternNode) {
  if (!tree.contains(patternNode) || tree.node(patternNode).kind != ast::SyntaxKind::EnumPattern) {
    return false;
  }
  const ast::NodeId path(tree.node(patternNode).payload.words[ast::kEnumPatternPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) { return false; }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  return tree.contains(segments) && segments.size > 2;
}

/// \brief Shape of an enum tuple-variant construction such as `Result::Ok(41)`.
/// The enum definition is the resolved enum; the enum type is its nominal
/// type; the variant is the resolved tuple-variant definition; the
/// discriminant is the variant's explicit integer discriminant when declared,
/// otherwise its zero-based source index; the payload carries the variant's
/// declared field types.
struct EnumVariantConstructionShape final {
  identity::SemanticTypeId enumType;
  identity::DefId enumDefinition;
  identity::DefId variant;
  uint64_t discriminant;
  zc::Vector<identity::SemanticTypeId> payload;
};

/// \brief Resolves an enum tuple-variant construction `Enum::Variant(args)`.
/// The node must be a CallExpression whose callee is a qualified member access
/// naming a tuple variant (non-empty payload) of an enum definition. The enum
/// type is interned as a closed nominal type.
zc::Maybe<EnumVariantConstructionShape> enumVariantConstructionShape(const BodyCheckingInput& input,
                                                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(node);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Qualified) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto baseDefinition = resolvedDefinition(input.boundModule.bindings(), object);
  if (baseDefinition == zc::none) return zc::none;
  const auto enumDefId = ZC_ASSERT_NONNULL(baseDefinition);
  bool baseIsEnum = false;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition == enumDefId) {
      baseIsEnum = definition.record.kind() == identity::DefinitionKind::Enum;
      break;
    }
  }
  if (!baseIsEnum) return zc::none;
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> variant;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != enumDefId ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominal = signature.payload.variant().get<signature::NominalSignature>();
    for (const auto candidate : nominal.variants) {
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition != candidate || definition.record.name() != propertyName) {
          continue;
        }
        if (definition.record.kind() != identity::DefinitionKind::EnumVariant) return zc::none;
        if (variant != zc::none) return zc::none;
        variant = candidate;
      }
    }
  }
  if (variant == zc::none) return zc::none;
  // A tuple variant (non-empty payload) is the admitted shape; a unit variant
  // has no constructor call and stays on the EnumVariantValue rail.
  zc::Vector<identity::SemanticTypeId> payload;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    const auto& variantSignature =
        signature.payload.variant().get<signature::EnumVariantSignature>();
    if (variantSignature.payload.size() == 0) return zc::none;
    for (const auto field : variantSignature.payload.asPtr()) { payload.add(field); }
  }
  if (payload.size() == 0) return zc::none;
  // Resolve the source-order discriminant from the enum's AST node. The
  // variants list in the nominal signature is sorted by canonical digest, so
  // the discriminant without an explicit override is the variant's source
  // declaration order, not its index in the sorted list.
  uint64_t discriminant = 0;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != enumDefId) continue;
    const auto& enumNode = tree.node(definition.node);
    if (enumNode.kind != ast::SyntaxKind::EnumDeclaration) return zc::none;
    const ast::NodeId variantListId(enumNode.payload.words[ast::kEnumDeclarationVariantsIdWord]);
    if (!tree.contains(variantListId)) return zc::none;
    const auto& variantList = tree.node(variantListId);
    if (variantList.kind != ast::SyntaxKind::EnumVariantList) return zc::none;
    const ast::NodeList variantNodes{
        variantList.payload.words[ast::kEnumVariantListVariantsFirstWord],
        variantList.payload.words[ast::kEnumVariantListVariantsSizeWord]};
    if (!tree.contains(variantNodes)) return zc::none;
    bool found = false;
    for (size_t sourceIndex = 0; sourceIndex < variantNodes.size; ++sourceIndex) {
      const ast::NodeId variantNodeId = tree.list(variantNodes)[sourceIndex];
      if (!tree.contains(variantNodeId)) continue;
      const auto& variantNode = tree.node(variantNodeId);
      if (variantNode.kind != ast::SyntaxKind::UnitVariant &&
          variantNode.kind != ast::SyntaxKind::TupleVariant) {
        continue;
      }
      const auto variantNodeDef = input.boundModule.definitions().definitionAt(variantNodeId);
      if (variantNodeDef == zc::none) continue;
      if (ZC_ASSERT_NONNULL(variantNodeDef) != ZC_ASSERT_NONNULL(variant)) continue;
      discriminant = static_cast<uint64_t>(sourceIndex);
      found = true;
      break;
    }
    if (!found) return zc::none;
    break;
  }
  // The variant signature carries the resolved discriminant: the written value
  // for `Ok = 10`, the zero-based source order otherwise.
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    const auto& variantSignature =
        signature.payload.variant().get<signature::EnumVariantSignature>();
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return zc::none;
    discriminant = ZC_ASSERT_NONNULL(resolved);
  }
  auto admitted = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{enumDefId, {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return EnumVariantConstructionShape{interned.get<type::SemanticTypeInterned>().id, enumDefId,
                                      ZC_ASSERT_NONNULL(variant), discriminant, zc::mv(payload)};
}

zc::Maybe<OwnerLocalFieldShape> ownerLocalFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), object);
  const auto receiverType = ownerLocalReferenceType(input, object, nodeTypes);
  if (binding == zc::none || receiverType == zc::none) return zc::none;

  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominalType = typeData.get<type::semantic::NominalTypeData>();

  auto field = nominalFieldShape(
      input, nominalType,
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) return zc::none;
  ZC_IF_SOME(local, binding) {
    ZC_IF_SOME(type, receiverType) {
      ZC_IF_SOME(member, field) {
        return OwnerLocalFieldShape{
            local, type, member.definition, member.type,
            member.mutableField && isMutableOwnerLocal(input.boundModule, object)};
      }
    }
  }
  ZC_UNREACHABLE
}

/// \brief Shape of `parameter.<field>` where `parameter` is an ordinary by-value
/// callable parameter of closed nominal struct type. The place root is the
/// callable parameter with one field projection; unlike the receiver shape it
/// carries no dereference.
struct ParameterFieldShape final {
  identity::CallableParameterId parameter;
  identity::SemanticTypeId receiverType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
};

zc::Maybe<identity::SemanticTypeId> callableParameterReferenceType(const BodyCheckingInput& input,
                                                                   ast::NodeId node);

zc::Maybe<ParameterFieldShape> parameterFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto parameter = resolvedCallableParameter(input.boundModule.bindings(), object);
  if (parameter == zc::none) return zc::none;
  auto receiverType = callableParameterReferenceType(input, object);
  if (receiverType == zc::none) return zc::none;

  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominalType = typeData.get<type::semantic::NominalTypeData>();

  auto field = nominalFieldShape(
      input, nominalType,
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) return zc::none;
  (void)nodeTypes;
  ZC_IF_SOME(param, parameter) {
    ZC_IF_SOME(type, receiverType) {
      ZC_IF_SOME(memberField, field) {
        return ParameterFieldShape{param, type, memberField.definition, memberField.type};
      }
    }
  }
  ZC_UNREACHABLE
}

/// \brief The implicit receiver of the inherent method enclosing a `this`
/// expression: the receiver parameter, the method and owner definitions, the
/// owner nominal type, the receiver reference type, and the receiver mode.
struct EnclosingMethodReceiver final {
  identity::CallableParameterId receiverParameter;
  identity::DefId methodDefinition;
  identity::DefId ownerDefinition;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId receiverReferenceType;
  bool receiverMutable;
};

/// \brief The impl head that owns a method definition supplied by a standalone
/// `impl` block, or none when the definition has no implementation owner.
zc::Maybe<identity::ImplId> enclosingImplementation(const BodyCheckingInput& input,
                                                    identity::DefId method) {
  ZC_IF_SOME(entry, input.boundModule.definitions().definition(method)) {
    for (const auto& owner : entry.record().owners()) {
      if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) { continue; }
      ZC_IF_SOME(key, owner.implKey()) {
        ZC_IF_SOME(impl, input.identities.implementation(key)) { return impl.handle(); }
      }
    }
  }
  return zc::none;
}

/// \brief Resolves the implicit receiver of the method enclosing a `this`
/// expression. Both a shared const receiver and a mutating mutable receiver are
/// accepted; the caller applies the slice-specific mode gate.
///
/// An inherent method names its owner through the member-signature scope. An
/// impl method's signature is module-scoped because its enclosing owner is an
/// impl rather than a definition, so its owner nominal is read from the self
/// type recorded on the verified impl head.
zc::Maybe<EnclosingMethodReceiver> enclosingMethodReceiver(const BodyCheckingInput& input,
                                                           ast::NodeId object) {
  const auto& tree = input.boundModule.tree();
  zc::Maybe<identity::CallableParameterId> receiverParameter;
  for (const auto& binding : input.boundModule.bindings().thisBindings()) {
    if (binding.expression != object) continue;
    if (receiverParameter != zc::none) { return zc::none; }
    receiverParameter = binding.binding.receiverParameter;
  }
  if (receiverParameter == zc::none) { return zc::none; }

  // The implicit receiver is declared with `Self` and is not part of the
  // callable parameter list. Resolve the enclosing method and its receiver from
  // the member-signature scope: the receiver key must name this parameter and
  // the referent is the scope's owner nominal.
  const auto& spans = input.boundModule.parsedModule();
  zc::Maybe<identity::SourceSpan> nodeSpan = spans.spanFor(tree.node(object).range);
  if (nodeSpan == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> methodDefinition;
  for (const auto& definition : input.boundModule.bindings().definitions()) {
    if (definition.kind != identity::DefinitionKind::Method ||
        !definition.site.value().is<binder::DeclarationDefinitionSite>()) {
      continue;
    }
    const ast::NodeId bodyNode =
        definition.site.value().get<binder::DeclarationDefinitionSite>().node;
    if (!tree.contains(bodyNode)) { continue; }
    auto bodySpan = spans.spanFor(tree.node(bodyNode).range);
    if (bodySpan == zc::none || nodeSpan == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(bodySpan).byteStart() <= ZC_ASSERT_NONNULL(nodeSpan).byteStart() &&
        ZC_ASSERT_NONNULL(nodeSpan).byteEnd() <= ZC_ASSERT_NONNULL(bodySpan).byteEnd()) {
      if (methodDefinition != zc::none) { return zc::none; }
      methodDefinition = definition.identity;
    }
  }
  if (methodDefinition == zc::none) { return zc::none; }

  auto receiverAuthority = input.identities.callableParameter(ZC_ASSERT_NONNULL(receiverParameter));
  if (receiverAuthority == zc::none) { return zc::none; }
  // The owner nominal of the enclosing method. An inherent method names it in
  // its member-signature scope; an impl method is module-scoped, so its owner is
  // the nominal self type recorded on the verified impl head.
  zc::Maybe<identity::DefId> ownerDefinition;
  zc::Maybe<identity::SemanticTypeId> ownerType;
  ZC_IF_SOME(impl, enclosingImplementation(input, ZC_ASSERT_NONNULL(methodDefinition))) {
    bool foundHead = false;
    for (const auto& head : input.coherence.implHeads()) {
      if (head.impl != impl) { continue; }
      foundHead = true;
      auto selfLookup = input.semanticTypes.get(head.selfType);
      if (!selfLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
      const auto& selfData = selfLookup.get<type::SemanticTypeLookup>().data();
      // A primitive self type (`impl I for str`) has no nominal field carrier
      // for a `this.<field>` projection, so it keeps its capability drain.
      if (!selfData.is<type::semantic::NominalTypeData>()) { return zc::none; }
      if (!selfData.get<type::semantic::NominalTypeData>().arguments.empty()) { return zc::none; }
      ownerType = head.selfType;
      ownerDefinition = selfData.get<type::semantic::NominalTypeData>().definition;
    }
    if (!foundHead) { return zc::none; }
  }
  zc::Maybe<identity::SemanticTypeId> receiverReferenceType;
  zc::Maybe<identity::SemanticTypeId> receiverType;
  bool receiverMutable = false;
  bool moveReceiver = false;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(methodDefinition)) { continue; }
    if (!signature.payload.variant().is<signature::CallableSignature>()) { continue; }
    const auto& callable = signature.payload.variant().get<signature::CallableSignature>();
    if (callable.receiver == zc::none || receiverType != zc::none) { return zc::none; }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if ((receiverSignature.mode != signature::ReceiverMode::Shared &&
         receiverSignature.mode != signature::ReceiverMode::Mutable &&
         receiverSignature.mode != signature::ReceiverMode::Move) ||
        receiverSignature.parameter != ZC_ASSERT_NONNULL(receiverAuthority).key()) {
      return zc::none;
    }
    moveReceiver = receiverSignature.mode == signature::ReceiverMode::Move;
    receiverMutable = receiverSignature.mode == signature::ReceiverMode::Mutable;
    if (ownerType == zc::none) {
      if (!signature.scope.variant().is<signature::MemberSignatureScope>()) { return zc::none; }
      const auto& scope = signature.scope.variant().get<signature::MemberSignatureScope>();
      // The implicit receiver carries the owner's parametric self type: open
      // type variables for a generic nominal, the zero-argument nominal for a
      // closed one. Building the empty-args nominal here would break the
      // field-shape arity check for a generic owner.
      auto selfType = parametricSelfType(input, scope.owner);
      if (selfType == zc::none) { return zc::none; }
      ownerType = ZC_ASSERT_NONNULL(selfType);
      ownerDefinition = scope.owner;
    }
    if (moveReceiver) {
      // A Move receiver is consumed by value, so the implicit `this` carries
      // the owner nominal type itself rather than a reference wrapping it.
      receiverReferenceType = ownerType;
    } else {
      auto referenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
          type::semantic::ReferenceTypeData{receiverMutable ? type::semantic::Mutability::Mutable
                                                            : type::semantic::Mutability::Const,
                                            ZC_ASSERT_NONNULL(ownerType)}));
      if (!referenceAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
      auto referenceInterned = input.semanticTypes.intern(
          zc::mv(referenceAdmitted).get<type::semantic::CanonicalTypeData>());
      if (!referenceInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
      receiverReferenceType = referenceInterned.get<type::SemanticTypeInterned>().id;
    }
    receiverType = ownerType;
  }
  if (receiverType == zc::none || receiverReferenceType == zc::none ||
      ownerDefinition == zc::none) {
    return zc::none;
  }
  auto referenceLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverReferenceType));
  if (!referenceLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& referenceData = referenceLookup.get<type::SemanticTypeLookup>().data();
  if (moveReceiver) {
    if (!referenceData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  } else if (!referenceData.is<type::semantic::ReferenceTypeData>() ||
             (referenceData.get<type::semantic::ReferenceTypeData>().mutability ==
              type::semantic::Mutability::Mutable) != receiverMutable) {
    return zc::none;
  }
  return EnclosingMethodReceiver{
      ZC_ASSERT_NONNULL(receiverParameter),     ZC_ASSERT_NONNULL(methodDefinition),
      ZC_ASSERT_NONNULL(ownerDefinition),       ZC_ASSERT_NONNULL(receiverType),
      ZC_ASSERT_NONNULL(receiverReferenceType), receiverMutable};
}

/// \brief Resolved field access through the implicit `this` receiver of an
/// inherent method: the receiver parameter root, the owner nominal type, and
/// the projected field. `receiverMutable` records the callable receiver mode;
/// a place derived from a shared receiver is never a mutable place.
struct ThisReceiverFieldShape final {
  identity::CallableParameterId receiverParameter;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId receiverReferenceType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
  bool receiverMutable;
};

/// \brief Resolves `this.field` inside an inherent method body to the
/// receiver parameter and field definition. Both a shared const receiver and a
/// mutating mutable receiver are accepted; the receiver source type is read from
/// the typed `this` expression and its mutability is returned to the caller.
zc::Maybe<ThisReceiverFieldShape> thisReceiverFieldShape(const BodyCheckingInput& input,
                                                         ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto receiver = enclosingMethodReceiver(input, object);
  if (receiver == zc::none) { return zc::none; }

  // Resolve the field against the receiver's instantiated self type: an open
  // parametric nominal for a generic owner, the zero-argument nominal for a
  // closed one. Looking it up from the resolved receiver keeps the field
  // substitution arity aligned with the owner's declared generic parameters;
  // passing an empty-args nominal would trip the substitution arity gate for a
  // generic owner.
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiver).receiverType);
  if (!receiverLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  if (!receiverData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  auto field = nominalFieldShape(
      input, receiverData.get<type::semantic::NominalTypeData>(),
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) { return zc::none; }
  return ThisReceiverFieldShape{ZC_ASSERT_NONNULL(receiver).receiverParameter,
                                ZC_ASSERT_NONNULL(receiver).receiverType,
                                ZC_ASSERT_NONNULL(receiver).receiverReferenceType,
                                ZC_ASSERT_NONNULL(field).definition,
                                ZC_ASSERT_NONNULL(field).type,
                                ZC_ASSERT_NONNULL(receiver).receiverMutable};
}

/// \brief Resolves the owner nominal definition of the destructor enclosing a
/// `this` expression. The destructor's signature scope is
/// ModuleDefinitionSignatureScope (the binder classifies it as a module-scope
/// callable), so the owner nominal cannot be read from the signature scope.
/// Walk the destructor's stable owners to find the enclosing nominal.
zc::Maybe<identity::DefId> destructorOwnerDefinition(const BodyCheckingInput& input,
                                                     ast::NodeId object) {
  auto owner = enclosingBodyOwner(input.boundModule, object);
  if (owner == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> ownerDefinition;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != ZC_ASSERT_NONNULL(owner)) { continue; }
    const auto owners = definition.record.owners();
    for (size_t remaining = owners.size(); remaining > 0; --remaining) {
      const auto& stableOwner = owners[remaining - 1];
      if (stableOwner.kind() != identity::EnclosingStableOwnerKind::Definition) { continue; }
      auto ownerKey = stableOwner.definitionKey();
      ZC_IF_SOME(key, ownerKey) {
        for (const auto& candidate : input.boundModule.definitions().definitions()) {
          if (candidate.key == key) {
            ownerDefinition = candidate.definition;
            break;
          }
        }
      }
      break;
    }
    break;
  }
  return ownerDefinition;
}

/// \brief Resolved field access through the implicit destruction place of a
/// destructor body: the owner nominal definition, the owner nominal type, a
/// mutable reference to that type, the projected field, and the field type.
///
/// RFC 0014 designs the destructor receiver as a DestructionPlace rather than
/// an ordinary callable receiver. The minimal slice admits `this.<field> =
/// <scalar-literal>` by resolving the owner nominal from the destructor's
/// enclosed signature scope and treating the place as mutable. Live destructor
/// field writes require the full RFC 0007/RFC 0014 DestructionPlace permission
/// analysis; the HIR builder dead-folds the store when the destructor is never
/// called.
struct DestructorFieldShape final {
  identity::DefId ownerDefinition;
  identity::SemanticTypeId receiverType;
  identity::SemanticTypeId receiverReferenceType;
  identity::DefId field;
  identity::SemanticTypeId fieldType;
};

/// \brief Resolves `this.field` inside a destructor body to the owner nominal
/// and field definition. The destruction place is always mutable.
zc::Maybe<DestructorFieldShape> destructorFieldShape(const BodyCheckingInput& input,
                                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto ownerDefinition = destructorOwnerDefinition(input, object);
  if (ownerDefinition == zc::none) { return zc::none; }
  auto field = nominalFieldShape(
      input, closedNominalData(ZC_ASSERT_NONNULL(ownerDefinition)),
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) { return zc::none; }
  auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ZC_ASSERT_NONNULL(ownerDefinition), {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  const auto ownerType = interned.get<type::SemanticTypeInterned>().id;
  auto referenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, ownerType}));
  if (!referenceAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto referenceInterned = input.semanticTypes.intern(
      zc::mv(referenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!referenceInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  const auto ownerReferenceType = referenceInterned.get<type::SemanticTypeInterned>().id;
  return DestructorFieldShape{ZC_ASSERT_NONNULL(ownerDefinition), ownerType, ownerReferenceType,
                              ZC_ASSERT_NONNULL(field).definition, ZC_ASSERT_NONNULL(field).type};
}

/// \brief One per-field concrete-to-existential erasure recorded inside a
/// struct literal. The field value's concrete type is erased to the declared
/// existential field type at MIR level via an Erase rvalue; the HIR builder
/// consumes the endpoints to build a HirErasureRecord for the MIR builder.
struct StructLiteralFieldErasure final {
  ast::NodeId valueNode;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId targetType;
  identity::ImplId impl;
  identity::DefId interface;
};

struct StructLiteralShape final {
  identity::DefId definition;
  identity::SemanticTypeId type;
  zc::Vector<checked::AggregateElementFact> elements;
  zc::Vector<StructLiteralFieldErasure> fieldErasures;
};

/// \brief A user-level error in a struct literal, classified so the production
/// site can drain it with a registered ZOM code instead of collapsing every
/// rejected literal into a MissingRequiredFact invariant.
struct StructLiteralRejection final {
  enum class Kind : uint8_t {
    UnknownField,
    MissingField,
    DuplicateField,
    UnsupportedIntegerField,
    UnsupportedFieldValue,
    TypeMismatch
  };
  Kind kind;
  zc::Maybe<identity::SemanticIdentifier> name;
  zc::Maybe<identity::DefId> field;
  zc::Maybe<identity::SemanticTypeId> actualType;
  zc::Maybe<identity::SemanticTypeId> expectedType;
};

using StructLiteralBuildResult = zc::Maybe<zc::OneOf<StructLiteralShape, StructLiteralRejection>>;

/// \brief The integer primitive kind of `type`, or none for non-integers.
zc::Maybe<type::semantic::PrimitiveKind> integerPrimitiveKind(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  if (kind < type::semantic::PrimitiveKind::I8 || kind > type::semantic::PrimitiveKind::Usize) {
    return zc::none;
  }
  return kind;
}

StructLiteralBuildResult buildStructLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::StructLiteralExpr) {
    return zc::none;
  }
  const auto& literal = tree.node(node);
  const ast::NodeId typeSyntax(literal.payload.words[ast::kStructLiteralExprTyWord]);
  const ast::NodeList properties{literal.payload.words[ast::kStructLiteralExprPropertiesFirstWord],
                                 literal.payload.words[ast::kStructLiteralExprPropertiesSizeWord]};
  if (!tree.contains(typeSyntax) || !tree.contains(properties)) return zc::none;
  const auto type = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                    typeSyntax, &input.importedSignatures);
  if (type == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(type));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominal = typeData.get<type::semantic::NominalTypeData>();

  // The complete declared-field set of the nominal; the inventory is the sole
  // authority for "this name is not a field", distinct from a missing fact.
  zc::Vector<identity::DefId> declaredFields;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    for (const auto field :
         nominalSignature.payload.variant().get<signature::NominalSignature>().fields) {
      declaredFields.add(field);
    }
  }
  auto fieldNamed = [&](zc::StringPtr propertyName) -> zc::Maybe<identity::DefId> {
    zc::Maybe<identity::DefId> result;
    for (const auto field : declaredFields) {
      bool named = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == field && definition.record.name() == propertyName) {
          named = true;
        }
      }
      if (!named) continue;
      if (result != zc::none) return zc::none;
      result = field;
    }
    return result;
  };

  zc::Vector<checked::AggregateElementFact> elements(properties.size);
  zc::Vector<StructLiteralFieldErasure> fieldErasures;
  zc::Vector<identity::DefId> initializedFields;
  for (uint32_t index = 0; index < properties.size; ++index) {
    const auto property = tree.list(properties)[index];
    if (!tree.contains(property) || tree.node(property).kind != ast::SyntaxKind::ObjectProperty) {
      return zc::none;
    }
    const auto& syntax = tree.node(property);
    if (syntax.payload.words[ast::kObjectPropertyShortFormWord] != 0) return zc::none;
    const ast::NodeId value(syntax.payload.words[ast::kObjectPropertyValueWord]);
    if (!tree.contains(value)) return zc::none;
    const auto propertyName =
        tree.ident(ast::IdentId(syntax.payload.words[ast::kObjectPropertyNameWord]));
    auto sourceName = identity::SemanticIdentifier::fromSource(propertyName);
    if (sourceName == zc::none) return zc::none;
    if (fieldNamed(propertyName) == zc::none) {
      return StructLiteralBuildResult(StructLiteralRejection{
          StructLiteralRejection::Kind::UnknownField, zc::mv(ZC_ASSERT_NONNULL(sourceName)),
          zc::none, zc::none, zc::none});
    }
    const auto field = nominalFieldShape(input, nominal, propertyName);
    if (field == zc::none) return zc::none;
    zc::Maybe<const checked::NodeTypeMap::Entry&> valueType;
    for (const auto& entry : nodeTypes) {
      if (entry.key != value) continue;
      if (valueType != zc::none) return zc::none;
      valueType = entry;
    }
    if (valueType == zc::none) {
      // A field value whose NodeType fact is produced in a later main-loop
      // stage (e.g. a `this.<field>` receiver read or a parameter reference)
      // is legal source the body slice cannot lower in this pre-pass. Drain
      // it as a capability rejection rather than falling through to the
      // MissingRequiredFact invariant, which would surface as an ICE.
      return StructLiteralBuildResult(
          StructLiteralRejection{StructLiteralRejection::Kind::UnsupportedFieldValue, zc::none,
                                 zc::none, zc::none, zc::none});
    }
    ZC_IF_SOME(member, field) {
      ZC_IF_SOME(sourceType, valueType) {
        for (const auto initialized : initializedFields) {
          if (initialized == member.definition) {
            return StructLiteralBuildResult(StructLiteralRejection{
                StructLiteralRejection::Kind::DuplicateField, zc::mv(ZC_ASSERT_NONNULL(sourceName)),
                zc::none, zc::none, zc::none});
          }
        }
        if (sourceType.value != member.type) {
          // A concrete value assigned to an existential field is a
          // concrete-to-dyn erasure, not a mismatch, when a unique applicable
          // impl exists. The AggregateElementFact.adjustment stays none here;
          // it is patched after the witness store freezes.
          bool erased = false;
          auto existentialRef = erasableExistentialType(input.semanticTypes, member.type);
          ZC_IF_SOME(existential, existentialRef) {
            ZC_IF_SOME(impl, selectDynEraseImpl(input, sourceType.value, existential)) {
              fieldErasures.add(StructLiteralFieldErasure{value, sourceType.value, member.type,
                                                          impl, existential.principal.definition});
              erased = true;
            }
          }
          if (!erased) {
            // An integer literal assigned to a non-i32 integer field is a valid
            // source relation the numeric-literal unification slice does not
            // implement yet; drain it as ZOM4099 like the scalar positions. Every
            // other unequal pair is a genuine type error (ZOM4009).
            const bool integerLiteralWidening =
                tree.node(value).kind == ast::SyntaxKind::IntLiteral &&
                integerPrimitiveKind(input.semanticTypes, member.type) != zc::none &&
                integerPrimitiveKind(input.semanticTypes, sourceType.value) != zc::none;
            if (integerLiteralWidening) {
              return StructLiteralBuildResult(
                  StructLiteralRejection{StructLiteralRejection::Kind::UnsupportedIntegerField,
                                         zc::none, zc::none, sourceType.value, member.type});
            }
            return StructLiteralBuildResult(
                StructLiteralRejection{StructLiteralRejection::Kind::TypeMismatch, zc::none,
                                       zc::none, sourceType.value, member.type});
          }
        }
        initializedFields.add(member.definition);
        zc::Maybe<identity::DefId> fieldDefinition = member.definition;
        zc::Maybe<checked::CoercionAdjustment> noAdjustment;
        elements.add(checked::AggregateElementFact{value, zc::mv(fieldDefinition), index,
                                                   sourceType.value, member.type,
                                                   zc::mv(noAdjustment)});
      }
    }
  }
  if (elements.size() != properties.size) return zc::none;
  for (const auto field : declaredFields) {
    bool fieldInitialized = false;
    for (const auto& initialized : initializedFields) {
      if (initialized == field) fieldInitialized = true;
    }
    if (!fieldInitialized) {
      return StructLiteralBuildResult(StructLiteralRejection{
          StructLiteralRejection::Kind::MissingField, zc::none, field, zc::none, zc::none});
    }
  }
  ZC_IF_SOME(value, type) {
    return StructLiteralBuildResult(
        StructLiteralShape{nominal.definition, value, zc::mv(elements), zc::mv(fieldErasures)});
  }
  ZC_UNREACHABLE
}

/// \brief The resolved shape of an array literal `[e0, e1, ..]` used as an
/// owner-local initializer. The array type is derived from the binding
/// annotation; every element must be a scalar literal whose type matches the
/// declared element type.
struct ArrayLiteralShape final {
  identity::SemanticTypeId type;
  identity::SemanticTypeId elementType;
  zc::Vector<checked::AggregateElementFact> elements;
};

struct ArrayLiteralElementMismatch final {
  ast::NodeId element;
  uint32_t index;
  identity::SemanticTypeId expected;
  identity::SemanticTypeId actual;
};

struct ArrayLiteralLengthMismatch final {
  identity::SemanticTypeId expected;
  identity::SemanticTypeId elementType;
  uint32_t actualLength;
};

using ArrayLiteralBuildResult =
    zc::OneOf<ArrayLiteralShape, ArrayLiteralElementMismatch, ArrayLiteralLengthMismatch>;

/// \brief Builds an annotated fixed-array literal or reports a type mismatch.
/// Returns none for literal shapes outside the admitted scalar-element subset.
zc::Maybe<ArrayLiteralBuildResult> buildArrayLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ArrayLiteral) {
    return zc::none;
  }
  const auto& literal = tree.node(node);
  const ast::NodeList elems{literal.payload.words[ast::kArrayLiteralElemsFirstWord],
                            literal.payload.words[ast::kArrayLiteralElemsSizeWord]};
  if (!tree.contains(elems)) return zc::none;

  // The array type comes from the binding annotation, not from the literal
  // itself (array literals carry no type syntax).
  auto declared = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  if (declared == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declared));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::FixedArrayTypeData>()) return zc::none;
  const auto& array = data.get<type::semantic::FixedArrayTypeData>();

  zc::Vector<checked::AggregateElementFact> elements(elems.size);
  for (uint32_t index = 0; index < elems.size; ++index) {
    const auto element = tree.list(elems)[index];
    if (!tree.contains(element) || !isScalarLiteral(tree.node(element).kind)) return zc::none;
    zc::Maybe<const checked::NodeTypeMap::Entry&> elementType;
    for (const auto& entry : nodeTypes) {
      if (entry.key != element) continue;
      if (elementType != zc::none) return zc::none;
      elementType = entry;
    }
    if (elementType == zc::none) return zc::none;
    ZC_IF_SOME(value, elementType) {
      if (value.value != array.element) {
        return ArrayLiteralBuildResult(
            ArrayLiteralElementMismatch{element, index, array.element, value.value});
      }
      zc::Maybe<identity::DefId> noField;
      zc::Maybe<checked::CoercionAdjustment> noAdjustment;
      elements.add(checked::AggregateElementFact{element, zc::mv(noField), index, value.value,
                                                 array.element, zc::mv(noAdjustment)});
    }
  }
  if (array.length != elems.size) {
    return ArrayLiteralBuildResult(
        ArrayLiteralLengthMismatch{ZC_ASSERT_NONNULL(declared), array.element, elems.size});
  }
  return ArrayLiteralBuildResult(
      ArrayLiteralShape{ZC_ASSERT_NONNULL(declared), array.element, zc::mv(elements)});
}

struct TupleLiteralShape final {
  identity::SemanticTypeId type;
  zc::Vector<checked::AggregateElementFact> elements;
};

/// \brief Resolves a tuple literal against its element types and builds the
/// per-element aggregate facts. The tuple type is inferred from the element
/// types produced by the scalar-literal pre-pass. Returns none when the node
/// is not a tuple literal, any element is not a scalar literal, or an element
/// type fact is missing.
zc::Maybe<TupleLiteralShape> buildTupleLiteral(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::TupleLiteral) {
    return zc::none;
  }
  const auto& literal = tree.node(node);
  const ast::NodeList elems{literal.payload.words[ast::kTupleLiteralElemsFirstWord],
                            literal.payload.words[ast::kTupleLiteralElemsSizeWord]};
  if (!tree.contains(elems)) return zc::none;

  zc::Vector<identity::SemanticTypeId> elementTypes(elems.size);
  zc::Vector<checked::AggregateElementFact> elements(elems.size);
  for (uint32_t index = 0; index < elems.size; ++index) {
    const auto element = tree.list(elems)[index];
    if (!tree.contains(element) || !isScalarLiteral(tree.node(element).kind)) return zc::none;
    zc::Maybe<const checked::NodeTypeMap::Entry&> elementType;
    for (const auto& entry : nodeTypes) {
      if (entry.key != element) continue;
      if (elementType != zc::none) return zc::none;
      elementType = entry;
    }
    if (elementType == zc::none) return zc::none;
    ZC_IF_SOME(value, elementType) {
      elementTypes.add(value.value);
      zc::Maybe<identity::DefId> noField;
      zc::Maybe<checked::CoercionAdjustment> noAdjustment;
      elements.add(checked::AggregateElementFact{element, zc::mv(noField), index, value.value,
                                                 value.value, zc::mv(noAdjustment)});
    }
  }
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(elementTypes)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return TupleLiteralShape{interned.get<type::SemanticTypeInterned>().id, zc::mv(elements)};
}

// Forward declaration: scalar-literal classification is defined below but is
// consulted by the primitive-comparison shape helper above it.
bool isScalarLiteral(ast::SyntaxKind kind) noexcept;

zc::Maybe<identity::SemanticTypeId> callableParameterReferenceType(const BodyCheckingInput& input,
                                                                   ast::NodeId node) {
  auto parameter = resolvedCallableParameter(input.boundModule.bindings(), node);
  if (parameter == zc::none) return zc::none;
  ZC_IF_SOME(handle, parameter) {
    auto authority = input.identities.callableParameter(handle);
    if (authority == zc::none) return zc::none;
    ZC_IF_SOME(entry, authority) {
      zc::Maybe<identity::SemanticTypeId> result;
      for (const auto& signature : input.signatureFacts.signatures()) {
        if (!signature.payload.variant().is<signature::CallableSignature>()) continue;
        const auto& callable = signature.payload.variant().get<signature::CallableSignature>();
        for (const auto& candidate : callable.parameters) {
          if (candidate.parameter != entry.key()) continue;
          if (result != zc::none) return zc::none;
          result = candidate.type;
        }
      }
      return result;
    }
  }
  return zc::none;
}

bool isIntegerIndexType(const type::SemanticTypeStore& semanticTypes,
                        identity::SemanticTypeId type) {
  auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  return kind >= type::semantic::PrimitiveKind::I8 && kind <= type::semantic::PrimitiveKind::Usize;
}

struct ReadIndexShape final {
  identity::CallableParameterId base;
  ast::NodeId baseNode;
  identity::SemanticTypeId collectionType;
  ast::NodeId indexNode;
  identity::SemanticTypeId indexType;
  identity::SemanticTypeId elementType;
};

zc::Maybe<ReadIndexShape> readIndexShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::IndexExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const ast::NodeId base(syntax.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId index(syntax.payload.words[ast::kIndexExpressionIndexWord]);
  if (!tree.contains(base) || !tree.contains(index) ||
      tree.node(base).kind != ast::SyntaxKind::IdentExpr ||
      tree.node(index).kind != ast::SyntaxKind::IntLiteral) {
    return zc::none;
  }
  auto parameter = resolvedCallableParameter(input.boundModule.bindings(), base);
  auto collection = callableParameterReferenceType(input, base);
  zc::Maybe<const checked::NodeTypeMap::Entry&> baseType;
  zc::Maybe<const checked::NodeTypeMap::Entry&> indexType;
  for (const auto& entry : nodeTypes) {
    if (entry.key == base) baseType = entry;
    if (entry.key == index) indexType = entry;
  }
  if (parameter == zc::none || collection == zc::none || baseType == zc::none ||
      indexType == zc::none) {
    return zc::none;
  }
  ZC_IF_SOME(baseValue, baseType) {
    ZC_IF_SOME(collectionValue, collection) {
      if (baseValue.value != collectionValue) return zc::none;
      ZC_IF_SOME(indexValue, indexType) {
        if (!isIntegerIndexType(input.semanticTypes, indexValue.value)) return zc::none;
        auto lookup = input.semanticTypes.get(collectionValue);
        if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
        const auto& data = lookup.get<type::SemanticTypeLookup>().data();
        zc::Maybe<identity::SemanticTypeId> element;
        if (data.is<type::semantic::DynamicArrayTypeData>()) {
          element = data.get<type::semantic::DynamicArrayTypeData>().element;
        } else if (data.is<type::semantic::SliceTypeData>()) {
          element = data.get<type::semantic::SliceTypeData>().element;
        } else if (data.is<type::semantic::FixedArrayTypeData>()) {
          element = data.get<type::semantic::FixedArrayTypeData>().element;
        }
        ZC_IF_SOME(elementValue, element) {
          ZC_IF_SOME(parameterValue, parameter) {
            return ReadIndexShape{parameterValue,   base,        collectionValue, index,
                                  indexValue.value, elementValue};
          }
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<checked::MarkerEvidence> copyEvidence(const BodyCheckingInput& input,
                                                identity::SemanticTypeId subject) {
  auto proofInput = marker::MarkerProofInput::from(input);
  if (proofInput == zc::none) return zc::none;
  ZC_IF_SOME(value, proofInput) {
    marker::MarkerProofEngine engine(zc::mv(value));
    auto proof = engine.prove(
        input.standardMarkers.definition(source::core::CoreSemanticRole::Copy), subject);
    if (!proof.is<marker::MarkerProofPositive>()) return zc::none;
    return zc::mv(proof).get<marker::MarkerProofPositive>().proof.evidence;
  }
  ZC_UNREACHABLE
}

/// \brief Shape of a primitive binary operation between two same-typed scalar
/// operands.
///
/// Each operand is a callable-parameter reference or a scalar literal of the
/// same primitive scalar type, with at least one parameter. `operation` is one
/// of the six relational comparisons (result type bool) or one of the twelve
/// arithmetic/bitwise operators (result type equal to `operandType`). Anything
/// else leaves the BinaryExpr production unsupported so the existing rejection
/// stands.
struct PrimitiveBinaryOperationShape final {
  ast::NodeId leftNode;
  ast::NodeId rightNode;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId resultType;
  PrimitiveOperation operation;
};

/// \brief One admitted primitive unary operation (`+` `-` `~` `!`) on a scalar
/// operand. The operand is a value reference (parameter or owner local) or a
/// scalar literal; at least one must be a reference. The HIR builder desugars
/// each to an equivalent binary operation, reusing the comparison-return path.
struct PrimitiveUnaryOperationShape final {
  ast::NodeId operandNode;
  identity::SemanticTypeId operandType;
  identity::SemanticTypeId resultType;
  PrimitiveOperation operation;
};

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the six relational comparisons of same-typed scalars.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. Strict identity (`===` / `!==`) and every arithmetic, bitwise, or
/// logical operator return none so their existing rejection stands.
zc::Maybe<PrimitiveOperation> scalarComparisonOperation(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Eq:
      case PrimitiveOperation::Ne:
      case PrimitiveOperation::Lt:
      case PrimitiveOperation::Le:
      case PrimitiveOperation::Gt:
      case PrimitiveOperation::Ge:
        return variant.get<PrimitiveOperation>();
      default:
        return zc::none;
    }
  }
  return zc::none;
}

/// \brief Projects a binary operator to its primitive operation when it is one
/// of the twelve arithmetic or bitwise operators of same-typed scalars, or one
/// of the two logical short-circuit operators (`&&` / `||`) on bool operands.
///
/// Reuses `OperatorKind::fromBinary` so the operator mapping lives in exactly
/// one place. The six relational comparisons (handled by
/// `scalarComparisonOperation`) and strict identity return none so their
/// existing handling stands. Unlike a comparison, the result type of the
/// arithmetic and bitwise operators is the operand type, not bool; the logical
/// operators also produce bool, but their operand type is bool too, so the
/// same contract holds.
zc::Maybe<PrimitiveOperation> scalarArithmeticOperation(ast::BinaryOperatorKind syntax) {
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Add:
      case PrimitiveOperation::Sub:
      case PrimitiveOperation::Mul:
      case PrimitiveOperation::Div:
      case PrimitiveOperation::Rem:
      case PrimitiveOperation::Pow:
      case PrimitiveOperation::Shl:
      case PrimitiveOperation::Shr:
      case PrimitiveOperation::UShr:
      case PrimitiveOperation::BitAnd:
      case PrimitiveOperation::BitOr:
      case PrimitiveOperation::BitXor:
      case PrimitiveOperation::LogicalAnd:
      case PrimitiveOperation::LogicalOr:
        return variant.get<PrimitiveOperation>();
      default:
        return zc::none;
    }
  }
  return zc::none;
}

/// \brief True when the node is the condition of an enclosing `if`, `while`,
/// or `for` statement. An arithmetic result is not bool, so it is not lowerable
/// as a condition and stays unsupported there; a comparison result is bool and
/// is lowerable in both positions.
bool isConditionPosition(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                         ast::NodeId node) {
  const auto& tree = boundModule.tree();
  bool isCondition = false;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::IfStmt &&
        ast::NodeId(syntax.payload.words[ast::kIfStmtCondWord]) == node) {
      isCondition = true;
    }
    if (syntax.kind == ast::SyntaxKind::WhileStmt &&
        ast::NodeId(syntax.payload.words[ast::kWhileStmtCondWord]) == node) {
      isCondition = true;
    }
    if (syntax.kind == ast::SyntaxKind::ForStmt &&
        ast::NodeId(syntax.payload.words[ast::kForStmtCondWord]) == node) {
      isCondition = true;
    }
  });
  return isCondition;
}

/// \brief Resolves a semantic type id to its primitive kind, or none for a
/// non-primitive (nominal, structural, or unknown) type.
zc::Maybe<type::semantic::PrimitiveKind> primitiveKindOf(
    const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId id) {
  auto lookup = semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return zc::none;
  return data.get<type::semantic::PrimitiveTypeData>().kind;
}

/// \brief Whether a dot member read targets a resolved owner local or by-value
/// parameter whose receiver carries no nominal field the body slice can read.
///
/// This is true for a primitive receiver (str, char, a numeric type, bool,
/// unit, ...), which never has a nominal field, and for a closed nominal
/// receiver whose named member does not resolve (every known field shape is
/// admitted by `ownerLocalFieldShape` / `parameterFieldShape` before this
/// guard runs). It keeps the site inside the expression capability family
/// instead of letting the missing fact reach the invariant rail. `this`
/// member reads and non-identifier receivers are not classified here.
bool isUnsupportedResolvedMemberRead(const BodyCheckingInput& input,
                                     zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return false;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object)) { return false; }
  // A chained member read (`a.b.c`) has a member expression for a receiver. No
  // field shape roots a projection at another projection, so the read is legal
  // source the slice cannot lower. Keep it on the capability rail.
  if (tree.node(object).kind == ast::SyntaxKind::MemberExpression) { return true; }
  // A member read whose receiver is a call result (`make().field`) is legal
  // source the field-projection slice cannot lower: every field shape requires
  // the receiver to be an owner local or a callable parameter. The member name
  // is resolved against the call's closed nominal result type, so the read is
  // well-typed and belongs on the capability rail rather than the invariant
  // rail. A call result whose type is unresolvable stays an invariant.
  if (tree.node(object).kind == ast::SyntaxKind::CallExpression ||
      tree.node(object).kind == ast::SyntaxKind::StructLiteralExpr) {
    // A member read on a value produced in place (`make().field`,
    // `P { x: 1 }.field`) is the same capability gap as a call result: the
    // member resolves against a closed nominal type, but no field-projection
    // shape has a place root for it.
    for (const auto& entry : nodeTypes) {
      if (entry.key != object) continue;
      auto lookup = input.semanticTypes.get(entry.value);
      if (!lookup.is<type::SemanticTypeLookup>()) { return false; }
      const auto& calledType = lookup.get<type::SemanticTypeLookup>().data();
      // Any nominal receiver, closed or instantiated, whose member read is not
      // claimed by a place-root field shape stays a capability drain rather
      // than falling through to the MissingRequiredFact invariant.
      return calledType.is<type::semantic::NominalTypeData>();
    }
    return false;
  }
  if (tree.node(object).kind != ast::SyntaxKind::IdentExpr) { return false; }
  zc::Maybe<identity::SemanticTypeId> receiverType;
  if (resolvedOwnerLocal(input.boundModule.bindings(), object) != zc::none) {
    receiverType = ownerLocalReferenceType(input, object, nodeTypes);
  } else if (resolvedCallableParameter(input.boundModule.bindings(), object) != zc::none) {
    receiverType = callableParameterReferenceType(input, object);
  }
  ZC_IF_SOME(type, receiverType) {
    if (primitiveKindOf(input.semanticTypes, type) != zc::none) { return true; }
    auto lookup = input.semanticTypes.get(type);
    if (lookup.is<type::SemanticTypeLookup>()) {
      const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
      // A `.length` read on an array-typed receiver (`a.length` where `a` is a
      // slice or array parameter) is legal source whose runtime length the
      // current slice cannot compute; only literal-initialized locals fold.
      // Drain it on the capability rail like the other unsupported member
      // reads instead of falling through to a fact invariant.
      if (typeData.is<type::semantic::SliceTypeData>() ||
          typeData.is<type::semantic::DynamicArrayTypeData>() ||
          typeData.is<type::semantic::FixedArrayTypeData>()) {
        return true;
      }
      if (typeData.is<type::semantic::NominalTypeData>()) {
        // A known field matches one of the field shapes (now including an
        // instantiated generic nominal) and never reaches this guard; an
        // unknown member name on any nominal is an unsupported member read.
        return true;
      }
    }
  }
  return false;
}

/// \brief Whether a dot member read `s.length` folds to the UTF-8 byte length
/// of a string-literal-initialized owner local at compile time.
///
/// The fold is purely structural: a Dot member access whose property is
/// `length`, whose object names an owner local, and whose local initializer is
/// a string literal. The check loop verifies the receiver type is Str and emits
/// the folded integer constant. Every other string operation stays unsupported.
bool isStringLengthFoldSite(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                            const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return false;
  }
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  if (propertyName != "length"_zc) { return false; }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  const auto binding = resolvedOwnerLocal(boundModule.bindings(), object);
  if (binding == zc::none) { return false; }
  // A `mut` binding may be written after its declaration, so the folded byte
  // length of the initializer is not necessarily the value the read observes.
  // Only an immutable binding folds; a mutable one keeps the runtime-member
  // drain, matching the HIR shape resolver which rejects the fold for a
  // mutable binding.
  if (isMutableOwnerLocal(boundModule, object)) { return false; }
  const auto initializer = ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(binding));
  if (initializer == zc::none) { return false; }
  return tree.contains(ZC_ASSERT_NONNULL(initializer)) &&
         tree.node(ZC_ASSERT_NONNULL(initializer)).kind == ast::SyntaxKind::StringLiteralExpr;
}

/// \brief Whether an index expression `a[i]` folds to the selected array
/// element at compile time.
///
/// The fold is purely structural: an IndexExpression whose base is an
/// identifier naming an owner-local whose initializer is an array literal, and
/// whose index is an integer literal. The check loop verifies the index is in
/// bounds and emits the folded element constant. Every other index access
/// stays on the ReadIndex rail.
bool isArrayIndexFoldSite(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                          const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::IndexExpression) {
    return false;
  }
  const auto& syntax = tree.node(node);
  const ast::NodeId base(syntax.payload.words[ast::kIndexExpressionObjectWord]);
  const ast::NodeId index(syntax.payload.words[ast::kIndexExpressionIndexWord]);
  if (!tree.contains(base) || tree.node(base).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(index) || tree.node(index).kind != ast::SyntaxKind::IntLiteral) {
    return false;
  }
  const auto binding = resolvedOwnerLocal(boundModule.bindings(), base);
  if (binding == zc::none) { return false; }
  const auto initializer = ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(binding));
  if (initializer == zc::none) { return false; }
  return tree.contains(ZC_ASSERT_NONNULL(initializer)) &&
         tree.node(ZC_ASSERT_NONNULL(initializer)).kind == ast::SyntaxKind::ArrayLiteral;
}

/// \brief Whether a member access `a.length` folds to the array length at
/// compile time.
///
/// The fold is purely structural: a Dot member access whose property is
/// `length`, whose object names an owner local, and whose local initializer is
/// an array literal. The check loop verifies the receiver type is a fixed
/// array and emits the folded integer constant. Every other member access
/// stays on the field-reference rail.
bool isArrayLengthFoldSite(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                           const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return false;
  }
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  if (propertyName != "length"_zc) { return false; }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  const auto binding = resolvedOwnerLocal(boundModule.bindings(), object);
  if (binding == zc::none) { return false; }
  // A `mut` array binding may be replaced wholesale after its declaration, so
  // its initializer's element count does not determine the observed length.
  // Only an immutable binding folds, matching the HIR shape resolver.
  if (isMutableOwnerLocal(boundModule, object)) { return false; }
  const auto initializer = ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(binding));
  if (initializer == zc::none) { return false; }
  return tree.contains(ZC_ASSERT_NONNULL(initializer)) &&
         tree.node(ZC_ASSERT_NONNULL(initializer)).kind == ast::SyntaxKind::ArrayLiteral;
}

/// \brief Whether a binary expression `"a" + "b"` folds to the concatenation
/// of its two string-literal operands at compile time.
///
/// The fold is purely structural: an Add binary whose two operands are both
/// string literals. The check loop verifies the operand types are Str and
/// emits the folded string constant. Every other string operation stays
/// unsupported.
bool isStringConcatFoldSite(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) { return false; }
  const auto& binary = tree.node(node);
  if (static_cast<ast::BinaryOperatorKind>(binary.payload.words[ast::kBinaryExprOpWord]) !=
      ast::BinaryOperatorKind::Add) {
    return false;
  }
  const ast::NodeId left(binary.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(binary.payload.words[ast::kBinaryExprRhsWord]);
  return tree.contains(left) && tree.contains(right) &&
         tree.node(left).kind == ast::SyntaxKind::StringLiteralExpr &&
         tree.node(right).kind == ast::SyntaxKind::StringLiteralExpr;
}

// Whether a binary node folds to a constant because both operands are scalar
// literals of the same primitive type. The result is computed at compile time
// and emitted as a scalar literal fact, so the HIR builder lowers the binary to
// a scalar constant through the literal-return path instead of requiring an
// operand the local-binary rail can anchor on. Only the arithmetic and bitwise
// families fold: a relational comparison yields bool, which the same literal
// path cannot express, and it already has its own shape.
bool isLiteralArithmeticFoldSite(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) { return false; }
  const auto& binary = tree.node(node);
  const auto syntax =
      static_cast<ast::BinaryOperatorKind>(binary.payload.words[ast::kBinaryExprOpWord]);
  ZC_IF_SOME(kind, OperatorKind::fromBinary(syntax)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return false;
    switch (variant.get<PrimitiveOperation>()) {
      case PrimitiveOperation::Add:
      case PrimitiveOperation::Sub:
      case PrimitiveOperation::Mul:
      case PrimitiveOperation::Div:
      case PrimitiveOperation::Rem:
      case PrimitiveOperation::BitAnd:
      case PrimitiveOperation::BitOr:
      case PrimitiveOperation::BitXor:
      case PrimitiveOperation::Shl:
      case PrimitiveOperation::Shr:
        break;
      default:
        return false;
    }
  }
  const ast::NodeId left(binary.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(binary.payload.words[ast::kBinaryExprRhsWord]);
  return tree.contains(left) && tree.contains(right) &&
         tree.node(left).kind == ast::SyntaxKind::IntLiteral &&
         tree.node(right).kind == ast::SyntaxKind::IntLiteral;
}

// Whether a unary node folds to a constant because its operand is an integer
// literal and the operator is one of the three integer unary operations. Such a
// node has no reference operand to anchor the operand type, so the
// primitive-unary rail cannot resolve it; the fold computes the constant
// instead.
bool isLiteralUnaryFoldSite(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return false;
  }
  const auto& unary = tree.node(node);
  auto operation = OperatorKind::fromUnary(
      static_cast<ast::UnaryOperatorKind>(unary.payload.words[ast::kUnaryExpressionOpWord]));
  if (operation == zc::none) return false;
  const auto& variant = ZC_ASSERT_NONNULL(operation).variant();
  if (!variant.is<PrimitiveOperation>()) return false;
  const auto primitive = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(unary.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return false;
  // An integer unary over an integer literal, or a logical-not over a bool
  // literal. Both fold to the result constant at compile time.
  if (primitive == PrimitiveOperation::LogicalNot) {
    return tree.node(operand).kind == ast::SyntaxKind::BoolLiteral;
  }
  if (primitive != PrimitiveOperation::Neg && primitive != PrimitiveOperation::UnaryPlus &&
      primitive != PrimitiveOperation::BitNot) {
    return false;
  }
  return tree.node(operand).kind == ast::SyntaxKind::IntLiteral;
}

// Returns true when `node` is an IdentifierReference whose binding's
// initializer is an integer cast expression. The cast's node-type fact is
// produced in stage 1, so the referencing site must be deferred alongside
// structured, direct-call, and ternary initializer references.
bool dependsOnCastLocalInitializer(const BodyCheckingInput& input, ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  zc::Vector<ast::NodeId> visited;
  ast::NodeId current = node;
  while (true) {
    const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), current);
    if (binding == zc::none) return false;
    binder::OwnerLocalBindingId bindingValue;
    ZC_IF_SOME(value, binding) { bindingValue = value; }
    const auto initializer = ownerLocalInitializer(input.boundModule, bindingValue);
    if (initializer == zc::none) return false;
    ast::NodeId initializerNode;
    ZC_IF_SOME(value, initializer) { initializerNode = value; }
    if (!tree.contains(initializerNode)) return false;
    if (tree.node(initializerNode).kind == ast::SyntaxKind::CastExpression) { return true; }
    if (tree.node(initializerNode).kind != ast::SyntaxKind::IdentExpr) return false;
    for (const auto seen : visited) {
      if (seen == initializerNode) return false;
    }
    visited.add(initializerNode);
    current = initializerNode;
  }
}

// Whether a cast node is a float-literal-to-integer cast fold candidate: the
// inner expression is a float literal. The target type is validated
// semantically by the production classifier; this predicate is shared with the
// HIR shape layer, which only sees the syntax tree.
bool isFloatToIntLiteralCastSite(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::CastExpression) {
    return false;
  }
  const ast::NodeId castExpr(tree.node(node).payload.words[ast::kCastExpressionExprWord]);
  return tree.contains(castExpr) && tree.node(castExpr).kind == ast::SyntaxKind::FloatLiteralExpr;
}

namespace {

// Builds the big-endian magnitude bytes of a non-negative integer, stripping
// leading zero bytes so zero is an empty magnitude (matching the canonical
// integer representation used by the literal facts).
zc::Array<uint8_t> magnitudeBytes(uint64_t magnitude) {
  zc::Vector<uint8_t> bytes;
  uint64_t remaining = magnitude;
  while (remaining != 0) {
    bytes.add(static_cast<uint8_t>(remaining & 0xff));
    remaining >>= 8;
  }
  auto result = zc::heapArray<uint8_t>(bytes.size());
  for (size_t index = 0; index < bytes.size(); ++index) {
    result[index] = bytes[bytes.size() - index - 1];
  }
  return result;
}

// Folds one integer binary over two integer-literal operands. Returns the
// canonical signed result, or none when the operation has no defined constant
// value at this slice (division by zero, a shift wider than the operand width,
// or a magnitude that does not fit the operand kind).
zc::Maybe<signature::CanonicalInteger> foldIntegerBinary(ast::BinaryOperatorKind syntax,
                                                         const signature::CanonicalInteger& left,
                                                         const signature::CanonicalInteger& right,
                                                         type::semantic::PrimitiveKind kind) {
  using type::semantic::PrimitiveKind;
  auto magnitudeOf = [](const signature::CanonicalInteger& value) -> zc::Maybe<uint64_t> {
    if (value.magnitude.size() > 8) return zc::none;
    uint64_t magnitude = 0;
    for (size_t index = 0; index < value.magnitude.size(); ++index) {
      magnitude = (magnitude << 8) | value.magnitude[index];
    }
    return magnitude;
  };
  auto leftMagnitude = magnitudeOf(left);
  auto rightMagnitude = magnitudeOf(right);
  if (leftMagnitude == zc::none || rightMagnitude == zc::none) return zc::none;
  const bool leftNegative = left.sign == signature::IntegerSign::Negative;
  const bool rightNegative = right.sign == signature::IntegerSign::Negative;
  const uint64_t leftValue = ZC_ASSERT_NONNULL(leftMagnitude);
  const uint64_t rightValue = ZC_ASSERT_NONNULL(rightMagnitude);
  // Width and signedness of the operand kind, so an out-of-range result is
  // refused instead of silently wrapping.
  uint64_t maxMagnitude = 0;
  bool signedKind = true;
  switch (kind) {
    case PrimitiveKind::I8:
      maxMagnitude = 128ull;
      break;
    case PrimitiveKind::I16:
      maxMagnitude = 32768ull;
      break;
    case PrimitiveKind::I32:
      maxMagnitude = 2147483648ull;
      break;
    case PrimitiveKind::I64:
    case PrimitiveKind::Isize:
      maxMagnitude = 9223372036854775808ull;
      break;
    case PrimitiveKind::U8:
      maxMagnitude = 255ull;
      signedKind = false;
      break;
    case PrimitiveKind::U16:
      maxMagnitude = 65535ull;
      signedKind = false;
      break;
    case PrimitiveKind::U32:
      maxMagnitude = 4294967295ull;
      signedKind = false;
      break;
    case PrimitiveKind::U64:
    case PrimitiveKind::Usize:
      maxMagnitude = 18446744073709551615ull;
      signedKind = false;
      break;
    default:
      return zc::none;
  }
  // Compute in unsigned space, tracking the sign separately. Only the four
  // basic operations and the shifts have a constant value this slice emits;
  // remainder follows C truncating semantics.
  bool negative = false;
  uint64_t magnitude = 0;
  switch (syntax) {
    case ast::BinaryOperatorKind::Add:
      if (leftNegative == rightNegative) {
        negative = leftNegative;
        if (leftValue > maxMagnitude - rightValue) return zc::none;
        magnitude = leftValue + rightValue;
      } else if (leftValue >= rightValue) {
        negative = leftNegative;
        magnitude = leftValue - rightValue;
      } else {
        negative = rightNegative;
        magnitude = rightValue - leftValue;
      }
      break;
    case ast::BinaryOperatorKind::Sub:
      if (leftNegative != rightNegative) {
        negative = leftNegative;
        if (leftValue > maxMagnitude - rightValue) return zc::none;
        magnitude = leftValue + rightValue;
      } else if (leftValue >= rightValue) {
        negative = leftNegative;
        magnitude = leftValue - rightValue;
      } else {
        negative = !leftNegative;
        magnitude = rightValue - leftValue;
      }
      break;
    case ast::BinaryOperatorKind::Mul:
      if (rightValue != 0 && leftValue > maxMagnitude / rightValue) return zc::none;
      negative = leftNegative != rightNegative;
      magnitude = leftValue * rightValue;
      break;
    case ast::BinaryOperatorKind::Div:
      if (rightValue == 0) return zc::none;
      negative = leftNegative != rightNegative;
      magnitude = leftValue / rightValue;
      break;
    case ast::BinaryOperatorKind::Mod:
      if (rightValue == 0) return zc::none;
      negative = leftNegative;
      magnitude = leftValue % rightValue;
      break;
    default:
      return zc::none;
  }
  // An unsigned operand kind cannot hold a negative result. A signed minimum
  // magnitude is representable, so the bound is inclusive.
  if (!signedKind && negative && magnitude != 0) return zc::none;
  if (magnitude > maxMagnitude) return zc::none;
  return signature::CanonicalInteger{negative && magnitude != 0
                                         ? signature::IntegerSign::Negative
                                         : signature::IntegerSign::NonNegative,
                                     magnitudeBytes(magnitude)};
}

// Saturating float-to-integer magnitude for the `as` cast fold. Truncates
// toward zero (Rust `as` semantics); NaN maps to zero and out-of-range values
// saturate to the target kind's minimum or maximum. Returns none when the
// target kind is not an integer primitive.
zc::Maybe<signature::CanonicalInteger> floatToIntMagnitude(double value,
                                                           type::semantic::PrimitiveKind kind) {
  using type::semantic::PrimitiveKind;
  const bool isSigned = kind == PrimitiveKind::I8 || kind == PrimitiveKind::I16 ||
                        kind == PrimitiveKind::I32 || kind == PrimitiveKind::I64 ||
                        kind == PrimitiveKind::Isize;
  const bool isUnsigned = kind == PrimitiveKind::U8 || kind == PrimitiveKind::U16 ||
                          kind == PrimitiveKind::U32 || kind == PrimitiveKind::U64 ||
                          kind == PrimitiveKind::Usize;
  if (!isSigned && !isUnsigned) return zc::none;
  // Maximum magnitude for the target kind. For signed kinds the minimum
  // magnitude is maxMagnitude, except I64/Isize whose minimum is 2^63.
  uint64_t maxMagnitude = 0;
  switch (kind) {
    case PrimitiveKind::I8:
      maxMagnitude = 127ull;
      break;
    case PrimitiveKind::I16:
      maxMagnitude = 32767ull;
      break;
    case PrimitiveKind::I32:
      maxMagnitude = 2147483647ull;
      break;
    case PrimitiveKind::I64:
      maxMagnitude = 9223372036854775807ull;
      break;
    case PrimitiveKind::Isize:
      maxMagnitude = 9223372036854775807ull;
      break;
    case PrimitiveKind::U8:
      maxMagnitude = 255ull;
      break;
    case PrimitiveKind::U16:
      maxMagnitude = 65535ull;
      break;
    case PrimitiveKind::U32:
      maxMagnitude = 4294967295ull;
      break;
    case PrimitiveKind::U64:
      maxMagnitude = 18446744073709551615ull;
      break;
    case PrimitiveKind::Usize:
      maxMagnitude = 18446744073709551615ull;
      break;
    default:
      return zc::none;
  }
  const auto zero = [] {
    return signature::CanonicalInteger{signature::IntegerSign::NonNegative, zc::Array<uint8_t>()};
  };
  if (zc::isNaN(value)) return zero();
  // Infinity saturates to the extreme value.
  if (value == zc::inf()) {
    return signature::CanonicalInteger{signature::IntegerSign::NonNegative,
                                       magnitudeBytes(maxMagnitude)};
  }
  if (value == -zc::inf()) {
    if (!isSigned) return zero();
    const uint64_t minMagnitude = (kind == PrimitiveKind::I64 || kind == PrimitiveKind::Isize)
                                      ? maxMagnitude + 1
                                      : maxMagnitude;
    return signature::CanonicalInteger{signature::IntegerSign::Negative,
                                       magnitudeBytes(minMagnitude)};
  }
  // Clamp to the int64 range before truncating so the cast is never undefined.
  constexpr double kInt64Max = 9223372036854775807.0;
  constexpr double kInt64MinAsDouble = -9223372036854775808.0;
  if (value >= kInt64Max) {
    return signature::CanonicalInteger{signature::IntegerSign::NonNegative,
                                       magnitudeBytes(maxMagnitude)};
  }
  if (value <= kInt64MinAsDouble) {
    if (!isSigned) return zero();
    const uint64_t minMagnitude = (kind == PrimitiveKind::I64 || kind == PrimitiveKind::Isize)
                                      ? maxMagnitude + 1
                                      : maxMagnitude;
    return signature::CanonicalInteger{signature::IntegerSign::Negative,
                                       magnitudeBytes(minMagnitude)};
  }
  const int64_t truncated = static_cast<int64_t>(value);
  if (truncated < 0) {
    if (!isSigned) return zero();
    // Avoid negating INT64_MIN, which overflows.
    const uint64_t magnitude = truncated == INT64_MIN ? static_cast<uint64_t>(INT64_MAX) + 1
                                                      : static_cast<uint64_t>(-truncated);
    const uint64_t minMagnitude = (kind == PrimitiveKind::I64 || kind == PrimitiveKind::Isize)
                                      ? maxMagnitude + 1
                                      : maxMagnitude;
    const uint64_t clamped = magnitude > minMagnitude ? minMagnitude : magnitude;
    return signature::CanonicalInteger{signature::IntegerSign::Negative, magnitudeBytes(clamped)};
  }
  const uint64_t magnitude = static_cast<uint64_t>(truncated);
  const uint64_t clamped = magnitude > maxMagnitude ? maxMagnitude : magnitude;
  return signature::CanonicalInteger{signature::IntegerSign::NonNegative, magnitudeBytes(clamped)};
}

// Folds one primitive unary operator over one integer-literal operand. The
// operand type decides the width and signedness bound; the result is the
// canonical signed value, or none when the operation has no defined constant at
// this slice (an unsigned kind cannot hold a negation) or the magnitude does not
// fit the operand kind.
zc::Maybe<signature::CanonicalInteger> foldIntegerUnary(checker::PrimitiveOperation operation,
                                                        const signature::CanonicalInteger& operand,
                                                        type::semantic::PrimitiveKind kind) {
  using type::semantic::PrimitiveKind;
  if (operand.magnitude.size() > 8) return zc::none;
  uint64_t magnitude = 0;
  for (size_t index = 0; index < operand.magnitude.size(); ++index) {
    magnitude = (magnitude << 8) | operand.magnitude[index];
  }
  const bool negative = operand.sign == signature::IntegerSign::Negative;
  bool signedKind = true;
  uint64_t maxMagnitude = 0;
  switch (kind) {
    case PrimitiveKind::I8:
      maxMagnitude = 128ull;
      break;
    case PrimitiveKind::I16:
      maxMagnitude = 32768ull;
      break;
    case PrimitiveKind::I32:
      maxMagnitude = 2147483648ull;
      break;
    case PrimitiveKind::I64:
    case PrimitiveKind::Isize:
      maxMagnitude = 9223372036854775808ull;
      break;
    case PrimitiveKind::U8:
      maxMagnitude = 255ull;
      signedKind = false;
      break;
    case PrimitiveKind::U16:
      maxMagnitude = 65535ull;
      signedKind = false;
      break;
    case PrimitiveKind::U32:
      maxMagnitude = 4294967295ull;
      signedKind = false;
      break;
    case PrimitiveKind::U64:
    case PrimitiveKind::Usize:
      maxMagnitude = 18446744073709551615ull;
      signedKind = false;
      break;
    default:
      return zc::none;
  }
  switch (operation) {
    case checker::PrimitiveOperation::Neg:
      // Negating the minimum magnitude is representable; an unsigned kind has no
      // negative value.
      if (!signedKind || magnitude > maxMagnitude) return zc::none;
      if (magnitude == 0) {
        return signature::CanonicalInteger{signature::IntegerSign::NonNegative, magnitudeBytes(0)};
      }
      return signature::CanonicalInteger{
          negative ? signature::IntegerSign::NonNegative : signature::IntegerSign::Negative,
          magnitudeBytes(magnitude)};
    case checker::PrimitiveOperation::UnaryPlus:
      if (magnitude > maxMagnitude) return zc::none;
      return signature::CanonicalInteger{operand.sign, magnitudeBytes(magnitude)};
    case checker::PrimitiveOperation::BitNot: {
      if (magnitude > maxMagnitude || !signedKind) return zc::none;
      // `~v` equals `-v - 1` in two's complement. For a non-negative operand
      // that is negative with magnitude `|v| + 1`; for a negative operand it is
      // non-negative with magnitude `|v| - 1`.
      if (negative) {
        // A canonical negative value always has a non-zero magnitude, but guard
        // the subtraction so a malformed sign/magnitude pair cannot underflow.
        if (magnitude == 0) return zc::none;
        return signature::CanonicalInteger{signature::IntegerSign::NonNegative,
                                           magnitudeBytes(magnitude - 1)};
      }
      if (magnitude + 1 > maxMagnitude) return zc::none;
      return signature::CanonicalInteger{signature::IntegerSign::Negative,
                                         magnitudeBytes(magnitude + 1)};
    }
    default:
      return zc::none;
  }
}

}  // namespace

namespace {
// Bound on how deep an unannotated local initializer chain may recurse while
// resolving a result type, mirroring the existential-initializer chain bound.
constexpr unsigned kUnannotatedBinaryMaxDepth = 64;

zc::Maybe<identity::SemanticTypeId> internPrimitiveKind(const BodyCheckingInput& input,
                                                        type::semantic::PrimitiveKind kind) {
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}
}  // namespace

zc::Maybe<identity::SemanticTypeId> unannotatedBinaryInitializerType(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes, unsigned depth) {
  if (depth > kUnannotatedBinaryMaxDepth) return zc::none;
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  const bool isArithmetic = comparison == zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // A typed operand anchors the result: an identifier resolving to a parameter
  // or an earlier local, or a one-level nested binary. A scalar literal carries
  // no type, so a literal-literal binary has no anchor and yields none.
  auto referenceOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operand, nodeTypes);
  };
  const ast::NodeId operands[2] = {left, right};
  zc::Maybe<identity::SemanticTypeId> operandType;
  for (const ast::NodeId operand : operands) {
    operandType = tree.node(operand).kind == ast::SyntaxKind::BinaryExpr
                      ? unannotatedBinaryInitializerType(input, operand, nodeTypes, depth + 1)
                      : referenceOperandType(operand);
    if (operandType != zc::none) break;
  }
  if (operandType == zc::none) return zc::none;
  const auto operation = ZC_ASSERT_NONNULL(comparison != zc::none ? comparison : arithmetic);
  auto primitive = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(operandType));
  if (primitive == zc::none ||
      !primitiveBinaryOperationAdmits(operation, ZC_ASSERT_NONNULL(primitive))) {
    return zc::none;
  }
  if (!isArithmetic) { return internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool); }
  return operandType;
}

/// \brief Operand types of a binary operation the shape validator refused.
struct InvalidBinaryOperandTypes final {
  identity::SemanticTypeId leftType;
  identity::SemanticTypeId rightType;
  PrimitiveOperation operation;
  bool isComparison;
};

/// \brief Classifies a refused binary operation as ill-typed, not unsupported.
///
/// `primitiveBinaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (nested operands, literal-vs-literal,
/// short-circuit operators), and operands whose types the operator is simply not
/// defined for. The first is a compiler-capability boundary and stays on the
/// invariant rail; the second is a user error and must reach the source rail as
/// `ZOM4029` for a comparison or `ZOM4028` for an arithmetic or bitwise
/// operation. Both operands must resolve to a type for the answer to be
/// trustworthy, so this returns none when either type is unknown, leaving the
/// existing fail-closed rejection in place.
///
/// An operation is ill-typed when the operand types differ, or when they agree
/// on a type the operator is not defined for (any non-scalar, including `Null`
/// and every nominal type).
zc::Maybe<InvalidBinaryOperandTypes> invalidBinaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  auto operation = comparison != zc::none ? comparison : arithmetic;
  if (operation == zc::none) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // Resolve each operand's type from the node-type facts already produced for
  // this body. A nested binary has no node-type fact yet at this point in schema
  // preorder, so an unresolved operand yields none and the caller keeps its
  // existing rejection.
  auto leftType = factEntry(nodeTypes, left);
  auto rightType = factEntry(nodeTypes, right);
  if (leftType == zc::none || rightType == zc::none) return zc::none;
  identity::SemanticTypeId leftValue;
  identity::SemanticTypeId rightValue;
  ZC_IF_SOME(entry, leftType) { leftValue = entry.value; }
  ZC_IF_SOME(entry, rightType) { rightValue = entry.value; }
  const PrimitiveOperation op = ZC_ASSERT_NONNULL(operation);
  // Operands of different types are ill-typed (ZOM has no numeric widening).
  // Same-typed operands are well-typed only when the operator is defined for
  // that primitive type; `bool + bool` or `bool < bool` are type errors even
  // though both operands agree, because arithmetic and ordering are not defined
  // for bool. A non-primitive (nominal/structural) operand is likewise ill-typed.
  if (leftValue == rightValue) {
    auto kind = primitiveKindOf(input.semanticTypes, leftValue);
    ZC_IF_SOME(value, kind) {
      if (primitiveBinaryOperationAdmits(op, value)) return zc::none;
    }
  }
  return InvalidBinaryOperandTypes{leftValue, rightValue, op, comparison != zc::none};
}

/// \brief Operand type of a unary operation the shape validator refused.
struct InvalidUnaryOperandTypes final {
  identity::SemanticTypeId operandType;
  PrimitiveOperation operation;
};

/// \brief Classifies a refused unary operation as ill-typed, not unsupported.
///
/// `primitiveUnaryOperationShape` returns none for two very different reasons:
/// a form this slice does not lower yet (a bare literal with no reference
/// anchor, an unresolvable operand), and an operand type the operator is simply
/// not defined for. The first is a compiler-capability boundary and stays on
/// the invariant rail; the second is a user error and must reach the source
/// rail as `ZOM4132`. The operand must resolve to a type for the answer to be
/// trustworthy, so this returns none when the type is unknown, leaving the
/// existing fail-closed rejection in place.
zc::Maybe<InvalidUnaryOperandTypes> invalidUnaryOperandTypes(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const auto unaryOperator =
      static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
  auto kind = OperatorKind::fromUnary(unaryOperator);
  if (kind == zc::none) return zc::none;
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<PrimitiveOperation>()) return zc::none;
  const auto operation = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return zc::none;
  // Resolve the operand's type the same way the shape validator does: a
  // reference (parameter or owner local) or a scalar literal. An unresolved
  // operand yields none and the caller keeps its existing rejection.
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) {
      operandType = parameter;
    } else {
      operandType = ownerLocalReferenceType(input, operand, nodeTypes);
    }
  } else if (isScalarLiteral(tree.node(operand).kind)) {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { operandType = entry.value; }
  }
  if (operandType == zc::none) return zc::none;
  identity::SemanticTypeId operandTypeValue;
  ZC_IF_SOME(value, operandType) { operandTypeValue = value; }
  auto operandKind = primitiveKindOf(input.semanticTypes, operandTypeValue);
  if (operandKind == zc::none ||
      primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
    return zc::none;
  }
  return InvalidUnaryOperandTypes{operandTypeValue, operation};
}

/// \brief Declared and produced types of a binary local initializer that disagree.
struct BinaryInitializerTypeMismatch final {
  identity::SemanticTypeId declaredType;
  identity::SemanticTypeId producedType;
};

/// \brief Classifies a refused binary as an initializer annotation mismatch.
///
/// `primitiveBinaryOperationShape` refuses a binary whose result type differs
/// from the annotation of the owner local it initializes (`let x: bool = a + b`)
/// by returning none, which the caller reports as a compiler invariant. That is
/// a user error and belongs on the source rail as `ZOM4009`, exactly as the
/// bare-identifier form `let x: bool = a` does.
///
/// This only answers for a binary whose operands are otherwise well-typed: same
/// primitive scalar type on both sides, so `invalidBinaryOperandTypes` has
/// already declined it. The result type is then the operand type for an
/// arithmetic operation and bool for a comparison, mirroring the shape
/// validator. Returns none when there is no annotation, when it agrees, or when
/// either operand type is unresolved, leaving the existing rejection in place.
zc::Maybe<identity::SemanticTypeId> primitiveBinaryReferenceType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode);
zc::Maybe<identity::SemanticTypeId> internBoolPrimitiveType(type::SemanticTypeStore& semanticTypes);
zc::Maybe<identity::SemanticTypeId> nestedPrimitiveBinaryResultType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode);
zc::Maybe<const signature::CallableSignature&> sameModuleCallable(const BodyCheckingInput& input,
                                                                  identity::DefId callee);

zc::Maybe<BinaryInitializerTypeMismatch> binaryInitializerTypeMismatch(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (comparison == zc::none && arithmetic == zc::none) return zc::none;
  auto declaredType = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  if (declaredType == zc::none) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // A nested binary operand's node-type fact is produced later in schema
  // preorder than the outer binary site, so fall back to the same structural
  // derivation the shape validator uses; an unresolvable operand keeps the
  // existing fail-closed rejection.
  auto resolveOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { return entry.value; }
    if (tree.node(operand).kind == ast::SyntaxKind::BinaryExpr) {
      return nestedPrimitiveBinaryResultType(input, nodeTypes, operand);
    }
    return zc::none;
  };
  auto leftType = resolveOperandType(left);
  auto rightType = resolveOperandType(right);
  if (leftType == zc::none || rightType == zc::none) return zc::none;
  identity::SemanticTypeId leftValue;
  identity::SemanticTypeId rightValue;
  ZC_IF_SOME(value, leftType) { leftValue = value; }
  ZC_IF_SOME(value, rightType) { rightValue = value; }
  // Ill-typed operands (different types, a type the operator is not defined
  // for, or a non-primitive) are the other diagnostic's business; only a
  // well-typed operand pair can have a meaningful result type to compare.
  if (leftValue != rightValue) { return zc::none; }
  {
    auto operandKind = primitiveKindOf(input.semanticTypes, leftValue);
    if (operandKind == zc::none) { return zc::none; }
    auto operationKind = comparison != zc::none ? comparison : arithmetic;
    if (!primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operationKind),
                                        ZC_ASSERT_NONNULL(operandKind))) {
      return zc::none;
    }
  }
  identity::SemanticTypeId resultType = leftValue;
  if (comparison != zc::none) {
    auto boolType = internBoolPrimitiveType(input.semanticTypes);
    if (boolType == zc::none) return zc::none;
    ZC_IF_SOME(value, boolType) { resultType = value; }
  }
  identity::SemanticTypeId declared;
  ZC_IF_SOME(value, declaredType) { declared = value; }
  if (declared == resultType) return zc::none;
  return BinaryInitializerTypeMismatch{declared, resultType};
}

/// \brief Returns the enclosing method's bare name when a node lies inside the
/// body of an inherent struct/class method.
///
/// Inherent method bodies are checked as ordinary function bodies with an
/// implicit `this` receiver, but the body checker cannot lower them yet. A
/// `this` expression inside a Method body is therefore well-formed receiver
/// syntax the later phases cannot accept; this predicate supplies the method
/// name so the rejection can be reported as a capability instead of an
/// invariant. Returns none when the node is outside every Method body (for
/// example a `this` expression in a module function, which the parser rejects
/// independently with ZOM2095).
zc::Maybe<identity::DeclaredDefinitionName> enclosingMethodName(const BodyCheckingInput& input,
                                                                ast::NodeId node) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();
  if (!tree.contains(node)) { return zc::none; }
  const source::SourceRange nodeRange = tree.node(node).range;
  zc::Maybe<identity::SourceSpan> nodeSpan = parsedModule.spanFor(nodeRange);
  for (const auto& definition : boundModule.bindings().definitions()) {
    if (definition.kind != identity::DefinitionKind::Method) { continue; }
    if (!definition.site.value().is<binder::DeclarationDefinitionSite>()) { continue; }
    const ast::NodeId bodyNode =
        definition.site.value().get<binder::DeclarationDefinitionSite>().node;
    if (!tree.contains(bodyNode)) { continue; }
    // A method body is parsed as a MethodDecl but bound as DefinitionKind::Method.
    const auto bodyKind = tree.node(bodyNode).kind;
    if (bodyKind != ast::SyntaxKind::FunctionDecl && bodyKind != ast::SyntaxKind::MethodDecl) {
      continue;
    }
    zc::Maybe<identity::SourceSpan> bodySpan = parsedModule.spanFor(tree.node(bodyNode).range);
    if (bodySpan == zc::none || nodeSpan == zc::none) { continue; }
    const auto& body = ZC_ASSERT_NONNULL(bodySpan);
    const auto& contained = ZC_ASSERT_NONNULL(nodeSpan);
    if (body.byteStart() <= contained.byteStart() && contained.byteEnd() <= body.byteEnd()) {
      // Trait methods supplied by a standalone impl block are not inherent
      // methods; the body checker drains them as ZOM4099, not ZOM4125.
      ZC_IF_SOME(entry, boundModule.definitions().definition(definition.identity)) {
        for (const auto& owner : entry.record().owners()) {
          if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) {
            return zc::none;
          }
        }
      }
      return definition.name.clone();
    }
  }
  return zc::none;
}

/// \brief Returns the enclosing method's bare name when a `this` expression is
/// the implicit receiver of an inherent struct/class method the later phases
/// cannot lower.
zc::Maybe<identity::DeclaredDefinitionName> unsupportedInherentMethodThis(
    const BodyCheckingInput& input, ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  return enclosingMethodName(input, node);
}

/// \brief Returns the enclosing method's name when a member projection has an
/// implicit `this` receiver (`this.field`) the later phases cannot lower yet.
///
/// A `this.field` read is well-formed inside an inherent method body but the
/// HIR/MIR/LIR receiver-field rail does not admit it; it must reach ZOM4125
/// rather than the owner-local field invariant.
zc::Maybe<identity::DeclaredDefinitionName> unsupportedThisFieldAccess(
    const BodyCheckingInput& input, ast::NodeId memberNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(memberNode) ||
      tree.node(memberNode).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(memberNode);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  return enclosingMethodName(input, object);
}

/// \brief Returns the resolved method when a well-formed shared-receiver
/// inherent method call on an immutable owner local cannot be lowered yet.
///
/// This mirrors concreteMethodCallShape's gates exactly, with the two receiver
/// choices inverted: the receiver is an immutable (`let`) owner local rather
/// than a `mut` one, and the resolved method's receiver mode is Shared rather
/// than Mutable. The later HIR/MIR/LIR phases do not admit this shape, so it
/// must reach a capability rejection (ZOM4125) instead of an invariant. Returns
/// none for every shape the mutable rail accepts or for malformed input, so
/// those keep their existing diagnostics.
zc::Maybe<identity::DeclaredDefinitionName> unsupportedSharedReceiverInherentMethodCall(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none ||
      isMutableOwnerLocal(input.boundModule, receiverNode)) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return zc::none;

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::DeclaredDefinitionName> selectedName;
  uint32_t parameterCount = 0;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (namedMethod) {
        for (const auto& binding : input.boundModule.bindings().definitions()) {
          if (binding.identity == candidate) { selectedName = binding.name.clone(); }
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(receiver, callable.receiver) {
          if (receiver.mode != signature::ReceiverMode::Shared) return zc::none;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
            return zc::none;
          }
          ++parameterCount;
        }
        selected = candidate;
      }
    }
  }
  if (selected == zc::none || parameterCount != arguments.size) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;
  return selectedName;
}

/// \brief Name and declared parameter count of a dot-method call on an owner
/// local, resolved without the lowering shape's receiver-mutability and arity
/// gates.
///
/// The lowering shape (`concreteMethodCallShape`) returns one undifferentiated
/// none for every unlowered call, so ordinary user errors -- wrong argument
/// count, an identifier argument, an unknown method -- would otherwise collapse
/// into a MissingRequiredFact invariant. This resolver returns none only for
/// sites that are not dot-method calls on a resolved owner-local receiver of a
/// non-generic nominal type. A uniquely resolved inherent method reports its
/// declared binding name and parameter count; an unknown or ambiguous member
/// name keeps the source spelling with `methodResolved == false`.
struct ReceiverMethodCallName final {
  identity::DeclaredDefinitionName name;
  bool methodResolved;
  uint32_t parameterCount;
};

/// \brief True when the given implementation authority declares a method with
/// the given name. Defined below, next to the resolver that shares its
/// owner-chain walk.
bool implDeclaresMethod(const BodyCheckingInput& input, identity::ImplId impl,
                        zc::StringPtr memberName);

zc::Maybe<ReceiverMethodCallName> receiverMethodCallName(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const bool ownerLocalReceiver =
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) != zc::none;
  const bool parameterReceiver =
      !ownerLocalReceiver &&
      resolvedCallableParameter(input.boundModule.bindings(), receiverNode) != zc::none;
  if (!ownerLocalReceiver && !parameterReceiver) { return zc::none; }
  zc::Maybe<identity::SemanticTypeId> receiverSourceType;
  if (ownerLocalReceiver) {
    receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  } else {
    receiverSourceType = callableParameterReferenceType(input, receiverNode);
  }
  if (receiverSourceType == zc::none) return zc::none;

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  auto sourceName = identity::DeclaredDefinitionName::fromSource(memberName);
  if (sourceName == zc::none) return zc::none;

  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    // A receiver whose type is not a closed nominal (a primitive such as str,
    // a `dyn` interface, ...) still names a dot-method call that has no
    // lowering yet, whether the receiver is an owner local or a by-value
    // parameter; drain it with the source spelling instead of an invariant.
    return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), false, 0};
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return zc::none;

  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::DeclaredDefinitionName> selectedName;
  uint32_t parameterCount = 0;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (namedMethod) {
        for (const auto& binding : input.boundModule.bindings().definitions()) {
          if (binding.identity == candidate) { selectedName = binding.name.clone(); }
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
            return zc::none;
          }
          ++parameterCount;
        }
        selected = candidate;
      }
    }
  }
  if (selected == zc::none) {
    // The method may be supplied by `impl I for T` rather than by the nominal's
    // own members. Report its declared parameter count so a genuine argument
    // mismatch stays ZOM4036 instead of collapsing into the capability drain.
    // A name declared by more than one impl is ambiguous and keeps the drain.
    auto selfCanonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::NominalTypeData{nominal.definition, {}}));
    if (selfCanonical.is<type::semantic::CanonicalTypeData>()) {
      auto selfInterned = input.semanticTypes.intern(
          zc::mv(selfCanonical).get<type::semantic::CanonicalTypeData>());
      if (selfInterned.is<type::SemanticTypeInterned>()) {
        const auto selfType = selfInterned.get<type::SemanticTypeInterned>().id;
        zc::Maybe<identity::ImplId> declaringImpl;
        bool ambiguousImpl = false;
        for (const auto& head : input.coherence.implHeads()) {
          if (head.selfType != selfType || head.genericParameters.size() != 0) { continue; }
          if (!implDeclaresMethod(input, head.impl, memberName)) { continue; }
          if (declaringImpl != zc::none) {
            ambiguousImpl = true;
            break;
          }
          declaringImpl = head.impl;
        }
        if (!ambiguousImpl && declaringImpl != zc::none) {
          auto declaringEntry = input.identities.implementation(ZC_ASSERT_NONNULL(declaringImpl));
          if (declaringEntry != zc::none) {
            const auto& declaringKey = ZC_ASSERT_NONNULL(declaringEntry).key();
            zc::Maybe<identity::DefId> implMethod;
            for (const auto& definition : input.boundModule.definitions().definitions()) {
              if (definition.record.kind() != identity::DefinitionKind::Method ||
                  definition.record.name() != memberName) {
                continue;
              }
              for (const auto& owner : definition.record.owners()) {
                if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) {
                  continue;
                }
                ZC_IF_SOME(ownerImpl, owner.implKey()) {
                  if (ownerImpl == declaringKey) { implMethod = definition.definition; }
                }
              }
            }
            ZC_IF_SOME(method, implMethod) {
              for (const auto& semanticSignature : input.signatureFacts.signatures()) {
                if (semanticSignature.definition != method ||
                    !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
                  continue;
                }
                const auto& callable =
                    semanticSignature.payload.variant().get<signature::CallableSignature>();
                return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), true,
                                              static_cast<uint32_t>(callable.parameters.size())};
              }
            }
          }
        }
      }
    }
    return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), false, 0};
  }
  if (selectedName == zc::none) return zc::none;
  return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(selectedName)), true, parameterCount};
}

/// \brief Returns the binary operator the checker does not yet implement.
///
/// Surface admission is deliberately operator-agnostic: it admits every
/// relational, arithmetic, bitwise, and logical short-circuit `BinaryExpr` of
/// the supported shape and leaves operator support to the checker, keeping that
/// contract in one place. The checker supports the six relational, the twelve
/// arithmetic and bitwise, and the two logical short-circuit operations.
/// `===` and `!==` are specified language syntax that it does not implement
/// yet, and reporting a compiler invariant for spec'd syntax is wrong --
/// `ZOM4103` says so honestly, mirroring the `ZOM4095`-`ZOM4099` family that
/// covers unadmitted body syntax.
///
/// Returns none for a supported operator, and for a syntax that maps to no
/// primitive operation at all, so those keep their existing rejection.
zc::Maybe<PrimitiveOperation> unsupportedBinaryOperator(const BodyCheckingInput& input,
                                                        ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(tree.node(node).payload.words[ast::kBinaryExprOpWord]);
  if (scalarComparisonOperation(binaryOperator) != zc::none) return zc::none;
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  if (arithmetic != zc::none) { return zc::none; }
  ZC_IF_SOME(kind, OperatorKind::fromBinary(binaryOperator)) {
    const auto& variant = kind.variant();
    if (!variant.is<PrimitiveOperation>()) return zc::none;
    return variant.get<PrimitiveOperation>();
  }
  return zc::none;
}

/// \brief True for a supported primitive comparison/arithmetic binary that has
/// no operand the local-binary slice can derive a value type from.
///
/// The shape validator resolves an operand from a callable parameter, an earlier
/// owner local, or a one-level nested binary; a scalar literal alone carries no
/// type. An identifier that resolves to neither a parameter nor a local (a
/// module-level function used as a value, `g + 1`) therefore leaves the binary
/// un-producible. Surface admission structurally lets the binary through, so the
/// checker must drain it as ZOM4099 here rather than falling to an invariant.
/// A literal-vs-literal comparison in a condition position is admitted because
/// the literal NodeType facts supply the operand type. Operands outside the
/// local-binary universe (receiver-field member reads in a method) are
/// deliberately left to their own production path.
bool primitiveBinaryLacksReferenceOperand(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return false;
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(tree.node(node).payload.words[ast::kBinaryExprOpWord]);
  if (scalarComparisonOperation(binaryOperator) == zc::none &&
      scalarArithmeticOperation(binaryOperator) == zc::none) {
    return false;
  }
  const ast::NodeId left(tree.node(node).payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(tree.node(node).payload.words[ast::kBinaryExprRhsWord]);
  bool hasReference = false;
  bool allLiterals = true;
  for (const ast::NodeId operand : {left, right}) {
    if (!tree.contains(operand)) return false;
    const auto kind = tree.node(operand).kind;
    if (kind == ast::SyntaxKind::IdentExpr) {
      allLiterals = false;
      if (callableParameterReferenceType(input, operand) != zc::none ||
          ownerLocalReferenceType(input, operand, nodeTypes) != zc::none) {
        hasReference = true;
      }
    } else if (kind == ast::SyntaxKind::BinaryExpr) {
      allLiterals = false;
      if (unannotatedBinaryInitializerType(input, operand, nodeTypes, 0) != zc::none) {
        hasReference = true;
      }
    } else if (isScalarLiteral(kind)) {
      // A literal contributes no value type; it cannot be the anchor by itself.
    } else {
      // Receiver-field reads and other non-local operands are handled elsewhere.
      return false;
    }
  }
  if (hasReference) return false;
  // A literal-vs-literal binary has no reference operand to anchor the operand
  // type. When the binary is the initializer of an annotated let binding, the
  // annotation supplies the closed primitive type, so the shape validator can
  // resolve it. When the binary is a comparison in a condition position, the
  // literal NodeType facts supply the operand type.
  if (allLiterals &&
      (ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                         node, &input.importedSignatures) != zc::none ||
       (scalarComparisonOperation(binaryOperator) != zc::none &&
        isConditionPosition(input.boundModule, node)))) {
    return false;
  }
  return true;
}

// Structural test for a `this.<field>` read operand: a dot member expression
// whose object is the implicit receiver. This is usable from the production
// classification traversal, which only has the bound module and tree (no
// `BodyCheckingInput`); the full semantic resolution (enclosing method, field
// type, receiver mutability) is left to `thisReceiverFieldShape` in the shape
// validator. A `this` base is only bound inside a method, so the structural
// shape is sufficient to schedule production.
bool isReceiverFieldRead(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return false;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  return tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::ThisExpr;
}

// An owner-local field read (`cell.value`) is a dot member expression whose
// object is an identifier resolving to an owner local. The binding and field
// type are resolved structurally by `ownerLocalFieldShape` in the shape
// validator, mirroring the receiver-field path.
bool isOwnerLocalFieldRead(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return false;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return false;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  return tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr;
}

/// \brief Resolves a value-reference operand's type the way the primitive
/// binary shape validator does: a callable parameter first, then an owner
/// local. Returns none for every other operand form.
zc::Maybe<identity::SemanticTypeId> primitiveBinaryReferenceType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  auto parameter = callableParameterReferenceType(input, operandNode);
  if (parameter != zc::none) return parameter;
  return ownerLocalReferenceType(input, operandNode, nodeTypes);
}

/// \brief Interns the canonical Bool primitive type, or none on store failure.
zc::Maybe<identity::SemanticTypeId> internBoolPrimitiveType(
    type::SemanticTypeStore& semanticTypes) {
  auto canonical = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned = semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief Derives the result type of a one-level nested primitive binary
/// operand (`a + b * c`) structurally.
///
/// The inner binary's node-type fact is produced later in schema preorder than
/// the outer binary's production site, so the result type is derived from a
/// reference operand, which resolves independent of node-type facts. Each
/// inner operand must be a reference or a scalar literal with at least one
/// reference; two-level nesting and unresolvable operands return none. A
/// comparison or logical operation yields Bool; arithmetic yields the operand
/// type.
zc::Maybe<identity::SemanticTypeId> nestedPrimitiveBinaryResultType(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId operandNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& inner = tree.node(operandNode);
  const auto innerOperator =
      static_cast<ast::BinaryOperatorKind>(inner.payload.words[ast::kBinaryExprOpWord]);
  const auto innerComparison = scalarComparisonOperation(innerOperator);
  const auto innerArithmetic = scalarArithmeticOperation(innerOperator);
  if (innerComparison == zc::none && innerArithmetic == zc::none) return zc::none;
  const bool innerIsLogical = innerArithmetic == PrimitiveOperation::LogicalAnd ||
                              innerArithmetic == PrimitiveOperation::LogicalOr;
  const bool innerIsArithmetic = innerComparison == zc::none && !innerIsLogical;
  const ast::NodeId innerLeft(inner.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId innerRight(inner.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(innerLeft) || !tree.contains(innerRight)) return zc::none;
  const bool innerLeftIsReference =
      tree.node(innerLeft).kind == ast::SyntaxKind::IdentExpr &&
      primitiveBinaryReferenceType(input, nodeTypes, innerLeft) != zc::none;
  const bool innerRightIsReference =
      tree.node(innerRight).kind == ast::SyntaxKind::IdentExpr &&
      primitiveBinaryReferenceType(input, nodeTypes, innerRight) != zc::none;
  const bool innerLeftIsLiteral = isScalarLiteral(tree.node(innerLeft).kind);
  const bool innerRightIsLiteral = isScalarLiteral(tree.node(innerRight).kind);
  // One-level bound: each inner operand is a reference or a scalar literal,
  // with at least one reference; a nested inner operand keeps two-level
  // nesting unsupported.
  if ((!innerLeftIsReference && !innerLeftIsLiteral) ||
      (!innerRightIsReference && !innerRightIsLiteral) ||
      (!innerLeftIsReference && !innerRightIsReference)) {
    return zc::none;
  }
  zc::Maybe<identity::SemanticTypeId> innerOperandType;
  if (innerLeftIsReference) {
    innerOperandType = primitiveBinaryReferenceType(input, nodeTypes, innerLeft);
  } else if (innerRightIsReference) {
    innerOperandType = primitiveBinaryReferenceType(input, nodeTypes, innerRight);
  }
  if (innerOperandType == zc::none) return zc::none;
  identity::SemanticTypeId innerOperand;
  ZC_IF_SOME(value, innerOperandType) { innerOperand = value; }
  auto innerOp = innerComparison != zc::none ? innerComparison : innerArithmetic;
  {
    auto kind = primitiveKindOf(input.semanticTypes, innerOperand);
    if (kind == zc::none ||
        !primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(innerOp), ZC_ASSERT_NONNULL(kind))) {
      return zc::none;
    }
  }
  if (innerIsArithmetic) { return innerOperand; }
  return internBoolPrimitiveType(input.semanticTypes);
}

/// \brief Classifies an arithmetic binary whose operands are both parameters
/// of the enclosing generic callable, typed with one shared type-parameter
/// key (`fn add<T>(a: T, b: T) -> T { return a + b; }`).
///
/// The template body cannot name a concrete machine carrier, so operator
/// legality against the instantiated type is deliberately not decided here; it
/// is re-validated on every substituted instance body. This only proves the
/// shape is parametrically sound: both operands are callable parameters, both
/// resolve to type-parameter data, the keys are equal, and that key is one of
/// the enclosing callable's own generic parameters. A type-parameter operand
/// paired with a concrete operand, two different keys, an owner-local operand,
/// and a parameter belonging to some other generic owner all return none.
zc::Maybe<identity::SemanticTypeId> parametricArithmeticBinary(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right) ||
      tree.node(left).kind != ast::SyntaxKind::IdentExpr ||
      tree.node(right).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  (void)nodeTypes;
  const auto leftType = callableParameterReferenceType(input, left);
  const auto rightType = callableParameterReferenceType(input, right);
  if (leftType == zc::none || rightType == zc::none) { return zc::none; }
  const auto resolveKey =
      [&](identity::SemanticTypeId type) -> zc::Maybe<identity::GenericParameterKey> {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    if (!data.is<type::semantic::TypeParameterTypeData>()) { return zc::none; }
    return data.get<type::semantic::TypeParameterTypeData>().parameter.clone();
  };
  auto leftKey = resolveKey(ZC_ASSERT_NONNULL(leftType));
  auto rightKey = resolveKey(ZC_ASSERT_NONNULL(rightType));
  if (leftKey == zc::none || rightKey == zc::none) { return zc::none; }
  if (ZC_ASSERT_NONNULL(leftKey) != ZC_ASSERT_NONNULL(rightKey)) { return zc::none; }
  const auto owner = enclosingBodyOwner(input.boundModule, node);
  if (owner == zc::none) { return zc::none; }
  auto callable = sameModuleCallable(input, ZC_ASSERT_NONNULL(owner));
  if (callable == zc::none || ZC_ASSERT_NONNULL(callable).genericParameters.size() == 0) {
    return zc::none;
  }
  for (const auto& generic : ZC_ASSERT_NONNULL(callable).genericParameters) {
    if (generic.parameter == ZC_ASSERT_NONNULL(leftKey)) { return ZC_ASSERT_NONNULL(leftType); }
  }
  return zc::none;
}

zc::Maybe<PrimitiveBinaryOperationShape> primitiveBinaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::ArrayPtr<const checked::LiteralFactMap::Entry> literals) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::BinaryExpr) return zc::none;
  const auto& syntax = tree.node(node);
  // A comparison result is bool; an arithmetic or bitwise result is the operand
  // type. A comparison is lowerable in any position; an arithmetic operation is
  // lowerable only outside a condition, since a non-bool value cannot drive an
  // `if` / `while` discriminant. The logical short-circuit operators (`&&` /
  // `||`) produce bool like a comparison and are lowerable in any position.
  const auto binaryOperator =
      static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
  auto comparison = scalarComparisonOperation(binaryOperator);
  auto arithmetic = scalarArithmeticOperation(binaryOperator);
  const bool isLogical =
      arithmetic == PrimitiveOperation::LogicalAnd || arithmetic == PrimitiveOperation::LogicalOr;
  const bool isArithmetic = comparison == zc::none && arithmetic != zc::none && !isLogical;
  auto operation = comparison != zc::none ? comparison : arithmetic;
  if (operation == zc::none) return zc::none;
  if (isArithmetic && isConditionPosition(input.boundModule, node)) return zc::none;
  const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
  const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
  if (!tree.contains(left) || !tree.contains(right)) return zc::none;
  // Parametric template body: an arithmetic binary over two parameters of the
  // enclosing generic callable that share one type-parameter key (`a + b` in
  // `fn add<T>(a: T, b: T) -> T`). The concrete operator legality is not
  // decidable in the template; it is re-validated on every substituted
  // instance, so only arithmetic over two same-key generic parameters is
  // admitted here. Comparisons, mixed parameter/local operands, and literals
  // keep the concrete scalar path below.
  if (isArithmetic) {
    auto parametric = parametricArithmeticBinary(input, node, nodeTypes);
    if (parametric != zc::none) {
      return PrimitiveBinaryOperationShape{left, right, ZC_ASSERT_NONNULL(parametric),
                                           ZC_ASSERT_NONNULL(parametric),
                                           ZC_ASSERT_NONNULL(arithmetic)};
    }
  }
  // Each operand is either a value reference (an IdentExpr resolving to a
  // callable parameter or an owner local) or a scalar literal. A
  // literal-vs-literal operation is admitted only as a comparison in a
  // condition position or as the initializer of an annotated let binding,
  // where the operand type is resolved from the literal NodeType facts or the
  // annotation respectively. The owner-local operand form supports a
  // primitive binary as a local initializer whose operand is an earlier local
  // (e.g. `let y: T = x * b`).
  auto referenceType = [&](ast::NodeId operandNode) -> zc::Maybe<identity::SemanticTypeId> {
    return primitiveBinaryReferenceType(input, nodeTypes, operandNode);
  };
  // A field operand is a `this.<field>` projection read inside an inherent
  // method or an owner-local field read (`cell.value`). Its operand type is
  // the field type. Like a nested operand, its node-type fact is produced at
  // a later production stage than the binary, so it is validated
  // structurally here rather than through a node-type fact lookup.
  auto receiverFieldType = [&](ast::NodeId operandNode) -> zc::Maybe<identity::SemanticTypeId> {
    ZC_IF_SOME(shape, thisReceiverFieldShape(input, operandNode)) { return shape.fieldType; }
    ZC_IF_SOME(shape, ownerLocalFieldShape(input, operandNode, nodeTypes)) {
      return shape.fieldType;
    }
    return zc::none;
  };
  // A nested operand is itself a one-level primitive binary (`a + b * c`).
  // nestedPrimitiveBinaryResultType derives its result type structurally
  // because the inner binary node-type fact is produced later in schema
  // preorder; two-level nesting and unresolvable operands are rejected there.
  const bool leftIsNested = tree.node(left).kind == ast::SyntaxKind::BinaryExpr;
  const bool rightIsNested = tree.node(right).kind == ast::SyntaxKind::BinaryExpr;
  // Exactly one operand may be nested in this slice; both operands nested stays
  // unsupported so its existing rejection stands.
  if (leftIsNested && rightIsNested) { return zc::none; }
  const bool leftIsReference =
      tree.node(left).kind == ast::SyntaxKind::IdentExpr && referenceType(left) != zc::none;
  const bool rightIsReference =
      tree.node(right).kind == ast::SyntaxKind::IdentExpr && referenceType(right) != zc::none;
  const bool leftIsLiteral = isScalarLiteral(tree.node(left).kind);
  const bool rightIsLiteral = isScalarLiteral(tree.node(right).kind);
  const bool leftIsReceiverField =
      (isReceiverFieldRead(tree, left) || isOwnerLocalFieldRead(tree, left)) &&
      receiverFieldType(left) != zc::none;
  const bool rightIsReceiverField =
      (isReceiverFieldRead(tree, right) || isOwnerLocalFieldRead(tree, right)) &&
      receiverFieldType(right) != zc::none;
  auto leftNestedType =
      leftIsNested ? nestedPrimitiveBinaryResultType(input, nodeTypes, left) : zc::none;
  auto rightNestedType =
      rightIsNested ? nestedPrimitiveBinaryResultType(input, nodeTypes, right) : zc::none;
  if (leftIsNested && leftNestedType == zc::none) { return zc::none; }
  if (rightIsNested && rightNestedType == zc::none) { return zc::none; }
  if ((!leftIsReference && !leftIsLiteral && !leftIsNested && !leftIsReceiverField) ||
      (!rightIsReference && !rightIsLiteral && !rightIsNested && !rightIsReceiverField)) {
    return zc::none;
  }
  // A literal-vs-literal binary has no reference operand to anchor the operand
  // type. When the binary is the initializer of an annotated let binding, the
  // annotation supplies the closed primitive type, and the fallback below
  // resolves it. When the binary is a comparison in a condition position, the
  // literal NodeType facts supply the operand type.
  const bool literalVsLiteral = !leftIsReference && !rightIsReference && !leftIsNested &&
                                !rightIsNested && !leftIsReceiverField && !rightIsReceiverField;
  const bool literalVsLiteralCondition =
      literalVsLiteral && comparison != zc::none && isConditionPosition(input.boundModule, node);
  if (literalVsLiteral && !literalVsLiteralCondition) {
    auto declaredType = ownerLocalInitializerDeclaredType(
        input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
    if (declaredType == zc::none) return zc::none;
  }
  // Derive the shared operand type from a reference operand, then from a
  // receiver-field operand, or from a nested operand's result type when no
  // operand is a plain reference; both operands must agree on this primitive
  // scalar type.
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (leftIsReference) {
    operandType = referenceType(left);
  } else if (rightIsReference) {
    operandType = referenceType(right);
  } else if (leftIsReceiverField) {
    operandType = receiverFieldType(left);
  } else if (rightIsReceiverField) {
    operandType = receiverFieldType(right);
  } else if (leftIsNested) {
    operandType = leftNestedType;
  } else if (rightIsNested) {
    operandType = rightNestedType;
  }
  if (operandType == zc::none) {
    // A literal-vs-literal binary has no reference operand to anchor the
    // operand type. When the binary is the initializer of an annotated let
    // binding, the annotation supplies the closed primitive type. When the
    // binary is a comparison in a condition position, the left literal's
    // NodeType fact supplies the operand type.
    if (literalVsLiteralCondition) {
      ZC_IF_SOME(entry, factEntry(nodeTypes, left)) { operandType = entry.value; }
    } else {
      operandType =
          ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                            input.semanticTypes, node, &input.importedSignatures);
    }
  }
  if (operandType == zc::none) { return zc::none; }
  identity::SemanticTypeId operand;
  ZC_IF_SOME(value, operandType) { operand = value; }
  {
    auto operandKind = primitiveKindOf(input.semanticTypes, operand);
    if (operandKind == zc::none ||
        !primitiveBinaryOperationAdmits(ZC_ASSERT_NONNULL(operation),
                                        ZC_ASSERT_NONNULL(operandKind))) {
      return zc::none;
    }
  }
  // A nested operand's result type must equal the shared operand type; a
  // comparison-under-arithmetic form (a bool inner feeding a non-bool parent) is
  // rejected here.
  if (leftIsNested) {
    bool nestedOk = false;
    ZC_IF_SOME(value, leftNestedType) { nestedOk = value == operand; }
    if (!nestedOk) return zc::none;
  }
  if (rightIsNested) {
    bool nestedOk = false;
    ZC_IF_SOME(value, rightNestedType) { nestedOk = value == operand; }
    if (!nestedOk) return zc::none;
  }
  // Cross-check one operand's node-type fact (and, for a literal operand, its
  // literal fact) against the shared operand type. The literal template mirrors
  // the call-argument literal validation. A nested operand is validated by its
  // own production site and only needs its result type to agree (checked above),
  // since its node-type fact is produced later in schema preorder.
  auto operandMatches = [&](ast::NodeId operandNode, bool isReference, bool isLiteral,
                            bool isNested, bool isReceiverField) -> bool {
    if (isNested) return true;
    // A receiver-field read is validated structurally: the projected field type
    // must equal the shared operand type. Its node-type fact is produced at a
    // later production stage than the binary, so a node-type lookup here would
    // always miss.
    if (isReceiverField) {
      auto fieldType = receiverFieldType(operandNode);
      bool fieldOk = false;
      ZC_IF_SOME(value, fieldType) { fieldOk = value == operand; }
      return fieldOk;
    }
    zc::Maybe<const checked::NodeTypeMap::Entry&> typeFact;
    for (const auto& entry : nodeTypes) {
      if (entry.key == operandNode) typeFact = entry;
    }
    if (typeFact == zc::none) {
      // A reference to an owner local whose own initializer is still being
      // produced has no node-type fact at this site yet. Resolve the operand
      // type from the binding instead; `referenceType` reads the binding's
      // declared annotation, tuple-destructure element type, or structurally
      // derived binary result, so it agrees with what the reference's own
      // production site will compute.
      //
      // This resolves types; it does not admit shapes. Every downstream stage
      // keeps its own barrier: an unannotated ternary or match initializer has
      // no resolvable type here and stays rejected, and an annotated one that
      // does resolve still meets the HIR whole-body predicate and the MIR
      // capability rail, so it drains rather than reaching a lowering that
      // cannot emit it. A literal operand has no binding rail and still
      // requires a fact.
      if (!isReference) return false;
      auto resolved = referenceType(operandNode);
      bool referenceOk = false;
      ZC_IF_SOME(value, resolved) { referenceOk = value == operand; }
      return referenceOk;
    }
    bool typeOk = false;
    ZC_IF_SOME(entry, typeFact) { typeOk = entry.value == operand; }
    if (!typeOk) return false;
    if (isReference) {
      auto resolved = referenceType(operandNode);
      bool referenceOk = false;
      ZC_IF_SOME(value, resolved) { referenceOk = value == operand; }
      return referenceOk;
    }
    if (!isLiteral) return false;
    zc::Maybe<const checked::LiteralFactMap::Entry&> literalFact;
    for (const auto& entry : literals) {
      if (entry.key == operandNode) literalFact = entry;
    }
    bool literalOk = false;
    ZC_IF_SOME(entry, literalFact) {
      literalOk = entry.value.node == operandNode && entry.value.type == operand;
    }
    return literalOk;
  };
  if (!operandMatches(left, leftIsReference, leftIsLiteral, leftIsNested, leftIsReceiverField) ||
      !operandMatches(right, rightIsReference, rightIsLiteral, rightIsNested,
                      rightIsReceiverField)) {
    return zc::none;
  }
  // A comparison or a logical short-circuit operation produces bool; an
  // arithmetic or bitwise operation produces the shared operand type.
  identity::SemanticTypeId resultType = operand;
  if (!isArithmetic) {
    auto canonical = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
        type::semantic::PrimitiveTypeData{type::semantic::PrimitiveKind::Bool}));
    if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto interned =
        input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
    resultType = interned.get<type::SemanticTypeInterned>().id;
  }
  // When the binary is an owner-local initializer, its result type must match the
  // local's declared annotation type; a mismatch (e.g. `let x: bool = a + b`)
  // fails closed here.
  auto declaredType = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, node, &input.importedSignatures);
  ZC_IF_SOME(declared, declaredType) {
    if (declared != resultType) return zc::none;
  }
  return PrimitiveBinaryOperationShape{left, right, operand, resultType,
                                       ZC_ASSERT_NONNULL(operation)};
}

zc::Maybe<PrimitiveUnaryOperationShape> primitiveUnaryOperationShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto& syntax = tree.node(node);
  const auto unaryOperator =
      static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
  auto kind = OperatorKind::fromUnary(unaryOperator);
  if (kind == zc::none) return zc::none;
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<PrimitiveOperation>()) return zc::none;
  const auto operation = variant.get<PrimitiveOperation>();
  const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand)) return zc::none;
  // The operand is a value reference (parameter or owner local) or a scalar
  // literal. At least one must be a reference; a literal-only unary has no
  // place to lower and is left unsupported.
  auto referenceType = [&](ast::NodeId operandNode) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operandNode) || tree.node(operandNode).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
    auto parameter = callableParameterReferenceType(input, operandNode);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operandNode, nodeTypes);
  };
  zc::Maybe<identity::SemanticTypeId> operandType;
  if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
    operandType = referenceType(operand);
  } else if (isScalarLiteral(tree.node(operand).kind)) {
    ZC_IF_SOME(entry, factEntry(nodeTypes, operand)) { operandType = entry.value; }
  }
  if (operandType == zc::none) { return zc::none; }
  identity::SemanticTypeId operandTypeValue;
  ZC_IF_SOME(value, operandType) { operandTypeValue = value; }
  auto operandKind = primitiveKindOf(input.semanticTypes, operandTypeValue);
  if (operandKind == zc::none ||
      !primitiveUnaryOperationAdmits(operation, ZC_ASSERT_NONNULL(operandKind))) {
    return zc::none;
  }
  // Prefix increment/decrement (`++x` / `--x`) writes to its operand, so the
  // operand must be a mutable owner local. Parameters and non-mut locals are
  // capability gaps the HIR write path cannot lower yet; the postfix path
  // applies the same gate.
  if ((operation == PrimitiveOperation::PreIncrement ||
       operation == PrimitiveOperation::PreDecrement) &&
      !isMutableOwnerLocal(input.boundModule, operand)) {
    return zc::none;
  }
  // LogicalNot produces bool; the arithmetic unary operators produce the
  // operand type.
  if (operation == PrimitiveOperation::LogicalNot) {
    auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
    if (boolType == zc::none) return zc::none;
    return PrimitiveUnaryOperationShape{operand, operandTypeValue, ZC_ASSERT_NONNULL(boolType),
                                        operation};
  }
  return PrimitiveUnaryOperationShape{operand, operandTypeValue, operandTypeValue, operation};
}

struct ReferenceReborrowShape final {
  ast::NodeId dereference;
  ast::NodeId source;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId referentType;
};

/// \brief Finds the nearest enclosing UnsafeBlockExpr ancestor of `target`
/// within the subtree rooted at `root`. The AST has no parent pointers, so
/// this walks the tree tracking the unsafe-block stack. Returns the nearest
/// enclosing unsafe block, or none when the target is outside every unsafe
/// block.
void findEnclosingUnsafe(const ast::Tree& tree, ast::NodeId node, ast::NodeId target,
                         zc::Vector<ast::NodeId>& unsafeStack, zc::Maybe<ast::NodeId>& result,
                         bool& done) {
  if (done) return;
  const auto& syntax = tree.node(node);
  bool pushed = false;
  if (syntax.kind == ast::SyntaxKind::UnsafeBlockExpr) {
    unsafeStack.add(node);
    pushed = true;
  }
  if (node == target) {
    if (!unsafeStack.empty()) { result = unsafeStack[unsafeStack.size() - 1]; }
    done = true;
    return;
  }
  ast::visitChildNodeIds(tree, syntax, [&](ast::NodeId child) {
    if (!done) findEnclosingUnsafe(tree, child, target, unsafeStack, result, done);
  });
  if (pushed) unsafeStack.pop();
}

zc::Maybe<ast::NodeId> enclosingUnsafeBlock(const ast::Tree& tree, ast::NodeId root,
                                            ast::NodeId target) {
  zc::Vector<ast::NodeId> unsafeStack;
  zc::Maybe<ast::NodeId> result;
  bool done = false;
  findEnclosingUnsafe(tree, root, target, unsafeStack, result, done);
  return result;
}

zc::Maybe<identity::SemanticTypeId> referenceSourceType(
    const BodyCheckingInput& input, ast::NodeId source,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  auto local = ownerLocalReferenceType(input, source, nodeTypes);
  if (local != zc::none) return local;
  return callableParameterReferenceType(input, source);
}

zc::Maybe<ReferenceReborrowShape> referenceReborrowShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(node).payload.words[ast::kUnaryExpressionOpWord]);
  if (operation != ast::UnaryOperatorKind::Ref && operation != ast::UnaryOperatorKind::RefMut) {
    return zc::none;
  }
  const ast::NodeId dereference(tree.node(node).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(dereference) ||
      tree.node(dereference).kind != ast::SyntaxKind::UnaryExpression ||
      static_cast<ast::UnaryOperatorKind>(
          tree.node(dereference).payload.words[ast::kUnaryExpressionOpWord]) !=
          ast::UnaryOperatorKind::Deref) {
    return zc::none;
  }
  const ast::NodeId source(tree.node(dereference).payload.words[ast::kUnaryExpressionOperandWord]);
  auto sourceType = referenceSourceType(input, source, nodeTypes);
  if (sourceType == zc::none) return zc::none;
  ZC_IF_SOME(type, sourceType) {
    auto lookup = input.semanticTypes.get(type);
    if (!lookup.is<type::SemanticTypeLookup>() ||
        !lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ReferenceTypeData>()) {
      return zc::none;
    }
    const auto& reference =
        lookup.get<type::SemanticTypeLookup>().data().get<type::semantic::ReferenceTypeData>();
    const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                        ? type::semantic::Mutability::Const
                                        : type::semantic::Mutability::Mutable;
    if (reference.mutability != expectedMutability) return zc::none;
    return ReferenceReborrowShape{dereference, source, type, reference.referent};
  }
  ZC_UNREACHABLE
}

struct LocalBorrowShape final {
  ast::NodeId source;
  identity::SemanticTypeId sourceType;
  identity::SemanticTypeId type;
  type::semantic::Mutability mutability;
};

zc::Maybe<LocalBorrowShape> localBorrowShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::UnaryExpression) {
    return zc::none;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(node).payload.words[ast::kUnaryExpressionOpWord]);
  if (operation != ast::UnaryOperatorKind::Ref && operation != ast::UnaryOperatorKind::RefMut) {
    return zc::none;
  }
  const ast::NodeId operand(tree.node(node).payload.words[ast::kUnaryExpressionOperandWord]);
  if (!tree.contains(operand) || tree.node(operand).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), operand) == zc::none) {
    return zc::none;
  }
  auto sourceType = ownerLocalReferenceType(input, operand, nodeTypes);
  if (sourceType == zc::none) return zc::none;
  const auto expectedMutability = operation == ast::UnaryOperatorKind::Ref
                                      ? type::semantic::Mutability::Const
                                      : type::semantic::Mutability::Mutable;
  auto canonical = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{expectedMutability, ZC_ASSERT_NONNULL(sourceType)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return LocalBorrowShape{operand, ZC_ASSERT_NONNULL(sourceType),
                          interned.get<type::SemanticTypeInterned>().id, expectedMutability};
}

struct DirectCallableShape final {
  identity::DefId callee;
  identity::SemanticTypeId calleeType;
  identity::SemanticTypeId success;
  zc::Maybe<identity::SemanticTypeId> raises;
  zc::Vector<identity::SemanticTypeId> parameters;
};

/// \brief One resolved generic direct call: the resolved parameter mapping in
/// canonical generic-parameter order plus the substituted scalar shape.
/// `carrierAdmitted` records whether every substituted parameter and the
/// success type belongs to the RFC 0056 first-slice carrier set; the call arm
/// still runs ordinary argument conformance (literal narrowing, ZOM4009)
/// before the carrier rejection so user diagnostics win over ZOM4099.
struct GenericCallAdmission final {
  identity::DefId callee;
  zc::Vector<identity::GenericParameterKey> parameterKeys;
  zc::Vector<identity::SemanticTypeId> arguments;
  identity::SemanticTypeId calleeType;
  zc::Vector<identity::SemanticTypeId> parameters;
  identity::SemanticTypeId success;
  zc::Maybe<identity::SemanticTypeId> raises;
  bool carrierAdmitted;
};

/// \brief Carrier set admitted by the RFC 0056 monomorphization slices.
///
/// i32 and bool are the stage-4 direct-return/initializer scalar carriers;
/// i64 joins for the same emitted shapes because the LIR and LLVM rails derive
/// every integer width from the semantic carrier.
bool isMonoSliceCarrier(const type::semantic::TypeData& data) {
  if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  return kind == type::semantic::PrimitiveKind::I32 || kind == type::semantic::PrimitiveKind::I64 ||
         kind == type::semantic::PrimitiveKind::Bool;
}

zc::Maybe<const signature::CallableSignature&> sameModuleCallable(const BodyCheckingInput& input,
                                                                  identity::DefId callee) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != callee) continue;
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) return zc::none;
    return semanticSignature.payload.variant().get<signature::CallableSignature>();
  }
  return zc::none;
}

/// \brief Resolved closure value: the anonymous closure definition and its
/// structural function type.
struct ClosureValueShape final {
  identity::DefId closure;
  identity::SemanticTypeId functionType;
};

/// \brief The single admitted RFC 0058 B1 capture: one inferred, by-value Copy
/// scalar owner local read by a block-body function-expression closure.
struct AdmittedScalarCapture final {
  binder::OwnerLocalBindingId binding;
  ast::NodeId referenceNode;
  identity::SemanticTypeId type;
};

bool isMutableOwnerLocal(const driver::module_graph_query::CheckerBoundModuleView& boundModule,
                         ast::NodeId reference);

/// \brief Classify one captured read of an enclosing owner local. Returns the
/// admitted capture when the identifier resolves to an initialized, read-only
/// owner-local scalar (i32/bool) with an explicit declared type.
zc::Maybe<AdmittedScalarCapture> classifyCapturedScalar(const BodyCheckingInput& input,
                                                        ast::NodeId valueNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(valueNode) || tree.node(valueNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), valueNode);
  if (binding == zc::none) { return zc::none; }
  const auto targetBinding = ZC_ASSERT_NONNULL(binding);
  // A `let mut` local (including an implicitly mutable for-loop init) is
  // outside the Copy scalar slice.
  if (isMutableOwnerLocal(input.boundModule, valueNode)) { return zc::none; }
  const auto initializer = ownerLocalInitializer(input.boundModule, targetBinding);
  if (initializer == zc::none) { return zc::none; }
  // Only an explicitly annotated scalar local is admitted; inferring the
  // captured type keeps draining until the general capture layout lands.
  auto declared =
      ownerLocalInitializerDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                        ZC_ASSERT_NONNULL(initializer), &input.importedSignatures);
  if (declared == zc::none) { return zc::none; }
  const auto capturedType = ZC_ASSERT_NONNULL(declared);
  auto lookup = input.semanticTypes.get(capturedType);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::PrimitiveTypeData>()) { return zc::none; }
  const auto primitiveKind = typeData.get<type::semantic::PrimitiveTypeData>().kind;
  if (primitiveKind != type::semantic::PrimitiveKind::I32 &&
      primitiveKind != type::semantic::PrimitiveKind::Bool) {
    return zc::none;
  }
  return AdmittedScalarCapture{targetBinding, valueNode, capturedType};
}

/// \brief True for an integer arithmetic binary operator admitted in a B2
/// capturing closure body. Comparison and logical operators stay drained.
bool isIntegerArithmeticBinarySyntax(const ast::Tree& tree, ast::NodeId binary) {
  if (!tree.contains(binary) || tree.node(binary).kind != ast::SyntaxKind::BinaryExpr) {
    return false;
  }
  auto kind = checker::OperatorKind::fromBinary(static_cast<ast::BinaryOperatorKind>(
      tree.node(binary).payload.words[ast::kBinaryExprOpWord]));
  if (kind == zc::none) { return false; }
  const auto& variant = ZC_ASSERT_NONNULL(kind).variant();
  if (!variant.is<checker::PrimitiveOperation>()) { return false; }
  switch (variant.get<checker::PrimitiveOperation>()) {
    case checker::PrimitiveOperation::Add:
    case checker::PrimitiveOperation::Sub:
    case checker::PrimitiveOperation::Mul:
    case checker::PrimitiveOperation::Div:
    case checker::PrimitiveOperation::Rem:
    case checker::PrimitiveOperation::Shl:
    case checker::PrimitiveOperation::Shr:
    case checker::PrimitiveOperation::UShr:
    case checker::PrimitiveOperation::BitAnd:
    case checker::PrimitiveOperation::BitOr:
    case checker::PrimitiveOperation::BitXor:
      return true;
    default:
      return false;
  }
}

/// \brief Classifies the flagged RFC 0058 B1/B2 capturing closure.
///
/// Returns the ordered (owner-local declaration preorder) inferred by-value
/// Copy scalar captures for a block-body `fn` expression in one of two
/// admitted shapes:
///
/// 1. Zero declared parameters. The sole body statement returns one captured
///    identifier (`return a;`) or one integer-arithmetic binary whose two
///    leaves are captured identifiers (`return a + b;`, `a + a` admitted with
///    one capture).
/// 2. One declared by-value i32 parameter. The sole body statement returns one
///    integer-arithmetic binary whose leaves are the closure's own declared
///    parameter and one captured identifier in either order (`return n + a;`);
///    exactly one capture is published.
///
/// Every other capture shape (two or more declared parameters, a parameter
/// capture mixed into a zero-parameter closure, the paren-arrow spelling, three
/// or more captures, captured references, moves, mutation, comparisons,
/// nested/non-identifier operands, explicit `use []`, mismatched result type)
/// returns none so the caller keeps the ZOM4099 capability drain.
zc::Maybe<zc::Vector<AdmittedScalarCapture>> admittedScalarCaptureSet(
    const BodyCheckingInput& input, const binder::AnonymousOwnerLocalKey& closureKey,
    ast::NodeId closureNode) {
  const auto& tree = input.boundModule.tree();
  const bool closureIsFunctionExpression =
      tree.node(closureNode).kind == ast::SyntaxKind::FunctionExpression;
  if (!tree.contains(closureNode) ||
      (tree.node(closureNode).kind != ast::SyntaxKind::FunctionExpression &&
       tree.node(closureNode).kind != ast::SyntaxKind::LambdaExpression)) {
    return zc::none;
  }
  const auto& closureExpr = tree.node(closureNode);
  // Generic parameters and an explicit capture clause are outside B2. A
  // paren-arrow lambda has no type-parameter or explicit-capture slot; its
  // raises slot uses the lambda word.
  if (closureIsFunctionExpression &&
      (tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionTypeParamsIdWord])) ||
       tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionCapturesIdWord])) ||
       tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionRaisesTyWord])))) {
    return zc::none;
  }
  if (!closureIsFunctionExpression &&
      tree.contains(ast::NodeId(closureExpr.payload.words[ast::kLambdaExpressionRaisesTyWord]))) {
    return zc::none;
  }
  ast::NodeId valueNode;
  if (closureIsFunctionExpression) {
    const ast::NodeId bodyNode(closureExpr.payload.words[ast::kFunctionExpressionBodyWord]);
    if (!tree.contains(bodyNode) || tree.node(bodyNode).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    const ast::NodeList statements{tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsFirstWord],
                                   tree.node(bodyNode).payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!tree.contains(statements) || statements.size != 1) { return zc::none; }
    ast::NodeId soleStatement = tree.list(statements)[0];
    // A block statement list holds StatementListItem wrappers; unwrap one level.
    if (tree.contains(soleStatement) &&
        tree.node(soleStatement).kind == ast::SyntaxKind::StatementListItem) {
      soleStatement =
          ast::NodeId(tree.node(soleStatement).payload.words[ast::kStatementListItemItemWord]);
    }
    if (!tree.contains(soleStatement) ||
        tree.node(soleStatement).kind != ast::SyntaxKind::ReturnStmt) {
      return zc::none;
    }
    valueNode = ast::NodeId(tree.node(soleStatement).payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(valueNode)) { return zc::none; }
  } else {
    // An expression-body paren-arrow lambda carries its sole yield in the
    // expression-body word with no block body word. The slice-2 expr-body
    // capture forms yield one captured identifier directly, combine two
    // captured identifiers in one integer arithmetic binary, or combine one
    // captured identifier with one integer literal. A binary whose operands
    // name two literals (no capture) or a declared parameter stays rejected.
    const ast::NodeId lambdaBlock(closureExpr.payload.words[ast::kLambdaExpressionBodyWord]);
    valueNode = ast::NodeId(closureExpr.payload.words[ast::kLambdaExpressionExprBodyWord]);
    if (tree.contains(lambdaBlock) || !tree.contains(valueNode)) { return zc::none; }
    if (tree.node(valueNode).kind == ast::SyntaxKind::BinaryExpr) {
      const ast::NodeId lambdaLeft(tree.node(valueNode).payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId lambdaRight(tree.node(valueNode).payload.words[ast::kBinaryExprRhsWord]);
      const bool leftIsIdent =
          tree.contains(lambdaLeft) && tree.node(lambdaLeft).kind == ast::SyntaxKind::IdentExpr;
      const bool rightIsIdent =
          tree.contains(lambdaRight) && tree.node(lambdaRight).kind == ast::SyntaxKind::IdentExpr;
      const bool leftIsIntLiteral =
          tree.contains(lambdaLeft) && tree.node(lambdaLeft).kind == ast::SyntaxKind::IntLiteral;
      const bool rightIsIntLiteral =
          tree.contains(lambdaRight) && tree.node(lambdaRight).kind == ast::SyntaxKind::IntLiteral;
      if (!isIntegerArithmeticBinarySyntax(tree, valueNode) ||
          !((leftIsIdent && rightIsIdent) || (leftIsIdent && rightIsIntLiteral) ||
            (leftIsIntLiteral && rightIsIdent))) {
        return zc::none;
      }
    } else if (tree.node(valueNode).kind != ast::SyntaxKind::IdentExpr) {
      return zc::none;
    }
  }
  // Resolve the closure definition and read its published callable signature
  // before classifying the body leaves so a leaf naming the closure's own
  // parameter is distinguishable from a capture.
  const auto closureDefId = input.boundModule.definitions().closureDefinitionAt(closureNode);
  if (closureDefId == zc::none) { return zc::none; }
  bool signatureAdmitted = false;
  identity::SemanticTypeId resultType{};
  identity::SemanticTypeId soleParameterType{};
  size_t signatureParameterCount = 0;
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != ZC_ASSERT_NONNULL(closureDefId)) { continue; }
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none || callable.raises != zc::none || callable.parameters.size() > 1) {
      return zc::none;
    }
    if (callable.parameters.size() == 1) {
      const auto& parameter = callable.parameters[0];
      if (parameter.mode != signature::ParameterMode::Value) { return zc::none; }
      soleParameterType = parameter.type;
    }
    signatureParameterCount = callable.parameters.size();
    resultType = callable.success;
    signatureAdmitted = true;
    break;
  }
  if (!signatureAdmitted) { return zc::none; }
  auto isI32 = [&](identity::SemanticTypeId type) {
    auto lookup = input.semanticTypes.get(type);
    return lookup.is<type::SemanticTypeLookup>() &&
           lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::PrimitiveTypeData>() &&
           lookup.get<type::SemanticTypeLookup>()
                   .data()
                   .get<type::semantic::PrimitiveTypeData>()
                   .kind == type::semantic::PrimitiveKind::I32;
  };
  if (signatureParameterCount == 1 &&
      (!isI32(soleParameterType) || soleParameterType != resultType || !isI32(resultType))) {
    return zc::none;
  }
  // A closure parameter has no materialized callable-parameter inventory; the
  // binder materializes it on the owner-local rail with a
  // DeclarationDefinitionSite at its FunctionParameterDecl. Build the set of
  // this closure's own parameter declaration nodes so a body leaf is
  // distinguishable from an enclosing-function parameter or a capture.
  zc::Vector<ast::NodeId> closureParameterNodes;
  if (signatureParameterCount == 1) {
    const uint32_t parameterListWord = closureIsFunctionExpression
                                           ? ast::kFunctionExpressionParamsIdWord
                                           : ast::kLambdaExpressionParamsIdWord;
    const ast::NodeId parameterListId(closureExpr.payload.words[parameterListWord]);
    if (!tree.contains(parameterListId) ||
        tree.node(parameterListId).kind != ast::SyntaxKind::FunctionParameterList) {
      return zc::none;
    }
    const ast::NodeList parameterNodes{
        tree.node(parameterListId).payload.words[ast::kFunctionParameterListParamsFirstWord],
        tree.node(parameterListId).payload.words[ast::kFunctionParameterListParamsSizeWord]};
    if (!tree.contains(parameterNodes) || parameterNodes.size != 1) { return zc::none; }
    closureParameterNodes.add(tree.list(parameterNodes)[0]);
  }
  // True when an identifier leaf resolves to this closure's own declared
  // parameter (and not to a parameter of an enclosing function).
  auto namesClosureParameter = [&](ast::NodeId leaf) -> bool {
    if (signatureParameterCount != 1) { return false; }
    auto binding = resolvedOwnerLocal(input.boundModule.bindings(), leaf);
    if (binding == zc::none) { return false; }
    for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != ZC_ASSERT_NONNULL(binding) ||
          !local.site.value().is<binder::DeclarationDefinitionSite>()) {
        continue;
      }
      const auto parameterNode = local.site.value().get<binder::DeclarationDefinitionSite>().node;
      return parameterNode == closureParameterNodes[0];
    }
    return false;
  };
  // Collect the body leaves: one identifier (zero-parameter closures only), or
  // the operands of an integer arithmetic binary. A binary operand is either an
  // identifier leaf (a capture or the declared parameter) or an integer literal
  // operand. The capture-plus-literal form is one identifier capture plus one
  // integer literal; identifier operands are gathered in leafNodes and literal
  // operands are counted in literalOperandCount.
  zc::Vector<ast::NodeId> leafNodes;
  bool bodyIsBinary = false;
  size_t literalOperandCount = 0;
  if (tree.node(valueNode).kind == ast::SyntaxKind::IdentExpr) {
    if (signatureParameterCount != 0) { return zc::none; }
    leafNodes.add(valueNode);
  } else if (tree.node(valueNode).kind == ast::SyntaxKind::BinaryExpr &&
             isIntegerArithmeticBinarySyntax(tree, valueNode)) {
    const ast::NodeId left(tree.node(valueNode).payload.words[ast::kBinaryExprLhsWord]);
    const ast::NodeId right(tree.node(valueNode).payload.words[ast::kBinaryExprRhsWord]);
    bodyIsBinary = true;
    for (const ast::NodeId operand : {left, right}) {
      if (!tree.contains(operand)) { return zc::none; }
      if (tree.node(operand).kind == ast::SyntaxKind::IdentExpr) {
        leafNodes.add(operand);
      } else if (tree.node(operand).kind == ast::SyntaxKind::IntLiteral) {
        ++literalOperandCount;
      } else {
        return zc::none;
      }
    }
  } else {
    return zc::none;
  }
  // Classify each leaf as either one captured enclosing scalar or, for the
  // one-parameter mixed form, the closure's own declared parameter. A
  // one-parameter closure admits exactly one parameter leaf and one capture
  // leaf (`return n + a;`); a zero-parameter closure admits only captures.
  zc::Vector<AdmittedScalarCapture> captured;
  size_t parameterLeafCount = 0;
  for (const auto leaf : leafNodes) {
    if (namesClosureParameter(leaf)) {
      ++parameterLeafCount;
      continue;
    }
    auto one = classifyCapturedScalar(input, leaf);
    if (one == zc::none) { return zc::none; }
    const auto& candidate = ZC_ASSERT_NONNULL(one);
    bool duplicate = false;
    for (const auto& existing : captured) {
      if (existing.binding == candidate.binding) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) { captured.add(zc::mv(ZC_ASSERT_NONNULL(one))); }
  }
  if (signatureParameterCount == 0) {
    if (parameterLeafCount != 0) { return zc::none; }
    if (literalOperandCount == 0) {
      // Identifier-only body: either one captured identifier or two captures of
      // an arithmetic binary.
      if (captured.size() < 1 || captured.size() > 2) { return zc::none; }
    } else {
      // Capture-plus-literal arithmetic: exactly one identifier capture and one
      // integer literal operand.
      if (literalOperandCount != 1 || leafNodes.size() != 1 || captured.size() != 1) {
        return zc::none;
      }
    }
  } else {
    if (literalOperandCount != 0 || parameterLeafCount != 1 || captured.size() != 1) {
      return zc::none;
    }
  }
  // The capture requirement inventory for this closure must name exactly the
  // classified bindings (one key+target-deduped row per capture).
  size_t requirementCount = 0;
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure != closureKey) { continue; }
    ++requirementCount;
    const auto& target = requirement.key.target.value();
    if (!target.is<binder::OwnerLocalBindingTarget>()) { return zc::none; }
    const auto requiredBinding = target.get<binder::OwnerLocalBindingTarget>().binding;
    bool known = false;
    for (const auto& entry : captured) {
      if (entry.binding == requiredBinding) {
        known = true;
        break;
      }
    }
    if (!known) { return zc::none; }
  }
  if (requirementCount != captured.size()) { return zc::none; }
  // Every captured scalar must have the closure's result type. A binary body is
  // integer arithmetic, so bool captures are admitted only for a bare return.
  for (const auto& entry : captured) {
    if (entry.type != resultType) { return zc::none; }
    if (bodyIsBinary && !isI32(entry.type)) { return zc::none; }
  }
  // Canonical field order: owner-local declaration preorder.
  for (size_t i = 1; i < captured.size(); ++i) {
    for (size_t j = 0; j < i; ++j) {
      if (captured[i].binding.index() < captured[j].binding.index()) {
        auto temporary = zc::mv(captured[j]);
        captured[j] = zc::mv(captured[i]);
        captured[i] = zc::mv(temporary);
      }
    }
  }
  return captured;
}

/// \brief Resolves a non-capturing closure literal to its anonymous closure
/// definition and structural function type.
///
/// RFC 0057 slice 1 admits a lambda only when it is fully annotated, has no
/// `raises` clause and no generic parameters, and captures nothing: the body
/// inventory lists no capture requirement for the closure key the binder
/// attached at this lambda node. The anonymous-entity inventory maps the
/// lambda node to that key, and the definition inventory maps the node to the
/// closure DefId whose published signature supplies the function type.
zc::Maybe<ClosureValueShape> closureValueShape(const BodyCheckingInput& input, ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || (tree.node(node).kind != ast::SyntaxKind::LambdaExpression &&
                               tree.node(node).kind != ast::SyntaxKind::FunctionExpression)) {
    return zc::none;
  }
  const auto& closureExpr = tree.node(node);
  const bool isFunctionExpression = closureExpr.kind == ast::SyntaxKind::FunctionExpression;
  // A `fn` function expression may carry generic parameters or an explicit
  // capture clause, both outside slice 1. The paren-arrow lambda has neither
  // slot. Generic parameters also arrive through the published signature
  // below; rejecting present slots here keeps the later check a defense in
  // depth rather than the only gate.
  if (isFunctionExpression &&
      (tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionTypeParamsIdWord])) ||
       tree.contains(
           ast::NodeId(closureExpr.payload.words[ast::kFunctionExpressionCapturesIdWord])))) {
    return zc::none;
  }
  const auto raisesWord = isFunctionExpression ? ast::kFunctionExpressionRaisesTyWord
                                               : ast::kLambdaExpressionRaisesTyWord;
  if (tree.contains(ast::NodeId(closureExpr.payload.words[raisesWord]))) { return zc::none; }
  zc::Maybe<identity::DefId> closure;
  // RFC 0058 Part A: a closure is not a skeleton definition, so it has no row
  // in bindings().definitions(). Its content-addressed DefId lives on the
  // separate frozen closure-definition rail keyed at the closure expression
  // node.
  closure = input.boundModule.definitions().closureDefinitionAt(node);
  zc::Maybe<binder::AnonymousOwnerLocalKey> closureKey;
  for (const auto& entity : input.boundModule.definitions().anonymousEntities()) {
    if (entity.node != node) { continue; }
    if (closureKey != zc::none) { return zc::none; }
    closureKey = entity.key.clone();
  }
  if (closure == zc::none || closureKey == zc::none) { return zc::none; }
  const auto& closureKeyValue = ZC_ASSERT_NONNULL(closureKey);
  bool capturesOuter = false;
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure == closureKeyValue) {
      capturesOuter = true;
      break;
    }
  }
  if (capturesOuter) {
    // RFC 0058 B1/B2: a closure reading one or two enclosing Copy scalars is
    // admitted only behind the experimental capture gate. The by-value
    // environment is a synthetic leading HIR parameter, so the structural
    // function type built below stays zero-argument and the direct call keeps
    // its Source edge.
    if (!input.experimentalCaptures ||
        admittedScalarCaptureSet(input, closureKeyValue, node) == zc::none) {
      return zc::none;
    }
  }
  // Read the published callable signature: non-generic, no receiver/ABI, no
  // raises, no defaulted parameters.
  const auto closureId = ZC_ASSERT_NONNULL(closure);
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != closureId) { continue; }
    if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return zc::none;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none || callable.raises != zc::none) {
      return zc::none;
    }
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault) { return zc::none; }
    }
    zc::Vector<identity::SemanticTypeId> parameterTypes;
    for (const auto& parameter : callable.parameters) { parameterTypes.add(parameter.type); }
    auto canonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::FunctionTypeData{
            zc::mv(parameterTypes), callable.success, zc::Maybe<identity::SemanticTypeId>{}}));
    if (!canonical.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
    return ClosureValueShape{closureId, interned.get<type::SemanticTypeInterned>().id};
  }
  return zc::none;
}

zc::Maybe<const type::semantic::TypeData&> lookupTypeData(const BodyCheckingInput& input,
                                                          identity::SemanticTypeId id);

zc::Maybe<DirectCallableShape> directCallableShape(const BodyCheckingInput& input,
                                                   ast::NodeId calleeNode) {
  const auto callee = resolvedDefinition(input.boundModule.bindings(), calleeNode);
  if (callee == zc::none) {
    // RFC 0057 slice 1: a callee identifier that names no definition may name
    // an owner local initialized by an admitted non-capturing closure literal.
    // The local is an alias for reading; the call targets the anonymous
    // closure definition directly, so the ordinary direct-call emission path
    // applies unchanged. Function-typed *parameters* stay rejected: their
    // initializer is not a closure literal and the call would need the
    // indirect-call ABI from a later slice.
    //
    // RFC 0057 slice 1b value carrier: the local may instead be one link in a
    // bounded chain of whole-local copies whose origin is a closure literal
    // (`let f = fn ...; let g = f; g(42)`). The chain is read-only here: the
    // closure value ultimately named is the same anonymous definition.
    if (input.boundModule.tree().contains(calleeNode) &&
        input.boundModule.tree().node(calleeNode).kind == ast::SyntaxKind::IdentExpr) {
      const auto local = resolvedOwnerLocal(input.boundModule.bindings(), calleeNode);
      if (local != zc::none) {
        const auto initializer = ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(local));
        zc::Maybe<ast::NodeId> closureInitializer;
        if (initializer != zc::none) {
          // Follow the bounded alias chain of identifier initializers until
          // one names a closure literal. Every hop must resolve to a distinct
          // owner local, so a cycle or a non-identifier/non-closure origin
          // fails closed onto the capability drain.
          ast::NodeId current = ZC_ASSERT_NONNULL(initializer);
          zc::Vector<ast::NodeId> visited;
          for (uint32_t hops = 0;; ++hops) {
            if (!input.boundModule.tree().contains(current) ||
                hops > input.boundModule.definitions().ownerLocalBindings().size()) {
              break;
            }
            const auto currentKind = input.boundModule.tree().node(current).kind;
            if (currentKind == ast::SyntaxKind::FunctionExpression ||
                currentKind == ast::SyntaxKind::LambdaExpression) {
              closureInitializer = current;
              break;
            }
            if (currentKind != ast::SyntaxKind::IdentExpr) { break; }
            bool cycle = false;
            for (const auto seen : visited) {
              if (seen == current) { cycle = true; }
            }
            if (cycle) { break; }
            visited.add(current);
            const auto nextLocal = resolvedOwnerLocal(input.boundModule.bindings(), current);
            if (nextLocal == zc::none) { break; }
            const auto nextInitializer =
                ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(nextLocal));
            if (nextInitializer == zc::none) { break; }
            current = ZC_ASSERT_NONNULL(nextInitializer);
          }
        }
        if (closureInitializer != zc::none) {
          auto closureShape = closureValueShape(input, ZC_ASSERT_NONNULL(closureInitializer));
          if (closureShape != zc::none) {
            auto data = lookupTypeData(input, ZC_ASSERT_NONNULL(closureShape).functionType);
            if (data != zc::none) {
              const auto& typeData = ZC_ASSERT_NONNULL(data);
              if (typeData.is<type::semantic::FunctionTypeData>()) {
                const auto& function = typeData.get<type::semantic::FunctionTypeData>();
                if (function.raises == zc::none) {
                  zc::Vector<identity::SemanticTypeId> parameters;
                  for (const auto parameter : function.parameters) { parameters.add(parameter); }
                  return DirectCallableShape{
                      ZC_ASSERT_NONNULL(closureShape).closure,
                      ZC_ASSERT_NONNULL(closureShape).functionType, function.success,
                      zc::Maybe<identity::SemanticTypeId>{}, zc::mv(parameters)};
                }
              }
            }
          }
        }
      }
    }
    return zc::none;
  }

  zc::Maybe<identity::SemanticTypeId> success;
  zc::Maybe<identity::SemanticTypeId> raises;
  zc::Vector<identity::SemanticTypeId> parameters;
  // Fills `success`/`raises`/`parameters` from one signature. Returns false when
  // the signature is outside the admitted direct-call slice.
  auto readCallable = [&](const signature::SemanticSignature& semanticSignature) -> bool {
    if (success != zc::none ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      return false;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver != zc::none ||
        callable.abi != zc::none) {
      return false;
    }
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault) { return false; }
      parameters.add(parameter.type);
    }
    success = callable.success;
    raises = callable.raises;
    return true;
  };
  ZC_IF_SOME(definition, callee) {
    for (const auto& semanticSignature : input.signatureFacts.signatures()) {
      if (semanticSignature.definition != definition) continue;
      if (!readCallable(semanticSignature)) { return zc::none; }
    }
    // A callee defined in another module has no entry in this module's
    // signature facts; its verified signature is reachable through the
    // imported-signature view the session installed for this module.
    if (success == zc::none) {
      ZC_IF_SOME(imported, input.importedSignatures.lookupDefinition(definition)) {
        if (!readCallable(imported)) { return zc::none; }
      }
    }
  }
  if (success == zc::none) return zc::none;

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) canonicalParameters.add(parameter);
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), raises}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(definition, callee) {
    return DirectCallableShape{definition, interned.get<type::SemanticTypeInterned>().id,
                               ZC_ASSERT_NONNULL(success), raises, zc::mv(parameters)};
  }
  ZC_UNREACHABLE
}

zc::Maybe<DirectCallableShape> directCallShape(const BodyCheckingInput& input,
                                               ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode)) return zc::none;
  const auto& call = tree.node(callNode);
  if (call.kind != ast::SyntaxKind::CallExpression) return zc::none;
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(typeArguments) || !tree.contains(arguments) || !typeArguments.empty()) {
    return zc::none;
  }
  auto shape = directCallableShape(input, callee);
  if (shape == zc::none) return zc::none;
  ZC_IF_SOME(value, shape) {
    if (arguments.size != value.parameters.size()) return zc::none;
  }
  return shape;
}

zc::Maybe<const type::semantic::TypeData&> lookupTypeData(const BodyCheckingInput& input,
                                                          identity::SemanticTypeId id) {
  auto lookup = input.semanticTypes.get(id);
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  return lookup.get<type::SemanticTypeLookup>().data();
}

zc::Maybe<identity::SemanticTypeId> internTypeData(const BodyCheckingInput& input,
                                                   type::semantic::TypeData&& data) {
  auto canonical = input.semanticTypes.canonicalizeClosed(zc::mv(data));
  if (!canonical.template is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.template is<type::SemanticTypeInterned>()) { return zc::none; }
  return interned.get<type::SemanticTypeInterned>().id;
}

// Reject helpers defined below; forward-declared for the generic-call
// resolver which precedes them.
checked::CheckedFactsSourceRejected rejectCallArgumentCount(const BodyProductionSite& site,
                                                            uint32_t ownerPreorder,
                                                            uint64_t expectedCount,
                                                            uint64_t actualCount);
checked::CheckedFactsSourceRejected rejectExplicitArgumentsRequireGeneric(
    const BodyProductionSite& site, uint32_t ownerPreorder);
checked::CheckedFactsSourceRejected rejectExplicitTypeArgumentCount(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    uint64_t expectedCount,
                                                                    uint64_t actualCount);
checked::CheckedFactsSourceRejected rejectCannotInferTypeParameter(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId parameterType);
checked::CheckedFactsSourceRejected rejectCannotUnifyTypes(const BodyProductionSite& site,
                                                           uint32_t ownerPreorder,
                                                           identity::SemanticTypeId first,
                                                           identity::SemanticTypeId second);
zc::Maybe<const BodyProductionSite&> productionSite(zc::ArrayPtr<const BodyProductionSite> sites,
                                                    ast::NodeId node);
zc::Maybe<uint32_t> definitionPreorder(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    identity::DefId definition);

/// \brief Resolves one call to a generic free function under the RFC 0056
/// first-slice rules. `zc::none` means the shape stays on the capability
/// drain (ZOM4099); a rejection is a precise user diagnostic.
zc::Maybe<zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>>
resolveGenericDirectCall(const BodyCheckingInput& input, const BodyProductionSite& site,
                         uint32_t ownerOrdinal,
                         zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(site.node) || tree.node(site.node).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(site.node);
  const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(calleeNode) || tree.node(calleeNode).kind != ast::SyntaxKind::IdentExpr ||
      !tree.contains(typeArguments) || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto callee = resolvedDefinition(input.boundModule.bindings(), calleeNode);
  if (callee == zc::none) { return zc::none; }
  const auto callablePtr = sameModuleCallable(input, ZC_ASSERT_NONNULL(callee));
  if (callablePtr == zc::none) { return zc::none; }
  const auto& callable = ZC_ASSERT_NONNULL(callablePtr);

  const bool isGeneric = callable.genericParameters.size() != 0;
  if (!isGeneric) {
    if (typeArguments.empty()) { return zc::none; }
    return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
        rejectExplicitArgumentsRequireGeneric(site, ownerOrdinal));
  }

  // Slice 1 admits only free, unbounded generic functions with no defaults,
  // no receiver, no ABI, and no defaulted value parameters.
  if (callable.receiver != zc::none || callable.abi != zc::none) { return zc::none; }
  for (const auto& generic : callable.genericParameters) {
    if (generic.defaultType != zc::none || generic.bounds.size() != 0 ||
        generic.markerBounds.size() != 0) {
      return zc::none;
    }
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault) { return zc::none; }
  }
  if (arguments.size != callable.parameters.size()) {
    return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
        rejectCallArgumentCount(site, ownerOrdinal, callable.parameters.size(), arguments.size));
  }

  // Index the callable's generic parameters by canonical key. Each slot starts
  // invalid until ground inference or an explicit argument fills it.
  zc::Vector<identity::SemanticTypeId> binding;
  binding.reserve(callable.genericParameters.size());
  for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
    binding.add(identity::SemanticTypeId{});
  }
  auto genericIndex = [&](const identity::GenericParameterKey& key) -> zc::Maybe<size_t> {
    for (size_t index = 0; index < callable.genericParameters.size(); ++index) {
      if (callable.genericParameters[index].parameter == key) { return index; }
    }
    return zc::none;
  };

  // Every value parameter must be a bare generic parameter of the callee.
  zc::Vector<size_t> parameterGenericIndex;
  parameterGenericIndex.reserve(callable.parameters.size());
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    const auto parameterData = lookupTypeData(input, callable.parameters[index].type);
    if (parameterData == zc::none) { return zc::none; }
    const auto& parameterTypeData = ZC_ASSERT_NONNULL(parameterData);
    if (!parameterTypeData.is<type::semantic::TypeParameterTypeData>()) { return zc::none; }
    const auto& key = parameterTypeData.get<type::semantic::TypeParameterTypeData>().parameter;
    const auto generic = genericIndex(key);
    if (generic == zc::none) { return zc::none; }
    parameterGenericIndex.add(ZC_ASSERT_NONNULL(generic));
  }

  const auto argumentNodes = tree.list(arguments);
  const auto typeArgumentNodes = tree.list(typeArguments);
  const auto bindGround =
      [&](size_t generic,
          identity::SemanticTypeId ground) -> zc::Maybe<checked::CheckedFactsSourceRejected> {
    if (binding[generic].isValid()) {
      if (binding[generic] != ground) {
        return zc::Maybe<checked::CheckedFactsSourceRejected>(
            rejectCannotUnifyTypes(site, ownerOrdinal, binding[generic], ground));
      }
    } else {
      binding[generic] = ground;
    }
    return zc::none;
  };

  if (!typeArguments.empty()) {
    if (typeArguments.size != callable.genericParameters.size()) {
      return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
          rejectExplicitTypeArgumentCount(site, ownerOrdinal, callable.genericParameters.size(),
                                          typeArguments.size));
    }
    for (size_t index = 0; index < typeArguments.size; ++index) {
      const auto resolved =
          probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                          typeArgumentNodes[index], &input.importedSignatures);
      if (resolved == zc::none) { return zc::none; }
      // Carrier admission happens only after argument conformance in the call
      // arm, so literal narrowing (ZOM4077) and mismatch (ZOM4009) take
      // precedence over the ZOM4099 capability drain.
      binding[index] = ZC_ASSERT_NONNULL(resolved);
    }
  } else {
    for (size_t index = 0; index < argumentNodes.size(); ++index) {
      const auto produced = [&] -> zc::Maybe<identity::SemanticTypeId> {
        for (const auto& entry : nodeTypes) {
          if (entry.key == argumentNodes[index]) { return entry.value; }
        }
        // The scalar-literal pre-pass runs before parameter IdentifierReference
        // sites, so a parameter argument has no node-type fact there. Resolve
        // its declared type structurally to keep pre-pass inference consistent
        // with the main loop.
        if (tree.contains(argumentNodes[index]) &&
            tree.node(argumentNodes[index]).kind == ast::SyntaxKind::IdentExpr) {
          return callableParameterReferenceType(input, argumentNodes[index]);
        }
        return zc::none;
      }();
      if (produced == zc::none) { return zc::none; }
      ZC_IF_SOME(conflict, bindGround(parameterGenericIndex[index], ZC_ASSERT_NONNULL(produced))) {
        return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
            zc::mv(conflict));
      }
    }
  }

  // Every generic parameter must be determined.
  for (size_t index = 0; index < binding.size(); ++index) {
    if (!binding[index].isValid()) {
      const auto& key = callable.genericParameters[index].parameter;
      auto parametric = internTypeData(
          input, type::semantic::TypeData(type::semantic::TypeParameterTypeData{key.clone()}));
      if (parametric == zc::none) { return zc::none; }
      return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(
          rejectCannotInferTypeParameter(site, ownerOrdinal, ZC_ASSERT_NONNULL(parametric)));
    }
  }

  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  zc::Vector<identity::GenericParameterKey> parameterKeys;
  zc::Vector<identity::SemanticTypeId> resolvedArguments;
  for (size_t index = 0; index < binding.size(); ++index) {
    parameterKeys.add(callable.genericParameters[index].parameter.clone());
    resolvedArguments.add(binding[index]);
    substitutions.add(type::semantic::TypeSubstitution{
        callable.genericParameters[index].parameter.clone(), binding[index]});
  }

  zc::Vector<identity::SemanticTypeId> substitutedParameters;
  bool carrierAdmitted = true;
  for (size_t index = 0; index < callable.parameters.size(); ++index) {
    auto result = type::semantic::substituteType(
        input.semanticTypes, callable.parameters[index].type, substitutions.asPtr());
    if (!result.template is<identity::SemanticTypeId>()) { return zc::none; }
    const auto substituted = result.template get<identity::SemanticTypeId>();
    const auto substitutedData = lookupTypeData(input, substituted);
    if (substitutedData == zc::none) { return zc::none; }
    if (!isMonoSliceCarrier(ZC_ASSERT_NONNULL(substitutedData))) { carrierAdmitted = false; }
    substitutedParameters.add(substituted);
  }
  auto substitutedSuccess =
      type::semantic::substituteType(input.semanticTypes, callable.success, substitutions.asPtr());
  if (!substitutedSuccess.template is<identity::SemanticTypeId>()) { return zc::none; }
  const auto successId = substitutedSuccess.template get<identity::SemanticTypeId>();
  {
    const auto successData = lookupTypeData(input, successId);
    if (successData == zc::none) { return zc::none; }
    if (!isMonoSliceCarrier(ZC_ASSERT_NONNULL(successData))) { carrierAdmitted = false; }
  }
  zc::Maybe<identity::SemanticTypeId> substitutedRaises;
  ZC_IF_SOME(raisesType, callable.raises) {
    auto result =
        type::semantic::substituteType(input.semanticTypes, raisesType, substitutions.asPtr());
    if (!result.template is<identity::SemanticTypeId>()) { return zc::none; }
    substitutedRaises = result.template get<identity::SemanticTypeId>();
  }
  zc::Vector<identity::SemanticTypeId> calleeParameterTypes;
  for (const auto& parameter : callable.parameters) { calleeParameterTypes.add(parameter.type); }
  const auto calleeType =
      internTypeData(input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                zc::mv(calleeParameterTypes), callable.success, callable.raises}));
  if (calleeType == zc::none) { return zc::none; }

  return zc::OneOf<GenericCallAdmission, checked::CheckedFactsSourceRejected>(GenericCallAdmission{
      ZC_ASSERT_NONNULL(callee), zc::mv(parameterKeys), zc::mv(resolvedArguments),
      ZC_ASSERT_NONNULL(calleeType), zc::mv(substitutedParameters), successId,
      zc::mv(substitutedRaises), carrierAdmitted});
}

bool isMethodCallCallee(const ast::Tree& tree, ast::NodeId member) {
  bool found = false;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::CallExpression) return;
    if (ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord]) == member) {
      found = true;
    }
  });
  return found;
}

/// \brief The generic function value type of an identifier that is the callee
/// of a direct generic call, or none. The callee node carries this
/// unsubstituted function type as its node fact; the call expression carries
/// the substitution evidence.
zc::Maybe<identity::SemanticTypeId> genericDirectCalleeType(const BodyCheckingInput& input,
                                                            ast::NodeId identifier) {
  const auto& tree = input.boundModule.tree();
  zc::Maybe<identity::SemanticTypeId> result;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (result != zc::none || syntax.kind != ast::SyntaxKind::CallExpression) { return; }
    if (ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord]) != identifier) { return; }
    const auto callee = resolvedDefinition(input.boundModule.bindings(), identifier);
    ZC_IF_SOME(definition, callee) {
      ZC_IF_SOME(callable, sameModuleCallable(input, definition)) {
        if (callable.genericParameters.size() == 0 || callable.receiver != zc::none) { return; }
        zc::Vector<identity::SemanticTypeId> parameters;
        for (const auto& parameter : callable.parameters) { parameters.add(parameter.type); }
        result = internTypeData(input, type::semantic::TypeData(type::semantic::FunctionTypeData{
                                           zc::mv(parameters), callable.success, callable.raises}));
      }
    }
  });
  return result;
}

struct ConcreteMethodCallShape final {
  ast::NodeId receiverNode;
  identity::DefId method;
  identity::SemanticTypeId receiverSourceType;
  identity::SemanticTypeId receiverParameterType;
  identity::SemanticTypeId calleeType;
  identity::SemanticTypeId success;
  signature::ReceiverMode receiverMode;
  zc::Vector<identity::SemanticTypeId> parameters;
  /// \brief The selected impl when this shape devirtualizes a dyn-trait call,
  /// or none for a direct concrete-method call.
  zc::Maybe<identity::ImplId> devirtualizedImpl;
  /// \brief The interface DefId when this shape dispatches a dyn-trait method
  /// call whose concrete type is not statically known, or none for a direct
  /// concrete-method or devirtualized call.
  zc::Maybe<identity::DefId> dynInterface;
};

/// RFC 0066 G2: the one narrow generic handle-method shape this slice opens.
///
/// A Move-self method call is admitted only when every guard holds at once:
/// the method declares no method-level type parameters, takes a Move receiver,
/// only ordinary value parameters with no defaults, and carries no raises or
/// ABI modifier, and the receiver nominal is instantiated with ground
/// arguments that zip one-to-one onto its declared parameters. Any deviation
/// keeps the existing ZOM4125 drain. The three body-checker classifiers must
/// apply this identical predicate so the admission cannot diverge across the
/// lowering shape, the shared-receiver classifier, and the diagnostic name
/// resolver.
struct NarrowMoveSelfGuard final {
  bool admitted;
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
};

NarrowMoveSelfGuard narrowMoveSelfGuard(const BodyCheckingInput& input,
                                        const signature::CallableSignature& callable,
                                        const signature::NominalSignature& nominalFacts,
                                        const type::semantic::NominalTypeData& subject) {
  if (callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
      callable.raises != zc::none || callable.abi != zc::none) {
    return NarrowMoveSelfGuard{false, {}};
  }
  ZC_IF_SOME(receiver, callable.receiver) {
    if (receiver.mode != signature::ReceiverMode::Move) { return NarrowMoveSelfGuard{false, {}}; }
  }
  for (const auto& parameter : callable.parameters) {
    if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
      return NarrowMoveSelfGuard{false, {}};
    }
  }
  // The subject's arguments must be ground and positionally match the nominal's
  // declared type parameters. nominalTypeSubstitutions validates arity,
  // ordinal position, and parameter ownership; containsTypeParameter rejects a
  // non-ground argument so no partially monomorphized receiver slips through.
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!signature::nominalTypeSubstitutions(input.identities, subject.definition, nominalFacts,
                                           subject, substitutions)) {
    return NarrowMoveSelfGuard{false, {}};
  }
  for (const auto& argument : subject.arguments) {
    if (type::semantic::containsTypeParameter(input.semanticTypes, argument)) {
      return NarrowMoveSelfGuard{false, {}};
    }
  }
  return NarrowMoveSelfGuard{true, zc::mv(substitutions)};
}

/// \brief Resolves a nominal's signature from the module's own verified facts,
/// falling back to the imported-signature lookup view. A nominal imported by a
/// user package (for example the core `Task<i64>` handle) has no entry in the
/// local facts; its verified `SemanticSignature` rides the requester-scoped
/// imported view instead. Both surfaces carry the same payload type.
const signature::NominalSignature* lookupNominalSignature(const BodyCheckingInput& input,
                                                          identity::DefId nominalDefinition) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != nominalDefinition ||
        !semanticSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    return &semanticSignature.payload.variant().get<signature::NominalSignature>();
  }
  auto imported = input.importedSignatures.lookupDefinition(nominalDefinition);
  if (imported != zc::none &&
      ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::NominalSignature>()) {
    return &ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::NominalSignature>();
  }
  return nullptr;
}

/// \brief Resolves a member's callable signature whose member scope is owned by
/// `owner`, from local facts first and the imported lookup view second.
const signature::CallableSignature* lookupMemberCallable(const BodyCheckingInput& input,
                                                         identity::DefId member,
                                                         identity::DefId owner) {
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != member ||
        !semanticSignature.scope.variant().is<signature::MemberSignatureScope>() ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      continue;
    }
    if (semanticSignature.scope.variant().get<signature::MemberSignatureScope>().owner != owner) {
      continue;
    }
    return &semanticSignature.payload.variant().get<signature::CallableSignature>();
  }
  auto imported = input.importedSignatures.lookupDefinition(member);
  if (imported != zc::none &&
      ZC_ASSERT_NONNULL(imported).scope.variant().is<signature::MemberSignatureScope>() &&
      ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::CallableSignature>() &&
      ZC_ASSERT_NONNULL(imported).scope.variant().get<signature::MemberSignatureScope>().owner ==
          owner) {
    return &ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::CallableSignature>();
  }
  return nullptr;
}

/// \brief True when `candidate` is a method declaration carrying `memberName`.
/// A locally defined member is matched through the bound definition inventory;
/// an imported member is absent from that inventory but its canonical identity
/// record exposes the same declared name and definition kind.
bool memberIsNamedMethod(const BodyCheckingInput& input, identity::DefId candidate,
                         zc::StringPtr memberName) {
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition == candidate &&
        definition.record.kind() == identity::DefinitionKind::Method &&
        definition.record.name() == memberName) {
      return true;
    }
  }
  auto entry = input.identities.definition(candidate);
  return entry != zc::none &&
         ZC_ASSERT_NONNULL(entry).record().kind() == identity::DefinitionKind::Method &&
         ZC_ASSERT_NONNULL(entry).record().name() == memberName;
}

/// RFC 0066 G2: lowering shape for the one admitted generic handle-method call,
/// `receiver.moveMethod(...)` where `receiver` is an owner local of a ground
/// generic nominal (for example `Task<i64>::join`). The zero-generic
/// Shared/Mutable rail in `concreteMethodCallShape` is unchanged; this handles
/// only the narrow Move-self shape the guard admits. Unlike the borrowed rail
/// the receiver is passed by value, so its parameter type is the nominal itself
/// rather than a reference, and the declared success and parameter types are
/// rewritten with the ground arguments.
zc::Maybe<ConcreteMethodCallShape> concreteMoveSelfMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    const type::semantic::NominalTypeData& nominal) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  const auto* nominalFacts = lookupNominalSignature(input, nominal.definition);
  if (nominalFacts == nullptr) { return zc::none; }
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> selectedSuccess;
  zc::Vector<identity::SemanticTypeId> selectedParameters;
  for (const auto candidate : nominalFacts->members) {
    if (!memberIsNamedMethod(input, candidate, memberName)) { continue; }
    if (selected != zc::none) { return zc::none; }
    const auto* callable = lookupMemberCallable(input, candidate, nominal.definition);
    if (callable == nullptr) { continue; }
    auto guard = narrowMoveSelfGuard(input, *callable, *nominalFacts, nominal);
    if (!guard.admitted) { continue; }
    auto substitutedSuccess = type::semantic::substituteType(input.semanticTypes, callable->success,
                                                             guard.substitutions.asPtr());
    if (!substitutedSuccess.is<identity::SemanticTypeId>()) { continue; }
    zc::Vector<identity::SemanticTypeId> substitutedParameters;
    for (const auto& parameter : callable->parameters) {
      auto substituted = type::semantic::substituteType(input.semanticTypes, parameter.type,
                                                        guard.substitutions.asPtr());
      if (!substituted.is<identity::SemanticTypeId>()) { return zc::none; }
      substitutedParameters.add(substituted.get<identity::SemanticTypeId>());
    }
    selected = candidate;
    selectedSuccess = substitutedSuccess.get<identity::SemanticTypeId>();
    selectedParameters = zc::mv(substitutedParameters);
  }
  if (selected == zc::none || selectedSuccess == zc::none ||
      arguments.size != selectedParameters.size()) {
    return zc::none;
  }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) { return zc::none; }

  // A Move receiver is consumed by value: its parameter type is the ground
  // nominal itself, not a reference wrapping it.
  zc::Vector<identity::SemanticTypeId> receiverArguments;
  for (const auto argument : nominal.arguments) { receiverArguments.add(argument); }
  auto receiverParameter = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{nominal.definition, zc::mv(receiverArguments)}));
  if (!receiverParameter.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto internedReceiver = input.semanticTypes.intern(
      zc::mv(receiverParameter).get<type::semantic::CanonicalTypeData>());
  if (!internedReceiver.is<type::SemanticTypeInterned>()) return zc::none;

  zc::Maybe<identity::SemanticTypeId> noRaises;
  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : selectedParameters) { canonicalParameters.add(parameter); }
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(selectedSuccess), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto internedCallee =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!internedCallee.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   ZC_ASSERT_NONNULL(receiverSourceType),
                                   internedReceiver.get<type::SemanticTypeInterned>().id,
                                   internedCallee.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(selectedSuccess),
                                   signature::ReceiverMode::Move,
                                   zc::mv(selectedParameters),
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

zc::Maybe<ConcreteMethodCallShape> concreteMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::Maybe<ast::NodeId>* immutableReceiver = nullptr) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const bool receiverLocalIsMutable = isMutableOwnerLocal(input.boundModule, receiverNode);
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) {
    // RFC 0066 G2: a ground generic nominal reaches the narrow Move-self
    // lowering shape; every other generic-method shape is declined and stays
    // on the ZOM4125 drain. Zero-argument nominals keep the Shared/Mutable rail.
    return concreteMoveSelfMethodCallShape(input, callNode, nodeTypes, nominal);
  }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> success;
  zc::Maybe<signature::ReceiverMode> receiverMode;
  zc::Vector<identity::SemanticTypeId> parameters;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        // The owner local's mutability must grant the method's receiver mode.
        // A shared receiver accepts either an immutable or mutable local (a
        // mutable place is always shareable); a mutable receiver requires a
        // `mut` local. The one genuine error -- mutable receiver on an
        // immutable `let` -- is reported as ZOM4024 by the caller once the rest
        // of the call resolves. A Move receiver consumes the local by value,
        // so it needs no borrow permission and is admitted alongside the
        // borrowed rails.
        ZC_IF_SOME(receiver, callable.receiver) {
          if (receiver.mode == signature::ReceiverMode::Mutable) {
            if (!receiverLocalIsMutable) {
              // The receiver is an immutable owner local. Record the receiver
              // identifier node so the caller emits ZOM4024 naming the binding
              // that cannot be mutably borrowed; owner locals have no DefId, so
              // the diagnostic carries the source identifier instead.
              if (immutableReceiver != nullptr) *immutableReceiver = receiverNode;
              return zc::none;
            }
          } else if (receiver.mode != signature::ReceiverMode::Shared &&
                     receiver.mode != signature::ReceiverMode::Move) {
            return zc::none;
          }
          receiverMode = receiver.mode;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value)
            return zc::none;
          parameters.add(parameter.type);
        }
        selected = candidate;
        success = callable.success;
      }
    }
  }
  if (selected == zc::none || success == zc::none || receiverMode == zc::none ||
      arguments.size != parameters.size()) {
    return zc::none;
  }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  zc::Maybe<identity::SemanticTypeId> receiverParameterType;
  if (ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Move) {
    // A Move receiver is consumed by value: its parameter is the owner local's
    // nominal type itself, not a reference wrapping it.
    receiverParameterType = ZC_ASSERT_NONNULL(receiverSourceType);
  } else {
    const auto receiverMutability =
        ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Mutable
            ? type::semantic::Mutability::Mutable
            : type::semantic::Mutability::Const;
    auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::ReferenceTypeData{
            receiverMutability, ZC_ASSERT_NONNULL(receiverSourceType)}));
    if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) return zc::none;
    auto receiverParameter = input.semanticTypes.intern(
        zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
    if (!receiverParameter.is<type::SemanticTypeInterned>()) return zc::none;
    receiverParameterType = receiverParameter.get<type::SemanticTypeInterned>().id;
  }

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) canonicalParameters.add(parameter);
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   ZC_ASSERT_NONNULL(receiverSourceType),
                                   ZC_ASSERT_NONNULL(receiverParameterType),
                                   interned.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(success),
                                   ZC_ASSERT_NONNULL(receiverMode),
                                   zc::mv(parameters),
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::SemanticTypeId> taskJoinInitializerType(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  if (input.intrinsicRoleRegistry == nullptr) { return zc::none; }
  // The imported join method carries a per-module DefId, so role ownership
  // cannot be compared by DefId across the module boundary. The task handle
  // nominal type (Task<i64>) is interned in the session-owned store and is
  // therefore stable: a move-self call whose receiver has that exact type is
  // the role-registered join, and every ordinary receiver method falls through
  // to its existing capability-drain stage.
  auto handleType = input.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
  if (handleType == zc::none) { return zc::none; }
  auto shape = concreteMethodCallShape(input, callNode, nodeTypes, nullptr);
  if (shape == zc::none ||
      ZC_ASSERT_NONNULL(shape).receiverSourceType != ZC_ASSERT_NONNULL(handleType)) {
    return zc::none;
  }
  return ZC_ASSERT_NONNULL(shape).success;
}

/// \brief True when the given implementation authority declares a method with
/// the given name. Impl methods are module-scope definitions owned by the
/// implementation, so the match walks each definition's stable owner chain.
bool implDeclaresMethod(const BodyCheckingInput& input, identity::ImplId impl,
                        zc::StringPtr memberName) {
  auto implEntry = input.identities.implementation(impl);
  if (implEntry == zc::none) { return false; }
  const auto& implKey = ZC_ASSERT_NONNULL(implEntry).key();
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) { continue; }
      ZC_IF_SOME(ownerImplKey, owner.implKey()) {
        if (ownerImplKey == implKey) { return true; }
      }
    }
  }
  return false;
}

/// \brief Builds the receiver-call shape for an impl method selected from a
/// statically known concrete receiver type.
///
/// The impl's methods are module-scope definitions owned by the implementation
/// authority, not members of the nominal signature, so the impl key is matched
/// against each definition's stable owner chain. The method name must resolve
/// uniquely inside the impl. The receiver source type is the concrete type the
/// caller resolved, which is what the HIR/MIR receiver rail already lowers.
///
/// \param requireMutableLocal When set, a mutable receiver on an immutable
///   owner local is declined and reported through \p immutableReceiver so the
///   caller emits ZOM4024. A devirtualized call resolves its mutable-receiver
///   permission from the erasure site instead, so it passes false.
zc::Maybe<ConcreteMethodCallShape> implMethodCallShapeForImpl(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    identity::SemanticTypeId concreteType, identity::ImplId impl, bool requireMutableLocal,
    zc::Maybe<ast::NodeId>* immutableReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const bool receiverLocalIsMutable = isMutableOwnerLocal(input.boundModule, receiverNode);
  auto implEntry = input.identities.implementation(impl);
  if (implEntry == zc::none) { return zc::none; }
  const auto& implKey = ZC_ASSERT_NONNULL(implEntry).key();
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selectedMethod;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    bool ownedByImpl = false;
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) {
        ZC_IF_SOME(ownerImplKey, owner.implKey()) {
          if (ownerImplKey == implKey) { ownedByImpl = true; }
        }
      }
    }
    if (!ownedByImpl) { continue; }
    if (selectedMethod != zc::none) { return zc::none; }
    selectedMethod = definition.definition;
  }
  if (selectedMethod == zc::none) { return zc::none; }
  // An impl method's signature is module-scoped, so only the CallableSignature
  // payload is needed; its scope is not a MemberSignatureScope.
  zc::Maybe<signature::ReceiverMode> receiverMode;
  zc::Maybe<identity::SemanticTypeId> success;
  zc::Vector<identity::SemanticTypeId> parameters;
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != ZC_ASSERT_NONNULL(selectedMethod) ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      continue;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return zc::none;
    }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if (requireMutableLocal && receiverSignature.mode == signature::ReceiverMode::Mutable &&
        !receiverLocalIsMutable) {
      // A mutable receiver on an immutable owner local is the genuine
      // mutability error (ZOM4024), reported by the caller.
      if (immutableReceiver != nullptr) *immutableReceiver = receiverNode;
      return zc::none;
    }
    if (receiverSignature.mode != signature::ReceiverMode::Shared &&
        receiverSignature.mode != signature::ReceiverMode::Mutable) {
      return zc::none;
    }
    receiverMode = receiverSignature.mode;
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
        return zc::none;
      }
      parameters.add(parameter.type);
    }
    success = callable.success;
  }
  if (receiverMode == zc::none || success == zc::none || arguments.size != parameters.size()) {
    return zc::none;
  }
  // The binder records a deferred member for a dot-method call on a receiver
  // whose type is not known at bind time.
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) { return zc::none; }

  const auto receiverMutability =
      ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Mutable
          ? type::semantic::Mutability::Mutable
          : type::semantic::Mutability::Const;
  auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{receiverMutability, concreteType}));
  if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto receiverParameter = input.semanticTypes.intern(
      zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
  if (!receiverParameter.is<type::SemanticTypeInterned>()) { return zc::none; }

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) { canonicalParameters.add(parameter); }
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return ConcreteMethodCallShape{receiverNode,
                                 ZC_ASSERT_NONNULL(selectedMethod),
                                 concreteType,
                                 receiverParameter.get<type::SemanticTypeInterned>().id,
                                 interned.get<type::SemanticTypeInterned>().id,
                                 ZC_ASSERT_NONNULL(success),
                                 ZC_ASSERT_NONNULL(receiverMode),
                                 zc::mv(parameters),
                                 zc::Maybe<identity::ImplId>(impl),
                                 zc::Maybe<identity::DefId>()};
}

/// \brief Resolves a dot-method call on a dyn-trait owner local whose concrete
/// type is statically known from its initializer, devirtualizing the call to
/// the impl method.
///
/// The receiver local's declared type is an erasable existential (`dyn I`);
/// its initializer's node type is the concrete nominal. A unique impl of the
/// existential's principal interface for the concrete type selects the impl,
/// and the impl method matching the trait method name supplies the callable
/// signature. The returned shape mirrors `ConcreteMethodCallShape` with the
/// concrete receiver source type so the HIR builder can lower a regular
/// receiver call without an existential carrier.
zc::Maybe<ConcreteMethodCallShape> devirtualizedMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto receiverBinding = resolvedOwnerLocal(input.boundModule.bindings(), receiverNode);
  const auto declaredType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (declaredType == zc::none) { return zc::none; }
  auto existentialRef =
      erasableExistentialType(input.semanticTypes, ZC_ASSERT_NONNULL(declaredType));
  if (existentialRef == zc::none) { return zc::none; }
  const auto& existential = ZC_ASSERT_NONNULL(existentialRef);
  // The concrete type is the initializer's node type, not the declared
  // existential. The initializer must be a non-generic nominal.
  const auto initializer =
      ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(receiverBinding));
  if (initializer == zc::none) { return zc::none; }
  const auto initializerType = factEntry(nodeTypes, ZC_ASSERT_NONNULL(initializer));
  if (initializerType == zc::none) { return zc::none; }
  const auto concreteType = ZC_ASSERT_NONNULL(initializerType).value;
  auto concreteLookup = input.semanticTypes.get(concreteType);
  if (!concreteLookup.is<type::SemanticTypeLookup>() ||
      !concreteLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& concreteNominal =
      concreteLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (!concreteNominal.arguments.empty()) { return zc::none; }
  ZC_IF_SOME(impl, selectDynEraseImpl(input, concreteType, existential)) {
    return implMethodCallShapeForImpl(input, callNode, nodeTypes, concreteType, impl,
                                      /*requireMutableLocal=*/false, nullptr);
  }
  return zc::none;
}

/// \brief Resolves a dot-method call on a concrete receiver type to an
/// interface method supplied by `impl I for ConcreteType`.
///
/// A nominal's own members are searched first (`concreteMethodCallShape`), so
/// an inherent struct method always wins over an interface method of the same
/// name. This resolver covers the remaining case: the method exists only in an
/// impl block. The impl head whose self type is the receiver's concrete type
/// supplies the impl; the impl's methods are matched by name inside that
/// authority. Two impls of different interfaces declaring the same method name
/// leave the call genuinely ambiguous, so it declines rather than selecting one
/// arbitrarily and keeps the site on the capability rail.
zc::Maybe<ConcreteMethodCallShape> concreteImplMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    zc::Maybe<ast::NodeId>* immutableReceiver) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  // The receiver rail borrows a place rooted at the owner local, which only a
  // nominal has an aggregate carrier for. A primitive self type (`impl I for
  // str`) has no such carrier in this slice, so it keeps its capability drain
  // rather than reaching an unlowered shape.
  if (!receiverData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  if (!receiverData.get<type::semantic::NominalTypeData>().arguments.empty()) { return zc::none; }
  const auto concreteType = ZC_ASSERT_NONNULL(receiverSourceType);
  // Count the impls of the receiver's concrete type that declare a method of
  // this name. An impl that declares nothing by that name cannot supply the
  // call; a second declaring impl makes the selection ambiguous.
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::ImplId> declaring;
  bool ambiguous = false;
  for (const auto& head : input.coherence.implHeads()) {
    if (head.selfType != concreteType || head.genericParameters.size() != 0) { continue; }
    if (!implDeclaresMethod(input, head.impl, memberName)) { continue; }
    if (declaring != zc::none) {
      ambiguous = true;
      break;
    }
    declaring = head.impl;
  }
  if (ambiguous || declaring == zc::none) { return zc::none; }
  return implMethodCallShapeForImpl(input, callNode, nodeTypes, concreteType,
                                    ZC_ASSERT_NONNULL(declaring), /*requireMutableLocal=*/true,
                                    immutableReceiver);
}

/// \brief Resolves a dot-method call on a dyn-trait receiver whose concrete
/// type is not statically known (a dyn parameter or a local erased from a
/// non-nominal source). The method is resolved from the existential's
/// principal interface definition rather than an impl, and the call dispatches
/// indirectly through a vtable at runtime.
zc::Maybe<ConcreteMethodCallShape> dynMethodCallShape(
    const BodyCheckingInput& input, ast::NodeId callNode,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  // The receiver may be an owner-local binding or a callable parameter.
  // Devirtualized shapes (which require an owner-local initializer) are
  // tried first in the cascade; reaching here means the concrete type is
  // not statically known, so indirect dispatch through the vtable is the
  // only remaining strategy.
  const bool isOwnerLocal =
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) != zc::none;
  const bool isParameter =
      resolvedCallableParameter(input.boundModule.bindings(), receiverNode) != zc::none;
  if (!isOwnerLocal && !isParameter) { return zc::none; }
  zc::Maybe<identity::SemanticTypeId> declaredType;
  if (isOwnerLocal) {
    declaredType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  } else {
    declaredType = callableParameterReferenceType(input, receiverNode);
  }
  if (declaredType == zc::none) { return zc::none; }
  auto existentialRef =
      erasableExistentialType(input.semanticTypes, ZC_ASSERT_NONNULL(declaredType));
  if (existentialRef == zc::none) { return zc::none; }
  const auto& existential = ZC_ASSERT_NONNULL(existentialRef);
  const auto interfaceId = existential.principal.definition;
  // Resolve the interface's stable definition key so method ownership can be
  // compared against the enclosing owner chain.
  auto interfaceEntry = input.identities.definition(interfaceId);
  if (interfaceEntry == zc::none) { return zc::none; }
  const auto& interfaceKey = ZC_ASSERT_NONNULL(interfaceEntry).key();
  // Resolve the interface method by name from the interface definition's
  // members. The method's CallableSignature supplies the receiver mode,
  // parameters, and success type.
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selectedMethod;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Method ||
        definition.record.name() != memberName) {
      continue;
    }
    bool ownedByInterface = false;
    for (const auto& owner : definition.record.owners()) {
      if (owner.kind() == identity::EnclosingStableOwnerKind::Definition) {
        ZC_IF_SOME(ownerDefKey, owner.definitionKey()) {
          if (ownerDefKey == interfaceKey) { ownedByInterface = true; }
        }
      }
    }
    if (!ownedByInterface) { continue; }
    if (selectedMethod != zc::none) { return zc::none; }
    selectedMethod = definition.definition;
  }
  if (selectedMethod == zc::none) { return zc::none; }
  zc::Maybe<signature::ReceiverMode> receiverMode;
  zc::Maybe<identity::SemanticTypeId> success;
  zc::Vector<identity::SemanticTypeId> parameters;
  for (const auto& semanticSignature : input.signatureFacts.signatures()) {
    if (semanticSignature.definition != ZC_ASSERT_NONNULL(selectedMethod) ||
        !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
      continue;
    }
    const auto& callable = semanticSignature.payload.variant().get<signature::CallableSignature>();
    if (callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
        callable.raises != zc::none || callable.abi != zc::none) {
      return zc::none;
    }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if (receiverSignature.mode != signature::ReceiverMode::Shared &&
        receiverSignature.mode != signature::ReceiverMode::Mutable) {
      return zc::none;
    }
    receiverMode = receiverSignature.mode;
    for (const auto& parameter : callable.parameters) {
      if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
        return zc::none;
      }
      parameters.add(parameter.type);
    }
    success = callable.success;
  }
  if (receiverMode == zc::none || success == zc::none || arguments.size != parameters.size()) {
    return zc::none;
  }
  // The binder records a deferred member for a dot-method call on a receiver
  // whose type is not known at bind time.
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) { return zc::none; }

  const auto receiverMutability =
      ZC_ASSERT_NONNULL(receiverMode) == signature::ReceiverMode::Mutable
          ? type::semantic::Mutability::Mutable
          : type::semantic::Mutability::Const;
  auto canonicalReceiver = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{receiverMutability, ZC_ASSERT_NONNULL(declaredType)}));
  if (!canonicalReceiver.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto receiverParameter = input.semanticTypes.intern(
      zc::mv(canonicalReceiver).get<type::semantic::CanonicalTypeData>());
  if (!receiverParameter.is<type::SemanticTypeInterned>()) { return zc::none; }

  zc::Vector<identity::SemanticTypeId> canonicalParameters;
  for (const auto parameter : parameters) { canonicalParameters.add(parameter); }
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(canonicalParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return ConcreteMethodCallShape{receiverNode,
                                 ZC_ASSERT_NONNULL(selectedMethod),
                                 ZC_ASSERT_NONNULL(declaredType),
                                 receiverParameter.get<type::SemanticTypeInterned>().id,
                                 interned.get<type::SemanticTypeInterned>().id,
                                 ZC_ASSERT_NONNULL(success),
                                 ZC_ASSERT_NONNULL(receiverMode),
                                 zc::mv(parameters),
                                 zc::Maybe<identity::ImplId>(zc::none),
                                 zc::Maybe<identity::DefId>(interfaceId)};
}
/// type.
///
/// Only the annotation-directed sites supply a hint, in priority order:
/// (a) the initializer of an annotated owner local, (b) a return value,
/// (c) a typed operand of an admitted primitive binary, (d) a direct or
/// concrete-method call argument, and (e) an admitted assignment RHS. An
/// unannotated or otherwise unconstrained literal yields none and keeps the
/// i32/f64 default. The hint only types the literal; it never widens a
/// non-literal value, so the ZOM4009 rails are unchanged.
zc::Maybe<identity::SemanticTypeId> expectedLiteralType(
    const BodyCheckingInput& input, ast::NodeId literal,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    const LocalWriteRegistry& writeRegistry, zc::ArrayPtr<const BodyProductionSite> sites) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(literal)) return zc::none;

  // (a) Annotated owner-local initializer.
  auto annotated = ownerLocalInitializerDeclaredType(
      input.boundModule, input.identities, input.semanticTypes, literal, &input.importedSignatures);
  if (annotated != zc::none) return annotated;

  // (b) Return value of the enclosing callable.
  auto returnOwner = returnValueOwner(input.boundModule, literal);
  ZC_IF_SOME(owner, returnOwner) {
    auto success = callableSuccess(input.signatureFacts, owner);
    if (success != zc::none) return success;
  }

  // A typed value anchoring a binary operand: a parameter or owner-local
  // reference, or a one-level nested binary with the same anchoring rule.
  auto referenceOperandType = [&](ast::NodeId operand) -> zc::Maybe<identity::SemanticTypeId> {
    if (!tree.contains(operand)) return zc::none;
    if (tree.node(operand).kind == ast::SyntaxKind::BinaryExpr) {
      return unannotatedBinaryInitializerType(input, operand, nodeTypes, 0);
    }
    if (tree.node(operand).kind != ast::SyntaxKind::IdentExpr) return zc::none;
    auto parameter = callableParameterReferenceType(input, operand);
    if (parameter != zc::none) return parameter;
    return ownerLocalReferenceType(input, operand, nodeTypes);
  };

  zc::Maybe<identity::SemanticTypeId> binaryHint;
  zc::Maybe<identity::SemanticTypeId> argumentHint;
  zc::Maybe<identity::SemanticTypeId> assignmentHint;
  zc::Maybe<identity::SemanticTypeId> castHint;
  zc::Maybe<identity::SemanticTypeId> arrayHint;
  zc::Maybe<identity::SemanticTypeId> fieldHint;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (arrayHint == zc::none && syntax.kind == ast::SyntaxKind::ArrayLiteral) {
      const ast::NodeList elements{syntax.payload.words[ast::kArrayLiteralElemsFirstWord],
                                   syntax.payload.words[ast::kArrayLiteralElemsSizeWord]};
      if (tree.contains(elements)) {
        for (const auto element : tree.list(elements)) {
          if (element != literal) continue;
          auto declared = ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                            input.semanticTypes, node,
                                                            &input.importedSignatures);
          ZC_IF_SOME(typeId, declared) {
            auto elementOwner = lookupTypeData(input, typeId);
            ZC_IF_SOME(data, elementOwner) {
              if (data.is<type::semantic::FixedArrayTypeData>()) {
                arrayHint = data.get<type::semantic::FixedArrayTypeData>().element;
              }
            }
          }
          break;
        }
      }
    }
    // (g) Integer literal used as a struct-literal property value: the named
    // field's declared type after generic substitution. Resolving the nominal
    // type directly from its type syntax keeps this available in the struct
    // literal pre-pass, before any body aggregate fact exists.
    if (fieldHint == zc::none && syntax.kind == ast::SyntaxKind::StructLiteralExpr) {
      const ast::NodeId typeSyntax(syntax.payload.words[ast::kStructLiteralExprTyWord]);
      const ast::NodeList properties{
          syntax.payload.words[ast::kStructLiteralExprPropertiesFirstWord],
          syntax.payload.words[ast::kStructLiteralExprPropertiesSizeWord]};
      if (tree.contains(typeSyntax) && tree.contains(properties)) {
        for (const auto property : tree.list(properties)) {
          if (!tree.contains(property) ||
              tree.node(property).kind != ast::SyntaxKind::ObjectProperty) {
            continue;
          }
          const auto& propertyNode = tree.node(property);
          if (propertyNode.payload.words[ast::kObjectPropertyShortFormWord] != 0) continue;
          const ast::NodeId value(propertyNode.payload.words[ast::kObjectPropertyValueWord]);
          if (value != literal) continue;
          auto nominalType =
              probeSourceType(input.boundModule, input.identities, input.semanticTypes, typeSyntax,
                              &input.importedSignatures);
          ZC_IF_SOME(typeId, nominalType) {
            auto lookup = input.semanticTypes.get(typeId);
            if (lookup.is<type::SemanticTypeLookup>()) {
              const auto& nominalData = lookup.get<type::SemanticTypeLookup>().data();
              if (nominalData.is<type::semantic::NominalTypeData>()) {
                const auto propertyName = tree.ident(
                    ast::IdentId(propertyNode.payload.words[ast::kObjectPropertyNameWord]));
                auto field = nominalFieldShape(
                    input, nominalData.get<type::semantic::NominalTypeData>(), propertyName);
                ZC_IF_SOME(shape, field) { fieldHint = shape.type; }
              }
            }
          }
        }
      }
    }
    // (f) Inner expression of an `as` cast: the cast's target type.
    if (castHint == zc::none && syntax.kind == ast::SyntaxKind::CastExpression) {
      const ast::NodeId castExpr(syntax.payload.words[ast::kCastExpressionExprWord]);
      if (castExpr == literal) {
        const ast::NodeId castTy(syntax.payload.words[ast::kCastExpressionTyWord]);
        if (tree.contains(castTy)) {
          castHint = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                     castTy, &input.importedSignatures);
        }
      }
    }
    // (c) Operand of an admitted primitive arithmetic/comparison binary; the
    // literal adopts the other, typed operand's type.
    if (binaryHint == zc::none && syntax.kind == ast::SyntaxKind::BinaryExpr) {
      const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
      const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
      zc::Maybe<ast::NodeId> other;
      if (left == literal) {
        other = right;
      } else if (right == literal) {
        other = left;
      }
      ZC_IF_SOME(otherNode, other) {
        const auto binaryOperator =
            static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
        auto comparison = scalarComparisonOperation(binaryOperator);
        auto arithmetic = scalarArithmeticOperation(binaryOperator);
        if (comparison != zc::none || arithmetic != zc::none) {
          auto otherType = referenceOperandType(otherNode);
          if (otherType == zc::none) {
            // A literal-vs-literal binary has no typed operand to anchor the
            // literal. When the binary is the initializer of an annotated
            // let binding, the annotation supplies the expected type.
            otherType = ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                          input.semanticTypes, node,
                                                          &input.importedSignatures);
          }
          ZC_IF_SOME(type, otherType) {
            auto kind = primitiveKindOf(input.semanticTypes, type);
            ZC_IF_SOME(kindValue, kind) {
              const auto operation =
                  ZC_ASSERT_NONNULL(comparison != zc::none ? comparison : arithmetic);
              if (primitiveBinaryOperationAdmits(operation, kindValue)) { binaryHint = type; }
            }
          }
        }
      }
    }

    // (d) Direct or concrete-method call argument: the corresponding parameter
    // type. Both shape resolvers are purely structural and already carry the
    // callee parameter vector.
    if (argumentHint == zc::none && syntax.kind == ast::SyntaxKind::CallExpression) {
      const ast::NodeList arguments{syntax.payload.words[ast::kCallExpressionArgsFirstWord],
                                    syntax.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (tree.contains(arguments)) {
        const auto argumentNodes = tree.list(arguments);
        for (size_t index = 0; index < argumentNodes.size(); ++index) {
          if (argumentNodes[index] != literal) continue;
          auto direct = directCallShape(input, node);
          if (direct != zc::none) {
            const auto& parameters = ZC_ASSERT_NONNULL(direct).parameters;
            if (index < parameters.size()) argumentHint = parameters[index];
          } else {
            auto method = concreteMethodCallShape(input, node, nodeTypes);
            if (method != zc::none) {
              const auto& parameters = ZC_ASSERT_NONNULL(method).parameters;
              if (index < parameters.size()) argumentHint = parameters[index];
            } else {
              // RFC 0056: a generic direct call supplies its substituted
              // parameter types once type arguments resolve (or parameter
              // grounds infer), so `identity<u8>(42)` narrows the literal
              // before the carrier gate drains the call (ZOM4099). Rejections
              // are ignored here; the main production pass owns them.
              auto genericSite = productionSite(sites, node);
              if (genericSite != zc::none) {
                const auto& callSite = ZC_ASSERT_NONNULL(genericSite);
                ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, node)) {
                  ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
                    auto resolution =
                        resolveGenericDirectCall(input, callSite, ownerOrdinal, nodeTypes);
                    if (resolution != zc::none) {
                      auto& result = ZC_ASSERT_NONNULL(resolution);
                      if (result.template is<GenericCallAdmission>()) {
                        const auto& parameters =
                            result.template get<GenericCallAdmission>().parameters;
                        if (index < parameters.size()) argumentHint = parameters[index];
                      }
                    }
                  }
                }
              }
              if (argumentHint == zc::none) {
                // An enum tuple-variant construction argument adopts the
                // corresponding payload field type.
                auto construction = enumVariantConstructionShape(input, node);
                if (construction != zc::none) {
                  const auto& payload = ZC_ASSERT_NONNULL(construction).payload;
                  if (index < payload.size()) argumentHint = payload[index];
                }
              }
            }
          }
          break;
        }
      }
    }

    // (e) RHS of an admitted local or field write: the LHS storage type. A
    // compound assignment (`x += 1`) desugars to a binary write, so its RHS
    // literal receives the same target-type hint as a plain write.
    if (assignmentHint == zc::none && syntax.kind == ast::SyntaxKind::AssignmentExpr &&
        ast::NodeId(syntax.payload.words[ast::kAssignmentExprRhsWord]) == literal) {
      const auto assignmentOp = static_cast<ast::AssignmentOperatorKind>(
          syntax.payload.words[ast::kAssignmentExprOpWord]);
      if (assignmentOp == ast::AssignmentOperatorKind::Assign ||
          isAdmittedCompoundAssignment(assignmentOp)) {
        const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
        if (tree.contains(target)) {
          if (isSimpleLocalWrite(input.boundModule, node) || writeRegistry.recognizes(node)) {
            assignmentHint = ownerLocalReferenceType(input, target, nodeTypes);
          } else if (isSimpleOwnerLocalFieldWrite(input.boundModule, node)) {
            auto shape = ownerLocalFieldShape(input, target, nodeTypes);
            ZC_IF_SOME(field, shape) { assignmentHint = field.fieldType; }
          } else if (isSimpleReceiverFieldWrite(input.boundModule, node)) {
            auto shape = thisReceiverFieldShape(input, target);
            ZC_IF_SOME(field, shape) { assignmentHint = field.fieldType; }
            if (shape == zc::none) {
              auto dshape = destructorFieldShape(input, target);
              ZC_IF_SOME(field, dshape) { assignmentHint = field.fieldType; }
            }
          }
        }
      }
    }
  });

  if (binaryHint != zc::none) return binaryHint;
  if (argumentHint != zc::none) return argumentHint;
  if (assignmentHint != zc::none) return assignmentHint;
  if (castHint != zc::none) return castHint;
  if (arrayHint != zc::none) return arrayHint;
  if (fieldHint != zc::none) return fieldHint;
  return zc::none;
}

/// \brief Resolves a zero-argument inherent method self-call
/// (`this.method()`) inside an inherent method body.
///
/// The implicit `this` receiver is already a reference parameter, so both the
/// receiver source and the callable receiver parameter are the enclosing
/// method's receiver reference type; lowering forwards the parameter directly
/// instead of borrowing an owner local. Only a shared enclosing receiver
/// calling a shared, non-generic, zero-parameter method is admitted; every
/// other self-call shape returns none and keeps its capability rejection.
zc::Maybe<ConcreteMethodCallShape> thisReceiverMethodCallShape(const BodyCheckingInput& input,
                                                               ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
      !arguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto receiver = enclosingMethodReceiver(input, receiverNode);
  if (receiver == zc::none || ZC_ASSERT_NONNULL(receiver).receiverMutable) { return zc::none; }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> success;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != ZC_ASSERT_NONNULL(receiver).ownerDefinition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != ZC_ASSERT_NONNULL(receiver).ownerDefinition ||
            callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
            callable.raises != zc::none || callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(targetReceiver, callable.receiver) {
          if (targetReceiver.mode != signature::ReceiverMode::Shared) { return zc::none; }
        }
        if (callable.parameters.size() != 0) { return zc::none; }
        selected = candidate;
        success = callable.success;
      }
    }
  }
  if (selected == zc::none || success == zc::none) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  zc::Vector<identity::SemanticTypeId> noParameters;
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(noParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    const auto receiverReferenceType = ZC_ASSERT_NONNULL(receiver).receiverReferenceType;
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   receiverReferenceType,
                                   receiverReferenceType,
                                   interned.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(success),
                                   signature::ReceiverMode::Shared,
                                   zc::Vector<identity::SemanticTypeId>{},
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

/// \brief Resolves a zero-argument self-call (`this.<method>()`) inside a
/// destructor body. The destruction place is a mutable reference to the owner
/// nominal; the target method's shared receiver is reached through a
/// mutable-to-shared reborrow recorded by the call's receiver adjustment.
///
/// RFC 0014 designs the destructor receiver as a DestructionPlace rather than
/// an ordinary callable receiver. The minimal slice admits the self-call by
/// resolving the owner nominal from the destructor's stable owners and treating
/// the place as mutable. The HIR builder dead-folds the call when the
/// destructor is never called.
zc::Maybe<ConcreteMethodCallShape> destructorSelfCallShape(const BodyCheckingInput& input,
                                                           ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments) ||
      !arguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto ownerDefinition = destructorOwnerDefinition(input, receiverNode);
  if (ownerDefinition == zc::none) { return zc::none; }

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::SemanticTypeId> success;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != ZC_ASSERT_NONNULL(ownerDefinition) ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != ZC_ASSERT_NONNULL(ownerDefinition) ||
            callable.genericParameters.size() != 0 || callable.receiver == zc::none ||
            callable.raises != zc::none || callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(targetReceiver, callable.receiver) {
          if (targetReceiver.mode != signature::ReceiverMode::Shared) { return zc::none; }
        }
        if (callable.parameters.size() != 0) { return zc::none; }
        selected = candidate;
        success = callable.success;
      }
    }
  }
  if (selected == zc::none || success == zc::none) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;

  auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ZC_ASSERT_NONNULL(ownerDefinition), {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto ownerType = interned.get<type::SemanticTypeInterned>().id;
  auto mutableReferenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, ownerType}));
  if (!mutableReferenceAdmitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto mutableReferenceInterned = input.semanticTypes.intern(
      zc::mv(mutableReferenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!mutableReferenceInterned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto ownerMutableReferenceType =
      mutableReferenceInterned.get<type::SemanticTypeInterned>().id;
  auto sharedReferenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, ownerType}));
  if (!sharedReferenceAdmitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto sharedReferenceInterned = input.semanticTypes.intern(
      zc::mv(sharedReferenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!sharedReferenceInterned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto ownerSharedReferenceType =
      sharedReferenceInterned.get<type::SemanticTypeInterned>().id;

  zc::Vector<identity::SemanticTypeId> noParameters;
  zc::Maybe<identity::SemanticTypeId> noRaises;
  auto canonical = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::FunctionTypeData{
          zc::mv(noParameters), ZC_ASSERT_NONNULL(success), zc::mv(noRaises)}));
  if (!canonical.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto functionInterned =
      input.semanticTypes.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
  if (!functionInterned.is<type::SemanticTypeInterned>()) return zc::none;
  ZC_IF_SOME(method, selected) {
    return ConcreteMethodCallShape{receiverNode,
                                   method,
                                   ownerMutableReferenceType,
                                   ownerSharedReferenceType,
                                   functionInterned.get<type::SemanticTypeInterned>().id,
                                   ZC_ASSERT_NONNULL(success),
                                   signature::ReceiverMode::Shared,
                                   zc::Vector<identity::SemanticTypeId>{},
                                   zc::Maybe<identity::ImplId>(),
                                   zc::Maybe<identity::DefId>()};
  }
  ZC_UNREACHABLE
}

zc::Maybe<uint32_t> definitionPreorder(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    identity::DefId definition) {
  ast::NodeId declaration;
  bool foundDefinition = false;
  for (const auto& candidate : boundModule.definitions().definitions()) {
    if (candidate.definition != definition) continue;
    if (foundDefinition) return zc::none;
    declaration = candidate.node;
    foundDefinition = true;
  }
  if (!foundDefinition) return zc::none;
  uint32_t preorder = 0;
  zc::Maybe<uint32_t> result;
  ast::visitTreePreOrder(boundModule.tree(), boundModule.tree().root(),
                         [&](ast::NodeId node, const ast::Node&) {
                           if (node == declaration) result = preorder;
                           ++preorder;
                         });
  return result;
}

checked::CheckedFactsSourceRejected rejectTypeMismatch(const BodyProductionSite& site,
                                                       uint32_t ownerPreorder,
                                                       identity::SemanticTypeId expected,
                                                       identity::SemanticTypeId actual) {
  zc::Maybe<identity::SemanticIdentifier> noExpectedAlias;
  zc::Maybe<identity::SemanticIdentifier> noActualAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{expected, zc::mv(noExpectedAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{actual, zc::mv(noActualAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::TypeCheckerTypeMismatch(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4045: a condition position carries a non-bool type. The single display
// argument is the actual type, matching the checked-facts projector contract
// (Type).
checked::CheckedFactsSourceRejected rejectConditionMustBeBool(const BodyProductionSite& site,
                                                              uint32_t ownerPreorder,
                                                              identity::SemanticTypeId actualType) {
  zc::Maybe<identity::SemanticIdentifier> noActualAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{actualType, zc::mv(noActualAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ConditionMustBeBool(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Condition,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4030: a dereference operation's source is neither a reference nor a raw
// pointer. The single display argument is the actual source type, matching the
// checked-facts projector contract (Type, Body, Dereference, InvalidOperation).
checked::CheckedFactsSourceRejected rejectDereferenceNonReference(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId sourceType) {
  zc::Maybe<identity::SemanticIdentifier> noSourceAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{sourceType, zc::mv(noSourceAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotDereferenceType(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Dereference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4013: an integer `as` cast whose source type is not an integer primitive
// (e.g. `true as i32`). Both display arguments are types, matching the
// checked-facts projector contract (Type, Type, Body, Cast, InvalidOperation).
checked::CheckedFactsSourceRejected rejectInvalidCast(const BodyProductionSite& site,
                                                      uint32_t ownerPreorder,
                                                      identity::SemanticTypeId sourceType,
                                                      identity::SemanticTypeId targetType) {
  zc::Maybe<identity::SemanticIdentifier> noSourceAlias;
  zc::Maybe<identity::SemanticIdentifier> noTargetAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{sourceType, zc::mv(noSourceAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{targetType, zc::mv(noTargetAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CheckerInvalidCast(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Cast,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4133: a match scrutinee type does not match the pattern type. Both
// display arguments are types, matching the checked-facts projector contract
// (Type, Type).
checked::CheckedFactsSourceRejected rejectMatchScrutineePatternMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId scrutineeType,
    identity::SemanticTypeId patternType) {
  zc::Maybe<identity::SemanticIdentifier> noScrutineeAlias;
  zc::Maybe<identity::SemanticIdentifier> noPatternAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{scrutineeType, zc::mv(noScrutineeAlias)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{patternType, zc::mv(noPatternAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::MatchScrutineePatternMismatch(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Condition,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4036: a call supplies a different number of arguments than the resolved
// callee declares. Both display arguments are plain counts, matching the
// projector contract (Count, Count).
checked::CheckedFactsSourceRejected rejectCallArgumentCount(const BodyProductionSite& site,
                                                            uint32_t ownerPreorder,
                                                            uint64_t expectedCount,
                                                            uint64_t actualCount) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{expectedCount}));
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{actualCount}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CallArgumentCountMismatch(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4035: explicit type arguments name a callee that is not generic.
checked::CheckedFactsSourceRejected rejectExplicitArgumentsRequireGeneric(
    const BodyProductionSite& site, uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ExplicitTypeArgumentsRequireGenericCallee(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4016: wrong number of explicit type arguments.
checked::CheckedFactsSourceRejected rejectExplicitTypeArgumentCount(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    uint64_t expectedCount,
                                                                    uint64_t actualCount) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{expectedCount}));
  arguments.add(checked::CheckerDisplayArgument(checked::CountDisplayArg{actualCount}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ExplicitTypeArgumentCountMismatch(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4014: a generic parameter has no inferred type argument. The display
// argument is the parametric type itself (Kind::Type).
checked::CheckedFactsSourceRejected rejectCannotInferTypeParameter(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    identity::SemanticTypeId parameterType) {
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{parameterType, zc::mv(noAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotInferTypeParameter(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::FailedInference, false}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4010: value arguments infer conflicting types for one parameter.
checked::CheckedFactsSourceRejected rejectCannotUnifyTypes(const BodyProductionSite& site,
                                                           uint32_t ownerPreorder,
                                                           identity::SemanticTypeId first,
                                                           identity::SemanticTypeId second) {
  zc::Maybe<identity::SemanticIdentifier> noAliasFirst;
  zc::Maybe<identity::SemanticIdentifier> noAliasSecond;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{first, zc::mv(noAliasFirst)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{second, zc::mv(noAliasSecond)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::ConstraintContextDisplayArg{checked::ConstraintReasonKind::Argument}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotUnifyTypes(), checked::CheckerDiagnosticStage::Body, site.node,
      site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4022: a match on a closed enum domain does not cover every variant.
// The display argument carries the missing variant patterns, matching the
// checked-facts projector contract (Patterns).
checked::CheckedFactsSourceRejected rejectNonExhaustiveMatch(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Vector<checked::PatternConstructor> missingPatterns) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::PatternsDisplayArg{zc::mv(missingPatterns)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CheckerNonExhaustiveMatch(),
      checked::CheckerDiagnosticStage::Exhaustiveness, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Exhaustiveness,
      checked::CheckerRecoveryPolicy(checked::NoRecoveryPolicy{}),
      checked::CheckerEmitterOrdinal{
          static_cast<uint8_t>(checked::CheckerDiagnosticStage::Exhaustiveness), ownerPreorder,
          site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4018: a concrete value assigned to an annotated dyn existential has no
// impl of the principal interface. Argument kinds are (Type, Definition),
// matching the checked-facts projector contract.
checked::CheckedFactsSourceRejected rejectTraitNotImplemented(const BodyProductionSite& site,
                                                              uint32_t ownerPreorder,
                                                              identity::SemanticTypeId concreteType,
                                                              identity::DefId interfaceDefinition) {
  zc::Maybe<identity::SemanticIdentifier> noConcreteAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{concreteType, zc::mv(noConcreteAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{interfaceDefinition}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CheckerTraitNotImplemented(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Obligation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::FailedObligation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4124: coherence has an impl of the principal interface for the concrete
// nominal, but the concrete type is generic (or the selected impl is), which
// the non-generic concrete-to-dyn erasure slice cannot lower. This is an
// unsupported-in-slice operation, not a missing trait obligation.
checked::CheckedFactsSourceRejected rejectGenericErasureUnsupported(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId concreteType,
    identity::DefId interfaceDefinition) {
  zc::Maybe<identity::SemanticIdentifier> noConcreteAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{concreteType, zc::mv(noConcreteAlias)}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{interfaceDefinition}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::GenericConcreteDynErasureUnsupported(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Obligation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectInvalidBinaryOperands(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const InvalidBinaryOperandTypes& operands) {
  zc::Maybe<identity::SemanticIdentifier> noLeftAlias;
  zc::Maybe<identity::SemanticIdentifier> noRightAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::OperatorDisplayArg{OperatorKind(operands.operation)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operands.leftType, zc::mv(noLeftAlias)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operands.rightType, zc::mv(noRightAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  const auto diagnostic = operands.isComparison
                              ? checked::CheckerErrorId::InvalidComparisonOperands()
                              : checked::CheckerErrorId::InvalidBinaryOperands();
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4132: a unary operator the operand type does not support (e.g. logical
// not on an integer). The display arguments are (Operator, Type), matching the
// checked-facts projector contract.
checked::CheckedFactsSourceRejected rejectInvalidUnaryOperands(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const InvalidUnaryOperandTypes& operands) {
  zc::Maybe<identity::SemanticIdentifier> noOperandAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::OperatorDisplayArg{OperatorKind(operands.operation)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operands.operandType, zc::mv(noOperandAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::InvalidUnaryOperands(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4031: a postfix increment/decrement on a non-numeric operand (bool, char,
// str, unit, or an aggregate). The display argument is (Type), matching the
// checked-facts projector contract. Float operands are a capability gap (the
// desugaring uses integer literal 1, not 1.0) and keep the ZOM4099 drain.
checked::CheckedFactsSourceRejected rejectPostfixUpdateRequiresNumeric(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId operandType) {
  zc::Maybe<identity::SemanticIdentifier> noOperandAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{operandType, zc::mv(noOperandAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::PostfixUpdateRequiresNumeric(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectUnsupportedBinaryOperator(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    PrimitiveOperation operation) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::OperatorDisplayArg{OperatorKind(operation)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::BinaryOperatorSemanticsUnavailable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Operator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectUnsupportedInherentMethodCall(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    identity::DeclaredDefinitionName methodName) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(checked::CheckerDisplayArgument(
      checked::DeclaredDefinitionNameDisplayArg{zc::mv(methodName)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::MethodCallSemanticsUnavailable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Call,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

/// \brief Rejects a well-typed value reference that the lowered body surface
/// cannot materialize (a module-level/imported symbol read) with ZOM4099. The
/// construct is valid source; only code generation for it is unimplemented.
checked::CheckedFactsSourceRejected rejectUnsupportedFunctionBodyConstruct(
    const BodyProductionSite& site, uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::FunctionBodySemanticsUnavailable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Inference,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

/// \brief Builds an aggregate-literal source rejection (ZOM4048 unknown field,
/// ZOM4049 missing field, or ZOM4131 duplicate field). The display argument is
/// the source property name for the identifier-arg codes and the field
/// definition for ZOM4049.
checked::CheckedFactsSourceRejected rejectAggregateLiteralField(
    const BodyProductionSite& site, uint32_t ownerPreorder, checked::CheckerErrorId diagnostic,
    zc::Vector<checked::CheckerDisplayArgument>&& arguments) {
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Aggregate,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

checked::CheckedFactsSourceRejected rejectArrayElementTypeMismatch(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    const ArrayLiteralElementMismatch& mismatch) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{mismatch.expected, zc::none}));
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{mismatch.actual, zc::none}));
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ArrayElementTypeMismatch(),
      checked::CheckerDiagnosticStage::Body,
      site.node,
      site.key.sourceSpan.clone(),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Aggregate,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::TypeMismatch, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, mismatch.index},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

checked::CheckedFactsSourceRejected rejectConstantArithmeticFailure(const BodyProductionSite& site,
                                                                    uint32_t ownerPreorder,
                                                                    PrimitiveOperation operation) {
  constexpr auto stage = checked::CheckerDiagnosticStage::ConstantEvaluation;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::OperatorDisplayArg{OperatorKind(operation)}));
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ConstantArithmeticFailure(),
      stage,
      site.node,
      site.key.sourceSpan.clone(),
      zc::mv(arguments),
      {},
      checked::CheckerDiagnosticProducer::Constant,
      checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
          checked::CheckerRecoveryClass::InvalidOperation, false}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(stage), ownerPreorder,
                                     site.key.schemaPreorder, 0},
      zc::none});
  return checked::CheckedFactsSourceRejected{zc::mv(failures), {}, {}};
}

checked::CheckedFactsSourceRejected rejectNonUnionErrorOperator(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId operandType,
    ast::PostfixOperatorKind operation) {
  zc::Maybe<identity::SemanticIdentifier> noAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{operandType, zc::mv(noAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  const auto diagnostic = operation == ast::PostfixOperatorKind::ErrorPropagate
                              ? checked::CheckerErrorId::ErrorPropagateNonUnion()
                              : checked::CheckerErrorId::ErrorUnwrapNonUnion();
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::ErrorOperator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4025: error propagation produces a residual type that the enclosing
// raises clause does not accept. The two display arguments are the residual
// type and the enclosing raises type, matching the checked-facts projector
// contract (Type, Type).
checked::CheckedFactsSourceRejected rejectErrorPropagateOutsideRaises(
    const BodyProductionSite& site, uint32_t ownerPreorder, identity::SemanticTypeId residual,
    identity::SemanticTypeId enclosingRaises) {
  zc::Maybe<identity::SemanticIdentifier> noResidualAlias;
  zc::Maybe<identity::SemanticIdentifier> noRaisesAlias;
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  arguments.add(
      checked::CheckerDisplayArgument(checked::TypeDisplayArg{residual, zc::mv(noResidualAlias)}));
  arguments.add(checked::CheckerDisplayArgument(
      checked::TypeDisplayArg{enclosingRaises, zc::mv(noRaisesAlias)}));
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ErrorPropagateOutsideRaises(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::ErrorOperator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4033: a postfix error operator was applied to a degenerate union with
// fewer than two alternatives. No display arguments, matching the
// checked-facts projector contract (empty).
checked::CheckedFactsSourceRejected rejectErrorUnionEmpty(const BodyProductionSite& site,
                                                          uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::ErrorUnionEmpty(), checked::CheckerDiagnosticStage::Body, site.node,
      site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::ErrorOperator,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

inference::RecoveryClass inferenceRecoveryClass(checked::CheckerRecoveryClass recovery) noexcept {
  switch (recovery) {
    case checked::CheckerRecoveryClass::TypeMismatch:
      return inference::RecoveryClass::TypeMismatch;
    case checked::CheckerRecoveryClass::InvalidOperation:
      return inference::RecoveryClass::InvalidOperation;
    case checked::CheckerRecoveryClass::InvalidTypeExpression:
      return inference::RecoveryClass::InvalidTypeExpression;
    case checked::CheckerRecoveryClass::FailedObligation:
      return inference::RecoveryClass::FailedObligation;
    case checked::CheckerRecoveryClass::FailedProjection:
      return inference::RecoveryClass::FailedProjection;
    case checked::CheckerRecoveryClass::FailedInference:
      return inference::RecoveryClass::FailedInference;
  }
  ZC_UNREACHABLE;
}

zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>
attachRecoveryLedger(checked::CheckedFactsSourceRejected&& rejection,
                     const BodyCheckingInput& input,
                     const identity::RegistryBrandIssuer& factStoreBrands) {
  if (rejection.failures.size() != 1 || rejection.recoveryLedgers.size() != 0) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                           input.boundModule.module(), 0);
  }
  auto& failure = rejection.failures[0];
  auto initializer = initializerOwner(input.boundModule, failure.primaryNode);
  // A failing node is owned by an initializer, or by a callable body. The two
  // recognized body positions are a return value and a condition expression;
  // both recover against the enclosing callable, so fall back to the enclosing
  // function when the node is neither an initializer nor a return value. An
  // ambiguous or absent owner still fails closed below.
  auto callable = returnValueOwner(input.boundModule, failure.primaryNode);
  if (initializer == zc::none && callable == zc::none) {
    callable = enclosingBodyOwner(input.boundModule, failure.primaryNode);
  }
  if ((initializer == zc::none) == (callable == zc::none) ||
      !failure.recoveryPolicy.variant().is<checked::CreateRootRecoveryPolicy>()) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                           input.boundModule.module(), failure.emitterOrdinal.siteSchemaPreorder,
                           zc::none, failure.primaryNode, failure.primarySpan.clone());
  }
  const auto& recoveryPolicy =
      failure.recoveryPolicy.variant().get<checked::CreateRootRecoveryPolicy>();

  identity::DefId ownerDefinition;
  bool initializerOwnerKind = false;
  ZC_IF_SOME(definition, initializer) {
    ownerDefinition = definition;
    initializerOwnerKind = true;
  }
  ZC_IF_SOME(definition, callable) { ownerDefinition = definition; }
  auto created = inference::InferenceRecoveryContext::create(
      input.identities, factStoreBrands, input.boundModule.parsedModule().source(),
      initializerOwnerKind ? inference::InferenceOwner::initializer(ownerDefinition)
                           : inference::InferenceOwner::callableBody(ownerDefinition));
  if (created.is<inference::InferenceRecoveryRejected>()) {
    return rejectRecoveryInvariant(zc::mv(created).get<inference::InferenceRecoveryRejected>());
  }
  auto context = zc::mv(created).get<zc::Own<inference::InferenceRecoveryContext>>();
  auto issued = context->issueRoot(failure.emitterOrdinal, failure.primaryNode, failure.primarySpan,
                                   inferenceRecoveryClass(recoveryPolicy.recoveryClass));
  if (issued.is<inference::InferenceRecoveryRejected>()) {
    return rejectRecoveryInvariant(zc::mv(issued).get<inference::InferenceRecoveryRejected>());
  }
  failure.recovery = zc::mv(issued).get<checked::TypeErrorId>();
  auto finished = context->finish();
  if (finished.is<inference::InferenceRecoveryRejected>()) {
    return rejectRecoveryInvariant(zc::mv(finished).get<inference::InferenceRecoveryRejected>());
  }
  if (!finished.is<inference::InferenceRecoveryRecovered>()) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle,
                           input.boundModule.module(), failure.emitterOrdinal.siteSchemaPreorder);
  }
  rejection.recoveryLedgers.add(
      zc::mv(finished).get<inference::InferenceRecoveryRecovered>().ledger);
  return zc::mv(rejection);
}

/// \brief Reject a direct free-function call whose identifier argument resolves
/// to a value outside the parameter-argument lowering slice (an owner local or
/// a module/imported symbol) as ZOM4125. Returns none when the enclosing owner
/// cannot be resolved so the caller keeps its existing invariant handling.
zc::Maybe<zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>>
rejectUnsupportedDirectCallArgument(const BodyProductionSite& site, const BodyCheckingInput& input,
                                    const identity::RegistryBrandIssuer& factStoreBrands,
                                    ast::NodeId calleeNode) {
  const auto& tree = input.boundModule.tree();
  zc::Maybe<identity::DeclaredDefinitionName> name;
  if (tree.contains(calleeNode) && tree.node(calleeNode).kind == ast::SyntaxKind::IdentExpr) {
    name = identity::DeclaredDefinitionName::fromSource(
        tree.ident(ast::IdentId(tree.node(calleeNode).payload.words[ast::kIdentExprNameWord])));
  }
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      ZC_IF_SOME(callName, name) {
        return attachRecoveryLedger(
            rejectUnsupportedInherentMethodCall(site, ownerOrdinal, zc::mv(callName)), input,
            factStoreBrands);
      }
    }
  }
  return zc::none;
}

/// \brief True when a direct-call argument is an owner local of closed nominal
/// struct type, the admitted by-value struct argument carrier. The local's
/// initializer shape and field set are checked by the HIR capability gate; here
/// only the semantic argument kind is decided so the call fact records the
/// aggregate argument instead of draining the call as an unlowered local read.
bool isByValueStructLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                  identity::SemanticTypeId argumentType) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(argument) || tree.node(argument).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  if (resolvedOwnerLocal(input.boundModule.bindings(), argument) == zc::none) { return false; }
  auto lookup = input.semanticTypes.get(argumentType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) { return false; }
  const auto& nominal = data.get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return false;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != nominal.definition) continue;
    return definition.record.kind() == identity::DefinitionKind::Struct;
  }
  return false;
}

/// \brief True when a direct-call argument is an owner local of scalar i32 type,
/// the admitted by-value scalar-local argument carrier. Only the semantic
/// argument kind is decided here; the local's literal-only initializer shape is
/// checked by the HIR capability gate. Resolving through an owner local excludes
/// globals and imported symbols, which keep the ZOM4125 drain.
bool isScalarOwnerLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                identity::SemanticTypeId argumentType) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(argument) || tree.node(argument).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  if (resolvedOwnerLocal(input.boundModule.bindings(), argument) == zc::none) { return false; }
  auto lookup = input.semanticTypes.get(argumentType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::PrimitiveTypeData>()) return false;
  const auto kind = data.get<type::semantic::PrimitiveTypeData>().kind;
  return kind == type::semantic::PrimitiveKind::I32 || kind == type::semantic::PrimitiveKind::Bool;
}

/// \brief True when a direct-call argument is an owner local whose declared
/// type is an existential (`dyn Trait`), the admitted stored-erase argument
/// carrier. The local's initializer shape and erasure fact are checked by the
/// HIR capability gate; here only the semantic argument kind is decided so the
/// call fact records the existential argument instead of draining the call as
/// an unlowered local read.
bool isExistentialOwnerLocalArgument(const BodyCheckingInput& input, ast::NodeId argument,
                                     identity::SemanticTypeId argumentType) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(argument) || tree.node(argument).kind != ast::SyntaxKind::IdentExpr) {
    return false;
  }
  if (resolvedOwnerLocal(input.boundModule.bindings(), argument) == zc::none) { return false; }
  auto lookup = input.semanticTypes.get(argumentType);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  return lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::ExistentialTypeData>();
}

/// \brief Source name of a method call whose callee is a member expression, or
/// none when the callee is not one.
///
/// Two shapes reach the capability rail through this resolver. An
/// interface-qualified call `I::m(receiver, ...)` names its dispatch target
/// statically and passes the receiver as the first argument (Ch.09 §9.5.3). A
/// dot call on a receiver that is neither an owner local nor a callable
/// parameter — an aggregate literal, a field projection, or a call result —
/// also has no admitted lowering shape. Both are legal source the body slice
/// cannot lower, so resolving the spelled name keeps the site on the
/// ZOM4125/ZOM4099 capability rail instead of reaching the missing-fact
/// invariant.
zc::Maybe<identity::DeclaredDefinitionName> memberCallName(const BodyCheckingInput& input,
                                                           ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const ast::NodeId callee(tree.node(callNode).payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  return identity::DeclaredDefinitionName::fromSource(
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
}

/// \brief Attaches a ZOM4125 recovery ledger for a method-call site, resolving
/// its enclosing callable owner exactly like the binary-operator rail.
///
/// The emitter ordinal must name the real enclosing body owner; hardcoding
/// ordinal zero makes the recovery issuer reject the root and collapse the
/// honest capability diagnostic back into an invariant. A site with no
/// resolvable body owner keeps its existing invariant rejection.
zc::OneOf<checked::CheckedFactsSourceRejected, checked::CheckedFactsInvariantRejected>
rejectMethodCallCapability(const BodyProductionSite& site, const BodyCheckingInput& input,
                           const identity::RegistryBrandIssuer& factStoreBrands,
                           zc::Maybe<identity::DeclaredDefinitionName>&& methodName) {
  ZC_IF_SOME(name, methodName) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        return attachRecoveryLedger(
            rejectUnsupportedInherentMethodCall(site, ownerOrdinal, zc::mv(name)), input,
            factStoreBrands);
      }
    }
  }
  zc::Vector<uint32_t> structuralPath;
  structuralPath.add(static_cast<uint32_t>(site.primaryGroup));
  return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                         input.boundModule.module(), site.key.schemaPreorder, zc::none, site.node,
                         site.key.sourceSpan.clone(), zc::mv(structuralPath));
}

/// \brief Drains a legal-source construct the current body slice cannot lower
/// to a user-facing capability rejection: ZOM4125 inside an inherent method,
/// ZOM4099 inside a free function or trait method. Returns none when the site
/// has no resolvable body owner, so the caller keeps its existing invariant
/// rejection as the last-resort fail-closed rail. A production-kind handler
/// whose shape validator rejects well-formed source calls this before its
/// fall-through invariant so the user sees a capability code, not an ICE.
zc::Maybe<BodyCheckingResult> drainUnsupportedBodyConstruct(
    const BodyProductionSite& site, const BodyCheckingInput& input,
    const identity::RegistryBrandIssuer& factStoreBrands) {
  ZC_IF_SOME(method, enclosingMethodName(input, site.node)) {
    return zc::Maybe<BodyCheckingResult>(
        rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(method)));
  }
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      return zc::Maybe<BodyCheckingResult>(attachRecoveryLedger(
          rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input, factStoreBrands));
    }
  }
  return zc::none;
}

// ZOM4024: a write targets an immutable definition. The display argument is the
// offending definition's source identifier (a local name or a struct field
// name), matching the checked-facts projector contract (Identifier, Body,
// Mutation, InvalidOperation).
checked::CheckedFactsSourceRejected rejectCannotMutateImmutableVariable(
    const BodyProductionSite& site, uint32_t ownerPreorder,
    zc::Maybe<identity::SemanticIdentifier> immutableName) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  ZC_IF_SOME(name, immutableName) {
    arguments.add(checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{zc::mv(name)}));
  }
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotMutateImmutableVariable(),
      checked::CheckerDiagnosticStage::Body, site.node, site.key.sourceSpan.clone(),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Mutation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

// ZOM4120 / ZOM4037: an enum pattern names nothing that exists. An unknown
// qualifier is an unresolved type name; an unknown member is a member lookup
// against the enum the qualifier resolved to, so it names both the member and
// the enum. Both are reported at the exhaustiveness stage because that is where
// the arm pattern was resolved, and both point at the pattern that named it,
// matching the checked-facts projector contract (Identifier for the qualifier,
// Identifier and Type for the member).
checked::CheckedFactsSourceRejected rejectEnumPatternName(const BodyProductionSite& site,
                                                          uint32_t ownerPreorder,
                                                          const EnumPatternResolution& resolution,
                                                          ast::NodeId patternNode,
                                                          identity::SourceSpan patternSpan) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  ZC_IF_SOME(name, resolution.name) {
    arguments.add(checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{name.clone()}));
    if (resolution.miss == EnumPatternMiss::kUnknownMember) {
      ZC_IF_SOME(enumType, resolution.enumType) {
        zc::Maybe<identity::SemanticIdentifier> noAlias;
        arguments.add(
            checked::CheckerDisplayArgument(checked::TypeDisplayArg{enumType, zc::mv(noAlias)}));
      }
    }
  }
  const auto diagnostic = resolution.miss == EnumPatternMiss::kUnknownQualifier
                              ? checked::CheckerErrorId::TypeNameUnresolved()
                              : checked::CheckerErrorId::MemberNotFound();
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      diagnostic, checked::CheckerDiagnosticStage::Exhaustiveness, patternNode, zc::mv(patternSpan),
      zc::mv(arguments), zc::mv(notes), checked::CheckerDiagnosticProducer::Exhaustiveness,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{
          static_cast<uint8_t>(checked::CheckerDiagnosticStage::Exhaustiveness), ownerPreorder,
          site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

/// \brief Rejects the bounded conditional-local-write diamond's definite
/// assignment violations in one batch: ZOM4024 for every extra immutable write
/// on an arm path, and ZOM4093 (with a ZOM4094 note at the binding) for the
/// trailing join read an empty arm leaves uninitialized. Reporting the join
/// read at this pre-pass keeps both errors in a single rejection; the MIR
/// ownership rail remains the backstop for shapes beyond the bounded slice.
zc::Maybe<BodyCheckingResult> rejectBoundedDiamondDefiniteAssignment(
    const BodyCheckingInput& input, const LocalWriteRegistry& registry,
    const identity::RegistryBrandIssuer& factStoreBrands) {
  if (registry.diamondExtraWrites.empty() && registry.diamondUninitReads.empty()) {
    return zc::none;
  }
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  zc::Vector<checked::CheckerFailureRef> failures;
  zc::Vector<checked::FrozenRecoveryLedger> ledgers;
  uint32_t itemOrdinal = 0;
  // Wraps one failure as a one-failure rejection, attaches its recovery ledger
  // through the standard lifecycle, and collects the annotated pair.
  auto collect = [&](checked::CheckerFailureRef&& failure) -> bool {
    zc::Vector<checked::CheckerFailureRef> single;
    single.add(zc::mv(failure));
    auto ledgered = attachRecoveryLedger(
        checked::CheckedFactsSourceRejected{zc::mv(single),
                                            zc::Vector<checked::CheckerAdvisoryRef>(),
                                            zc::Vector<checked::FrozenRecoveryLedger>()},
        input, factStoreBrands);
    if (ledgered.is<checked::CheckedFactsInvariantRejected>()) { return false; }
    auto& rejected = ledgered.get<checked::CheckedFactsSourceRejected>();
    if (rejected.failures.size() != 1 || rejected.recoveryLedgers.size() != 1) { return false; }
    failures.add(zc::mv(rejected.failures[0]));
    ledgers.add(zc::mv(rejected.recoveryLedgers[0]));
    return true;
  };
  auto makeFailure = [&](ast::NodeId node, identity::SourceSpan&& span,
                         checked::CheckerErrorId diagnostic,
                         zc::Vector<checked::CheckerDisplayArgument> arguments,
                         zc::Vector<checked::CheckerNoteRef> notes,
                         uint32_t ownerPreorder) -> checked::CheckerFailureRef {
    zc::Maybe<checked::TypeErrorId> noRecovery;
    return checked::CheckerFailureRef{
        diagnostic,
        checked::CheckerDiagnosticStage::Body,
        node,
        zc::mv(span),
        zc::mv(arguments),
        zc::mv(notes),
        checked::CheckerDiagnosticProducer::Mutation,
        checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
            checked::CheckerRecoveryClass::InvalidOperation, true}),
        checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                       ownerPreorder, ownerPreorder, itemOrdinal++},
        zc::mv(noRecovery)};
  };

  for (const auto& extra : registry.diamondExtraWrites) {
    ZC_IF_SOME(ownerPreorder, definitionPreorder(boundModule, extra.owner)) {
      ZC_IF_SOME(writeSpan, parsedModule.spanFor(tree.node(extra.assignment).range)) {
        const ast::NodeId lhs(
            tree.node(extra.assignment).payload.words[ast::kAssignmentExprLhsWord]);
        ZC_IF_SOME(immutableName, identity::SemanticIdentifier::fromSource(tree.ident(ast::IdentId(
                                      tree.node(lhs).payload.words[ast::kIdentExprNameWord])))) {
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          arguments.add(checked::CheckerDisplayArgument(
              checked::IdentifierDisplayArg{zc::mv(immutableName)}));
          if (!collect(makeFailure(extra.assignment, zc::mv(writeSpan),
                                   checked::CheckerErrorId::CannotMutateImmutableVariable(),
                                   zc::mv(arguments), zc::Vector<checked::CheckerNoteRef>(),
                                   ownerPreorder))) {
            return zc::none;
          }
        }
      }
    }
  }
  for (const auto& uninit : registry.diamondUninitReads) {
    ZC_IF_SOME(ownerPreorder, definitionPreorder(boundModule, uninit.owner)) {
      ZC_IF_SOME(readSpan, parsedModule.spanFor(tree.node(uninit.read).range)) {
        ZC_IF_SOME(bindingSpan, parsedModule.spanFor(tree.node(uninit.bindingName).range)) {
          zc::Vector<checked::CheckerNoteRef> notes;
          zc::Vector<checked::CheckerDisplayArgument> noArguments;
          zc::Maybe<identity::DefId> noCause;
          notes.add(checked::CheckerNoteRef{checked::CheckerNoteId::PlaceBecameUnavailableHere(),
                                            zc::mv(bindingSpan), zc::mv(noArguments),
                                            zc::mv(noCause)});
          if (!collect(makeFailure(
                  uninit.read, zc::mv(readSpan), checked::CheckerErrorId::UninitializedPlaceUse(),
                  zc::Vector<checked::CheckerDisplayArgument>(), zc::mv(notes), ownerPreorder))) {
            return zc::none;
          }
        }
      }
    }
  }
  if (failures.empty()) { return zc::none; }
  return zc::Maybe<BodyCheckingResult>(checked::CheckedFactsSourceRejected{
      zc::mv(failures), zc::Vector<checked::CheckerAdvisoryRef>(), zc::mv(ledgers)});
}

// RFC 0066 G2b: join-once obligation. The handle behind a Move-receiver method
// call must be joined exactly once on one straight-line path that dominates
// every function exit. This is a pure AST-structural pre-pass over the bound
// module, the same architecture as the LocalWriteRegistry: it reads binder
// resolutions and published Move-receiver signatures but never a checked fact,
// and every shape the block walk cannot prove fails closed with ZOM4095 plus
// one condition-specific note. General alias tracking and the MIR-level move
// chain remain G4 ownership-overlay work.
enum class JoinOnceCondition : uint8_t {
  Conditional,
  Parameter,
  Returned,
  StoredInField,
  Repeated,
  NotDominated,
  Unjoined,
  AnonymousSpawn,
  // RFC 0062: a spawn child of a `scope` block that the scope cannot account
  // for, either because nothing joins it inside the scope or because the handle
  // leaves the scope.
  ScopeChild
};

struct JoinOnceViolation {
  JoinOnceCondition condition;
  ast::NodeId primaryNode;
  ast::NodeId noteNode;
  identity::DefId owner;
};

struct JoinOnceCallSite {
  ast::NodeId call;
  ast::NodeId receiverIdent;
  binder::OwnerLocalBindingId binding;
  identity::DefId owner;
};

struct JoinOnceHandle {
  binder::OwnerLocalBindingId binding;
  identity::DefId owner;
  ast::NodeId bindingNode;
};

// Resolves the closed declared type of an owner local binding without reading
// any node-type fact: a `let`/`mut` declarator annotation or a callable
// parameter annotation. Unannotated and pattern-leaf bindings have no
// join-once-visible nominal type and contribute nothing.
zc::Maybe<identity::SemanticTypeId> resolveLocalBindingDeclaredType(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    const CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes,
    binder::OwnerLocalBindingId binding,
    const cross_module::ImportedSignatureView* importedSignatures) {
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding) continue;
    const auto& site = local.site.value();
    if (site.is<binder::PatternBindingSite>()) {
      const auto& patternSite = site.get<binder::PatternBindingSite>();
      if (!tree.contains(patternSite.introducer) ||
          tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        return zc::none;
      }
      const ast::NodeId annotation(
          tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorTyWord]);
      if (!tree.contains(annotation)) return zc::none;
      return probeSourceType(boundModule, identities, semanticTypes, annotation,
                             importedSignatures);
    }
    const auto& declarationSiteValue = site.get<binder::DeclarationDefinitionSite>();
    if (!tree.contains(declarationSiteValue.node) ||
        tree.node(declarationSiteValue.node).kind != ast::SyntaxKind::FunctionParameterDecl) {
      return zc::none;
    }
    const ast::NodeId annotation(
        tree.node(declarationSiteValue.node).payload.words[ast::kFunctionParameterDeclTyWord]);
    if (!tree.contains(annotation)) return zc::none;
    return probeSourceType(boundModule, identities, semanticTypes, annotation, importedSignatures);
  }
  return zc::none;
}

zc::Maybe<identity::SemanticTypeId> joinOnceLocalDeclaredType(const BodyCheckingInput& input,
                                                              binder::OwnerLocalBindingId binding) {
  return resolveLocalBindingDeclaredType(input.boundModule, input.identities, input.semanticTypes,
                                         binding, &input.importedSignatures);
}

zc::Maybe<identity::SemanticTypeId> joinOnceLocalDeclaredTypeForInventory(
    const BodyFactRequirementInventoryBuildInput& buildInput, binder::OwnerLocalBindingId binding) {
  return resolveLocalBindingDeclaredType(buildInput.boundModule, buildInput.identities,
                                         buildInput.semanticTypes, binding,
                                         buildInput.importedSignatures);
}

// True when the nominal defines a member of this name whose only callable
// signature carries a Move receiver. The join-once obligation follows the
// source shape, so it deliberately does not apply the G2 ground-argument
// admission guard; a call the body checker later drains still joins a handle.
// An imported nominal (for example the core Task handle) is reached through
// the imported-signature view via the same lookup helpers as the lowering
// shape.
bool nominalDeclaresMoveSelfMember(const BodyCheckingInput& input,
                                   identity::DefId nominalDefinition, zc::StringPtr memberName) {
  const auto* nominalFacts = lookupNominalSignature(input, nominalDefinition);
  if (nominalFacts == nullptr) { return false; }
  bool found = false;
  for (const auto candidate : nominalFacts->members) {
    if (!memberIsNamedMethod(input, candidate, memberName)) { continue; }
    const auto* callable = lookupMemberCallable(input, candidate, nominalDefinition);
    if (callable == nullptr || callable->receiver == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(callable->receiver).mode != signature::ReceiverMode::Move) { continue; }
    if (found) { return false; }
    found = true;
  }
  return found;
}

// True when the nominal publishes at least one Move-receiver callable member.
// Such a nominal is a join-once handle type: every local of this type is in
// scope of the obligation even when the body never reaches a join call.
bool nominalHasMoveSelfMember(const BodyCheckingInput& input, identity::DefId nominalDefinition) {
  const auto* nominalFacts = lookupNominalSignature(input, nominalDefinition);
  if (nominalFacts == nullptr) { return false; }
  for (const auto candidate : nominalFacts->members) {
    const auto* callable = lookupMemberCallable(input, candidate, nominalDefinition);
    if (callable != nullptr && callable->receiver != zc::none &&
        ZC_ASSERT_NONNULL(callable->receiver).mode == signature::ReceiverMode::Move) {
      return true;
    }
  }
  return false;
}

// Resolves the join-once-visible type of an owner local binding: a declared
// annotation when present, or the task_spawn intrinsic's ground success type
// for an unannotated binding whose initializer is an admitted keyword spawn
// (`let h = spawn f(a);`). Every other unannotated binding contributes
// nothing.
zc::Maybe<identity::SemanticTypeId> joinOnceHandleType(const BodyCheckingInput& input,
                                                       binder::OwnerLocalBindingId binding) {
  auto declaredType = joinOnceLocalDeclaredType(input, binding);
  if (declaredType != zc::none) { return declaredType; }
  const auto& tree = input.boundModule.tree();
  for (const auto& local : input.boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != binding || !local.site.value().is<binder::PatternBindingSite>()) {
      continue;
    }
    const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(patternSite.introducer) ||
        tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return zc::none;
    }
    const ast::NodeId initializer(
        tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
    if (tree.contains(initializer) &&
        tree.node(initializer).kind == ast::SyntaxKind::SpawnExpression &&
        callFormSpawnInnerCall(tree, initializer) != zc::none) {
      return taskSpawnIntrinsicHandleType(input);
    }
    return zc::none;
  }
  return zc::none;
}

// Resolves the join-once handle nominal behind an owner local binding, or none
// when the binding has no join-once-visible nominal type carrying a Move-self
// member.
zc::Maybe<identity::DefId> joinOnceHandleNominal(const BodyCheckingInput& input,
                                                 binder::OwnerLocalBindingId binding) {
  const auto declaredType = joinOnceHandleType(input, binding);
  if (declaredType == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declaredType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto nominalDefinition = typeData.get<type::semantic::NominalTypeData>().definition;
  if (!nominalHasMoveSelfMember(input, nominalDefinition)) return zc::none;
  return nominalDefinition;
}

// Resolves the handle nominal behind a callable-parameter declaration node,
// or none when its annotation is not a nominal carrying a Move-self member.
zc::Maybe<identity::DefId> joinOnceParameterHandleNominal(const BodyCheckingInput& input,
                                                          ast::NodeId parameterNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(parameterNode) ||
      tree.node(parameterNode).kind != ast::SyntaxKind::FunctionParameterDecl) {
    return zc::none;
  }
  const ast::NodeId annotation(
      tree.node(parameterNode).payload.words[ast::kFunctionParameterDeclTyWord]);
  if (!tree.contains(annotation)) return zc::none;
  const auto declaredType =
      probeSourceType(input.boundModule, input.identities, input.semanticTypes, annotation,
                      &input.importedSignatures);
  if (declaredType == zc::none) return zc::none;
  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declaredType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto nominalDefinition = typeData.get<type::semantic::NominalTypeData>().definition;
  if (!nominalHasMoveSelfMember(input, nominalDefinition)) return zc::none;
  return nominalDefinition;
}

// The executable body block owned by `owner`, or none when the owner has no
// block body the walk can analyze.
zc::Maybe<ast::NodeId> joinOnceOwnerBodyBlock(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule, identity::DefId owner) {
  const auto& tree = boundModule.tree();
  for (const auto& definition : boundModule.definitions().definitions()) {
    if (definition.definition != owner) continue;
    const auto kind = definition.record.kind();
    const bool isFunction = kind == identity::DefinitionKind::Function &&
                            tree.node(definition.node).kind == ast::SyntaxKind::FunctionDecl;
    const bool isMethod = kind == identity::DefinitionKind::Method &&
                          tree.node(definition.node).kind == ast::SyntaxKind::MethodDecl;
    const bool isDestructor = kind == identity::DefinitionKind::Destructor &&
                              tree.node(definition.node).kind == ast::SyntaxKind::DestructorDecl;
    if (!isFunction && !isMethod && !isDestructor) return zc::none;
    const auto bodyWord = isFunction ? ast::kFunctionDeclBodyWord
                          : isMethod ? ast::kMethodDeclBodyWord
                                     : ast::kDestructorDeclBodyWord;
    const ast::NodeId bodyNode(tree.node(definition.node).payload.words[bodyWord]);
    if (!tree.contains(bodyNode) || tree.node(bodyNode).kind != ast::SyntaxKind::BlockStmt) {
      return zc::none;
    }
    return bodyNode;
  }
  return zc::none;
}

bool isJoinOnceControlNode(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::IfStmt || kind == ast::SyntaxKind::MatchStmt;
}

// Walks parent nodes from `node` up to (excluding) `stop`, returning the first
// conditional node. A join on only one branch is unprovable even when both
// arms join, so it fails closed. A loop nesting never reaches this pass: the
// ownership surface admission rejects a call-bearing loop as ZOM4096 first.
ast::NodeId joinOnceControlAncestor(const ast::Tree& tree, zc::ArrayPtr<const ast::NodeId> parents,
                                    ast::NodeId node, ast::NodeId stop) {
  ast::NodeId current = node;
  while (current && current != stop) {
    const auto parent = parents[current.value];
    if (!parent || parent == stop) break;
    if (isJoinOnceControlNode(tree.node(parent).kind)) return parent;
    current = parent;
  }
  return ast::NodeId();
}

// Finds the StatementListItem directly under `bodyBlock` containing `node`.
ast::NodeId joinOnceEnclosingStatementItem(const ast::Tree& tree,
                                           zc::ArrayPtr<const ast::NodeId> parents,
                                           ast::NodeId node, ast::NodeId bodyBlock) {
  ast::NodeId current = node;
  while (current && current != bodyBlock) {
    const auto parent = parents[current.value];
    if (!parent) break;
    if (parent == bodyBlock && tree.node(current).kind == ast::SyntaxKind::StatementListItem) {
      return current;
    }
    current = parent;
  }
  return ast::NodeId();
}

checked::CheckerNoteId joinOnceNoteId(JoinOnceCondition condition) {
  switch (condition) {
    case JoinOnceCondition::Conditional:
      return checked::CheckerNoteId::TaskJoinConditionalNote();
    case JoinOnceCondition::Parameter:
      return checked::CheckerNoteId::TaskJoinParameterNote();
    case JoinOnceCondition::Returned:
      return checked::CheckerNoteId::TaskJoinReturnedNote();
    case JoinOnceCondition::StoredInField:
      return checked::CheckerNoteId::TaskJoinStoredInFieldNote();
    case JoinOnceCondition::Repeated:
      return checked::CheckerNoteId::TaskJoinRepeatedNote();
    case JoinOnceCondition::NotDominated:
      return checked::CheckerNoteId::TaskJoinNotDominatedNote();
    case JoinOnceCondition::Unjoined:
      return checked::CheckerNoteId::TaskJoinUnjoinedNote();
    case JoinOnceCondition::ScopeChild:
      // ZOM4157 carries the whole obligation in its own message; the scope
      // rejection is emitted without a note.
      return checked::CheckerNoteId::TaskJoinUnjoinedNote();
    case JoinOnceCondition::AnonymousSpawn:
      return checked::CheckerNoteId::TaskSpawnAnonymousNote();
  }
  ZC_UNREACHABLE
}

// Collects every join-once violation in the module. A module with no Move-self
// method call on an owner local contributes nothing.
// \brief True when `node` sits inside a function-expression or lambda body
// nested between it and `root`.
//
// A closure literal inside the analysed function body is a separate callable
// with its own returns and references. The join-once dominance and escape
// walks must not treat a closure body's `return` (or a handle reference inside
// it) as the enclosing function's exit, or a spawn whose callee is a closure
// literal reports a spurious not-dominated/returned violation and masks the
// whitelist rejection of that entry.
bool insideNestedClosure(const ast::Tree& tree, zc::ArrayPtr<const ast::NodeId> parents,
                         ast::NodeId node, ast::NodeId root) {
  ast::NodeId current = node;
  while (current && current != root) {
    const auto parent = parents[current.value];
    if (!parent) break;
    const auto parentKind = tree.node(parent).kind;
    if (parentKind == ast::SyntaxKind::FunctionExpression ||
        parentKind == ast::SyntaxKind::LambdaExpression) {
      return true;
    }
    current = parent;
  }
  return false;
}

// RFC 0062: the nearest `scope` block between `node` and `boundary`, or an
// invalid NodeId when the node sits outside every scope of that body. A scope
// child carries the scope join obligation instead of the function-level
// join-once obligation.
ast::NodeId enclosingScope(const ast::Tree& tree, zc::ArrayPtr<const ast::NodeId> parents,
                           ast::NodeId node, ast::NodeId boundary) {
  ast::NodeId current = node;
  while (current && current != boundary) {
    const auto parent = parents[current.value];
    if (!parent) break;
    if (tree.node(parent).kind == ast::SyntaxKind::ScopeExpression) return parent;
    current = parent;
  }
  return ast::NodeId();
}

zc::Vector<JoinOnceViolation> collectJoinOnceViolations(const BodyCheckingInput& input,
                                                        zc::ArrayPtr<const ast::NodeId> parents,
                                                        zc::ArrayPtr<const uint32_t> preorders) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  zc::Vector<JoinOnceViolation> violations;
  auto addViolation = [&](JoinOnceCondition condition, ast::NodeId primary, ast::NodeId note,
                          identity::DefId owner) {
    for (const auto& existing : violations) {
      if (existing.condition == condition && existing.primaryNode == primary &&
          existing.noteNode == note && existing.owner == owner) {
        return;
      }
    }
    violations.add(JoinOnceViolation{condition, primary, note, owner});
  };

  // Every owner local whose declared nominal type carries a Move-self member
  // is a join-once handle, including locals that never reach a join call. The
  // parameter, return, and field escape shapes fail closed on their own.
  zc::Vector<JoinOnceHandle> handles;
  // Bindings of handles already carrying a non-unjoined violation (parameter
  // crossing, return, or field-storage escape). A never-joined handle with one
  // of these keeps its precise escape note instead of a redundant unjoined one.
  zc::Vector<binder::OwnerLocalBindingId> escapeFlaggedBindings;
  auto markEscape = [&](binder::OwnerLocalBindingId binding) {
    for (const auto& existing : escapeFlaggedBindings) {
      if (existing == binding) { return; }
    }
    escapeFlaggedBindings.add(binding);
  };
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (joinOnceHandleNominal(input, local.binding) == zc::none) continue;
    const auto owner = enclosingBodyOwner(boundModule, local.node);
    if (owner == zc::none) continue;
    bool known = false;
    for (const auto& handle : handles) {
      if (handle.binding == local.binding && handle.owner == ZC_ASSERT_NONNULL(owner)) known = true;
    }
    if (!known) {
      handles.add(JoinOnceHandle{local.binding, ZC_ASSERT_NONNULL(owner), local.node});
    }
  }

  // A handle entering through a callable parameter can never have its join
  // count tracked inside this function; it fails closed on its own, even when
  // the body never reaches a join call.
  for (const auto& parameter : boundModule.definitions().callableParameters()) {
    if (joinOnceParameterHandleNominal(input, parameter.node) == zc::none) continue;
    const auto owner = enclosingBodyOwner(boundModule, parameter.node);
    if (owner == zc::none) continue;
    addViolation(JoinOnceCondition::Parameter, parameter.node, parameter.node,
                 ZC_ASSERT_NONNULL(owner));
  }

  zc::Vector<JoinOnceCallSite> callSites;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::CallExpression || !tree.contains(node)) return;
    const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
    if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
      return;
    }
    const auto& member = tree.node(callee);
    if (static_cast<ast::MemberAccessKind>(
            member.payload.words[ast::kMemberExpressionAccessWord]) != ast::MemberAccessKind::Dot) {
      return;
    }
    const ast::NodeId receiver(member.payload.words[ast::kMemberExpressionObjectWord]);
    if (!tree.contains(receiver) || tree.node(receiver).kind != ast::SyntaxKind::IdentExpr) return;
    const auto binding = resolvedOwnerLocal(boundModule.bindings(), receiver);
    if (binding == zc::none) return;
    const auto declaredType = joinOnceHandleType(input, ZC_ASSERT_NONNULL(binding));
    if (declaredType == zc::none) return;
    auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declaredType));
    if (!lookup.is<type::SemanticTypeLookup>()) return;
    const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
    if (!typeData.is<type::semantic::NominalTypeData>()) return;
    const auto memberName =
        tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
    if (!nominalDeclaresMoveSelfMember(
            input, typeData.get<type::semantic::NominalTypeData>().definition, memberName)) {
      return;
    }
    const auto owner = enclosingBodyOwner(boundModule, node);
    if (owner == zc::none) return;
    callSites.add(
        JoinOnceCallSite{node, receiver, ZC_ASSERT_NONNULL(binding), ZC_ASSERT_NONNULL(owner)});
  });

  // Per (owner, binding) straight-line classification over every handle.
  for (const auto& handle : handles) {
    const auto bodyBlock = joinOnceOwnerBodyBlock(boundModule, handle.owner);
    if (bodyBlock == zc::none) continue;

    // A handle that enters through a callable parameter can never have its
    // join count tracked inside this function.
    for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != handle.binding ||
          !local.site.value().is<binder::DeclarationDefinitionSite>()) {
        continue;
      }
      const auto parameterNode = local.site.value().get<binder::DeclarationDefinitionSite>().node;
      addViolation(JoinOnceCondition::Parameter, handle.bindingNode, parameterNode, handle.owner);
      markEscape(handle.binding);
    }

    // Join calls on this handle, in tree preorder.
    zc::Vector<const JoinOnceCallSite*> handleCalls;
    for (const auto& site : callSites) {
      if (site.binding == handle.binding && site.owner == handle.owner) handleCalls.add(&site);
    }

    // A join nested in a conditional branch is not a straight-line fact.
    for (const auto* site : handleCalls) {
      const auto control =
          joinOnceControlAncestor(tree, parents, site->call, ZC_ASSERT_NONNULL(bodyBlock));
      if (control) {
        addViolation(JoinOnceCondition::Conditional, site->call, control, handle.owner);
      }
    }

    // A second join on the same handle consumes it twice.
    for (size_t siteIndex = 1; siteIndex < handleCalls.size(); ++siteIndex) {
      addViolation(JoinOnceCondition::Repeated, handleCalls[siteIndex]->call,
                   handleCalls[siteIndex]->call, handle.owner);
    }
  }

  // Escape and domination analysis per (owner, binding).
  for (const auto& handle : handles) {
    const auto binding = handle.binding;
    const auto owner = handle.owner;
    const auto bodyBlock = joinOnceOwnerBodyBlock(boundModule, owner);
    if (bodyBlock == zc::none) continue;
    const ast::NodeId block = ZC_ASSERT_NONNULL(bodyBlock);

    // RFC 0062: a handle bound inside a `scope` block belongs to that scope. The
    // scope accounts for a child only when the child is joined once inside the
    // scope and the handle never leaves it; anything else is ZOM4157. The
    // function-level arms below would accept a join outside the scope or a use
    // that resumes after the scope ends, so scope handles take this dedicated
    // walk and skip every generic arm.
    const ast::NodeId scopeNode = enclosingScope(tree, parents, handle.bindingNode, block);
    if (scopeNode) {
      const auto scope = scopeNode;
      const JoinOnceCallSite* straightJoinInScope = nullptr;
      size_t straightJoinInScopeCount = 0;
      for (const auto& site : callSites) {
        if (site.binding != binding || site.owner != owner) continue;
        if (!subtreeContains(tree, scope, site.call)) continue;
        if (joinOnceControlAncestor(tree, parents, site.call, scope)) continue;
        straightJoinInScope = &site;
        ++straightJoinInScopeCount;
      }

      ast::NodeId escapeNode;
      ast::visitTreePreOrder(tree, block, [&](ast::NodeId node, const ast::Node& syntax) {
        if (escapeNode || syntax.kind != ast::SyntaxKind::IdentExpr) return;
        const auto resolvedBinding = resolvedOwnerLocal(boundModule.bindings(), node);
        if (resolvedBinding == zc::none || ZC_ASSERT_NONNULL(resolvedBinding) != binding) return;
        if (straightJoinInScope != nullptr && straightJoinInScope->receiverIdent == node) return;
        if (!subtreeContains(tree, scope, node)) {
          escapeNode = node;
          return;
        }
        ast::NodeId current = node;
        while (current && current != scope) {
          const auto parent = parents[current.value];
          if (!parent || parent == scope) break;
          const auto parentKind = tree.node(parent).kind;
          if (parentKind == ast::SyntaxKind::ReturnStmt ||
              parentKind == ast::SyntaxKind::StructLiteralExpr ||
              parentKind == ast::SyntaxKind::ObjectLiteralExpr ||
              parentKind == ast::SyntaxKind::AssignmentExpr ||
              parentKind == ast::SyntaxKind::CallExpression) {
            escapeNode = node;
            return;
          }
          current = parent;
        }
      });

      if (straightJoinInScopeCount != 1) {
        addViolation(JoinOnceCondition::ScopeChild, handle.bindingNode, scope, owner);
        markEscape(binding);
      } else if (escapeNode) {
        addViolation(JoinOnceCondition::ScopeChild, escapeNode, scope, owner);
        markEscape(binding);
      }
      continue;
    }

    zc::Vector<ast::NodeId> returnStmts;
    ast::visitTreePreOrder(tree, block, [&](ast::NodeId node, const ast::Node& syntax) {
      if (syntax.kind == ast::SyntaxKind::ReturnStmt &&
          !insideNestedClosure(tree, parents, node, block)) {
        returnStmts.add(node);
      }
    });

    // Every non-join reference of the binding is a potential escape: a return,
    // an aggregate field, or a call argument hands the handle to a scope the
    // block walk cannot follow.
    ast::visitTreePreOrder(tree, block, [&](ast::NodeId node, const ast::Node& syntax) {
      if (syntax.kind != ast::SyntaxKind::IdentExpr) return;
      const auto resolvedBinding = resolvedOwnerLocal(boundModule.bindings(), node);
      if (resolvedBinding == zc::none || ZC_ASSERT_NONNULL(resolvedBinding) != binding) { return; }
      bool isJoinReceiver = false;
      for (const auto& site : callSites) {
        if (site.owner == owner && site.binding == binding && site.receiverIdent == node) {
          isJoinReceiver = true;
        }
      }
      if (isJoinReceiver) return;

      for (const auto returnStmt : returnStmts) {
        if (subtreeContains(tree, returnStmt, node)) {
          addViolation(JoinOnceCondition::Returned, returnStmt, returnStmt, owner);
          markEscape(binding);
          return;
        }
      }
      ast::NodeId current = node;
      while (current && current != block) {
        const auto parent = parents[current.value];
        if (!parent || parent == block) break;
        const auto parentKind = tree.node(parent).kind;
        if (parentKind == ast::SyntaxKind::StructLiteralExpr ||
            parentKind == ast::SyntaxKind::ObjectLiteralExpr) {
          addViolation(JoinOnceCondition::StoredInField, parent, parent, owner);
          markEscape(binding);
          return;
        }
        if (parentKind == ast::SyntaxKind::AssignmentExpr) {
          const ast::NodeId lhs(tree.node(parent).payload.words[ast::kAssignmentExprLhsWord]);
          if (tree.contains(lhs) && tree.node(lhs).kind == ast::SyntaxKind::MemberExpression) {
            addViolation(JoinOnceCondition::StoredInField, parent, parent, owner);
            return;
          }
        }
        if (parentKind == ast::SyntaxKind::CallExpression) {
          addViolation(JoinOnceCondition::Parameter, parent, parent, owner);
          markEscape(binding);
          return;
        }
        current = parent;
      }
    });

    // Domination: one straight-line join must precede every return. Only a
    // binding with exactly one unencumbered straight-line join reaches here;
    // repeated and conditional joins already carry their own violation.
    zc::Maybe<JoinOnceCallSite> straightJoin;
    unsigned straightJoinCount = 0;
    for (const auto& site : callSites) {
      if (site.owner != owner || site.binding != binding) continue;
      const auto control = joinOnceControlAncestor(tree, parents, site.call, block);
      if (control) continue;
      straightJoin = JoinOnceCallSite{site.call, site.receiverIdent, site.binding, site.owner};
      ++straightJoinCount;
    }
    if (straightJoinCount == 1) {
      const auto joinItem = joinOnceEnclosingStatementItem(
          tree, parents, ZC_ASSERT_NONNULL(straightJoin).call, block);
      if (joinItem) {
        const ast::NodeId joinItemNode = joinItem;
        const ast::NodeList blockStatements{
            tree.node(block).payload.words[ast::kBlockStmtStmtsFirstWord],
            tree.node(block).payload.words[ast::kBlockStmtStmtsSizeWord]};
        if (tree.contains(blockStatements)) {
          uint32_t joinIndex = 0;
          bool foundJoin = false;
          for (ast::NodeId item : tree.list(blockStatements)) {
            if (item == joinItemNode) foundJoin = true;
            if (!foundJoin) ++joinIndex;
          }
          if (foundJoin) {
            uint32_t statementIndex = 0;
            for (ast::NodeId item : tree.list(blockStatements)) {
              if (statementIndex >= joinIndex) break;
              const auto returnNode = [&]() -> ast::NodeId {
                if (!tree.contains(item) ||
                    tree.node(item).kind != ast::SyntaxKind::StatementListItem) {
                  return ast::NodeId();
                }
                const ast::NodeId statement(
                    tree.node(item).payload.words[ast::kStatementListItemItemWord]);
                if (tree.contains(statement) &&
                    tree.node(statement).kind == ast::SyntaxKind::ReturnStmt) {
                  return statement;
                }
                ast::NodeId found;
                ast::visitTreePreOrder(
                    tree, statement, [&](ast::NodeId child, const ast::Node& childSyntax) {
                      if (!found && childSyntax.kind == ast::SyntaxKind::ReturnStmt &&
                          !insideNestedClosure(tree, parents, child, statement)) {
                        found = child;
                      }
                    });
                return found;
              }();
              if (returnNode) {
                addViolation(JoinOnceCondition::NotDominated, ZC_ASSERT_NONNULL(straightJoin).call,
                             returnNode, owner);
              }
              ++statementIndex;
            }
          }
        }
      }
    }
  }

  // A bound handle whose only problem is that it is never joined gets the
  // unjoined note. Handles already carrying a parameter, return, or
  // field-storage escape keep that more precise note; conditional, repeated,
  // and dominated joins cannot occur on a zero-call handle.
  for (const auto& handle : handles) {
    bool hasJoin = false;
    for (const auto& site : callSites) {
      if (site.binding == handle.binding && site.owner == handle.owner) {
        hasJoin = true;
        break;
      }
    }
    if (hasJoin) { continue; }
    bool escapeFlagged = false;
    for (const auto& flagged : escapeFlaggedBindings) {
      if (flagged == handle.binding) {
        escapeFlagged = true;
        break;
      }
    }
    if (!escapeFlagged) {
      addViolation(JoinOnceCondition::Unjoined, handle.bindingNode, handle.bindingNode,
                   handle.owner);
    }
  }

  // A zero-modifier keyword spawn whose result is discarded (an expression
  // statement rather than a let initializer) publishes no handle, so its task
  // can never be joined. Collect the spawn nodes that initialize an owner
  // local; every other call-form spawn in an executable body is anonymous.
  zc::Vector<ast::NodeId> boundSpawns;
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (!local.site.value().is<binder::PatternBindingSite>()) { continue; }
    const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
    if (!tree.contains(patternSite.introducer) ||
        tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const ast::NodeId initializer(
        tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
    if (tree.contains(initializer) &&
        tree.node(initializer).kind == ast::SyntaxKind::SpawnExpression) {
      boundSpawns.add(initializer);
    }
  }
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::SpawnExpression ||
        callFormSpawnInnerCall(tree, node) == zc::none) {
      return;
    }
    for (const auto& bound : boundSpawns) {
      if (bound == node) { return; }
    }
    const auto owner = enclosingBodyOwner(boundModule, node);
    if (owner == zc::none) { return; }
    addViolation(JoinOnceCondition::AnonymousSpawn, node, node, ZC_ASSERT_NONNULL(owner));
  });

  // Emitter ordinals must be globally ordered by owner preorder and then by
  // the primary node's tree preorder; the rejection builder assigns item
  // ordinals in this final order.
  for (size_t i = 1; i < violations.size(); ++i) {
    for (size_t j = i; j > 0; --j) {
      const auto& left = violations[j - 1];
      const auto& right = violations[j];
      const auto leftOwner = definitionPreorder(boundModule, left.owner);
      const auto rightOwner = definitionPreorder(boundModule, right.owner);
      const uint64_t leftKey = (static_cast<uint64_t>(ZC_ASSERT_NONNULL(leftOwner)) << 32) |
                               preorders[left.primaryNode.value];
      const uint64_t rightKey = (static_cast<uint64_t>(ZC_ASSERT_NONNULL(rightOwner)) << 32) |
                                preorders[right.primaryNode.value];
      if (leftKey > rightKey) {
        auto temporary = zc::mv(violations[j - 1]);
        violations[j - 1] = zc::mv(violations[j]);
        violations[j] = zc::mv(temporary);
      }
    }
  }
  return violations;
}

/// \brief Enforces the RFC 0066 G2b join-once obligation before any body fact
/// is produced. Each unprovable shape is one ZOM4095 failure with a
/// condition-specific note; a module without Move-self handle calls is
/// untouched.
zc::Maybe<BodyCheckingResult> rejectJoinOnceViolations(
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  zc::Vector<ast::NodeId> parents;
  parents.resize(tree.nodeCount() + 1);
  for (auto& parent : parents) { parent = ast::NodeId(); }
  zc::Vector<uint32_t> preorders;
  preorders.resize(tree.nodeCount() + 1);
  for (auto& ordinal : preorders) { ordinal = UINT32_MAX; }
  uint32_t nextPreorder = 0;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    preorders[node.value] = nextPreorder++;
    ast::visitChildNodeIds(tree, tree.node(node), [&](ast::NodeId child) {
      if (tree.contains(child)) parents[child.value] = node;
    });
  });

  auto violations = collectJoinOnceViolations(input, parents.asPtr(), preorders.asPtr());
  if (violations.empty()) return zc::none;

  zc::Vector<checked::CheckerFailureRef> failures;
  zc::Vector<checked::FrozenRecoveryLedger> ledgers;
  uint32_t itemOrdinal = 0;
  for (const auto& violation : violations) {
    ZC_IF_SOME(ownerPreorder, definitionPreorder(boundModule, violation.owner)) {
      ZC_IF_SOME(primarySpan, parsedModule.spanFor(tree.node(violation.primaryNode).range)) {
        ZC_IF_SOME(noteSpan, parsedModule.spanFor(tree.node(violation.noteNode).range)) {
          zc::Vector<checked::CheckerNoteRef> notes;
          if (violation.condition != JoinOnceCondition::ScopeChild) {
            zc::Vector<checked::CheckerDisplayArgument> noNoteArguments;
            zc::Maybe<identity::DefId> noCause;
            notes.add(checked::CheckerNoteRef{joinOnceNoteId(violation.condition), zc::mv(noteSpan),
                                              zc::mv(noNoteArguments), zc::mv(noCause)});
          }
          zc::Vector<checked::CheckerDisplayArgument> arguments;
          zc::Maybe<checked::TypeErrorId> noRecovery;
          checked::CheckerFailureRef failure{
              violation.condition == JoinOnceCondition::ScopeChild
                  ? checked::CheckerErrorId::ScopeChildNotJoined()
                  : checked::CheckerErrorId::ConcurrencySemanticsUnavailable(),
              checked::CheckerDiagnosticStage::Body,
              violation.primaryNode,
              zc::mv(primarySpan),
              zc::mv(arguments),
              zc::mv(notes),
              checked::CheckerDiagnosticProducer::Call,
              checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
                  checked::CheckerRecoveryClass::InvalidOperation, true}),
              checked::CheckerEmitterOrdinal{
                  static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body), ownerPreorder,
                  preorders[violation.primaryNode.value], itemOrdinal++},
              zc::mv(noRecovery)};
          zc::Vector<checked::CheckerFailureRef> single;
          single.add(zc::mv(failure));
          auto ledgered = attachRecoveryLedger(
              checked::CheckedFactsSourceRejected{zc::mv(single),
                                                  zc::Vector<checked::CheckerAdvisoryRef>(),
                                                  zc::Vector<checked::FrozenRecoveryLedger>()},
              input, factStoreBrands);
          if (ledgered.is<checked::CheckedFactsInvariantRejected>()) return zc::none;
          auto& rejected = ledgered.get<checked::CheckedFactsSourceRejected>();
          if (rejected.failures.size() != 1 || rejected.recoveryLedgers.size() != 1) {
            return zc::none;
          }
          failures.add(zc::mv(rejected.failures[0]));
          ledgers.add(zc::mv(rejected.recoveryLedgers[0]));
        }
      }
    }
  }
  if (failures.empty()) return zc::none;
  return zc::Maybe<BodyCheckingResult>(checked::CheckedFactsSourceRejected{
      zc::mv(failures), zc::Vector<checked::CheckerAdvisoryRef>(), zc::mv(ledgers)});
}

namespace {

// True when a semantic type is the i64 primitive, the single RFC 0066 task
// carrier width. Non-i64 intrinsic arguments fail closed in G3c.
bool isI64Type(const type::SemanticTypeStore& semanticTypes, identity::SemanticTypeId type) {
  auto kind = integerPrimitiveKind(semanticTypes, type);
  return kind != zc::none && ZC_ASSERT_NONNULL(kind) == type::semantic::PrimitiveKind::I64;
}

// One resolved spawn entry projected from either the skeleton definition rail
// (a module-level function) or the closure-definition rail (a closure
// expression). Both carry the node, canonical ModuleKey, and definition kind
// the whitelist needs, so callers do not branch on the source rail.
struct TaskEntryView final {
  ast::NodeId node;
  identity::DefinitionKind kind;
  const identity::ModuleKey& moduleKey;
  zc::Maybe<binder::AnonymousOwnerLocalKey> closureKey;
};

// Resolves a spawn entry DefId into a whitelist view across both definition
// rails. Returns none when the DefId is materialized on neither rail, which is
// a structural precondition left to the producer's fail-closed invariant.
zc::Maybe<TaskEntryView> resolveTaskEntryView(
    const driver::module_graph_query::CheckerBoundModuleView& boundModule,
    identity::DefId entryDef) {
  for (const auto& entry : boundModule.definitions().definitions()) {
    if (entry.definition == entryDef) {
      return TaskEntryView{entry.node, entry.record.kind(), entry.record.module(), zc::none};
    }
  }
  for (const auto& closure : boundModule.definitions().closureDefinitions()) {
    if (closure.definition == entryDef) {
      return TaskEntryView{closure.node, identity::DefinitionKind::Closure, closure.record.module(),
                           closure.closureKey.clone()};
    }
  }
  return zc::none;
}

// True when two ModuleKey values encode to the same canonical module. ModuleKey
// has no exposed equality operator, so the canonical byte encoding is the
// structural comparison, matching the signature-facts builder.
bool sameModuleKey(const identity::ModuleKey& left, const identity::ModuleKey& right) {
  return left.encode().asPtr() == right.encode().asPtr();
}

// True when the spawned entry function's body subtree contains an unsafe block.
// The whitelist admits only safe entry bodies; any UnsafeBlockExpr descendant of
// the entry declaration violates it.
bool entryBodyContainsUnsafe(const ast::Tree& tree, ast::NodeId entryNode) {
  if (!tree.contains(entryNode)) return false;
  bool found = false;
  ast::visitTreePreOrder(tree, entryNode, [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::UnsafeBlockExpr) found = true;
  });
  return found;
}

// True when a closure-typed entry references an enclosing local. A module-level
// function has no closure owner key and can never capture, so only an entry
// carrying a closure owner key is checked against the capture requirements,
// matching the closure shape resolver's present-requirement test.
bool entryCapturesEnclosingLocal(const BodyCheckingInput& input, const TaskEntryView& entry) {
  if (entry.kind != identity::DefinitionKind::Closure || entry.closureKey == zc::none) {
    return false;
  }
  for (const auto& requirement : input.requirements.captureRequirements()) {
    if (requirement.key.closure == ZC_ASSERT_NONNULL(entry.closureKey)) return true;
  }
  return false;
}

}  // namespace

// One task intrinsic call whose whitelist validation failed. The primary node
// is the call expression; the owner is the enclosing executable definition so
// the emitter ordinal can name a real body owner, matching the join-once
// rejection lifecycle.
struct TaskWhitelistViolation final {
  ast::NodeId callNode;
  identity::DefId owner;
};

// RFC 0066 G3c pre-pass: validates the temporary task spawn whitelist for every
// Spawn requirement before ordinary body facts are produced. A whitelist
// violation is bad user source, not a broken pipeline, so it returns a ZOM4095
// source rejection carrying the ZOM4147 note through the same Producer::Call +
// InvalidOperation lifecycle as the join-once pre-pass. The admitted entry must
// be same-module, non-capturing, and contain no unsafe block. The i64 carrier is
// enforced by the signature role contract and the ordinary ZOM4009 argument
// conformance, so a wrong-width argument never reaches this note. Structural
// preconditions (a missing tree node or unresolvable definition) are
// intentionally left to buildTaskIntrinsicFacts' fail-closed invariant.
zc::Maybe<BodyCheckingResult> rejectTaskIntrinsicWhitelistViolations(
    const BodyCheckingInput& input, const identity::RegistryBrandIssuer& factStoreBrands) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  auto currentModule = input.identities.module(boundModule.module());
  if (currentModule == zc::none) return zc::none;
  const auto& currentModuleKey = ZC_ASSERT_NONNULL(currentModule).key();

  zc::Vector<TaskWhitelistViolation> violations;
  for (const auto& requirement : input.requirements.nodeRequirements()) {
    if (requirement.group != checked::CheckedFactGroup::Spawn) continue;
    const ast::NodeId spawnNode = requirement.node;
    if (!tree.contains(spawnNode)) { continue; }
    // The node the violation is attached to: the intrinsic call for the
    // two-argument form, or the SpawnExpression for the keyword form.
    ast::NodeId violationNode = spawnNode;
    ast::NodeId entryArg;
    if (tree.node(spawnNode).kind == ast::SyntaxKind::SpawnExpression) {
      // Keyword form: the entry function is the sole inner call's callee, and
      // exactly one i64 argument follows it.
      const auto innerCallNode = callFormSpawnInnerCall(tree, spawnNode);
      if (innerCallNode == zc::none) { continue; }
      const auto& innerCall = tree.node(ZC_ASSERT_NONNULL(innerCallNode));
      const ast::NodeList innerArgs{innerCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                    innerCall.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!tree.contains(innerArgs) || tree.list(innerArgs).size() != 1) { continue; }
      const ast::NodeId innerCallee(innerCall.payload.words[ast::kCallExpressionCalleeWord]);
      if (!tree.contains(innerCallee)) { continue; }
      entryArg = innerCallee;
    } else if (tree.node(spawnNode).kind == ast::SyntaxKind::CallExpression) {
      const auto& call = tree.node(spawnNode);
      const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
      const auto callee = resolvedDefinition(boundModule.bindings(), calleeNode);
      if (callee == zc::none) continue;
      const auto role = callableIntrinsicRole(input.signatureFacts, ZC_ASSERT_NONNULL(callee));
      if (role == zc::none || ZC_ASSERT_NONNULL(role) != ast::CoreIntrinsicRole::TaskSpawn) {
        continue;
      }
      const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!tree.contains(arguments) || tree.list(arguments).size() != 2) continue;
      entryArg = tree.list(arguments)[0];
    } else {
      continue;
    }
    // A module-level function entry binds as an ordinary definition; a closure
    // expression entry has no skeleton binding and instead resolves through the
    // separate closure-definition rail keyed at its expression node.
    zc::Maybe<identity::DefId> entryDef = resolvedDefinition(boundModule.bindings(), entryArg);
    if (entryDef == zc::none && (tree.node(entryArg).kind == ast::SyntaxKind::FunctionExpression ||
                                 tree.node(entryArg).kind == ast::SyntaxKind::LambdaExpression)) {
      entryDef = boundModule.definitions().closureDefinitionAt(entryArg);
    }
    if (entryDef == zc::none) { continue; }
    auto entryView = resolveTaskEntryView(boundModule, ZC_ASSERT_NONNULL(entryDef));
    if (entryView == zc::none) {
      // The entry resolves to a definition whose body is not published in this
      // module: an imported callee, or a definition without a lowerable local
      // body. The spawn contract requires a same-module entry, so reject it as a
      // whitelist violation instead of silently admitting a shape the lowering
      // cannot consume.
      auto importedOwner = enclosingBodyOwner(boundModule, violationNode);
      if (importedOwner != zc::none) {
        violations.add(TaskWhitelistViolation{violationNode, ZC_ASSERT_NONNULL(importedOwner)});
      }
      continue;
    }
    const auto& entry = ZC_ASSERT_NONNULL(entryView);
    auto owner = enclosingBodyOwner(boundModule, violationNode);
    if (owner == zc::none) continue;

    // The admitted spawn entry is a plain i64-to-i64 callable. A non-i64
    // parameter or result is a spawn-contract violation, not a lowering
    // concern: reject it here as a whitelist failure so fact production never
    // sees a shape it can only decline as an internal invariant. Functional
    // and closure entries both publish a callable signature keyed by the entry
    // definition, so one lookup covers both; a missing signature fails closed.
    bool entrySignatureIsI64 = false;
    for (const auto& semanticSignature : input.signatureFacts.signatures()) {
      if (semanticSignature.definition != ZC_ASSERT_NONNULL(entryDef)) { continue; }
      if (!semanticSignature.payload.variant().is<signature::CallableSignature>()) { continue; }
      const auto& callable =
          semanticSignature.payload.variant().get<signature::CallableSignature>();
      if (callable.receiver == zc::none && callable.genericParameters.size() == 0 &&
          callable.raises == zc::none && callable.abi == zc::none &&
          callable.parameters.size() == 1 &&
          isI64Type(input.semanticTypes, callable.parameters[0].type) &&
          isI64Type(input.semanticTypes, callable.success)) {
        entrySignatureIsI64 = true;
      }
    }

    // Defense in depth: intrinsics cannot be exported, so a cross-module entry
    // by name is already unreachable; reject it anyway. A capturing closure or
    // an entry body containing an unsafe block violates the temporary
    // whitelist RFC 0062's Send/Sync derivation will later replace.
    const bool violates =
        !entrySignatureIsI64 || !sameModuleKey(entry.moduleKey, currentModuleKey) ||
        entryCapturesEnclosingLocal(input, entry) || entryBodyContainsUnsafe(tree, entry.node);
    if (violates) {
      violations.add(TaskWhitelistViolation{violationNode, ZC_ASSERT_NONNULL(owner)});
    }
  }

  if (violations.empty()) return zc::none;

  zc::Vector<uint32_t> preorders;
  preorders.resize(tree.nodeCount() + 1);
  for (auto& ordinal : preorders) { ordinal = UINT32_MAX; }
  uint32_t nextPreorder = 0;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node&) {
    preorders[node.value] = nextPreorder++;
  });
  // Emitter ordinals must be globally ordered by owner preorder and then by the
  // call node's tree preorder; use the same insertion sort as the join-once
  // rejection so item ordinals are assigned in this final order.
  for (size_t i = 1; i < violations.size(); ++i) {
    for (size_t j = i; j > 0; --j) {
      const auto& left = violations[j - 1];
      const auto& right = violations[j];
      const auto leftOwner = definitionPreorder(boundModule, left.owner);
      const auto rightOwner = definitionPreorder(boundModule, right.owner);
      if (leftOwner == zc::none || rightOwner == zc::none) return zc::none;
      const uint64_t leftKey = (static_cast<uint64_t>(ZC_ASSERT_NONNULL(leftOwner)) << 32) |
                               preorders[left.callNode.value];
      const uint64_t rightKey = (static_cast<uint64_t>(ZC_ASSERT_NONNULL(rightOwner)) << 32) |
                                preorders[right.callNode.value];
      if (leftKey > rightKey) {
        auto temporary = zc::mv(violations[j - 1]);
        violations[j - 1] = zc::mv(violations[j]);
        violations[j] = zc::mv(temporary);
      }
    }
  }

  zc::Vector<checked::CheckerFailureRef> failures;
  zc::Vector<checked::FrozenRecoveryLedger> ledgers;
  uint32_t itemOrdinal = 0;
  for (const auto& violation : violations) {
    auto ownerPreorder = definitionPreorder(boundModule, violation.owner);
    auto primarySpan = parsedModule.spanFor(tree.node(violation.callNode).range);
    if (ownerPreorder == zc::none || primarySpan == zc::none) return zc::none;
    zc::Vector<checked::CheckerNoteRef> notes;
    zc::Vector<checked::CheckerDisplayArgument> noNoteArguments;
    zc::Maybe<identity::DefId> noCause;
    notes.add(checked::CheckerNoteRef{checked::CheckerNoteId::TaskSpawnWhitelistNote(),
                                      ZC_ASSERT_NONNULL(primarySpan).clone(),
                                      zc::mv(noNoteArguments), zc::mv(noCause)});
    zc::Vector<checked::CheckerDisplayArgument> noArguments;
    zc::Maybe<checked::TypeErrorId> noRecovery;
    checked::CheckerFailureRef failure{
        checked::CheckerErrorId::ConcurrencySemanticsUnavailable(),
        checked::CheckerDiagnosticStage::Body,
        violation.callNode,
        ZC_ASSERT_NONNULL(primarySpan).clone(),
        zc::mv(noArguments),
        zc::mv(notes),
        checked::CheckerDiagnosticProducer::Call,
        checked::CheckerRecoveryPolicy(checked::CreateRootRecoveryPolicy{
            checked::CheckerRecoveryClass::InvalidOperation, true}),
        checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                       ZC_ASSERT_NONNULL(ownerPreorder),
                                       preorders[violation.callNode.value], itemOrdinal++},
        zc::mv(noRecovery)};
    zc::Vector<checked::CheckerFailureRef> single;
    single.add(zc::mv(failure));
    auto ledgered = attachRecoveryLedger(
        checked::CheckedFactsSourceRejected{zc::mv(single),
                                            zc::Vector<checked::CheckerAdvisoryRef>(),
                                            zc::Vector<checked::FrozenRecoveryLedger>()},
        input, factStoreBrands);
    if (ledgered.is<checked::CheckedFactsInvariantRejected>()) return zc::none;
    auto& rejected = ledgered.get<checked::CheckedFactsSourceRejected>();
    if (rejected.failures.size() != 1 || rejected.recoveryLedgers.size() != 1) return zc::none;
    failures.add(zc::mv(rejected.failures[0]));
    ledgers.add(zc::mv(rejected.recoveryLedgers[0]));
  }
  return zc::Maybe<BodyCheckingResult>(checked::CheckedFactsSourceRejected{
      zc::mv(failures), zc::Vector<checked::CheckerAdvisoryRef>(), zc::mv(ledgers)});
}

// Builds the node-keyed Spawn/Join facts for every task intrinsic call whose
// requirement the inventory published. The facts ride the same CallExpression
// nodes as the ordinary Call fact; the entry callee, i64 argument/handle node,
// and result/handle type are derived from the bound tree and NodeType facts.
// Returns false (an invariant) when a required task node cannot be resolved.
bool buildTaskIntrinsicFacts(const BodyCheckingInput& input,
                             zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
                             zc::Vector<checked::TaskSpawnFactMap::Entry>& taskSpawns,
                             zc::Vector<checked::TaskJoinFactMap::Entry>& taskJoins) {
  const auto& boundModule = input.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();

  auto nodeType = [&](ast::NodeId node) -> zc::Maybe<identity::SemanticTypeId> {
    for (const auto& entry : nodeTypes) {
      if (entry.key == node) return entry.value;
    }
    return zc::none;
  };

  for (const auto& requirement : input.requirements.nodeRequirements()) {
    if (requirement.group != checked::CheckedFactGroup::Spawn &&
        requirement.group != checked::CheckedFactGroup::Join) {
      continue;
    }
    const ast::NodeId node = requirement.node;
    if (!tree.contains(node)) { return false; }

    // RFC 0060 R2: a keyword `spawn f(a)` is keyed on the SpawnExpression node.
    // Its one-argument inner call supplies the entry function and the i64
    // argument; the task_spawn intrinsic DefId comes from the session role
    // registry rather than a user-visible intrinsic call node.
    if (tree.node(node).kind == ast::SyntaxKind::SpawnExpression) {
      if (requirement.group != checked::CheckedFactGroup::Spawn) { return false; }
      if (input.intrinsicRoleRegistry == nullptr) { return false; }
      const auto intrinsicDefId =
          input.intrinsicRoleRegistry->ownerOf(ast::CoreIntrinsicRole::TaskSpawn);
      if (intrinsicDefId == zc::none) { return false; }
      const auto innerCallNode = callFormSpawnInnerCall(tree, node);
      if (innerCallNode == zc::none) { return false; }
      const auto& innerCall = tree.node(ZC_ASSERT_NONNULL(innerCallNode));
      const ast::NodeId innerCallee(innerCall.payload.words[ast::kCallExpressionCalleeWord]);
      const auto entryDef = resolvedDefinition(boundModule.bindings(), innerCallee);
      if (entryDef == zc::none) { return false; }
      const ast::NodeList innerArgs{innerCall.payload.words[ast::kCallExpressionArgsFirstWord],
                                    innerCall.payload.words[ast::kCallExpressionArgsSizeWord]};
      if (!tree.contains(innerArgs) || tree.list(innerArgs).size() != 1) { return false; }
      const ast::NodeId valueArg = tree.list(innerArgs)[0];
      const auto handleType = nodeType(node);
      const auto valueType = nodeType(valueArg);
      auto span = parsedModule.spanFor(tree.node(node).range);
      if (handleType == zc::none || valueType == zc::none || span == zc::none ||
          !isI64Type(input.semanticTypes, ZC_ASSERT_NONNULL(valueType))) {
        return false;
      }
      taskSpawns.add(checked::TaskSpawnFactMap::Entry{
          node,
          checked::TaskSpawnFact{node, ZC_ASSERT_NONNULL(entryDef), valueArg,
                                 ZC_ASSERT_NONNULL(handleType), zc::mv(ZC_ASSERT_NONNULL(span))},
          zc::Array<uint8_t>()});
      continue;
    }

    if (tree.node(node).kind != ast::SyntaxKind::CallExpression) { return false; }
    const auto& call = tree.node(node);
    const ast::NodeId calleeNode(call.payload.words[ast::kCallExpressionCalleeWord]);
    // RFC 0060 R2 W6: the method-form task join (`let answer = handle.join();`)
    // has no intrinsic role in this module. The inventory publishes its Join
    // requirement from the imported move-self member contract; satisfy it with
    // a TaskJoinFact whose handle is the receiver owner local. The call shape
    // is resolved through the same move-self admission as the production arm,
    // so the fact and the later Call fact describe one lowering.
    if (requirement.group == checked::CheckedFactGroup::Join && tree.contains(calleeNode) &&
        tree.node(calleeNode).kind == ast::SyntaxKind::MemberExpression) {
      auto methodShape = concreteMethodCallShape(input, node, nodeTypes, nullptr);
      if (methodShape == zc::none ||
          ZC_ASSERT_NONNULL(methodShape).receiverMode != signature::ReceiverMode::Move) {
        return false;
      }
      const auto resultType = nodeType(node);
      auto methodSpan = parsedModule.spanFor(call.range);
      if (resultType == zc::none || methodSpan == zc::none) { return false; }
      taskJoins.add(checked::TaskJoinFactMap::Entry{
          node,
          checked::TaskJoinFact{node, ZC_ASSERT_NONNULL(methodShape).receiverNode,
                                ZC_ASSERT_NONNULL(resultType),
                                zc::mv(ZC_ASSERT_NONNULL(methodSpan))},
          zc::Array<uint8_t>()});
      continue;
    }
    const auto callee = resolvedDefinition(boundModule.bindings(), calleeNode);
    if (callee == zc::none) return false;
    const auto role = callableIntrinsicRole(input.signatureFacts, ZC_ASSERT_NONNULL(callee));
    if (role == zc::none) return false;
    const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                  call.payload.words[ast::kCallExpressionArgsSizeWord]};
    auto span = parsedModule.spanFor(call.range);
    if (span == zc::none) return false;
    if (!tree.contains(arguments)) return false;
    const auto argumentNodes = tree.list(arguments);

    if (ZC_ASSERT_NONNULL(role) == ast::CoreIntrinsicRole::TaskSpawn) {
      // spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>
      if (argumentNodes.size() != 2) return false;
      const ast::NodeId entryArg = argumentNodes[0];
      const ast::NodeId valueArg = argumentNodes[1];
      const auto entryDef = resolvedDefinition(boundModule.bindings(), entryArg);
      if (entryDef == zc::none) return false;
      const auto handleType = nodeType(node);
      const auto valueType = nodeType(valueArg);
      if (handleType == zc::none || valueType == zc::none ||
          !isI64Type(input.semanticTypes, ZC_ASSERT_NONNULL(valueType))) {
        return false;
      }
      taskSpawns.add(checked::TaskSpawnFactMap::Entry{
          node,
          checked::TaskSpawnFact{node, ZC_ASSERT_NONNULL(entryDef), valueArg,
                                 ZC_ASSERT_NONNULL(handleType), zc::mv(ZC_ASSERT_NONNULL(span))},
          zc::Array<uint8_t>()});
    } else if (ZC_ASSERT_NONNULL(role) == ast::CoreIntrinsicRole::TaskJoin) {
      // join(handle: i64) -> i64
      if (argumentNodes.size() != 1) return false;
      const ast::NodeId handleArg = argumentNodes[0];
      const auto resultType = nodeType(node);
      if (resultType == zc::none) return false;
      taskJoins.add(checked::TaskJoinFactMap::Entry{
          node,
          checked::TaskJoinFact{node, handleArg, ZC_ASSERT_NONNULL(resultType),
                                zc::mv(ZC_ASSERT_NONNULL(span))},
          zc::Array<uint8_t>()});
    }
  }
  return true;
}

/// \brief Rejects a field write through a shared (immutable) method receiver
/// with ZOM4126. The offending place is the implicit receiver keyword, so the
/// diagnostic carries no display arguments.
checked::CheckedFactsSourceRejected rejectCannotMutateSharedReceiver(const BodyProductionSite& site,
                                                                     uint32_t ownerPreorder) {
  zc::Vector<checked::CheckerDisplayArgument> arguments;
  zc::Vector<checked::CheckerNoteRef> notes;
  zc::Maybe<checked::TypeErrorId> noRecovery;
  zc::Vector<checked::CheckerFailureRef> failures;
  failures.add(checked::CheckerFailureRef{
      checked::CheckerErrorId::CannotMutateSharedReceiver(), checked::CheckerDiagnosticStage::Body,
      site.node, site.key.sourceSpan.clone(), zc::mv(arguments), zc::mv(notes),
      checked::CheckerDiagnosticProducer::Mutation,
      checked::CheckerRecoveryPolicy(
          checked::CreateRootRecoveryPolicy{checked::CheckerRecoveryClass::InvalidOperation, true}),
      checked::CheckerEmitterOrdinal{static_cast<uint8_t>(checked::CheckerDiagnosticStage::Body),
                                     ownerPreorder, site.key.schemaPreorder, 0},
      zc::mv(noRecovery)});
  return checked::CheckedFactsSourceRejected{zc::mv(failures),
                                             zc::Vector<checked::CheckerAdvisoryRef>(),
                                             zc::Vector<checked::FrozenRecoveryLedger>()};
}

zc::Vector<uint32_t> factPath(CheckedFactGroup group) {
  zc::Vector<uint32_t> path;
  path.add(static_cast<uint32_t>(group));
  return path;
}

bool isPattern(ast::SyntaxKind kind) noexcept {
  switch (kind) {
    case ast::SyntaxKind::RestPattern:
    case ast::SyntaxKind::LiteralPattern:
    case ast::SyntaxKind::IsPattern:
    case ast::SyntaxKind::WildcardPattern:
    case ast::SyntaxKind::BindingPattern:
    case ast::SyntaxKind::IdentifierPattern:
    case ast::SyntaxKind::TuplePattern:
    case ast::SyntaxKind::StructPattern:
    case ast::SyntaxKind::PatternProperty:
    case ast::SyntaxKind::ArrayPattern:
    case ast::SyntaxKind::ExpressionPattern:
    case ast::SyntaxKind::EnumPattern:
      return true;
    default:
      return false;
  }
}

bool isExpression(ast::SyntaxKind kind) noexcept {
  switch (kind) {
    case ast::SyntaxKind::UnsafeBlockExpr:
    case ast::SyntaxKind::ErrorDefaultExpr:
    case ast::SyntaxKind::NullCoalesceExpr:
    case ast::SyntaxKind::IsExpression:
    case ast::SyntaxKind::NullLiteral:
    case ast::SyntaxKind::BoolLiteral:
    case ast::SyntaxKind::IntLiteral:
    case ast::SyntaxKind::FloatLiteralExpr:
    case ast::SyntaxKind::BigIntLiteral:
    case ast::SyntaxKind::StringLiteralExpr:
    case ast::SyntaxKind::ArrayLiteral:
    case ast::SyntaxKind::TupleLiteral:
    case ast::SyntaxKind::UnitLiteral:
    case ast::SyntaxKind::CharacterLiteralExpr:
    case ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr:
    case ast::SyntaxKind::ThisExpr:
    case ast::SyntaxKind::IdentExpr:
    case ast::SyntaxKind::CallExpression:
    case ast::SyntaxKind::BinaryExpr:
    case ast::SyntaxKind::ConditionalExpr:
    case ast::SyntaxKind::AssignmentExpr:
    case ast::SyntaxKind::CommaExpr:
    case ast::SyntaxKind::MemberExpression:
    case ast::SyntaxKind::IndexExpression:
    case ast::SyntaxKind::NewExpression:
    case ast::SyntaxKind::FunctionExpression:
    case ast::SyntaxKind::ImportCallExpression:
    case ast::SyntaxKind::ObjectLiteralExpr:
    case ast::SyntaxKind::TemplateLiteralExpr:
    case ast::SyntaxKind::TypeOfExpression:
    case ast::SyntaxKind::UnaryExpression:
    case ast::SyntaxKind::PostfixExpression:
    case ast::SyntaxKind::CastExpression:
    case ast::SyntaxKind::LambdaExpression:
    case ast::SyntaxKind::ScopeExpression:
    case ast::SyntaxKind::SpawnExpression:
    case ast::SyntaxKind::StructLiteralExpr:
    case ast::SyntaxKind::SuperExpr:
    case ast::SyntaxKind::MatchExpr:
      return true;
    default:
      return false;
  }
}

bool isScalarLiteral(ast::SyntaxKind kind) noexcept {
  switch (kind) {
    case ast::SyntaxKind::NullLiteral:
    case ast::SyntaxKind::BoolLiteral:
    case ast::SyntaxKind::IntLiteral:
    case ast::SyntaxKind::FloatLiteralExpr:
    case ast::SyntaxKind::BigIntLiteral:
    case ast::SyntaxKind::StringLiteralExpr:
    case ast::SyntaxKind::UnitLiteral:
    case ast::SyntaxKind::CharacterLiteralExpr:
    case ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr:
      return true;
    default:
      return false;
  }
}

void addNodeRequirement(zc::Vector<checked::NodeFactRequirement>& requirements,
                        CheckedFactGroup group, ast::NodeId node,
                        const checked::CheckedNodeKey& key) {
  requirements.add(checked::NodeFactRequirement{group, node, cloneNodeKey(key)});
}

bool hasCapture(zc::ArrayPtr<const checked::CaptureFactRequirement> requirements,
                const checked::CaptureKey& key) {
  for (const auto& requirement : requirements) {
    if (requirement.key == key) return true;
  }
  return false;
}

bool addOperatorRequirements(const ast::Node& syntax, ast::NodeId node,
                             const checked::CheckedNodeKey& key,
                             zc::Vector<checked::NodeFactRequirement>& requirements) {
  if (syntax.kind == ast::SyntaxKind::ScopeExpression) return true;
  if (syntax.kind == ast::SyntaxKind::UnaryExpression) {
    auto operation = OperatorKind::fromUnary(
        static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]));
    if (operation == zc::none) return false;
    if (static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]) ==
            ast::UnaryOperatorKind::Ref ||
        static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]) ==
            ast::UnaryOperatorKind::RefMut) {
      return true;
    }
    if (static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]) ==
        ast::UnaryOperatorKind::Deref) {
      // A dereference may be an unsafe raw-pointer dereference; the body
      // checker produces an UnsafeScopeFact on the deref node when the source
      // type is a raw pointer. Register the requirement so the additional-fact
      // gate admits it. Reference dereferences produce no fact and the
      // requirement stays unused.
      addNodeRequirement(requirements, CheckedFactGroup::UnsafeOperation, node, key);
      return true;
    }
    addNodeRequirement(requirements, CheckedFactGroup::Call, node, key);
    return true;
  }
  if (syntax.kind == ast::SyntaxKind::BinaryExpr) {
    auto operation = OperatorKind::fromBinary(
        static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]));
    if (operation == zc::none) return false;
    addNodeRequirement(requirements, CheckedFactGroup::Call, node, key);
    return true;
  }
  if (syntax.kind == ast::SyntaxKind::PostfixExpression) {
    auto operation = OperatorKind::fromPostfix(
        static_cast<ast::PostfixOperatorKind>(syntax.payload.words[ast::kPostfixExpressionOpWord]));
    if (operation == zc::none) return false;
    ZC_IF_SOME(value, operation) {
      if (value.variant().is<checker::ErrorOperatorKind>()) {
        // ErrorUnionShapeFact is produced on the operand (call) node by the
        // DirectCall production and validated through cross-fact rules, not
        // through the requirement system.
        addNodeRequirement(requirements, CheckedFactGroup::ErrorOperator, node, key);
      } else {
        addNodeRequirement(requirements, CheckedFactGroup::Call, node, key);
      }
    }
    return true;
  }
  if (syntax.kind == ast::SyntaxKind::AssignmentExpr) {
    auto operation = OperatorKind::fromAssignment(
        static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]));
    if (operation == zc::none) return false;
    // A compound assignment (`x += 1`) desugars to a binary write
    // (`x = x + 1`) in the HIR builder. The CompoundAssignmentFactMap is
    // intentionally empty, so no checker requirement is added here; the
    // admitted compound operators are gated by isSimpleLocalWrite and the
    // surface admission boundary.
    return true;
  }
  return false;
}

template <typename Map>
Map emptyFactMap() {
  zc::Vector<typename Map::Entry> entries;
  return Map::fromEntries(zc::mv(entries));
}

template <typename Entry, typename Key>
zc::Maybe<const Entry&> factEntry(zc::ArrayPtr<Entry> entries, const Key& key) {
  for (const auto& entry : entries) {
    if (entry.key == key) return entry;
  }
  return zc::none;
}

zc::Maybe<const BodyProductionSite&> productionSite(zc::ArrayPtr<const BodyProductionSite> sites,
                                                    ast::NodeId node) {
  for (const auto& site : sites) {
    if (site.node == node) return site;
  }
  return zc::none;
}

// Decodes a non-negative integer literal fact into a uint64_t index. Returns
// none if the fact is missing, the value is negative, or the magnitude does
// not fit in uint64_t. Shared by the array-index fold and the write-aware
// fold scan so both decode indices identically.
zc::Maybe<uint64_t> decodeNonNegativeLiteralIndex(
    zc::ArrayPtr<const checked::LiteralFactMap::Entry> literals, ast::NodeId indexNode) {
  auto indexFact = factEntry(literals, indexNode);
  if (indexFact == zc::none) return zc::none;
  const auto indexInteger = ZC_ASSERT_NONNULL(indexFact).value.literal.integerValue();
  if (indexInteger == zc::none ||
      ZC_ASSERT_NONNULL(indexInteger).sign != signature::IntegerSign::NonNegative) {
    return zc::none;
  }
  uint64_t indexValue = 0;
  for (uint8_t byte : ZC_ASSERT_NONNULL(indexInteger).magnitude) {
    if (indexValue > (uint64_t(-1) >> 8)) return zc::none;
    indexValue = (indexValue << 8) | byte;
  }
  return indexValue;
}

size_t requirementCount(zc::ArrayPtr<const checked::NodeFactRequirement> requirements,
                        CheckedFactGroup group) noexcept {
  size_t count = 0;
  for (const auto& requirement : requirements) {
    if (requirement.group == group) ++count;
  }
  return count;
}

bool hasDefinitionRequirement(zc::ArrayPtr<const checked::DefinitionFactRequirement> requirements,
                              identity::DefId definition) noexcept {
  for (const auto& requirement : requirements) {
    if (requirement.definition == definition) return true;
  }
  return false;
}

size_t definitionRequirementCount(
    zc::ArrayPtr<const checked::DefinitionFactRequirement> requirements,
    CheckedFactGroup group) noexcept {
  size_t count = 0;
  for (const auto& requirement : requirements) {
    if (requirement.group == group) ++count;
  }
  return count;
}

zc::Maybe<checked::PatternFactMap::Entry> identifierPatternFact(
    const BodyProductionSite& site, identity::DefId definition,
    identity::SemanticTypeId semanticType) {
  zc::Vector<checked::PatternBindingFact> bindings;
  bindings.add(checked::PatternBindingFact{definition, semanticType});
  zc::Vector<checked::PatternRefinementFact> refinements;
  zc::Maybe<identity::SemanticTypeId> noGuard;

  return checked::PatternFactMap::Entry{
      site.node,
      checked::CheckedPatternFact{site.node, semanticType,
                                  checked::PatternConstructor(checked::WildcardPattern{}),
                                  zc::mv(bindings), zc::mv(refinements), true, zc::mv(noGuard)},
      zc::Array<uint8_t>()};
}

checked::ConstantFactMap::Entry scalarConstantFact(identity::DefId definition,
                                                   ast::NodeId expression,
                                                   const checked::LiteralFactMap::Entry& literal) {
  using DependencyMap = checked::ImmutableFactMap<identity::DefId, identity::Sha256Digest>;
  zc::Vector<DependencyMap::Entry> dependencyEntries;
  auto dependencies = DependencyMap::fromEntries(zc::mv(dependencyEntries));
  return checked::ConstantFactMap::Entry{
      definition,
      checked::ConstantEvaluationFact{definition, expression, literal.value.literal.clone(),
                                      literal.value.type, zc::mv(dependencies),
                                      identity::Sha256Digest()},
      zc::Array<uint8_t>()};
}

bool hasCompleteFamilyCoverage(zc::ArrayPtr<const BodyFactFamilyCoverage> coverage) {
  if (coverage.size() != 24) return false;
  for (size_t index = 0; index < coverage.size(); ++index) {
    if (static_cast<uint8_t>(coverage[index].group) != index + 1) return false;
  }
  return true;
}

}  // namespace

struct VerifiedBodyFactRequirementInventory::Impl final {
  Impl(identity::SemanticContextBrand semanticContext, identity::ModuleId module,
       const identity::Sha256Digest& sourceContentDigest,
       const binder::ParsedModuleReceipt& parsedModuleReceipt,
       zc::Vector<BodyFactFamilyCoverage>&& familyCoverage,
       zc::Vector<checked::NodeFactRequirement>&& nodeRequirements,
       zc::Vector<checked::DefinitionFactRequirement>&& definitionRequirements,
       zc::Vector<checked::CaptureFactRequirement>&& captureRequirements,
       zc::Vector<BodyProductionSite>&& productionSites)
      : semanticContextValue(semanticContext),
        moduleValue(module),
        sourceContentDigestValue(sourceContentDigest),
        parsedModuleReceiptValue(parsedModuleReceipt),
        familyCoverageValues(zc::mv(familyCoverage)),
        nodeRequirementValues(zc::mv(nodeRequirements)),
        definitionRequirementValues(zc::mv(definitionRequirements)),
        captureRequirementValues(zc::mv(captureRequirements)),
        productionSiteValues(zc::mv(productionSites)) {}

  identity::SemanticContextBrand semanticContextValue;
  identity::ModuleId moduleValue;
  identity::Sha256Digest sourceContentDigestValue;
  binder::ParsedModuleReceipt parsedModuleReceiptValue;
  zc::Vector<BodyFactFamilyCoverage> familyCoverageValues;
  zc::Vector<checked::NodeFactRequirement> nodeRequirementValues;
  zc::Vector<checked::DefinitionFactRequirement> definitionRequirementValues;
  zc::Vector<checked::CaptureFactRequirement> captureRequirementValues;
  zc::Vector<BodyProductionSite> productionSiteValues;
};

VerifiedBodyFactRequirementInventory::VerifiedBodyFactRequirementInventory(
    zc::Own<Impl>&& impl) noexcept
    : impl(zc::mv(impl)) {}
VerifiedBodyFactRequirementInventory::~VerifiedBodyFactRequirementInventory() noexcept(false) =
    default;
VerifiedBodyFactRequirementInventory::VerifiedBodyFactRequirementInventory(
    VerifiedBodyFactRequirementInventory&&) noexcept = default;
VerifiedBodyFactRequirementInventory& VerifiedBodyFactRequirementInventory::operator=(
    VerifiedBodyFactRequirementInventory&&) noexcept = default;
identity::SemanticContextBrand VerifiedBodyFactRequirementInventory::semanticContext()
    const noexcept {
  return impl->semanticContextValue;
}
identity::ModuleId VerifiedBodyFactRequirementInventory::module() const noexcept {
  return impl->moduleValue;
}
const identity::Sha256Digest& VerifiedBodyFactRequirementInventory::sourceContentDigest()
    const noexcept {
  return impl->sourceContentDigestValue;
}
const binder::ParsedModuleReceipt& VerifiedBodyFactRequirementInventory::parsedModuleReceipt()
    const noexcept {
  return impl->parsedModuleReceiptValue;
}
zc::ArrayPtr<const BodyFactFamilyCoverage> VerifiedBodyFactRequirementInventory::familyCoverage()
    const noexcept {
  return impl->familyCoverageValues.asPtr();
}
zc::ArrayPtr<const checked::NodeFactRequirement>
VerifiedBodyFactRequirementInventory::nodeRequirements() const noexcept {
  return impl->nodeRequirementValues.asPtr();
}
zc::ArrayPtr<const checked::DefinitionFactRequirement>
VerifiedBodyFactRequirementInventory::definitionRequirements() const noexcept {
  return impl->definitionRequirementValues.asPtr();
}
zc::ArrayPtr<const checked::CaptureFactRequirement>
VerifiedBodyFactRequirementInventory::captureRequirements() const noexcept {
  return impl->captureRequirementValues.asPtr();
}

/// \brief Recognizes the method-form task join the inventory must publish a
/// Join requirement for: `handle.join()` where `handle` is an owner local
/// whose declared type is a nominal carrying a Move-self member. The
/// join-once obligation and the move-self lowering shape apply the same
/// contract; this mirrors them without depending on body-stage node-type
/// facts. Returns the receiver's owner-local binding, or none for every other
/// member call.
bool inventoryNominalDeclaresMoveSelfMember(
    const BodyFactRequirementInventoryBuildInput& buildInput, identity::DefId nominalDefinition,
    zc::StringPtr memberName) {
  const signature::NominalSignature* nominalFacts = nullptr;
  for (const auto& semanticSignature : buildInput.signatureFacts->signatures()) {
    if (semanticSignature.definition == nominalDefinition &&
        semanticSignature.payload.variant().is<signature::NominalSignature>()) {
      nominalFacts = &semanticSignature.payload.variant().get<signature::NominalSignature>();
      break;
    }
  }
  if (nominalFacts == nullptr) {
    auto imported = buildInput.importedSignatures->lookupDefinition(nominalDefinition);
    if (imported != zc::none &&
        ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::NominalSignature>()) {
      nominalFacts =
          &ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalFacts == nullptr) { return false; }

  auto isNamedMethod = [&](identity::DefId candidate) -> bool {
    for (const auto& definition : buildInput.boundModule.definitions().definitions()) {
      if (definition.definition == candidate &&
          definition.record.kind() == identity::DefinitionKind::Method &&
          definition.record.name() == memberName) {
        return true;
      }
    }
    auto entry = buildInput.identities.definition(candidate);
    return entry != zc::none &&
           ZC_ASSERT_NONNULL(entry).record().kind() == identity::DefinitionKind::Method &&
           ZC_ASSERT_NONNULL(entry).record().name() == memberName;
  };
  auto moveSelfCallable = [&](identity::DefId candidate) -> const signature::CallableSignature* {
    for (const auto& semanticSignature : buildInput.signatureFacts->signatures()) {
      if (semanticSignature.definition == candidate &&
          semanticSignature.scope.variant().is<signature::MemberSignatureScope>() &&
          semanticSignature.payload.variant().is<signature::CallableSignature>()) {
        return &semanticSignature.payload.variant().get<signature::CallableSignature>();
      }
    }
    auto imported = buildInput.importedSignatures->lookupDefinition(candidate);
    if (imported != zc::none &&
        ZC_ASSERT_NONNULL(imported).scope.variant().is<signature::MemberSignatureScope>() &&
        ZC_ASSERT_NONNULL(imported).payload.variant().is<signature::CallableSignature>()) {
      return &ZC_ASSERT_NONNULL(imported).payload.variant().get<signature::CallableSignature>();
    }
    return nullptr;
  };

  bool found = false;
  for (const auto candidate : nominalFacts->members) {
    if (!isNamedMethod(candidate)) { continue; }
    const auto* callable = moveSelfCallable(candidate);
    if (callable == nullptr || callable->receiver == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(callable->receiver).mode != signature::ReceiverMode::Move) { continue; }
    if (found) { return false; }
    found = true;
  }
  return found;
}

zc::Maybe<binder::OwnerLocalBindingId> inventoryTaskJoinReceiver(
    const BodyFactRequirementInventoryBuildInput& buildInput, ast::NodeId callNode) {
  const auto& boundModule = buildInput.boundModule;
  const auto& tree = boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiver(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiver) || tree.node(receiver).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(boundModule.bindings(), receiver);
  if (binding == zc::none) { return zc::none; }
  // The Move-self member walk needs signature facts (local or imported). A
  // focused test that supplies neither still gets every ordinary requirement;
  // only the task join requirement is skipped.
  if (buildInput.signatureFacts == nullptr || buildInput.importedSignatures == nullptr) {
    return zc::none;
  }
  const auto declaredType =
      joinOnceLocalDeclaredTypeForInventory(buildInput, ZC_ASSERT_NONNULL(binding));
  // An unannotated keyword spawn binding (`let h = spawn f(a);`) has no
  // declared annotation; its handle type is the task_spawn intrinsic's ground
  // success type recorded on the session role registry, mirroring the
  // join-once handle-type fallback used by the body checker.
  zc::Maybe<identity::SemanticTypeId> handleType = declaredType;
  if (handleType == zc::none && buildInput.intrinsicRoleRegistry != nullptr) {
    const auto& tree = buildInput.boundModule.tree();
    for (const auto& local : buildInput.boundModule.definitions().ownerLocalBindings()) {
      if (local.binding != ZC_ASSERT_NONNULL(binding) ||
          !local.site.value().is<binder::PatternBindingSite>()) {
        continue;
      }
      const auto& patternSite = local.site.value().get<binder::PatternBindingSite>();
      if (!tree.contains(patternSite.introducer) ||
          tree.node(patternSite.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        break;
      }
      const ast::NodeId initializer(
          tree.node(patternSite.introducer).payload.words[ast::kVariableDeclaratorInitWord]);
      if (tree.contains(initializer) &&
          tree.node(initializer).kind == ast::SyntaxKind::SpawnExpression &&
          callFormSpawnInnerCall(tree, initializer) != zc::none) {
        handleType =
            buildInput.intrinsicRoleRegistry->handleTypeOf(ast::CoreIntrinsicRole::TaskSpawn);
      }
      break;
    }
  }
  if (handleType == zc::none) { return zc::none; }
  auto lookup = buildInput.semanticTypes.get(ZC_ASSERT_NONNULL(handleType));
  if (!lookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  const bool moveself = inventoryNominalDeclaresMoveSelfMember(
      buildInput, typeData.get<type::semantic::NominalTypeData>().definition, memberName);
  if (!moveself) { return zc::none; }
  return binding;
}

BodyFactRequirementInventoryBuildResult BodyFactRequirementInventoryBuilder::build(
    const BodyFactRequirementInventoryBuildInput& buildInput) {
  const auto& boundModule = buildInput.boundModule;
  const auto& tree = boundModule.tree();
  const auto& parsedModule = boundModule.parsedModule();
  if (!boundModule.semanticContext().isValid() || !tree.contains(tree.root()) ||
      &tree != &parsedModule.tree()) {
    return rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                           boundModule.module(), 0);
  }

  // RFC 0055: pure straight-line classification of immutable-local writes;
  // rebuilt here and in BodyChecker::check from the same bound module.
  const LocalWriteRegistry writeRegistry = buildLocalWriteRegistry(boundModule);

  zc::Vector<BodyFactFamilyCoverage> coverage;
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::NodeType, BodyFactRequirementOrigin::Syntax});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::DefinitionType, BodyFactRequirementOrigin::Binding});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Literal, BodyFactRequirementOrigin::Syntax});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Constant, BodyFactRequirementOrigin::Binding});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Aggregate, BodyFactRequirementOrigin::Syntax});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Place, BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Coercion,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Cast, BodyFactRequirementOrigin::Syntax});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Call, BodyFactRequirementOrigin::Syntax});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::CompoundAssignment,
                                      BodyFactRequirementOrigin::Syntax});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Member, BodyFactRequirementOrigin::Syntax});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Index, BodyFactRequirementOrigin::Syntax});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Pattern, BodyFactRequirementOrigin::Syntax});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::ObservedOperation,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Capture, BodyFactRequirementOrigin::Binding});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::MarkerObligation,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Exhaustiveness, BodyFactRequirementOrigin::Syntax});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::UnsafeOperation,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Projection,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::Obligation,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(BodyFactFamilyCoverage{CheckedFactGroup::ErrorUnionShape,
                                      BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::ErrorOperator, BodyFactRequirementOrigin::Syntax});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Spawn, BodyFactRequirementOrigin::SemanticAnalysis});
  coverage.add(
      BodyFactFamilyCoverage{CheckedFactGroup::Join, BodyFactRequirementOrigin::SemanticAnalysis});

  zc::Vector<checked::NodeFactRequirement> nodeRequirements;
  zc::Vector<checked::DefinitionFactRequirement> definitionRequirements;
  zc::Vector<checked::CaptureFactRequirement> captureRequirements;
  zc::Vector<BodyProductionSite> productionSites;
  zc::Maybe<checked::CheckedFactsInvariantRejected> failure;
  uint32_t schemaPreorder = 0;
  // Pre-compute return value nodes whose enclosing function returns an erasable
  // dyn existential. The visitor below adds a Coercion requirement for each
  // such node (except identity returns), matching the coercion fact the body
  // checker records at the same site.
  struct ReturnValueInfo {
    ast::NodeId node;
    identity::SemanticTypeId expectedType;
  };
  zc::Vector<ReturnValueInfo> erasableReturnValues;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::ReturnStmt) return;
    const ast::NodeId value(syntax.payload.words[ast::kReturnStmtValueWord]);
    if (!tree.contains(value)) return;
    auto owner = enclosingBodyOwner(boundModule, value);
    if (owner == zc::none) return;
    auto returnType =
        functionReturnType(boundModule, buildInput.identities, buildInput.semanticTypes,
                           ZC_ASSERT_NONNULL(owner), buildInput.importedSignatures);
    if (returnType == zc::none) return;
    if (erasableExistentialType(buildInput.semanticTypes, ZC_ASSERT_NONNULL(returnType)) ==
        zc::none) {
      return;
    }
    erasableReturnValues.add(ReturnValueInfo{value, ZC_ASSERT_NONNULL(returnType)});
  });
  // Collect IdentExpr nodes that are the base of a qualified member access
  // (`Color` in `Color::Red`). These are type-namespace references resolved by
  // the binder, not value references; the body checker must not classify them
  // as IdentifierReference production sites or require NodeType facts for them.
  zc::Vector<ast::NodeId> qualifiedMemberBases;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::MemberExpression) return;
    if (static_cast<ast::MemberAccessKind>(
            syntax.payload.words[ast::kMemberExpressionAccessWord]) !=
        ast::MemberAccessKind::Qualified) {
      return;
    }
    const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
    if (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr) {
      qualifiedMemberBases.add(object);
    }
  });
  // Collect discriminant expression nodes of enum variants with explicit
  // discriminants (`Red = 10`). These are part of the variant signature, not
  // the function body; the signature facts builder encodes them in the variant
  // signature. The body checker must not produce node-type or literal facts
  // for them, since the HIR count equations only cover function bodies and
  // value-declaration initializers.
  zc::Vector<ast::NodeId> enumDiscriminantNodes;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::UnitVariant) {
      const ast::NodeId discriminant(syntax.payload.words[ast::kUnitVariantDiscriminantWord]);
      if (tree.contains(discriminant)) { enumDiscriminantNodes.add(discriminant); }
    } else if (syntax.kind == ast::SyntaxKind::TupleVariant) {
      const ast::NodeId discriminant(syntax.payload.words[ast::kTupleVariantDiscriminantWord]);
      if (tree.contains(discriminant)) { enumDiscriminantNodes.add(discriminant); }
    }
  });
  // Collect callee MemberExpression nodes of enum tuple-variant construction
  // calls (`Result::Ok(41)`). The constructor callee is a type-namespace
  // reference resolved by the binder, not a value reference; the body checker
  // must not classify it as an EnumVariantValue production site or require
  // Literal/Member/Place facts for it. The CallExpression itself is classified
  // as EnumVariantConstruction and carries only a NodeType requirement. A unit
  // variant is a value, not a callable, so only TupleVariant definitions admit
  // the construction shape and a call on a unit variant keeps its existing
  // ConcreteMethodCall rejection.
  zc::Vector<ast::NodeId> constructionCallees;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::CallExpression) return;
    const ast::NodeId callee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
    if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
      return;
    }
    const auto& member = tree.node(callee);
    if (static_cast<ast::MemberAccessKind>(
            member.payload.words[ast::kMemberExpressionAccessWord]) !=
        ast::MemberAccessKind::Qualified) {
      return;
    }
    const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
    if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) { return; }
    const auto baseDefinition = resolvedDefinition(boundModule.bindings(), object);
    if (baseDefinition == zc::none) return;
    const auto enumDefId = ZC_ASSERT_NONNULL(baseDefinition);
    bool baseIsEnum = false;
    for (const auto& definition : boundModule.definitions().definitions()) {
      if (definition.definition == enumDefId) {
        baseIsEnum = definition.record.kind() == identity::DefinitionKind::Enum;
        break;
      }
    }
    if (!baseIsEnum) return;
    const auto propertyName =
        tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
    for (const auto& definition : boundModule.definitions().definitions()) {
      if (definition.record.kind() != identity::DefinitionKind::EnumVariant ||
          definition.record.name() != propertyName) {
        continue;
      }
      if (tree.contains(definition.node) &&
          tree.node(definition.node).kind == ast::SyntaxKind::TupleVariant) {
        constructionCallees.add(callee);
      }
      break;
    }
  });
  // Collect Deref nodes that are the direct operand of a Ref/RefMut unary
  // expression (the `*p` inside `&*p`).  The ReferenceReborrow production
  // handles the outer node and produces no UnsafeOperation fact on the inner
  // deref, so the operator-requirement pass must not register one for it.
  zc::Vector<ast::NodeId> reborrowDereferences;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::UnaryExpression) return;
    const auto op =
        static_cast<ast::UnaryOperatorKind>(syntax.payload.words[ast::kUnaryExpressionOpWord]);
    if (op != ast::UnaryOperatorKind::Ref && op != ast::UnaryOperatorKind::RefMut) return;
    const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
    if (!tree.contains(operand)) return;
    const auto& inner = tree.node(operand);
    if (inner.kind != ast::SyntaxKind::UnaryExpression) return;
    if (static_cast<ast::UnaryOperatorKind>(inner.payload.words[ast::kUnaryExpressionOpWord]) ==
        ast::UnaryOperatorKind::Deref) {
      reborrowDereferences.add(operand);
    }
  });
  // Collect for-in collection nodes: an ArrayLiteral that is the collection
  // of a ForInStatement has no declared type and needs no NodeType fact; the
  // for-in binding's type is resolved from the first element's NodeType fact.
  zc::Vector<ast::NodeId> forInCollections;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::ForInStatement) {
      const ast::NodeId collection(syntax.payload.words[ast::kForInStatementExpressionWord]);
      if (tree.contains(collection)) { forInCollections.add(collection); }
    }
  });
  // Collect every node inside a struct or class field's default-value
  // expression. A field default belongs to the field signature, not to any
  // executable body: `FieldDecl` owns no body, so nothing downstream claims a
  // checked fact on its initializer, and the pre-pass has no owner to attach a
  // recovery ledger to when a shape does not build. Producing facts there only
  // gives the inventory a shape it cannot lower, which surfaced as a
  // missing-fact invariant for `a: i32 = 1 + 2` or `v: [i32; 2] = [1, 2]`.
  zc::Vector<ast::NodeId> fieldInitializerNodes;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::FieldDecl) { return; }
    const ast::NodeId initializer(syntax.payload.words[ast::kFieldDeclInitWord]);
    if (!tree.contains(initializer)) { return; }
    ast::visitTreePreOrder(tree, initializer, [&](ast::NodeId node, const ast::Node&) {
      fieldInitializerNodes.add(node);
    });
  });
  // Collect every node inside an attribute subtree (`#[...]`). Attribute
  // arguments are a closed declarative vocabulary, not executable code: the
  // binder does not resolve their identifiers and no downstream producer claims
  // checked facts for them. Registering requirements on keyword arguments such
  // as the `role = task_spawn` assignment would surface as a missing-fact
  // invariant, so the whole subtree is excluded like a field initializer.
  zc::Vector<ast::NodeId> attributeSubtreeNodes;
  ast::visitTreePreOrder(
      tree, tree.root(), [&](ast::NodeId attributeNode, const ast::Node& syntax) {
        if (syntax.kind != ast::SyntaxKind::Attribute) { return; }
        ast::visitTreePreOrder(tree, attributeNode, [&](ast::NodeId node, const ast::Node&) {
          attributeSubtreeNodes.add(node);
        });
      });
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (failure != zc::none) return;
    const uint32_t ordinal = schemaPreorder++;
    if (syntax.kind == ast::SyntaxKind::Unknown) {
      failure = rejectInvariant(signature::CheckerInvariantKind::InvalidFact, boundModule.module(),
                                ordinal, zc::none, node);
      return;
    }
    // The ordinal above must still advance for a skipped node: the checked-node
    // key of every later node is derived from this dense preorder range.
    for (const auto fieldInitializer : fieldInitializerNodes) {
      if (fieldInitializer == node) { return; }
    }
    for (const auto attributeNode : attributeSubtreeNodes) {
      if (attributeNode == node) { return; }
    }
    // EnumPattern nodes inside match arms are skipped by the bodyNode check
    // below (match-arm patterns are covered by the arm's exhaustiveness fact),
    // but the exhaustiveness loop produces NodeType and Literal facts on them
    // so the HIR builder can synthesize `scrutinee == discriminant`. Add the
    // requirements here, before the skip, so the count gate admits the facts.
    if (syntax.kind == ast::SyntaxKind::EnumPattern && isMatchArmPattern(tree, node)) {
      auto span = parsedModule.spanFor(syntax.range);
      if (span == zc::none) {
        failure = rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                  boundModule.module(), ordinal, zc::none, node);
        return;
      }
      checked::CheckedNodeKey enumKey{static_cast<uint32_t>(syntax.kind), ordinal,
                                      ZC_ASSERT_NONNULL(span).clone()};
      addNodeRequirement(nodeRequirements, CheckedFactGroup::NodeType, node, enumKey);
      addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, enumKey);
      return;
    }
    // IdentifierPattern nodes inside tuple-variant EnumPattern arms carry a
    // NodeType fact (the variant payload type) produced by the exhaustiveness
    // pass so the body checker resolves the binding's type when the arm body
    // references it. Add the requirement before the bodyNode skip.
    if (syntax.kind == ast::SyntaxKind::IdentifierPattern && isMatchArmPattern(tree, node)) {
      auto span = parsedModule.spanFor(syntax.range);
      if (span == zc::none) {
        failure = rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                  boundModule.module(), ordinal, zc::none, node);
        return;
      }
      checked::CheckedNodeKey bindingKey{static_cast<uint32_t>(syntax.kind), ordinal,
                                         ZC_ASSERT_NONNULL(span).clone()};
      addNodeRequirement(nodeRequirements, CheckedFactGroup::NodeType, node, bindingKey);
      return;
    }
    const bool bodyNode = (isExpression(syntax.kind) || isPattern(syntax.kind) ||
                           syntax.kind == ast::SyntaxKind::MatchStmt ||
                           syntax.kind == ast::SyntaxKind::SuspendStatement) &&
                          !(isPattern(syntax.kind) && isMatchArmPattern(tree, node));
    if (!bodyNode) return;
    // A for-in collection ArrayLiteral has no declared type and needs no
    // production site; its element types are produced by the scalar-literal
    // pre-pass and the for-in binding's type is resolved from the first
    // element's NodeType fact.
    if (syntax.kind == ast::SyntaxKind::ArrayLiteral) {
      bool isForInCollection = false;
      for (const auto collection : forInCollections) {
        if (collection == node) {
          isForInCollection = true;
          break;
        }
      }
      if (isForInCollection) return;
    }
    // Skip enum variant discriminant expressions; they belong to the variant
    // signature, not the body.
    for (const auto discriminant : enumDiscriminantNodes) {
      if (discriminant == node) return;
    }
    // Skip the base identifier of a qualified member access; it is a
    // type-namespace reference, not a value production site, and needs no
    // NodeType fact or production site.
    if (syntax.kind == ast::SyntaxKind::IdentExpr) {
      for (const auto base : qualifiedMemberBases) {
        if (base == node) return;
      }
    }
    // Skip the constructor-callee MemberExpression of an enum tuple-variant
    // construction call; it is a type-namespace reference, not a value
    // production site, and needs no NodeType/Literal/Member/Place fact.
    for (const auto callee : constructionCallees) {
      if (callee == node) return;
    }
    auto span = parsedModule.spanFor(syntax.range);
    if (span == zc::none) {
      failure = rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch,
                                boundModule.module(), ordinal, zc::none, node);
      return;
    }
    ZC_IF_SOME(sourceSpan, span) {
      checked::CheckedNodeKey key{static_cast<uint32_t>(syntax.kind), ordinal, sourceSpan.clone()};
      // RFC 0060 R2: an admitted keyword spawn (`spawn f(a)`) is owned by the
      // dedicated task fact path rather than the generic production-site flow.
      // Record its NodeType and Spawn requirements and skip the production site
      // so it cannot drain as an unsupported construct. The inner call and its
      // operands are still traversed and admitted through their own nodes.
      if (callFormSpawnInnerCall(tree, node) != zc::none) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::NodeType, node, key);
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Spawn, node, key);
        return;
      }
      if (isExpression(syntax.kind)) {
        // A for-in collection ArrayLiteral has no declared type; its element
        // types are produced by the scalar-literal pre-pass and the for-in
        // binding's type is resolved from the first element's NodeType fact.
        bool isForInCollection = false;
        for (const auto collection : forInCollections) {
          if (collection == node) {
            isForInCollection = true;
            break;
          }
        }
        if (!isForInCollection) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::NodeType, node, key);
        }
      }
      // A bare identifier initializer whose annotation is an erasable dyn
      // existential drives a concrete-to-dyn coercion, except when the source
      // already has that exact existential type: a dyn-to-dyn identity copy
      // needs no DynErase. The identity test statically mirrors the producer's
      // identifier type resolution so this requirement and the produced
      // coercion fact always agree (a mismatch either way fails the count gate).
      if (syntax.kind == ast::SyntaxKind::IdentExpr) {
        auto declaredType = ownerLocalInitializerDeclaredType(boundModule, buildInput.identities,
                                                              buildInput.semanticTypes, node,
                                                              buildInput.importedSignatures);
        ZC_IF_SOME(declared, declaredType) {
          if (erasableExistentialType(buildInput.semanticTypes, declared) != zc::none &&
              !isIdentityExistentialInitializer(boundModule, buildInput.identities,
                                                buildInput.semanticTypes, node, declared, 0,
                                                buildInput.importedSignatures)) {
            addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
          }
        }
      }
      // A struct literal initializer whose annotation is an erasable dyn
      // existential drives a concrete-to-dyn coercion. The literal always
      // carries a concrete nominal type, so no identity-existential test is
      // needed (unlike the identifier-reference path).
      if (syntax.kind == ast::SyntaxKind::StructLiteralExpr ||
          syntax.kind == ast::SyntaxKind::ObjectLiteralExpr ||
          syntax.kind == ast::SyntaxKind::NewExpression) {
        auto declaredType = ownerLocalInitializerDeclaredType(boundModule, buildInput.identities,
                                                              buildInput.semanticTypes, node,
                                                              buildInput.importedSignatures);
        ZC_IF_SOME(declared, declaredType) {
          if (erasableExistentialType(buildInput.semanticTypes, declared) != zc::none) {
            addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
          }
        }
      }
      // A return expression whose enclosing function returns an erasable dyn
      // existential drives a concrete-to-dyn coercion, except when the return
      // expression already carries that exact existential type: a dyn-to-dyn
      // identity return needs no DynErase. The identity test statically
      // mirrors the producer's return type resolution so this requirement and
      // the produced coercion fact always agree.
      for (const auto& info : erasableReturnValues) {
        if (info.node != node) continue;
        if (!isIdentityExistentialReturn(boundModule, buildInput.identities,
                                         buildInput.semanticTypes, node, info.expectedType, 0,
                                         buildInput.importedSignatures)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
        }
        break;
      }
      if (isScalarLiteral(syntax.kind)) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
      } else if (syntax.kind == ast::SyntaxKind::ArrayLiteral ||
                 syntax.kind == ast::SyntaxKind::TupleLiteral ||
                 syntax.kind == ast::SyntaxKind::ObjectLiteralExpr ||
                 syntax.kind == ast::SyntaxKind::StructLiteralExpr ||
                 syntax.kind == ast::SyntaxKind::NewExpression) {
        // A for-in collection ArrayLiteral has no declared type and needs no
        // Aggregate fact; its element types are produced by the scalar-literal
        // pre-pass.
        bool isForInCollection = false;
        for (const auto collection : forInCollections) {
          if (collection == node) {
            isForInCollection = true;
            break;
          }
        }
        if (!isForInCollection) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Aggregate, node, key);
        }
      } else if (syntax.kind == ast::SyntaxKind::CastExpression) {
        // A float-to-int cast fold emits a Literal fact, not a Cast fact, so it
        // needs only a Literal requirement and skips the Cast requirement.
        if (isFloatToIntLiteralCastSite(tree, node)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
        } else {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Cast, node, key);
        }
      } else if (syntax.kind == ast::SyntaxKind::CallExpression ||
                 syntax.kind == ast::SyntaxKind::ImportCallExpression) {
        bool isConstruction = false;
        if (syntax.kind == ast::SyntaxKind::CallExpression) {
          const ast::NodeId callCallee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
          for (const auto callee : constructionCallees) {
            if (callee == callCallee) {
              isConstruction = true;
              break;
            }
          }
        }
        if (isConstruction) {
          // An enum tuple-variant construction (`Result::Ok(41)`) produces a
          // discriminant Literal fact and an Aggregate fact alongside its
          // NodeType fact; the constructor call has no Call fact because no
          // callable is invoked.
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Aggregate, node, key);
        } else {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Call, node, key);
          // RFC 0066 G3: a call whose callee publishes a task intrinsic role
          // additionally requires its node-keyed Spawn/Join fact.
          if (buildInput.signatureFacts != nullptr &&
              syntax.kind == ast::SyntaxKind::CallExpression) {
            const ast::NodeId callCallee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
            const auto callee = resolvedDefinition(boundModule.bindings(), callCallee);
            if (callee != zc::none) {
              const auto role =
                  callableIntrinsicRole(*buildInput.signatureFacts, ZC_ASSERT_NONNULL(callee));
              if (role != zc::none) {
                if (ZC_ASSERT_NONNULL(role) == ast::CoreIntrinsicRole::TaskSpawn) {
                  addNodeRequirement(nodeRequirements, CheckedFactGroup::Spawn, node, key);
                } else if (ZC_ASSERT_NONNULL(role) == ast::CoreIntrinsicRole::TaskJoin) {
                  addNodeRequirement(nodeRequirements, CheckedFactGroup::Join, node, key);
                }
              }
            }
            // RFC 0060 R2 W6: the method-form task join
            // (`let answer = handle.join();`) has no intrinsic role in this
            // module; the Task nominal and its Move-self join arrive through
            // the imported-signature view. Publish the Join requirement the
            // body checker's method-form TaskJoinFact satisfies.
            if (inventoryTaskJoinReceiver(buildInput, node) != zc::none) {
              addNodeRequirement(nodeRequirements, CheckedFactGroup::Join, node, key);
            }
          }
        }
      } else if (syntax.kind == ast::SyntaxKind::MemberExpression) {
        // A qualified enum variant access (`Color::Red`) lowers to an integer
        // constant; it needs a Literal requirement, not Member/Place.
        const auto accessKind = static_cast<ast::MemberAccessKind>(
            syntax.payload.words[ast::kMemberExpressionAccessWord]);
        bool isEnumVariant = false;
        if (accessKind == ast::MemberAccessKind::Qualified) {
          const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
          if (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr) {
            const auto baseDefinition = resolvedDefinition(boundModule.bindings(), object);
            if (baseDefinition != zc::none) {
              // The enum may be defined by another module: its kind is an
              // identity fact owned by the session, not a local declaration.
              ZC_IF_SOME(record,
                         buildInput.identities.definition(ZC_ASSERT_NONNULL(baseDefinition))) {
                isEnumVariant = record.record().kind() == identity::DefinitionKind::Enum;
              }
            }
          }
        }
        if (isEnumVariant || isStringLengthFoldSite(boundModule, tree, node) ||
            isArrayLengthFoldSite(boundModule, tree, node)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
          if (isEnumVariant) {
            // A qualified enum variant access used as an initializer whose
            // annotation is an erasable dyn existential drives a
            // concrete-to-dyn coercion, mirroring the struct-literal path so
            // `let c: dyn RedCheck = Color::Red;` records both the literal and
            // the erase.
            auto declaredType = ownerLocalInitializerDeclaredType(
                boundModule, buildInput.identities, buildInput.semanticTypes, node,
                buildInput.importedSignatures);
            ZC_IF_SOME(declared, declaredType) {
              if (erasableExistentialType(buildInput.semanticTypes, declared) != zc::none) {
                addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
              }
            }
          }
        } else {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Member, node, key);
          if (!isMethodCallCallee(tree, node)) {
            addNodeRequirement(nodeRequirements, CheckedFactGroup::Place, node, key);
          }
        }
      } else if (syntax.kind == ast::SyntaxKind::IndexExpression) {
        if (isArrayIndexFoldSite(boundModule, tree, node)) {
          // A constant-index read on an array-literal-initialized local folds
          // to the selected element at compile time; it needs only a Literal
          // requirement, mirroring the string-length fold.
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
        } else {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Call, node, key);
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Place, node, key);
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Index, node, key);
          addNodeRequirement(nodeRequirements, CheckedFactGroup::MarkerObligation, node, key);
        }
      } else if (isPattern(syntax.kind) && !((syntax.kind == ast::SyntaxKind::IdentifierPattern ||
                                              syntax.kind == ast::SyntaxKind::TuplePattern) &&
                                             isOwnerLocalPattern(boundModule, node))) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Pattern, node, key);
      } else if (syntax.kind == ast::SyntaxKind::MatchStmt) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Exhaustiveness, node, key);
      } else if (syntax.kind == ast::SyntaxKind::SuspendStatement) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::ObservedOperation, node, key);
      } else if (syntax.kind == ast::SyntaxKind::NullCoalesceExpr) {
        const OperatorKind operation(PrimitiveOperation::NullCoalesce);
        if (operation.variant().is<PrimitiveOperation>()) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Call, node, key);
        }
      } else if (syntax.kind == ast::SyntaxKind::UnaryExpression ||
                 syntax.kind == ast::SyntaxKind::BinaryExpr ||
                 syntax.kind == ast::SyntaxKind::PostfixExpression ||
                 syntax.kind == ast::SyntaxKind::AssignmentExpr) {
        // A folded binary emits a Literal fact, not a Call fact, so it needs
        // only a Literal requirement and skips the operator requirement. This
        // covers the string-concat fold and the integer-literal arithmetic
        // fold; both compute the constant at compile time.
        if (syntax.kind == ast::SyntaxKind::BinaryExpr &&
            (isStringConcatFoldSite(tree, node) ||
             (isLiteralArithmeticFoldSite(tree, node) &&
              !isAnnotatedOwnerLocalInitializer(boundModule, node)))) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
        } else if (syntax.kind == ast::SyntaxKind::UnaryExpression &&
                   isLiteralUnaryFoldSite(tree, node)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Literal, node, key);
        } else if (syntax.kind == ast::SyntaxKind::UnaryExpression &&
                   static_cast<ast::UnaryOperatorKind>(
                       syntax.payload.words[ast::kUnaryExpressionOpWord]) ==
                       ast::UnaryOperatorKind::Deref) {
          // A deref inside a reborrow (`&*p`) is handled by the
          // ReferenceReborrow production on the outer node, which produces no
          // UnsafeOperation fact.  Skip the operator requirement so the count
          // gate does not demand a fact that will never arrive.
          bool isReborrowDeref = false;
          for (const auto reborrow : reborrowDereferences) {
            if (reborrow == node) {
              isReborrowDeref = true;
              break;
            }
          }
          if (!isReborrowDeref && !addOperatorRequirements(syntax, node, key, nodeRequirements)) {
            failure =
                rejectInvariant(signature::CheckerInvariantKind::InvalidFact, boundModule.module(),
                                ordinal, zc::none, node, sourceSpan.clone());
            return;
          }
        } else if (!addOperatorRequirements(syntax, node, key, nodeRequirements)) {
          failure =
              rejectInvariant(signature::CheckerInvariantKind::InvalidFact, boundModule.module(),
                              ordinal, zc::none, node, sourceSpan.clone());
          return;
        }
      }
      BodyProductionKind production = BodyProductionKind::Unsupported;
      switch (syntax.kind) {
        case ast::SyntaxKind::NullLiteral:
          production = BodyProductionKind::NullLiteral;
          break;
        case ast::SyntaxKind::BoolLiteral:
          production = BodyProductionKind::BoolLiteral;
          break;
        case ast::SyntaxKind::IntLiteral:
          production = BodyProductionKind::IntLiteral;
          break;
        case ast::SyntaxKind::FloatLiteralExpr:
          production = BodyProductionKind::FloatLiteral;
          break;
        case ast::SyntaxKind::BigIntLiteral:
          production = BodyProductionKind::BigIntLiteral;
          break;
        case ast::SyntaxKind::StringLiteralExpr:
          production = BodyProductionKind::StringLiteral;
          break;
        case ast::SyntaxKind::UnitLiteral:
          production = BodyProductionKind::UnitLiteral;
          break;
        case ast::SyntaxKind::CharacterLiteralExpr:
          production = BodyProductionKind::CharacterLiteral;
          break;
        case ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr:
          production = BodyProductionKind::NoSubstitutionTemplateLiteral;
          break;
        case ast::SyntaxKind::CallExpression: {
          const ast::NodeId callCallee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
          bool isConstruction = false;
          for (const auto callee : constructionCallees) {
            if (callee == callCallee) {
              isConstruction = true;
              break;
            }
          }
          if (isConstruction) {
            production = BodyProductionKind::EnumVariantConstruction;
          } else {
            production = tree.node(callCallee).kind == ast::SyntaxKind::MemberExpression
                             ? BodyProductionKind::ConcreteMethodCall
                             : BodyProductionKind::DirectCall;
          }
          break;
        }
        case ast::SyntaxKind::IdentExpr:
          production = BodyProductionKind::IdentifierReference;
          break;
        case ast::SyntaxKind::AssignmentExpr:
          if (isSimpleLocalWrite(boundModule, node)) {
            production = BodyProductionKind::LocalWrite;
          } else if (writeRegistry.recognizes(node)) {
            // RFC 0055: a write to an immutable (let) owner local. A first
            // initialization is admitted; a re-initialization is classified as
            // a LocalWrite so the post-write loop can reject it as ZOM4024.
            production = BodyProductionKind::LocalWrite;
          } else if (isSimpleOwnerLocalFieldWrite(boundModule, node)) {
            production = BodyProductionKind::OwnerLocalFieldWrite;
          } else if (isSimpleReceiverFieldWrite(boundModule, node)) {
            production = BodyProductionKind::ReceiverFieldWrite;
          } else if (isSimpleRawPointerWrite(boundModule, node)) {
            production = BodyProductionKind::RawPointerWrite;
          } else if (isSimpleArrayElementWrite(boundModule, node)) {
            production = BodyProductionKind::ArrayElementWrite;
          }
          break;
        case ast::SyntaxKind::MemberExpression: {
          // A qualified access whose base resolves to an enum definition is an
          // enum variant value. The full variant resolution and type production
          // happen in the check loop via `enumVariantValueShape`.
          const auto& memberSyntax = tree.node(node);
          const auto accessKind = static_cast<ast::MemberAccessKind>(
              memberSyntax.payload.words[ast::kMemberExpressionAccessWord]);
          if (accessKind == ast::MemberAccessKind::Qualified) {
            const ast::NodeId object(memberSyntax.payload.words[ast::kMemberExpressionObjectWord]);
            if (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr) {
              const auto baseDefinition = resolvedDefinition(boundModule.bindings(), object);
              if (baseDefinition != zc::none) {
                // An imported enum is an enum too; its kind comes from the
                // identity authority rather than this module's declarations.
                ZC_IF_SOME(record,
                           buildInput.identities.definition(ZC_ASSERT_NONNULL(baseDefinition))) {
                  if (record.record().kind() == identity::DefinitionKind::Enum) {
                    production = BodyProductionKind::EnumVariantValue;
                  }
                }
              }
            }
          }
          if (production == BodyProductionKind::Unsupported &&
              isStringLengthFoldSite(boundModule, tree, node)) {
            // A `s.length` read on a string-literal-initialized local folds to
            // its UTF-8 byte length at compile time.
            production = BodyProductionKind::StringLengthFold;
          }
          if (production == BodyProductionKind::Unsupported &&
              isArrayLengthFoldSite(boundModule, tree, node)) {
            // An `a.length` read on an array-literal-initialized local folds to
            // the array length at compile time.
            production = BodyProductionKind::ArrayLengthFold;
          }
          if (production == BodyProductionKind::Unsupported) {
            production = isMethodCallCallee(tree, node)
                             ? BodyProductionKind::OwnerLocalMethodReference
                             : BodyProductionKind::OwnerLocalFieldReference;
          }
          break;
        }
        case ast::SyntaxKind::IndexExpression:
          if (isArrayIndexFoldSite(boundModule, tree, node)) {
            production = BodyProductionKind::ArrayIndexFold;
          } else {
            production = BodyProductionKind::ReadIndex;
          }
          break;
        case ast::SyntaxKind::StructLiteralExpr:
          production = BodyProductionKind::StructLiteral;
          break;
        case ast::SyntaxKind::ArrayLiteral:
          production = BodyProductionKind::ArrayLiteral;
          break;
        case ast::SyntaxKind::TupleLiteral:
          production = BodyProductionKind::TupleLiteral;
          break;
        case ast::SyntaxKind::BinaryExpr: {
          // A literal-vs-literal `+` on two string literals folds to the
          // concatenated string constant at compile time. This wins over the
          // primitive-binary classification below, which would otherwise claim
          // the annotated form (`let s: str = "a" + "b"`) via the
          // literal-vs-literal-annotated path and reject it with ZOM4028.
          if (isStringConcatFoldSite(tree, node)) {
            production = BodyProductionKind::StringConcatFold;
            break;
          }
          // A binary over two integer literals folds to a constant for the same
          // reason: the primitive-binary rail needs a reference operand to
          // anchor the operand type, and a literal pair has none. An annotated
          // `let` initializer is excluded because its annotation anchors the
          // operand type and that rail already produces the facts; claiming it
          // here would replace a working path. An unannotated one has no
          // anchor, so it folds here.
          if (isLiteralArithmeticFoldSite(tree, node) &&
              !isAnnotatedOwnerLocalInitializer(boundModule, node)) {
            production = BodyProductionKind::LiteralArithmeticFold;
            break;
          }
          // Admit the six relational comparisons (result bool, any position),
          // the twelve arithmetic/bitwise operators (result operand type, only
          // outside a condition), and the two logical short-circuit operators
          // (result bool, any position) where each operand is a scalar value
          // reference (a parameter or an owner local) or a scalar literal and
          // at least one operand is a reference; every other binary shape stays
          // unsupported so its existing rejection stands. A literal-vs-literal
          // binary is admitted only when it is the initializer of an annotated
          // let binding, so the annotation anchors the operand type.
          const auto operation =
              static_cast<ast::BinaryOperatorKind>(syntax.payload.words[ast::kBinaryExprOpWord]);
          const bool isComparison = scalarComparisonOperation(operation) != zc::none;
          const auto arithmeticOp = scalarArithmeticOperation(operation);
          const bool isLogical = arithmeticOp == PrimitiveOperation::LogicalAnd ||
                                 arithmeticOp == PrimitiveOperation::LogicalOr;
          const bool isArithmetic = !isComparison && arithmeticOp != zc::none && !isLogical;
          if (!isComparison && arithmeticOp == zc::none) break;
          // An arithmetic result is not bool, so it cannot drive an `if` /
          // `while` condition; it stays unsupported there and the existing
          // rejection stands. Logical operators produce bool and are admitted
          // in any position.
          if (isArithmetic && isConditionPosition(boundModule, node)) break;
          const ast::NodeId left(syntax.payload.words[ast::kBinaryExprLhsWord]);
          const ast::NodeId right(syntax.payload.words[ast::kBinaryExprRhsWord]);
          if (tree.contains(left) && tree.contains(right)) {
            const bool leftIsReference =
                tree.node(left).kind == ast::SyntaxKind::IdentExpr &&
                (resolvedCallableParameter(boundModule.bindings(), left) != zc::none ||
                 resolvedOwnerLocal(boundModule.bindings(), left) != zc::none);
            const bool rightIsReference =
                tree.node(right).kind == ast::SyntaxKind::IdentExpr &&
                (resolvedCallableParameter(boundModule.bindings(), right) != zc::none ||
                 resolvedOwnerLocal(boundModule.bindings(), right) != zc::none);
            // An operand may also be a nested primitive binary (`a + b * c`). This
            // is structural; the shape validator enforces the one-level bound and
            // the shared operand type. Both operands nested is left unsupported.
            const bool leftIsNested = tree.node(left).kind == ast::SyntaxKind::BinaryExpr;
            const bool rightIsNested = tree.node(right).kind == ast::SyntaxKind::BinaryExpr;
            // An operand may be a `this.<field>` projection read inside an
            // inherent method or an owner-local field read (`cell.value`).
            // This is structural; the shape validator resolves the enclosing
            // method, field type, and receiver mutability.
            const bool leftIsReceiverField =
                isReceiverFieldRead(tree, left) || isOwnerLocalFieldRead(tree, left);
            const bool rightIsReceiverField =
                isReceiverFieldRead(tree, right) || isOwnerLocalFieldRead(tree, right);
            const bool leftOk = leftIsReference || isScalarLiteral(tree.node(left).kind) ||
                                leftIsNested || leftIsReceiverField;
            const bool rightOk = rightIsReference || isScalarLiteral(tree.node(right).kind) ||
                                 rightIsNested || rightIsReceiverField;
            // A literal-vs-literal binary has no reference operand to anchor
            // the operand type. When the binary is the initializer of an
            // annotated let binding, the annotation supplies the closed
            // primitive type and the shape validator resolves it. When the
            // binary is a comparison in a condition position, the literal
            // NodeType facts supply the operand type.
            bool literalVsLiteralAnnotated = false;
            bool literalVsLiteralCondition = false;
            if (leftOk && rightOk && !leftIsReference && !rightIsReference && !leftIsNested &&
                !rightIsNested && !leftIsReceiverField && !rightIsReceiverField) {
              literalVsLiteralAnnotated =
                  ownerLocalInitializerDeclaredType(boundModule, buildInput.identities,
                                                    buildInput.semanticTypes, node,
                                                    buildInput.importedSignatures) != zc::none;
              if (!literalVsLiteralAnnotated && isComparison &&
                  isConditionPosition(boundModule, node)) {
                literalVsLiteralCondition = true;
              }
            }
            if (leftOk && rightOk &&
                (leftIsReference || rightIsReference || leftIsNested || rightIsNested ||
                 leftIsReceiverField || rightIsReceiverField || literalVsLiteralAnnotated ||
                 literalVsLiteralCondition)) {
              production = BodyProductionKind::PrimitiveBinaryOperation;
            }
          }
          break;
        }
        case ast::SyntaxKind::UnaryExpression: {
          const auto operation = static_cast<ast::UnaryOperatorKind>(
              syntax.payload.words[ast::kUnaryExpressionOpWord]);
          if (operation == ast::UnaryOperatorKind::Ref ||
              operation == ast::UnaryOperatorKind::RefMut) {
            const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
            if (tree.contains(operand) && tree.node(operand).kind == ast::SyntaxKind::IdentExpr &&
                resolvedOwnerLocal(boundModule.bindings(), operand) != zc::none) {
              production = BodyProductionKind::LocalBorrow;
            } else {
              production = BodyProductionKind::ReferenceReborrow;
            }
          } else if (operation == ast::UnaryOperatorKind::Deref) {
            production = BodyProductionKind::ReferenceDereference;
          } else if (operation == ast::UnaryOperatorKind::Plus ||
                     operation == ast::UnaryOperatorKind::Minus ||
                     operation == ast::UnaryOperatorKind::LogicalNot ||
                     operation == ast::UnaryOperatorKind::BitNot ||
                     operation == ast::UnaryOperatorKind::PreIncrement ||
                     operation == ast::UnaryOperatorKind::PreDecrement) {
            // Admit the primitive unary operators (`+` `-` `~` `!` `++` `--`)
            // where the operand is a scalar value reference (a parameter or an
            // owner local). A literal-only unary has no reference to anchor
            // the operand type and no place to lower, so it stays unsupported
            // and its existing rejection stands.
            const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
            if (tree.contains(operand)) {
              const bool operandIsReference =
                  tree.node(operand).kind == ast::SyntaxKind::IdentExpr &&
                  (resolvedCallableParameter(boundModule.bindings(), operand) != zc::none ||
                   resolvedOwnerLocal(boundModule.bindings(), operand) != zc::none);
              if (operandIsReference) {
                production = BodyProductionKind::PrimitiveUnaryOperation;
              } else if (isLiteralUnaryFoldSite(tree, node)) {
                production = BodyProductionKind::LiteralUnaryFold;
              }
            }
          }
          break;
        }
        case ast::SyntaxKind::PostfixExpression: {
          const auto operation = static_cast<ast::PostfixOperatorKind>(
              syntax.payload.words[ast::kPostfixExpressionOpWord]);
          if (operation == ast::PostfixOperatorKind::ErrorPropagate ||
              operation == ast::PostfixOperatorKind::ErrorUnwrap) {
            production = BodyProductionKind::ErrorOperator;
          } else if (operation == ast::PostfixOperatorKind::Increment ||
                     operation == ast::PostfixOperatorKind::Decrement) {
            // Admit postfix increment/decrement on a mutable owner local or a
            // callable parameter reference. The HIR builder desugars the write
            // to `x = x + 1` (or `x = x - 1`), reusing the binary-write path.
            // The operand type is verified at consumption time: a non-numeric
            // operand is a type error (ZOM4031); a numeric parameter that the
            // HIR builder cannot write yet stays a capability-gap drain.
            const ast::NodeId operand(syntax.payload.words[ast::kPostfixExpressionOperandWord]);
            if (tree.contains(operand) && tree.node(operand).kind == ast::SyntaxKind::IdentExpr &&
                (isMutableOwnerLocal(boundModule, operand) ||
                 resolvedCallableParameter(boundModule.bindings(), operand) != zc::none)) {
              production = BodyProductionKind::PostfixIncrement;
            }
          }
          break;
        }
        case ast::SyntaxKind::UnsafeBlockExpr:
          production = BodyProductionKind::UnsafeBlock;
          break;
        case ast::SyntaxKind::ScopeExpression:
          production = BodyProductionKind::ScopeValue;
          break;
        case ast::SyntaxKind::CastExpression: {
          // Admit an integer `as` cast whose inner expression is a scalar
          // literal or an integer-typed value reference (a parameter or an
          // owner local) and whose target type resolves to a closed integer
          // primitive. A float-literal inner folds to an integer literal at
          // compile time (FloatToIntCastFold). Every other cast shape stays
          // unsupported so its existing rejection stands.
          const ast::NodeId castExpr(syntax.payload.words[ast::kCastExpressionExprWord]);
          const ast::NodeId castTy(syntax.payload.words[ast::kCastExpressionTyWord]);
          if (tree.contains(castExpr) && tree.contains(castTy)) {
            auto targetType =
                probeSourceType(boundModule, buildInput.identities, buildInput.semanticTypes,
                                castTy, buildInput.importedSignatures);
            if (targetType != zc::none &&
                integerPrimitiveKind(buildInput.semanticTypes, ZC_ASSERT_NONNULL(targetType)) !=
                    zc::none) {
              if (isFloatToIntLiteralCastSite(tree, node)) {
                production = BodyProductionKind::FloatToIntCastFold;
              } else if (isScalarLiteral(tree.node(castExpr).kind)) {
                production = BodyProductionKind::IntegerCast;
              } else if (tree.node(castExpr).kind == ast::SyntaxKind::IdentExpr &&
                         (resolvedCallableParameter(boundModule.bindings(), castExpr) != zc::none ||
                          resolvedOwnerLocal(boundModule.bindings(), castExpr) != zc::none)) {
                // An integer-typed reference inner is classified structurally
                // here; the cast production pass validates its resolved source
                // type and the conversion kind.
                production = BodyProductionKind::IntegerCast;
              }
            }
          }
          break;
        }
        case ast::SyntaxKind::ConditionalExpr: {
          // Admit a ternary conditional expression whose condition is a scalar
          // bool literal or reference (parameter or owner local) and whose
          // branches are scalar literals of the same type. Every other ternary
          // shape stays unsupported so its existing rejection stands.
          const ast::NodeId condNode(syntax.payload.words[ast::kConditionalExprCondWord]);
          const ast::NodeId thenNode(syntax.payload.words[ast::kConditionalExprThenExprWord]);
          const ast::NodeId elseNode(syntax.payload.words[ast::kConditionalExprElseExprWord]);
          if (!tree.contains(condNode) || !tree.contains(thenNode) || !tree.contains(elseNode)) {
            break;
          }
          const auto& condSyntax = tree.node(condNode);
          const auto& thenSyntax = tree.node(thenNode);
          const auto& elseSyntax = tree.node(elseNode);
          if (condSyntax.kind != ast::SyntaxKind::IdentExpr &&
              condSyntax.kind != ast::SyntaxKind::BoolLiteral) {
            break;
          }
          if (!isScalarLiteral(thenSyntax.kind) || !isScalarLiteral(elseSyntax.kind)) { break; }
          production = BodyProductionKind::ConditionalExpression;
          break;
        }
        case ast::SyntaxKind::MatchExpr: {
          // Admit a boolean match expression whose scrutinee is a bool
          // literal or reference and whose two literal arms carry bool
          // patterns (true/false) and scalar-literal bodies. An optional
          // third default (wildcard) arm is semantically unreachable for
          // bool and is dropped during HIR shape normalization. The HIR
          // shape layer normalizes this to the ternary conditional-select
          // path. Every other match-expr shape stays unsupported so its
          // existing rejection stands.
          const ast::NodeId scrutinee(syntax.payload.words[ast::kMatchExprScrutineeWord]);
          const ast::NodeList arms{syntax.payload.words[ast::kMatchExprArmsFirstWord],
                                   syntax.payload.words[ast::kMatchExprArmsSizeWord]};
          if (!tree.contains(scrutinee) || !tree.contains(arms) ||
              (arms.size != 2 && arms.size != 3)) {
            break;
          }
          const auto& scrutineeSyntax = tree.node(scrutinee);
          if (scrutineeSyntax.kind != ast::SyntaxKind::IdentExpr &&
              scrutineeSyntax.kind != ast::SyntaxKind::BoolLiteral) {
            break;
          }
          if (arms.size == 3) {
            const ast::NodeId defaultArmId = tree.list(arms)[2];
            if (!tree.contains(defaultArmId) ||
                tree.node(defaultArmId).kind != ast::SyntaxKind::MatchArmExpr) {
              break;
            }
            const auto& defaultArm = tree.node(defaultArmId);
            const ast::NodeId defaultGuard(defaultArm.payload.words[ast::kMatchArmExprGuardWord]);
            if (tree.contains(defaultGuard)) break;
            const ast::NodeId defaultPattern(
                defaultArm.payload.words[ast::kMatchArmExprPatternWord]);
            if (!tree.contains(defaultPattern) ||
                tree.node(defaultPattern).kind != ast::SyntaxKind::WildcardPattern) {
              break;
            }
            const ast::NodeId defaultBody(defaultArm.payload.words[ast::kMatchArmExprBodyWord]);
            if (!tree.contains(defaultBody) || !isScalarLiteral(tree.node(defaultBody).kind)) {
              break;
            }
          }
          bool sawTrue = false;
          bool sawFalse = false;
          bool armsAdmitted = true;
          for (size_t index = 0; index < 2; ++index) {
            const ast::NodeId armId = tree.list(arms)[index];
            if (!tree.contains(armId) || tree.node(armId).kind != ast::SyntaxKind::MatchArmExpr) {
              armsAdmitted = false;
              break;
            }
            const auto& arm = tree.node(armId);
            const ast::NodeId guard(arm.payload.words[ast::kMatchArmExprGuardWord]);
            if (tree.contains(guard)) {
              armsAdmitted = false;
              break;
            }
            const ast::NodeId pattern(arm.payload.words[ast::kMatchArmExprPatternWord]);
            if (!tree.contains(pattern) ||
                tree.node(pattern).kind != ast::SyntaxKind::LiteralPattern) {
              armsAdmitted = false;
              break;
            }
            const ast::NodeId literal(
                tree.node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
            if (!tree.contains(literal) ||
                tree.node(literal).kind != ast::SyntaxKind::BoolLiteral) {
              armsAdmitted = false;
              break;
            }
            if (tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0) {
              sawTrue = true;
            } else {
              sawFalse = true;
            }
            const ast::NodeId body(arm.payload.words[ast::kMatchArmExprBodyWord]);
            if (!tree.contains(body) || !isScalarLiteral(tree.node(body).kind)) {
              armsAdmitted = false;
              break;
            }
          }
          if (armsAdmitted && sawTrue && sawFalse) {
            production = BodyProductionKind::MatchExpression;
          }
          break;
        }
        case ast::SyntaxKind::LambdaExpression:
        case ast::SyntaxKind::FunctionExpression:
          // RFC 0057 slice 1: a fully annotated, non-raising, non-generic,
          // zero-capture closure literal produces its structural function
          // type. Both closure spellings (the paren-arrow lambda and the
          // `fn` function expression) bind as DefinitionKind::Closure. The
          // shape validator rejects every other closure so it keeps the
          // existing capability drain at the literal.
          production = BodyProductionKind::ClosureValue;
          break;
        default:
          break;
      }
      CheckedFactGroup primary = CheckedFactGroup::NodeType;
      if (isPattern(syntax.kind)) primary = CheckedFactGroup::Pattern;
      if (syntax.kind == ast::SyntaxKind::MatchStmt) primary = CheckedFactGroup::Exhaustiveness;
      if (syntax.kind == ast::SyntaxKind::SuspendStatement) {
        primary = CheckedFactGroup::ObservedOperation;
      }
      productionSites.add(BodyProductionSite{node, cloneNodeKey(key), primary, production});
    }
  });
  ZC_IF_SOME(rejection, failure) { return zc::mv(rejection); }

  for (const auto& definition : boundModule.bindings().definitions()) {
    switch (definition.kind) {
      case identity::DefinitionKind::Parameter:
      case identity::DefinitionKind::Constant:
      case identity::DefinitionKind::Static:
      case identity::DefinitionKind::Local:
      case identity::DefinitionKind::PatternBinding:
      case identity::DefinitionKind::Closure:
        definitionRequirements.add(checked::DefinitionFactRequirement{
            CheckedFactGroup::DefinitionType, definition.identity});
        if (definition.kind == identity::DefinitionKind::Constant) {
          definitionRequirements.add(
              checked::DefinitionFactRequirement{CheckedFactGroup::Constant, definition.identity});
        }
        break;
      default:
        break;
    }
  }
  for (const auto& closure : boundModule.bindings().closureFreeVariables()) {
    for (const auto& variable : closure.variables) {
      checked::CaptureKey key{closure.closure.clone(), variable.target.clone()};
      if (!hasCapture(captureRequirements.asPtr(), key)) {
        captureRequirements.add(checked::CaptureFactRequirement{zc::mv(key)});
      }
    }
  }
  for (const auto& closure : boundModule.bindings().explicitClosureCaptures()) {
    for (const auto& capture : closure.captures) {
      checked::CaptureKey key{closure.closure.clone(), capture.target.clone()};
      if (!hasCapture(captureRequirements.asPtr(), key)) {
        captureRequirements.add(checked::CaptureFactRequirement{zc::mv(key)});
      }
    }
  }

  return VerifiedBodyFactRequirementInventory(zc::heap<VerifiedBodyFactRequirementInventory::Impl>(
      boundModule.semanticContext(), boundModule.module(), parsedModule.contentDigest(),
      parsedModule.receipt(), zc::mv(coverage), zc::mv(nodeRequirements),
      zc::mv(definitionRequirements), zc::mv(captureRequirements), zc::mv(productionSites)));
}

struct BodyChecker::Impl final {};

BodyChecker::BodyChecker() : impl(zc::heap<Impl>()) {}
BodyChecker::~BodyChecker() noexcept(false) = default;

BodyCheckingResult BodyChecker::check(const BodyCheckingInput& input,
                                      const identity::RegistryBrandIssuer& factStoreBrands) {
  const auto context = input.boundModule.semanticContext();
  const auto module = input.boundModule.module();
  const auto& parsedModule = input.boundModule.parsedModule();
  if (!context.isValid() || input.signatureFacts.semanticContext() != context ||
      input.importedSignatures.semanticContext() != context ||
      input.coherence.semanticContext() != context ||
      input.identities.semanticContext() != context || input.semanticTypes.context() != context ||
      input.requirements.semanticContext() != context || input.signatureFacts.module() != module ||
      input.importedSignatures.requester() != module || input.requirements.module() != module ||
      input.boundModule.bindingSurface().revision().digest() !=
          input.signatureFacts.bindingSurfaceRevision().digest() ||
      input.boundModule.semanticFingerprint().digest() !=
          input.signatureFacts.contextFingerprint().digest() ||
      input.boundModule.semanticFingerprint().digest() !=
          input.importedSignatures.contextFingerprint().digest() ||
      input.boundModule.semanticFingerprint().digest() !=
          input.coherence.contextFingerprint().digest() ||
      parsedModule.contentDigest() != input.signatureFacts.sourceContentDigest() ||
      parsedModule.contentDigest() != input.requirements.sourceContentDigest() ||
      parsedModule.receipt().digest() != input.signatureFacts.parsedModuleReceipt().digest() ||
      parsedModule.receipt().digest() != input.requirements.parsedModuleReceipt().digest() ||
      !hasCompleteFamilyCoverage(input.requirements.familyCoverage())) {
    return rejectInvariant(signature::CheckerInvariantKind::InputReceiptMismatch, module, 0);
  }

  struct LocalAnnotation final {
    ast::NodeId declarator;
    identity::SemanticTypeId type;
  };
  zc::Vector<LocalAnnotation> annotations;
  zc::Vector<signature::SignatureSourceFailureRef> annotationFailures;
  const auto& annotationTree = input.boundModule.tree();
  zc::Maybe<ast::NodeId> unresolvedAnnotation;
  const auto checkAnnotations = [&](auto&& visit, ast::NodeId node, bool inBlock) -> void {
    const auto& syntax = annotationTree.node(node);
    inBlock |= syntax.kind == ast::SyntaxKind::BlockStmt;
    if (inBlock && syntax.kind == ast::SyntaxKind::VariableDeclarator) {
      const ast::NodeId typeSyntax(syntax.payload.words[ast::kVariableDeclaratorTyWord]);
      if (annotationTree.contains(typeSyntax)) {
        auto resolved =
            signature::resolveSourceType(input.boundModule, input.identities, input.semanticTypes,
                                         typeSyntax, &input.importedSignatures);
        if (resolved.type != zc::none) {
          annotations.add(LocalAnnotation{node, ZC_ASSERT_NONNULL(resolved.type)});
        } else if (resolved.failures.empty()) {
          unresolvedAnnotation = typeSyntax;
        }
        for (auto& failure : resolved.failures) { annotationFailures.add(zc::mv(failure)); }
      }
    }
    ast::visitChildNodeIds(annotationTree, syntax,
                           [&](ast::NodeId child) { visit(visit, child, inBlock); });
  };
  checkAnnotations(checkAnnotations, annotationTree.root(), false);
  ZC_IF_SOME(node, unresolvedAnnotation) {
    return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, node.value);
  }
  if (!annotationFailures.empty()) {
    return BodyTypeAnnotationsRejected{zc::mv(annotationFailures)};
  }

  const auto rejectInitializer =
      [&](ast::NodeId initializer, identity::SemanticTypeId declared,
          zc::Maybe<identity::SemanticTypeId> actual) -> BodyCheckingResult {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, initializer)) {
      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
        for (const auto& requirement : input.requirements.nodeRequirements()) {
          if (requirement.node != initializer || requirement.group != CheckedFactGroup::NodeType) {
            continue;
          }
          const BodyProductionSite site{initializer, cloneNodeKey(requirement.key),
                                        requirement.group, BodyProductionKind::Unsupported};
          ZC_IF_SOME(type, actual) {
            return attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, declared, type),
                                        input, factStoreBrands);
          }
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
        }
      }
    }
    return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                           initializer.value, zc::none, initializer, zc::none,
                           factPath(CheckedFactGroup::NodeType));
  };
  const auto spawnHandleType = taskSpawnIntrinsicHandleType(input);
  for (const auto& annotation : annotations) {
    const ast::NodeId initializer(
        annotationTree.node(annotation.declarator).payload.words[ast::kVariableDeclaratorInitWord]);
    if (spawnHandleType != annotation.type &&
        callFormSpawnInnerCall(annotationTree, initializer) != zc::none) {
      return rejectInitializer(initializer, annotation.type, spawnHandleType);
    }
  }

  // RFC 0055: pure straight-line classification of immutable-local writes,
  // rebuilt from the same bound module as the requirements inventory.
  const LocalWriteRegistry writeRegistry = buildLocalWriteRegistry(input.boundModule);

  // Bounded conditional-local-write diamonds report all definite-assignment
  // violations (ZOM4024 arm re-writes and the ZOM4093/ZOM4094 missing-arm join
  // read) in one rejection before any production site is analyzed.
  ZC_IF_SOME(diamondResult,
             rejectBoundedDiamondDefiniteAssignment(input, writeRegistry, factStoreBrands)) {
    return zc::mv(diamondResult);
  }

  // RFC 0066 G2b: the join-once obligation is an AST-structural fact over
  // task-handle locals. Every shape the straight-line block walk cannot prove
  // fails closed with ZOM4095 and a condition-specific note before any body
  // fact is produced.
  ZC_IF_SOME(joinOnceResult, rejectJoinOnceViolations(input, factStoreBrands)) {
    return zc::mv(joinOnceResult);
  }

  // RFC 0066 G3c: the temporary task spawn whitelist (same-module,
  // non-capturing, no-unsafe entry) is enforced before any body fact is
  // produced, mirroring the join-once pre-pass and failing closed as ZOM4095
  // with the ZOM4147 note rather than a missing-fact invariant.
  ZC_IF_SOME(taskWhitelistResult, rejectTaskIntrinsicWhitelistViolations(input, factStoreBrands)) {
    return zc::mv(taskWhitelistResult);
  }

  // RFC 0058 B1/B2: behind the default-off experimental gate, an ordered set of
  // one or two inferred by-value Copy scalar captures per block-body
  // function-expression closure is admitted and published as one capture fact
  // per captured binding. Every other capture (three or more captures,
  // captured parameters, references, moves, mutation, comparisons, explicit
  // `use []`, escape) keeps the capability drain below. The `captures` vector
  // stays empty unless the flag is on and every requirement is admitted.
  zc::Vector<checked::CaptureFactMap::Entry> captures;
  zc::Maybe<binder::AnonymousOwnerLocalKey> firstRejectedCaptureClosure;
  bool capturesAllAdmitted = input.experimentalCaptures;
  if (input.experimentalCaptures) {
    for (const auto& requirement : input.requirements.captureRequirements()) {
      const auto& closureKey = requirement.key.closure;
      // Classify each closure once; its whole admitted set is published
      // together in canonical order.
      bool alreadyClassified = false;
      for (const auto& existing : captures) {
        if (existing.value.closure == closureKey) {
          alreadyClassified = true;
          break;
        }
      }
      if (alreadyClassified) { continue; }
      zc::Maybe<zc::Vector<AdmittedScalarCapture>> admittedSet;
      for (const auto& entity : input.boundModule.definitions().anonymousEntities()) {
        if (entity.key == closureKey) {
          admittedSet = admittedScalarCaptureSet(input, entity.key, entity.node);
          break;
        }
      }
      if (admittedSet == zc::none) {
        capturesAllAdmitted = false;
        if (firstRejectedCaptureClosure == zc::none) {
          firstRejectedCaptureClosure = closureKey.clone();
        }
        continue;
      }
      for (const auto& captured : ZC_ASSERT_NONNULL(admittedSet)) {
        auto capturedSpan =
            parsedModule.spanFor(input.boundModule.tree().node(captured.referenceNode).range);
        if (capturedSpan == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 zc::none, captured.referenceNode, zc::none,
                                 factPath(CheckedFactGroup::Capture));
        }
        auto captureKey = checked::CaptureKey{closureKey.clone(),
                                              binder::BindingTarget::ownerLocal(captured.binding)};
        zc::Vector<checked::PlaceProjection> projections;
        captures.add(checked::CaptureFactMap::Entry{
            captureKey.clone(),
            checked::CheckedCaptureFact{
                closureKey.clone(), captureKey.target.clone(),
                checked::CheckedPlaceFact{
                    captured.referenceNode,
                    checked::PlaceRoot(checked::OwnerLocalPlaceRoot{captured.binding}),
                    zc::mv(projections), captured.type, /*mutablePlace=*/false,
                    /*movable=*/true},
                checked::CaptureMode::Copy, checked::CaptureOrigin::Inferred, captured.type,
                ZC_ASSERT_NONNULL(capturedSpan).clone()},
            zc::Array<uint8_t>()});
      }
    }
  }

  if (input.requirements.captureRequirements().size() != 0 && !capturesAllAdmitted) {
    // An explicit `use [...]` clause or an inferred free-variable capture this
    // slice cannot lower is legal source it drains as a capability rejection
    // (ZOM4125 inside an inherent method, ZOM4099 otherwise) instead of
    // reaching the MissingRequiredFact invariant, which surfaces to the user as
    // an internal compiler error. When the gate admitted some requirements but
    // not all, the span targets the first closure that stayed outside the
    // slice.
    const auto& closure = firstRejectedCaptureClosure != zc::none
                              ? ZC_ASSERT_NONNULL(firstRejectedCaptureClosure)
                              : input.requirements.captureRequirements()[0].key.closure;
    for (const auto& entity : input.boundModule.definitions().anonymousEntities()) {
      if (entity.key != closure) { continue; }
      const auto& tree = input.boundModule.tree();
      if (!tree.contains(entity.node)) { break; }
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, entity.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          BodyProductionSite site{
              entity.node,
              checked::CheckedNodeKey{static_cast<uint32_t>(tree.node(entity.node).kind),
                                      ownerOrdinal, entity.source.clone()},
              CheckedFactGroup::NodeType, BodyProductionKind::Unsupported};
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
        }
      }
      break;
    }
    zc::Maybe<identity::DefId> closureOwner;
    ZC_IF_SOME(ownerKey, closure.owner().definitionKey()) {
      ZC_IF_SOME(owner, input.identities.definition(ownerKey)) { closureOwner = owner.handle(); }
    }
    return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                           zc::mv(closureOwner), zc::none, zc::none,
                           factPath(CheckedFactGroup::Capture));
  }

  // Capability gate for concrete methods supplied by a standalone `impl`
  // block. Their signatures are published upstream so coherence observes the
  // complete impl, but an impl method body lowers only when it declares a
  // shared/mutable borrowed receiver (the same admission predicate as the HIR
  // builder). Every other impl method body -- receiverless, move, by-value,
  // raising, or ABI -- is rejected once as ZOM4099 before any production site
  // is analyzed. Inherent struct/class methods are owned by their nominal and
  // stay unaffected.
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (!providedByImplWithBody(input.boundModule, definition)) { continue; }
    if (implMethodReceiverIsBorrowed(input, definition.definition)) { continue; }
    const auto& tree = input.boundModule.tree();
    auto span = parsedModule.spanFor(tree.node(definition.node).range);
    auto ordinal = definitionPreorder(input.boundModule, definition.definition);
    ZC_IF_SOME(ownerOrdinal, ordinal) {
      ZC_IF_SOME(sourceSpan, span) {
        const auto& syntax = tree.node(definition.node);
        BodyProductionSite site{definition.node,
                                checked::CheckedNodeKey{static_cast<uint32_t>(syntax.kind),
                                                        ownerOrdinal, sourceSpan.clone()},
                                CheckedFactGroup::NodeType, BodyProductionKind::Unsupported};
        return attachRecoveryLedger(rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal),
                                    input, factStoreBrands);
      }
    }
    return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module, 0,
                           zc::Maybe<identity::DefId>(definition.definition));
  }

  zc::Vector<checked::NodeTypeMap::Entry> nodeTypes;
  zc::Vector<checked::DefinitionTypeMap::Entry> definitionTypes;
  zc::Vector<checked::LiteralFactMap::Entry> literals;
  zc::Vector<checked::ConstantFactMap::Entry> constants;
  zc::Vector<checked::PatternFactMap::Entry> patterns;
  zc::Vector<checked::CallFactMap::Entry> calls;
  zc::Vector<checked::CastFactMap::Entry> casts;
  zc::Vector<checked::AggregateFactMap::Entry> aggregates;
  zc::Vector<checked::PlaceFactMap::Entry> places;
  zc::Vector<checked::MemberFactMap::Entry> members;
  zc::Vector<checked::IndexFactMap::Entry> indexes;
  zc::Vector<checked::MarkerObligationFactMap::Entry> markerObligations;
  zc::Vector<checked::ExhaustivenessFactMap::Entry> exhaustiveness;
  zc::Vector<checked::ErrorUnionShapeFactMap::Entry> errorUnionShapes;
  zc::Vector<checked::ErrorOperatorFactMap::Entry> errorOperators;
  // Unsafe-scope facts for raw-pointer dereferences inside `unsafe {}` blocks.
  // One entry per dereference expression node; the enclosing unsafe block (if
  // any) determines whether the operation is acknowledged.
  zc::Vector<checked::UnsafeOperationFactMap::Entry> unsafeOperations;
  // Concrete-to-dyn erasures selected at annotated initializer sites, one per
  // initializer expression node. Consumed into the coercion fact map and the
  // witness store after every production site has been checked.
  struct SelectedDynErase final {
    ast::NodeId node;
    identity::SemanticTypeId concrete;
    identity::SemanticTypeId existential;
    identity::DefId interface;
    identity::ImplId impl;
    zc::Vector<checked::AssociatedTypeBindingData> bindings;
    checked::CoercionSite site;
  };
  zc::Vector<SelectedDynErase> dynErases;
  // RFC 0056: generic direct calls resolved in this body, awaiting frozen
  // substitution/witness record ids. The call envelopes are fixup-edited once
  // the frozen stores are assembled.
  struct PendingGenericCall final {
    ast::NodeId node;
    zc::Vector<identity::GenericParameterKey> parameters;
    zc::Vector<identity::SemanticTypeId> arguments;
  };
  zc::Vector<PendingGenericCall> pendingGenericCalls;
  // Pre-pass: produce the NodeType (task handle type) on admitted keyword spawn
  // nodes from the session-registered task_spawn intrinsic's success type.
  // These nodes have no generic production site.
  ast::visitTreePreOrder(
      input.boundModule.tree(), input.boundModule.tree().root(),
      [&](ast::NodeId spawnNode, const ast::Node&) {
        if (callFormSpawnInnerCall(input.boundModule.tree(), spawnNode) == zc::none) { return; }
        if (factEntry(nodeTypes.asPtr(), spawnNode) != zc::none) { return; }
        const auto handleType = taskSpawnIntrinsicHandleType(input);
        if (handleType == zc::none) { return; }
        nodeTypes.add(checked::NodeTypeMap::Entry{spawnNode, ZC_ASSERT_NONNULL(handleType),
                                                  zc::Array<uint8_t>()});
      });
  // Pre-pass: produce NodeType facts on IdentifierPattern nodes inside
  // tuple-variant EnumPattern arms. The main production loop resolves
  // IdentifierReference sites through ownerLocalReferenceType, which reads
  // the pattern binding's NodeType fact; the exhaustiveness pass that
  // resolves the variant payload type runs after the main loop, so the
  // facts must be produced here first.
  for (const auto& site : input.requirements.impl->productionSiteValues) {
    if (site.primaryGroup != CheckedFactGroup::Exhaustiveness) continue;
    const auto& matchNode = input.boundModule.tree().node(site.node);
    if (matchNode.kind != ast::SyntaxKind::MatchStmt) continue;
    const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                             matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
    if (!input.boundModule.tree().contains(arms)) continue;
    for (size_t armIndex = 0; armIndex < arms.size; ++armIndex) {
      const ast::NodeId armId = input.boundModule.tree().list(arms)[armIndex];
      if (!input.boundModule.tree().contains(armId)) continue;
      const auto& arm = input.boundModule.tree().node(armId);
      if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
      const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
      if (!input.boundModule.tree().contains(pattern) ||
          input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::EnumPattern) {
        continue;
      }
      const uint32_t argsSize =
          input.boundModule.tree().node(pattern).payload.words[ast::kEnumPatternArgsSizeWord];
      if (argsSize == 0) continue;
      auto resolution = resolveEnumPatternVariant(input, pattern);
      ZC_IF_SOME(value, resolution.shape) {
        if (value.payload.size() != argsSize) continue;
        const ast::NodeList args{
            input.boundModule.tree().node(pattern).payload.words[ast::kEnumPatternArgsFirstWord],
            argsSize};
        if (!input.boundModule.tree().contains(args)) continue;
        for (size_t argIndex = 0; argIndex < args.size; ++argIndex) {
          const ast::NodeId bindingNode = input.boundModule.tree().list(args)[argIndex];
          if (input.boundModule.tree().contains(bindingNode) &&
              input.boundModule.tree().node(bindingNode).kind ==
                  ast::SyntaxKind::IdentifierPattern) {
            nodeTypes.add(checked::NodeTypeMap::Entry{bindingNode, value.payload[argIndex],
                                                      zc::Array<uint8_t>()});
          }
        }
      }
    }
  }
  // Pre-pass: produce NodeType and Aggregate facts on StructLiteral sites in
  // reverse pre-order so a nested struct literal's type is available when its
  // enclosing struct literal is built. The main stage loop processes sites in
  // pre-order, which would visit the outer literal before the inner one and
  // fail the value-type lookup. Reverse order guarantees inner-first.
  //
  // Scalar literal types must be in nodeTypes before buildStructLiteral runs,
  // so produce them here first. The main stage loop skips re-emission for
  // scalar literals whose type is already present.
  {
    for (const auto& site : input.requirements.impl->productionSiteValues) {
      if (!isScalarLiteralProduction(site.production)) continue;
      if (factEntry(nodeTypes.asPtr(), site.node) != zc::none) continue;
      auto emitted = scalar_literal::FactEmitter::emit(scalar_literal::FactEmissionInput{
          context, module, input.boundModule.tree(), site.node, site.key,
          input.boundModule.parsedModule().source(), input.identities, input.semanticTypes,
          expectedLiteralType(input, site.node, nodeTypes.asPtr(), writeRegistry,
                              input.requirements.impl->productionSiteValues.asPtr())});
      if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
        return zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>();
      }
      if (emitted.is<checked::CheckedFactsSourceRejected>()) {
        return attachRecoveryLedger(zc::mv(emitted).get<checked::CheckedFactsSourceRejected>(),
                                    input, factStoreBrands);
      }
      auto facts = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
      nodeTypes.add(zc::mv(facts.nodeType));
      literals.add(zc::mv(facts.literal));
    }
    zc::Vector<const BodyProductionSite*> structLiteralSites;
    for (const auto& site : input.requirements.impl->productionSiteValues) {
      if (site.production == BodyProductionKind::StructLiteral) { structLiteralSites.add(&site); }
    }
    for (size_t idx = structLiteralSites.size(); idx > 0; --idx) {
      const auto& site = *structLiteralSites[idx - 1];
      auto built = buildStructLiteral(input, site.node, nodeTypes.asPtr());
      if (built == zc::none) {
        ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
          return zc::mv(drained);
        }
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate));
      }
      ZC_IF_SOME(result, built) {
        if (result.is<StructLiteralRejection>()) {
          const auto& rejection = result.get<StructLiteralRejection>();
          // A field value whose NodeType fact is produced in a later main-loop
          // stage (e.g. a `this.<field>` receiver read or a parameter
          // reference) is legal source the body slice cannot lower in this
          // pre-pass. Drain it as a capability rejection (ZOM4125 inside an
          // inherent method, ZOM4099 otherwise) instead of falling through to
          // the MissingRequiredFact invariant, which would surface as an ICE.
          if (rejection.kind == StructLiteralRejection::Kind::UnsupportedFieldValue) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
          }
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              switch (rejection.kind) {
                case StructLiteralRejection::Kind::UnknownField:
                case StructLiteralRejection::Kind::DuplicateField: {
                  ZC_IF_SOME(name, rejection.name) {
                    zc::Vector<checked::CheckerDisplayArgument> arguments;
                    arguments.add(checked::CheckerDisplayArgument(
                        checked::IdentifierDisplayArg{name.clone()}));
                    const auto diagnostic =
                        rejection.kind == StructLiteralRejection::Kind::UnknownField
                            ? checked::CheckerErrorId::UnknownStructField()
                            : checked::CheckerErrorId::DuplicateStructField();
                    return attachRecoveryLedger(
                        rejectAggregateLiteralField(site, ownerOrdinal, diagnostic,
                                                    zc::mv(arguments)),
                        input, factStoreBrands);
                  }
                  break;
                }
                case StructLiteralRejection::Kind::MissingField: {
                  ZC_IF_SOME(field, rejection.field) {
                    zc::Vector<checked::CheckerDisplayArgument> arguments;
                    arguments.add(
                        checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{field}));
                    return attachRecoveryLedger(
                        rejectAggregateLiteralField(site, ownerOrdinal,
                                                    checked::CheckerErrorId::MissingStructField(),
                                                    zc::mv(arguments)),
                        input, factStoreBrands);
                  }
                  break;
                }
                case StructLiteralRejection::Kind::UnsupportedIntegerField:
                  return attachRecoveryLedger(
                      rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input,
                      factStoreBrands);
                case StructLiteralRejection::Kind::UnsupportedFieldValue:
                  // Already drained above via drainUnsupportedBodyConstruct;
                  // if that returned none the fallthrough invariant stands.
                  break;
                case StructLiteralRejection::Kind::TypeMismatch:
                  ZC_IF_SOME(expected, rejection.expectedType) {
                    ZC_IF_SOME(actual, rejection.actualType) {
                      return attachRecoveryLedger(
                          rejectTypeMismatch(site, ownerOrdinal, expected, actual), input,
                          factStoreBrands);
                    }
                  }
                  break;
              }
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Aggregate));
        }
        auto& value = result.get<StructLiteralShape>();
        // Per-field concrete-to-existential erasures participate in witness
        // store construction; their AggregateElementFact.adjustment is
        // patched after the witness store freezes.
        for (auto& fe : value.fieldErasures) {
          zc::Vector<checked::AssociatedTypeBindingData> bindings;
          dynErases.add(SelectedDynErase{fe.valueNode, fe.sourceType, fe.targetType, fe.interface,
                                         fe.impl, zc::mv(bindings),
                                         checked::CoercionSite::AggregateField});
        }
        aggregates.add(checked::AggregateFactMap::Entry{
            site.node,
            checked::CheckedAggregateFact{
                site.node, checked::AggregateKind(checked::NominalAggregate{value.definition}),
                value.type, zc::mv(value.elements), site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
        // A concrete struct literal assigned to an annotated dyn existential
        // is a concrete-to-dyn coercion, not a mismatch, when a unique
        // applicable impl exists.
        ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                               input.semanticTypes, site.node,
                                                               &input.importedSignatures)) {
          if (declared != value.type) {
            auto existentialRef = erasableExistentialType(input.semanticTypes, declared);
            bool erased = false;
            ZC_IF_SOME(existential, existentialRef) {
              ZC_IF_SOME(impl, selectDynEraseImpl(input, value.type, existential)) {
                zc::Vector<checked::AssociatedTypeBindingData> bindings;
                for (const auto& binding : existential.associatedBindings) {
                  bindings.add(
                      checked::AssociatedTypeBindingData{binding.associated, binding.type});
                }
                dynErases.add(SelectedDynErase{
                    site.node, value.type, declared, existential.principal.definition, impl,
                    zc::mv(bindings), checked::CoercionSite::AnnotatedInitializer});
                erased = true;
              }
            }
            if (!erased) {
              ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                  if (existentialRef != zc::none) {
                    const auto& existentialValue = ZC_ASSERT_NONNULL(existentialRef);
                    if (hasImplForErasureOutsideSlice(input, value.type, existentialValue)) {
                      return attachRecoveryLedger(
                          rejectGenericErasureUnsupported(site, ownerOrdinal, value.type,
                                                          existentialValue.principal.definition),
                          input, factStoreBrands);
                    }
                    return attachRecoveryLedger(
                        rejectTraitNotImplemented(site, ownerOrdinal, value.type,
                                                  existentialValue.principal.definition),
                        input, factStoreBrands);
                  }
                  return attachRecoveryLedger(
                      rejectTypeMismatch(site, ownerOrdinal, declared, value.type), input,
                      factStoreBrands);
                }
              }
            }
          }
        }
        nodeTypes.add(checked::NodeTypeMap::Entry{site.node, value.type, zc::Array<uint8_t>()});
      }
    }
    // Array literals ride the same pre-pass: scalar element types are already
    // produced above, so build the aggregate facts here and let the main stage
    // loop reuse the node-type entry.
    for (const auto& site : input.requirements.impl->productionSiteValues) {
      if (site.production != BodyProductionKind::ArrayLiteral) continue;
      if (factEntry(nodeTypes.asPtr(), site.node) != zc::none) continue;
      auto built = buildArrayLiteral(input, site.node, nodeTypes.asPtr());
      ZC_IF_SOME(result, built) {
        if (result.is<ArrayLiteralShape>()) {
          auto& value = result.get<ArrayLiteralShape>();
          aggregates.add(checked::AggregateFactMap::Entry{
              site.node,
              checked::CheckedAggregateFact{
                  site.node, checked::AggregateKind(checked::ArrayAggregate{}), value.type,
                  zc::mv(value.elements), site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
          nodeTypes.add(checked::NodeTypeMap::Entry{site.node, value.type, zc::Array<uint8_t>()});
          continue;
        }
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            if (result.is<ArrayLiteralElementMismatch>()) {
              const auto& mismatch = result.get<ArrayLiteralElementMismatch>();
              ZC_IF_SOME(elementSite,
                         productionSite(input.requirements.impl->productionSiteValues.asPtr(),
                                        mismatch.element)) {
                return attachRecoveryLedger(
                    rejectArrayElementTypeMismatch(elementSite, ownerOrdinal, mismatch), input,
                    factStoreBrands);
              }
            } else {
              const auto& mismatch = result.get<ArrayLiteralLengthMismatch>();
              auto actual =
                  internTypeData(input, type::semantic::TypeData(type::semantic::FixedArrayTypeData{
                                            mismatch.elementType, mismatch.actualLength}));
              ZC_IF_SOME(actualType, actual) {
                return attachRecoveryLedger(
                    rejectTypeMismatch(site, ownerOrdinal, mismatch.expected, actualType), input,
                    factStoreBrands);
              }
            }
          }
        }
      } else {
        ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
          return zc::mv(drained);
        }
      }
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate));
    }
    // Tuple literals ride the same pre-pass: scalar element types are already
    // produced above, so build the aggregate facts here and let the main stage
    // loop reuse the node-type entry.
    for (const auto& site : input.requirements.impl->productionSiteValues) {
      if (site.production != BodyProductionKind::TupleLiteral) continue;
      if (factEntry(nodeTypes.asPtr(), site.node) != zc::none) continue;
      auto built = buildTupleLiteral(input, site.node, nodeTypes.asPtr());
      if (built == zc::none) {
        ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
          return zc::mv(drained);
        }
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate));
      }
      ZC_IF_SOME(value, built) {
        aggregates.add(checked::AggregateFactMap::Entry{
            site.node,
            checked::CheckedAggregateFact{
                site.node, checked::AggregateKind(checked::TupleAggregate{}), value.type,
                zc::mv(value.elements), site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
        nodeTypes.add(checked::NodeTypeMap::Entry{site.node, value.type, zc::Array<uint8_t>()});
      }
    }
  }
  for (uint8_t stage = 0; stage != 5; ++stage) {
    for (const auto& site : input.requirements.impl->productionSiteValues) {
      bool deferredLocalReference = false;
      if (site.production == BodyProductionKind::IdentifierReference) {
        deferredLocalReference = dependsOnStructuredLocalInitializer(input, site.node) ||
                                 dependsOnDirectCallLocalInitializer(input, site.node) ||
                                 dependsOnTernaryLocalInitializer(input, site.node) ||
                                 dependsOnCastLocalInitializer(input, site.node);
      }
      const bool structured = site.production == BodyProductionKind::StructLiteral ||
                              site.production == BodyProductionKind::ArrayLiteral ||
                              site.production == BodyProductionKind::TupleLiteral;
      const bool projected = site.production == BodyProductionKind::OwnerLocalFieldReference ||
                             site.production == BodyProductionKind::OwnerLocalMethodReference ||
                             deferredLocalReference;
      const bool methodReference = site.production == BodyProductionKind::OwnerLocalMethodReference;
      const bool fieldWrite = site.production == BodyProductionKind::OwnerLocalFieldWrite;
      const bool receiverFieldWrite = site.production == BodyProductionKind::ReceiverFieldWrite;
      const bool rawPointerWrite = site.production == BodyProductionKind::RawPointerWrite;
      const bool directCall = site.production == BodyProductionKind::DirectCall;
      const bool enumConstruction = site.production == BodyProductionKind::EnumVariantConstruction;
      const bool concreteMethodCall = site.production == BodyProductionKind::ConcreteMethodCall;
      const bool errorOperator = site.production == BodyProductionKind::ErrorOperator;
      const bool indexed = site.production == BodyProductionKind::ReadIndex;
      const bool unsafeBlock = site.production == BodyProductionKind::UnsafeBlock;
      const bool primitiveBinary = site.production == BodyProductionKind::PrimitiveBinaryOperation;
      const bool integerCast = site.production == BodyProductionKind::IntegerCast;
      const bool conditionalExpr = site.production == BodyProductionKind::ConditionalExpression;
      const bool matchExpr = site.production == BodyProductionKind::MatchExpression;
      if ((stage == 0 &&
           (structured || projected || fieldWrite || receiverFieldWrite || rawPointerWrite ||
            directCall || enumConstruction || concreteMethodCall || errorOperator || indexed ||
            unsafeBlock || primitiveBinary || integerCast || conditionalExpr || matchExpr)) ||
          (stage == 1 &&
           (((!structured && !directCall && !enumConstruction) || errorOperator || indexed) &&
            !primitiveBinary && !integerCast && !conditionalExpr && !matchExpr)) ||
          (stage == 2 && ((!projected && !indexed) || methodReference)) ||
          (stage == 3 && (!fieldWrite && !receiverFieldWrite && !rawPointerWrite &&
                          !concreteMethodCall && !methodReference)) ||
          (stage == 4 && !errorOperator)) {
        continue;
      }
      if (site.production == BodyProductionKind::Unsupported) {
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::IdentifierPattern) {
          continue;
        }
        // A tuple-destructure pattern in a let binding is an owner-local
        // pattern whose sub-patterns carry the element types; the pattern
        // node itself needs no production fact.
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::TuplePattern) {
          continue;
        }
        // An admitted two-arm boolean match produces its exhaustiveness fact in
        // a dedicated pass after the main production loop; skip it here so the
        // Unsupported fallthrough does not reject it.
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::MatchStmt) {
          continue;
        }
        // An admitted for-in loop is a control-flow construct whose children
        // (array literal elements, body write expressions) carry their own
        // production sites. Skip the wrapper so the child sites can be
        // processed instead of draining the function.
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::ForInStatement) {
          continue;
        }
        // An ExpressionStatement wraps an inner expression that has its own
        // production site. When the inner expression is admitted (e.g. a
        // postfix increment on a mutable owner local), skip the wrapper so
        // the inner site can be processed instead of draining the function.
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::ExpressionStatement) {
          const ast::NodeId innerExpr(input.boundModule.tree()
                                          .node(site.node)
                                          .payload.words[ast::kExpressionStatementExpressionWord]);
          bool innerAdmitted = false;
          for (const auto& candidate : input.requirements.impl->productionSiteValues) {
            if (candidate.node == innerExpr &&
                candidate.production != BodyProductionKind::Unsupported) {
              innerAdmitted = true;
              break;
            }
          }
          if (innerAdmitted) { continue; }
        }
        // A binary operator the checker does not implement yet reaches here as
        // Unsupported, because body admission classifies only the six relational,
        // twelve arithmetic, and two logical short-circuit operators. `===` and
        // `!==` are specified language syntax, so report ZOM4103 rather than a
        // compiler invariant. Every other unsupported node keeps its existing
        // rejection.
        ZC_IF_SOME(operation, unsupportedBinaryOperator(input, site.node)) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(
                  rejectUnsupportedBinaryOperator(site, ownerOrdinal, operation), input,
                  factStoreBrands);
            }
          }
        }
        // A `this` expression inside the body of an inherent struct/class
        // method is well-formed receiver syntax the later HIR/MIR/LIR phases do
        // not admit yet. When it is enclosed by a Method definition, route it
        // to a method-call capability diagnostic. A `this` outside every
        // method body keeps its existing rejection (the parser independently
        // rejects `this` in module functions with ZOM2095).
        // A `this` expression that is the receiver of an admitted `this.field`
        // read produces only its receiver node-type fact; the enclosing member
        // expression's place fact covers the projection.
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::ThisExpr) {
          zc::Maybe<ThisReceiverFieldShape> admittedThisField;
          const auto& tree = input.boundModule.tree();
          for (size_t index = 1; index <= tree.nodeCount(); ++index) {
            const ast::NodeId candidate(static_cast<uint32_t>(index));
            if (!tree.contains(candidate) ||
                tree.node(candidate).kind != ast::SyntaxKind::MemberExpression) {
              continue;
            }
            const auto& member = tree.node(candidate);
            if (static_cast<ast::MemberAccessKind>(
                    member.payload.words[ast::kMemberExpressionAccessWord]) !=
                ast::MemberAccessKind::Dot) {
              continue;
            }
            const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
            if (object != site.node) { continue; }
            auto shape = thisReceiverFieldShape(input, candidate);
            if (shape != zc::none) {
              if (admittedThisField != zc::none) {
                admittedThisField = zc::none;
                break;
              }
              admittedThisField = shape;
            }
          }
          if (admittedThisField != zc::none) {
            nodeTypes.add(checked::NodeTypeMap::Entry{
                site.node, ZC_ASSERT_NONNULL(admittedThisField).receiverReferenceType,
                zc::Array<uint8_t>()});
            continue;
          }
          // A `this` expression inside a destructor body that is the receiver
          // of an admitted `this.field` access produces the destruction-place
          // reference type.
          zc::Maybe<DestructorFieldShape> admittedDestructorField;
          for (size_t index = 1; index <= tree.nodeCount(); ++index) {
            const ast::NodeId candidate(static_cast<uint32_t>(index));
            if (!tree.contains(candidate) ||
                tree.node(candidate).kind != ast::SyntaxKind::MemberExpression) {
              continue;
            }
            const auto& member = tree.node(candidate);
            if (static_cast<ast::MemberAccessKind>(
                    member.payload.words[ast::kMemberExpressionAccessWord]) !=
                ast::MemberAccessKind::Dot) {
              continue;
            }
            const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
            if (object != site.node) { continue; }
            auto shape = destructorFieldShape(input, candidate);
            if (shape != zc::none) {
              if (admittedDestructorField != zc::none) {
                admittedDestructorField = zc::none;
                break;
              }
              admittedDestructorField = shape;
            }
          }
          if (admittedDestructorField != zc::none) {
            nodeTypes.add(checked::NodeTypeMap::Entry{
                site.node, ZC_ASSERT_NONNULL(admittedDestructorField).receiverReferenceType,
                zc::Array<uint8_t>()});
            continue;
          }
          // A `this` expression that is the receiver of an admitted zero-arg
          // self-call (`this.method()`) is typed as the enclosing receiver
          // reference; the call site supplies the typed call fact.
          zc::Maybe<identity::SemanticTypeId> admittedThisCallReceiver;
          for (size_t index = 1; index <= tree.nodeCount(); ++index) {
            const ast::NodeId candidate(static_cast<uint32_t>(index));
            if (!tree.contains(candidate) ||
                tree.node(candidate).kind != ast::SyntaxKind::CallExpression) {
              continue;
            }
            const ast::NodeId callCallee(
                tree.node(candidate).payload.words[ast::kCallExpressionCalleeWord]);
            if (!tree.contains(callCallee) ||
                tree.node(callCallee).kind != ast::SyntaxKind::MemberExpression) {
              continue;
            }
            const ast::NodeId callObject(
                tree.node(callCallee).payload.words[ast::kMemberExpressionObjectWord]);
            if (callObject != site.node) { continue; }
            if (thisReceiverMethodCallShape(input, candidate) == zc::none) { continue; }
            if (admittedThisCallReceiver != zc::none) {
              admittedThisCallReceiver = zc::none;
              break;
            }
            admittedThisCallReceiver =
                ZC_ASSERT_NONNULL(enclosingMethodReceiver(input, site.node)).receiverReferenceType;
          }
          if (admittedThisCallReceiver != zc::none) {
            nodeTypes.add(checked::NodeTypeMap::Entry{
                site.node, ZC_ASSERT_NONNULL(admittedThisCallReceiver), zc::Array<uint8_t>()});
            continue;
          }
          // A `this` expression inside a destructor body that is the receiver
          // of an admitted zero-arg self-call (`this.method()`) is typed as
          // the destruction-place mutable reference; the call site supplies
          // the typed call fact.
          zc::Maybe<identity::SemanticTypeId> admittedDestructorCallReceiver;
          for (size_t index = 1; index <= tree.nodeCount(); ++index) {
            const ast::NodeId candidate(static_cast<uint32_t>(index));
            if (!tree.contains(candidate) ||
                tree.node(candidate).kind != ast::SyntaxKind::CallExpression) {
              continue;
            }
            const ast::NodeId callCallee(
                tree.node(candidate).payload.words[ast::kCallExpressionCalleeWord]);
            if (!tree.contains(callCallee) ||
                tree.node(callCallee).kind != ast::SyntaxKind::MemberExpression) {
              continue;
            }
            const ast::NodeId callObject(
                tree.node(callCallee).payload.words[ast::kMemberExpressionObjectWord]);
            if (callObject != site.node) { continue; }
            auto shape = destructorSelfCallShape(input, candidate);
            if (shape == zc::none) { continue; }
            if (admittedDestructorCallReceiver != zc::none) {
              admittedDestructorCallReceiver = zc::none;
              break;
            }
            admittedDestructorCallReceiver = ZC_ASSERT_NONNULL(shape).receiverSourceType;
          }
          if (admittedDestructorCallReceiver != zc::none) {
            nodeTypes.add(checked::NodeTypeMap::Entry{
                site.node, ZC_ASSERT_NONNULL(admittedDestructorCallReceiver),
                zc::Array<uint8_t>()});
            continue;
          }
        }
        ZC_IF_SOME(method, unsupportedInherentMethodThis(input, site.node)) {
          return rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(method));
        }
        // A supported primitive comparison/arithmetic binary whose operands the
        // local slice cannot resolve (a function or module value used as an
        // operand, `g + 1`, or a literal-only operation) is a capability gap in
        // a free function body, not an invariant. Surface admission stops most
        // shapes, but a nested-operand form can still classify here; drain it as
        // ZOM4099.
        if (input.boundModule.tree().node(site.node).kind == ast::SyntaxKind::BinaryExpr &&
            primitiveBinaryLacksReferenceOperand(input, site.node, nodeTypes.asPtr())) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(
                  rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input,
                  factStoreBrands);
            }
          }
        }
        // Every other unproduced site inside an inherent method body is a
        // well-formed construct the current HIR/MIR/LIR slice does not admit
        // (binary results over receiver fields, control flow, nested method
        // calls, and so on). The HIR gate drains the method definition as a
        // capability rejection; emit the checker-side method capability code
        // ZOM4125 here so the unsupported construct never falls through to a
        // MissingRequiredFact invariant.
        ZC_IF_SOME(method, enclosingMethodName(input, site.node)) {
          return rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(method));
        }
        // An unproduced site inside a trait method body or a free function
        // body is legal source the body slice cannot lower yet. Drain it as
        // ZOM4099 rather than a missing-fact invariant.
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return attachRecoveryLedger(rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal),
                                        input, factStoreBrands);
          }
        }
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(), factPath(site.primaryGroup));
      }
      zc::Maybe<identity::SemanticTypeId> producedType;
      if (site.production == BodyProductionKind::IdentifierReference) {
        auto shape = directCallableShape(input, site.node);
        ZC_IF_SOME(value, shape) { producedType = value.calleeType; }
        if (producedType == zc::none) {
          producedType = ownerLocalReferenceType(input, site.node, nodeTypes.asPtr());
        }
        if (producedType == zc::none) {
          producedType = callableParameterReferenceType(input, site.node);
        }
        // When this reference is itself an owner local's initializer, the local's
        // declared annotation is authoritative and the initializer must match it.
        // `ownerLocalReferenceType` reports a local's type as its initializer's
        // type, so without this check `let x: bool = a` with an i32 `a` binds a
        // bool local to an i32 and the mismatch is never reported. The
        // primitive-binary path already performs the same comparison for
        // `let x: bool = a + b`; this extends it to a bare reference.
        ZC_IF_SOME(produced, producedType) {
          ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(
                                   input.boundModule, input.identities, input.semanticTypes,
                                   site.node, &input.importedSignatures)) {
            if (declared != produced) {
              // A concrete initializer assigned to an annotated dyn
              // existential is a concrete-to-dyn coercion, not a mismatch,
              // when a unique applicable impl exists. The initializer node
              // keeps its concrete type; the local binds to the declared
              // existential at the definition-type decision point below.
              auto existentialRef = erasableExistentialType(input.semanticTypes, declared);
              bool erased = false;
              ZC_IF_SOME(existential, existentialRef) {
                ZC_IF_SOME(impl, selectDynEraseImpl(input, produced, existential)) {
                  zc::Vector<checked::AssociatedTypeBindingData> bindings;
                  for (const auto& binding : existential.associatedBindings) {
                    bindings.add(
                        checked::AssociatedTypeBindingData{binding.associated, binding.type});
                  }
                  dynErases.add(SelectedDynErase{
                      site.node, produced, declared, existential.principal.definition, impl,
                      zc::mv(bindings), checked::CoercionSite::AnnotatedInitializer});
                  erased = true;
                }
              }
              if (!erased) {
                ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                  ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                    // An erasable existential with no selected impl is either a
                    // genuine missing obligation (no impl exists -> ZOM4018) or
                    // an impl that the non-generic erasure slice cannot lower
                    // yet (generic concrete or generic impl -> ZOM4124). Every
                    // other declared/produced disagreement is ZOM4009.
                    if (existentialRef != zc::none) {
                      const auto& existentialValue = ZC_ASSERT_NONNULL(existentialRef);
                      if (hasImplForErasureOutsideSlice(input, produced, existentialValue)) {
                        return attachRecoveryLedger(
                            rejectGenericErasureUnsupported(site, ownerOrdinal, produced,
                                                            existentialValue.principal.definition),
                            input, factStoreBrands);
                      }
                      return attachRecoveryLedger(
                          rejectTraitNotImplemented(site, ownerOrdinal, produced,
                                                    existentialValue.principal.definition),
                          input, factStoreBrands);
                    }
                    return attachRecoveryLedger(
                        rejectTypeMismatch(site, ownerOrdinal, declared, produced), input,
                        factStoreBrands);
                  }
                }
              }
            }
          }
        }
        if (producedType == zc::none) {
          // RFC 0056: the callee identifier of a generic direct call carries
          // the unsubstituted generic function type as its node fact; the
          // call-expression site carries the substitution evidence.
          producedType = genericDirectCalleeType(input, site.node);
        }
        if (producedType == zc::none) {
          // An unannotated binary-result local referenced inside an inherent
          // method cannot be typed at this stage; surface admission does not
          // gate method bodies, so drain the method as ZOM4125 here instead of
          // reaching the invariant rail. The annotated binding form is the
          // admitted method lowering shape.
          ZC_IF_SOME(method, enclosingMethodName(input, site.node)) {
            return rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(method));
          }
          // Every remaining bare reference with no produced type is legal source
          // the body slice cannot lower yet: a module-level constant/static, an
          // imported symbol, or a function used as a first-class value (including
          // a binary operand such as `g + 1`). An unbound name is rejected by the
          // binder before this stage. Drain it as ZOM4099 rather than a
          // missing-fact invariant.
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(
                  rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input,
                  factStoreBrands);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
      } else if (site.production == BodyProductionKind::ConcreteMethodCall) {
        zc::Maybe<ast::NodeId> immutableReceiver;
        auto shape =
            concreteMethodCallShape(input, site.node, nodeTypes.asPtr(), &immutableReceiver);
        if (shape == zc::none) {
          // A zero-argument self-call through the implicit `this` receiver is
          // the same typed call shape with the enclosing receiver reference
          // forwarded directly.
          shape = thisReceiverMethodCallShape(input, site.node);
        }
        if (shape == zc::none) {
          // A zero-argument self-call inside a destructor body resolves
          // through the destruction-place mutable reference.
          shape = destructorSelfCallShape(input, site.node);
        }
        if (shape == zc::none) {
          // A dot-method call on a dyn-trait local whose concrete type is
          // statically known from its initializer devirtualizes to the impl
          // method.
          shape = devirtualizedMethodCallShape(input, site.node, nodeTypes.asPtr());
        }
        if (shape == zc::none) {
          // A dot-method call on a dyn-trait receiver whose concrete type is
          // not statically known (a dyn parameter or a non-nominal erase)
          // dispatches indirectly through a vtable at runtime.
          shape = dynMethodCallShape(input, site.node, nodeTypes.asPtr());
        }
        if (shape == zc::none) {
          // A dot-method call on a concrete receiver whose method is supplied
          // by `impl I for T` rather than by the nominal's own members.
          shape =
              concreteImplMethodCallShape(input, site.node, nodeTypes.asPtr(), &immutableReceiver);
        }
        if (shape == zc::none) {
          // A mutable-receiver method invoked on an immutable `let` local is a
          // genuine mutability error (ZOM4024), distinct from a method the
          // lowering does not implement yet (ZOM4125).
          if (immutableReceiver != zc::none) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                auto receiverName =
                    identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                        ast::IdentId(input.boundModule.tree()
                                         .node(ZC_ASSERT_NONNULL(immutableReceiver))
                                         .payload.words[ast::kIdentExprNameWord])));
                return attachRecoveryLedger(
                    rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(receiverName)),
                    input, factStoreBrands);
              }
            }
          }
          // A wrong argument count is ZOM4036, while an unknown or unlowered
          // method drains ZOM4125. An interface-qualified call (`I::m(recv)`)
          // names its target statically and has no receiver-call lowering, so
          // it drains with the method name it spells.
          const auto& fallbackTree = input.boundModule.tree();
          const ast::NodeList fallbackArguments{
              fallbackTree.node(site.node).payload.words[ast::kCallExpressionArgsFirstWord],
              fallbackTree.node(site.node).payload.words[ast::kCallExpressionArgsSizeWord]};
          auto methodName = receiverMethodCallName(input, nodeTypes.asPtr(), site.node);
          ZC_IF_SOME(resolved, methodName) {
            if (resolved.methodResolved && fallbackTree.contains(fallbackArguments) &&
                fallbackArguments.size != resolved.parameterCount) {
              ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                  return attachRecoveryLedger(
                      rejectCallArgumentCount(site, ownerOrdinal, resolved.parameterCount,
                                              fallbackArguments.size),
                      input, factStoreBrands);
                }
              }
            }
            return rejectMethodCallCapability(site, input, factStoreBrands,
                                              zc::mv(ZC_ASSERT_NONNULL(methodName).name));
          }
          if (auto spelled = memberCallName(input, site.node); spelled != zc::none) {
            return rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(spelled));
          }
          return rejectMethodCallCapability(
              site, input, factStoreBrands,
              unsupportedSharedReceiverInherentMethodCall(input, nodeTypes.asPtr(), site.node));
        }
        ZC_IF_SOME(value, shape) {
          const auto& call = input.boundModule.tree().node(site.node);
          const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                        call.payload.words[ast::kCallExpressionArgsSizeWord]};
          if (!input.boundModule.tree().contains(arguments) ||
              arguments.size != value.parameters.size()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          zc::Vector<checked::CheckedArgumentFact> checkedArguments;
          for (size_t index = 0; index < input.boundModule.tree().list(arguments).size(); ++index) {
            const auto argument = input.boundModule.tree().list(arguments)[index];
            auto argumentType = factEntry(nodeTypes.asPtr(), argument);
            auto literal = factEntry(literals.asPtr(), argument);
            // A field-projection argument on the receiver local
            // (`cell.echo(cell.value)`) is admitted structurally: its node-type
            // fact is produced at a later production stage, so the field type
            // is resolved from the binding rather than looked up. The two
            // `cell` identifiers are distinct AST nodes, so the match is by
            // owner-local binding, not by NodeId.
            const auto& argumentTree = input.boundModule.tree();
            const bool isReceiverFieldArgument =
                argumentTree.contains(argument) &&
                argumentTree.node(argument).kind == ast::SyntaxKind::MemberExpression &&
                resolvedOwnerLocal(
                    input.boundModule.bindings(),
                    ast::NodeId(argumentTree.node(argument)
                                    .payload.words[ast::kMemberExpressionObjectWord])) ==
                    resolvedOwnerLocal(input.boundModule.bindings(), value.receiverNode);
            if (isReceiverFieldArgument) {
              auto fieldShape = ownerLocalFieldShape(input, argument, nodeTypes.asPtr());
              if (fieldShape == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              if (ZC_ASSERT_NONNULL(fieldShape).fieldType != value.parameters[index]) {
                ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                  ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                    return attachRecoveryLedger(
                        rejectTypeMismatch(site, ownerOrdinal, value.parameters[index],
                                           ZC_ASSERT_NONNULL(fieldShape).fieldType),
                        input, factStoreBrands);
                  }
                }
                return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(
                  checked::CheckedArgumentFact{argument, ZC_ASSERT_NONNULL(fieldShape).fieldType,
                                               value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            // A primitive binary argument (`cell.compare(cell.value > 0)`) is
            // admitted structurally: its node-type fact (produced at the
            // primitive-binary production stage) gives the result type, which
            // must match the callee parameter type. The binary operation and
            // operand support are checked at the binary's own production site.
            if (input.boundModule.tree().contains(argument) &&
                input.boundModule.tree().node(argument).kind == ast::SyntaxKind::BinaryExpr) {
              if (argumentType == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              if (ZC_ASSERT_NONNULL(argumentType).value != value.parameters[index]) {
                ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                  ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                    return attachRecoveryLedger(
                        rejectTypeMismatch(site, ownerOrdinal, value.parameters[index],
                                           ZC_ASSERT_NONNULL(argumentType).value),
                        input, factStoreBrands);
                  }
                }
                return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(
                  checked::CheckedArgumentFact{argument, ZC_ASSERT_NONNULL(argumentType).value,
                                               value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            if (!input.boundModule.tree().contains(argument) ||
                !isScalarLiteral(input.boundModule.tree().node(argument).kind) ||
                argumentType == zc::none || literal == zc::none) {
              // A non-literal (for example an identifier) argument names a
              // well-typed call the receiver-call lowering does not admit yet;
              // report the method capability code rather than an invariant.
              if (input.boundModule.tree().contains(argument) &&
                  !isScalarLiteral(input.boundModule.tree().node(argument).kind)) {
                auto calleeName = receiverMethodCallName(input, nodeTypes.asPtr(), site.node);
                if (calleeName != zc::none) {
                  return rejectMethodCallCapability(site, input, factStoreBrands,
                                                    zc::mv(ZC_ASSERT_NONNULL(calleeName).name));
                }
              }
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            ZC_IF_SOME(type, argumentType) {
              ZC_IF_SOME(literalFact, literal) {
                if (type.value != value.parameters[index]) {
                  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                      return attachRecoveryLedger(
                          rejectTypeMismatch(site, ownerOrdinal, value.parameters[index],
                                             type.value),
                          input, factStoreBrands);
                    }
                  }
                  return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                         site.key.schemaPreorder, zc::none, site.node,
                                         site.key.sourceSpan.clone(), factPath(site.primaryGroup));
                }
                if (literalFact.value.node != argument || literalFact.value.type != type.value) {
                  return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                         site.key.schemaPreorder, zc::none, site.node,
                                         site.key.sourceSpan.clone(), factPath(site.primaryGroup));
                }
                zc::Maybe<checked::CoercionAdjustment> noAdjustment;
                checkedArguments.add(checked::CheckedArgumentFact{
                    argument, type.value, value.parameters[index], zc::mv(noAdjustment)});
              }
            }
          }
          zc::Maybe<checked::CoercionAdjustment> noReceiverCoercion;
          zc::Maybe<checked::CheckedArgumentFact> receiver;
          receiver =
              checked::CheckedArgumentFact{value.receiverNode, value.receiverSourceType,
                                           value.receiverParameterType, zc::mv(noReceiverCoercion)};
          zc::Maybe<signature::ReceiverMode> receiverMode = value.receiverMode;
          const bool receiverIsThis =
              input.boundModule.tree().contains(value.receiverNode) &&
              input.boundModule.tree().node(value.receiverNode).kind == ast::SyntaxKind::ThisExpr;
          zc::Vector<checked::ReceiverAdjustmentStep> adjustmentSteps;
          if (receiverIsThis && value.receiverMode == signature::ReceiverMode::Shared &&
              value.receiverSourceType == value.receiverParameterType) {
            // `this` is already a shared receiver parameter; the self-call
            // forwards it directly rather than borrowing an owner local.
            adjustmentSteps.add(checked::ReceiverAdjustmentStep::ReborrowShared);
          } else if (value.receiverMode == signature::ReceiverMode::Move) {
            // RFC 0066 step-6 B2: the Move-self call consumes the owner
            // local by value. This is the producer of MoveValue (0x07). The
            // HIR/MIR rail lowers the return-position carrier on an
            // aggregate-initialized owner local; every other Move position
            // stays a capability drain.
            adjustmentSteps.add(checked::ReceiverAdjustmentStep::MoveValue);
          } else {
            adjustmentSteps.add(value.receiverMode == signature::ReceiverMode::Mutable
                                    ? checked::ReceiverAdjustmentStep::BorrowMutable
                                    : checked::ReceiverAdjustmentStep::BorrowShared);
          }
          zc::Maybe<checked::ReceiverAdjustment> receiverAdjustment;
          receiverAdjustment =
              checked::ReceiverAdjustment{value.receiverSourceType, value.receiverParameterType,
                                          zc::mv(adjustmentSteps), site.key.sourceSpan.clone()};
          zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
          zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
          zc::Maybe<identity::SemanticTypeId> noRaises;
          producedType = value.success;
          // A dyn-trait call whose concrete type is not statically known
          // selects the interface method for indirect dispatch; a
          // devirtualized dyn-trait call selects the impl method; a direct
          // concrete-method call selects the inherent method.
          checked::SelectedCallable selectedCallable =
              value.dynInterface != zc::none
                  ? checked::SelectedCallable(checked::DynMethodCallable{
                        ZC_ASSERT_NONNULL(value.dynInterface), value.method})
              : value.devirtualizedImpl != zc::none
                  ? checked::SelectedCallable(checked::ImplMethodCallable{
                        ZC_ASSERT_NONNULL(value.devirtualizedImpl), value.method})
                  : checked::SelectedCallable(checked::ConcreteMethodCallable{value.method});
          calls.add(checked::CallFactMap::Entry{
              site.node,
              checked::TypedCallFact{
                  site.node,
                  checked::CheckedCallEnvelope{
                      zc::mv(selectedCallable), value.calleeType, zc::mv(receiver),
                      zc::mv(receiverMode), zc::mv(receiverAdjustment), zc::mv(checkedArguments),
                      value.success, value.success, zc::mv(noSubstitutions), zc::mv(noWitnesses),
                      zc::mv(noRaises)},
                  site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::DirectCall) {
        auto shape = directCallShape(input, site.node);
        // RFC 0056: false for a generic call whose substituted carrier set is
        // outside the first slice. The ordinary argument loop still runs so
        // narrowing and mismatch diagnostics take precedence; the capability
        // drain follows conformance.
        bool genericCarrierAdmitted = true;
        if (shape == zc::none) {
          // RFC 0056: try admitting a free, unbounded generic direct call
          // before falling through to the arity check and capability drain.
          ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
              auto resolution =
                  resolveGenericDirectCall(input, site, ownerOrdinal, nodeTypes.asPtr());
              ZC_IF_SOME(result, resolution) {
                if (result.template is<checked::CheckedFactsSourceRejected>()) {
                  return attachRecoveryLedger(
                      zc::mv(result).template get<checked::CheckedFactsSourceRejected>(), input,
                      factStoreBrands);
                }
                auto admitted = zc::mv(result).template get<GenericCallAdmission>();
                genericCarrierAdmitted = admitted.carrierAdmitted;
                shape = zc::Maybe<DirectCallableShape>(
                    DirectCallableShape{admitted.callee, admitted.calleeType, admitted.success,
                                        zc::mv(admitted.raises), zc::mv(admitted.parameters)});
                if (genericCarrierAdmitted) {
                  pendingGenericCalls.add(PendingGenericCall{
                      site.node, zc::mv(admitted.parameterKeys), zc::mv(admitted.arguments)});
                }
              }
            }
          }
        }
        if (shape == zc::none) {
          // A resolved callee supplied with the wrong number of arguments is a
          // user error (ZOM4036); every other unresolved direct call is legal
          // source the body slice cannot lower yet (generic callee, receiver
          // placement, ABI restriction, higher-order callee). Drain it as a
          // capability rejection rather than a missing-fact invariant.
          const auto& tree = input.boundModule.tree();
          if (tree.contains(site.node) &&
              tree.node(site.node).kind == ast::SyntaxKind::CallExpression) {
            const auto& failedCall = tree.node(site.node);
            const ast::NodeId callee(failedCall.payload.words[ast::kCallExpressionCalleeWord]);
            const ast::NodeList failedTypeArguments{
                failedCall.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                failedCall.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
            const ast::NodeList failedArguments{
                failedCall.payload.words[ast::kCallExpressionArgsFirstWord],
                failedCall.payload.words[ast::kCallExpressionArgsSizeWord]};
            if (tree.contains(callee) && tree.node(callee).kind == ast::SyntaxKind::IdentExpr &&
                tree.contains(failedTypeArguments) && failedTypeArguments.empty() &&
                tree.contains(failedArguments)) {
              auto resolved = directCallableShape(input, callee);
              ZC_IF_SOME(callable, resolved) {
                if (failedArguments.size != callable.parameters.size()) {
                  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                      return attachRecoveryLedger(
                          rejectCallArgumentCount(site, ownerOrdinal, callable.parameters.size(),
                                                  failedArguments.size),
                          input, factStoreBrands);
                    }
                  }
                }
              }
            }
          }
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) {
          const auto& call = input.boundModule.tree().node(site.node);
          const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                        call.payload.words[ast::kCallExpressionArgsSizeWord]};
          if (!input.boundModule.tree().contains(arguments) ||
              arguments.size != value.parameters.size()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          producedType = value.success;
          // A raising call produces the error-union type `success | raises`
          // as its result. The union is canonicalized (flattened, sorted,
          // deduplicated) so downstream consumers see a single closed type.
          zc::Maybe<identity::SemanticTypeId> raisingResultType;
          ZC_IF_SOME(raises, value.raises) {
            raisingResultType = canonicalErrorUnionType(input, value.success, raises);
            if (raisingResultType == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            ZC_IF_SOME(unionType, raisingResultType) { producedType = unionType; }
          }
          zc::Maybe<checked::CheckedArgumentFact> noReceiver;
          zc::Maybe<signature::ReceiverMode> noReceiverMode;
          zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
          zc::Vector<checked::CheckedArgumentFact> checkedArguments;
          const auto argumentNodes = input.boundModule.tree().list(arguments);
          // RFC 0066 G3c: resolve the callee's intrinsic role once. A
          // task_spawn intrinsic's first parameter is a same-module,
          // non-capturing entry function whose first-class function value has
          // no ordinary direct-call argument carrier. The node-keyed
          // TaskSpawnFact independently records the entry DefId, so the entry
          // argument is admitted through its declared function type instead of
          // draining the whole call as an unsupported construct.
          const auto directCallIntrinsicRole =
              callableIntrinsicRole(input.signatureFacts, value.callee);
          for (size_t index = 0; index < argumentNodes.size(); ++index) {
            const auto argument = argumentNodes[index];
            auto argumentType = factEntry(nodeTypes.asPtr(), argument);
            auto literal = factEntry(literals.asPtr(), argument);
            const bool isLiteralArgument =
                input.boundModule.tree().contains(argument) &&
                isScalarLiteral(input.boundModule.tree().node(argument).kind);
            const bool isParameterArgument =
                input.boundModule.tree().contains(argument) &&
                input.boundModule.tree().node(argument).kind == ast::SyntaxKind::IdentExpr &&
                resolvedCallableParameter(input.boundModule.bindings(), argument) != zc::none;
            const bool isIdentifierArgument =
                input.boundModule.tree().contains(argument) &&
                input.boundModule.tree().node(argument).kind == ast::SyntaxKind::IdentExpr;
            const bool isLocalOrGlobalArgument =
                isIdentifierArgument && !isLiteralArgument && !isParameterArgument;
            // A receiver-field place (`this.<field>`) read inside a method body
            // and passed by value as a direct-call argument. Its member and
            // place facts root at the receiver parameter with one field
            // projection. The node-type fact is produced by the
            // OwnerLocalFieldReference rail in a later stage, so when it is not
            // published yet the argument type is resolved directly from the
            // field shape, mirroring the deferred owner-local carrier.
            auto receiverFieldShape =
                (input.boundModule.tree().contains(argument) &&
                 input.boundModule.tree().node(argument).kind == ast::SyntaxKind::MemberExpression)
                    ? thisReceiverFieldShape(input, argument)
                    : zc::Maybe<ThisReceiverFieldShape>{zc::none};
            const bool isReceiverFieldArgument = receiverFieldShape != zc::none;
            zc::Maybe<identity::SemanticTypeId> receiverFieldType;
            if (isReceiverFieldArgument && argumentType == zc::none) {
              receiverFieldType = ZC_ASSERT_NONNULL(receiverFieldShape).fieldType;
            }
            // A reference to an aggregate- or scalar-initialized owner local is
            // scheduled after this direct-call site (a deferred local reference
            // at stage 2), so its node-type fact does not exist yet. Resolve its
            // type from the binding (the declared annotation or the already-
            // typed initializer) for the by-value aggregate, scalar-local, and
            // stored-existential argument carriers.
            zc::Maybe<identity::SemanticTypeId> deferredLocalType;
            if (isLocalOrGlobalArgument && argumentType == zc::none) {
              deferredLocalType = ownerLocalReferenceType(input, argument, nodeTypes.asPtr());
              // RFC 0060 R2 W6: the i64 owner-local value argument of the entry
              // call nested in a keyword spawn resolves through the same
              // unprojected-place task carrier as the intrinsic value argument;
              // its node-type fact is still pending at this stage, so the
              // deferred resolution is kept rather than reset.
              const bool isKeywordSpawnI64Local =
                  deferredLocalType != zc::none &&
                  isCallFormSpawnInnerCall(input.boundModule.tree(), site.node) &&
                  isI64Type(input.semanticTypes, ZC_ASSERT_NONNULL(deferredLocalType));
              if (deferredLocalType != zc::none &&
                  (isByValueStructLocalArgument(input, argument,
                                                ZC_ASSERT_NONNULL(deferredLocalType)) ||
                   isScalarOwnerLocalArgument(input, argument,
                                              ZC_ASSERT_NONNULL(deferredLocalType)) ||
                   isExistentialOwnerLocalArgument(input, argument,
                                                   ZC_ASSERT_NONNULL(deferredLocalType)) ||
                   isKeywordSpawnI64Local)) {
                argumentType = zc::Maybe<const checked::NodeTypeMap::Entry&>{};
              } else {
                deferredLocalType = zc::none;
              }
            }
            // An enum variant value argument (`Color::Red`) is a
            // MemberExpression with Qualified access. Its node-type fact may
            // already exist (stage 0) or be pending (stage 1, processed after
            // this call site). Resolve its type from the variant shape so the
            // argument carrier admits it either way.
            zc::Maybe<identity::SemanticTypeId> enumVariantType;
            if (input.boundModule.tree().contains(argument) &&
                input.boundModule.tree().node(argument).kind == ast::SyntaxKind::MemberExpression) {
              auto variantShape = enumVariantValueShape(input, argument);
              ZC_IF_SOME(shape, variantShape) { enumVariantType = shape.enumType; }
            }
            const bool hasArgumentType =
                argumentType != zc::none || deferredLocalType != zc::none ||
                receiverFieldType != zc::none || enumVariantType != zc::none;
            const auto argumentTypeId =
                argumentType != zc::none ? ZC_ASSERT_NONNULL(argumentType).value
                                         : (deferredLocalType != zc::none
                                                ? ZC_ASSERT_NONNULL(deferredLocalType)
                                                : (receiverFieldType != zc::none
                                                       ? ZC_ASSERT_NONNULL(receiverFieldType)
                                                       : (enumVariantType != zc::none
                                                              ? ZC_ASSERT_NONNULL(enumVariantType)
                                                              : identity::SemanticTypeId{})));
            // The task_spawn entry argument is a same-module function value
            // named by an identifier. Its function type already matches the
            // declared entry parameter and the TaskSpawnFact carries the entry
            // DefId, so admit it as an ordinary argument fact rather than
            // routing it through the unlowered-identifier capability drain.
            const bool isTaskSpawnEntryArgument =
                directCallIntrinsicRole != zc::none &&
                ZC_ASSERT_NONNULL(directCallIntrinsicRole) == ast::CoreIntrinsicRole::TaskSpawn &&
                index == 0 && isIdentifierArgument && hasArgumentType &&
                argumentTypeId == value.parameters[index];
            if (isTaskSpawnEntryArgument) {
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(checked::CheckedArgumentFact{
                  argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            // The task_spawn value argument is an i64 read of an unprojected
            // place: an owner local or a callable parameter. The role contract
            // pins the carrier to i64 and the task MIR/LIR lowering admits a
            // Copy/Move place, so admit it as an ordinary argument fact instead
            // of routing it through the general direct-call local drain, whose
            // scalar owner-local carrier is i32/bool-only. A projected,
            // non-identifier, or non-i64 place stays on the fail-closed rail.
            const bool isOwnerLocalIdentifier =
                isIdentifierArgument &&
                resolvedOwnerLocal(input.boundModule.bindings(), argument) != zc::none;
            const bool isTaskSpawnValueArgument =
                directCallIntrinsicRole != zc::none &&
                ZC_ASSERT_NONNULL(directCallIntrinsicRole) == ast::CoreIntrinsicRole::TaskSpawn &&
                index == 1 && isIdentifierArgument && hasArgumentType &&
                argumentTypeId == value.parameters[index] &&
                isI64Type(input.semanticTypes, argumentTypeId) &&
                (isParameterArgument || isOwnerLocalIdentifier);
            if (isTaskSpawnValueArgument) {
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(checked::CheckedArgumentFact{
                  argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            // RFC 0060 R2 W6: the single value argument of the ordinary entry
            // call nested in a keyword spawn (`spawn f(seed)`) is lowered by
            // the task-spawn HIR/MIR/LIR rail as an unprojected Copy/Move
            // place, exactly like the two-argument intrinsic's value carrier.
            // The general direct-call owner-local carrier admits i32/bool only,
            // so the i64 widening is scoped to the admitted spawn containment
            // and leaves every unrelated direct call on its existing drain.
            const bool isKeywordSpawnValueArgument =
                directCallIntrinsicRole == zc::none &&
                isCallFormSpawnInnerCall(input.boundModule.tree(), site.node) && index == 0 &&
                isIdentifierArgument && hasArgumentType &&
                argumentTypeId == value.parameters[index] &&
                isI64Type(input.semanticTypes, argumentTypeId) &&
                (isParameterArgument || isOwnerLocalIdentifier);
            if (isKeywordSpawnValueArgument) {
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(checked::CheckedArgumentFact{
                  argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            if (isLocalOrGlobalArgument && hasArgumentType &&
                argumentTypeId == value.parameters[index] &&
                !isByValueStructLocalArgument(input, argument, argumentTypeId) &&
                !isScalarOwnerLocalArgument(input, argument, argumentTypeId) &&
                !isExistentialOwnerLocalArgument(input, argument, argumentTypeId)) {
              // A typed owner-local or module/imported identifier argument is
              // valid source the direct-call lowering slice does not admit yet
              // (only parameter arguments lower). Its type already matches the
              // parameter, so drain the unlowered call shape (ZOM4125) instead
              // of a missing-fact invariant. A type-disagreeing identifier
              // argument is left for the ordinary type-error block below.
              const ast::NodeId calleeNode(input.boundModule.tree()
                                               .node(site.node)
                                               .payload.words[ast::kCallExpressionCalleeWord]);
              auto capability =
                  rejectUnsupportedDirectCallArgument(site, input, factStoreBrands, calleeNode);
              if (capability != zc::none) { return zc::mv(ZC_ASSERT_NONNULL(capability)); }
            }
            if ((!isLiteralArgument && !isParameterArgument && !isReceiverFieldArgument &&
                 !(isLocalOrGlobalArgument && hasArgumentType) && enumVariantType == zc::none) ||
                !hasArgumentType || (isLiteralArgument && literal == zc::none)) {
              // A call argument whose shape the direct-call slice does not
              // admit (e.g. a binary expression) is legal source the body
              // slice cannot lower yet. Drain it as ZOM4099/ZOM4125 rather
              // than a missing-fact invariant.
              ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
                return zc::mv(drained);
              }
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            if (deferredLocalType != zc::none) {
              // The by-value aggregate argument's node-type fact is produced by
              // a later stage; its type was resolved from the binding above. A
              // parameter type disagreement is either a concrete-to-dyn
              // DynErase or an ordinary type error.
              if (argumentTypeId != value.parameters[index]) {
                auto parameterExistential =
                    erasableExistentialType(input.semanticTypes, value.parameters[index]);
                bool argumentErased = false;
                ZC_IF_SOME(existential, parameterExistential) {
                  ZC_IF_SOME(impl, selectDynEraseImpl(input, argumentTypeId, existential)) {
                    zc::Vector<checked::AssociatedTypeBindingData> bindings;
                    for (const auto& binding : existential.associatedBindings) {
                      bindings.add(
                          checked::AssociatedTypeBindingData{binding.associated, binding.type});
                    }
                    dynErases.add(
                        SelectedDynErase{argument, argumentTypeId, value.parameters[index],
                                         existential.principal.definition, impl, zc::mv(bindings),
                                         checked::CoercionSite::Argument});
                    argumentErased = true;
                  }
                }
                if (!argumentErased) {
                  ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
                    ZC_IF_SOME(callOwnerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
                      return attachRecoveryLedger(
                          rejectTypeMismatch(site, callOwnerOrdinal, value.parameters[index],
                                             argumentTypeId),
                          input, factStoreBrands);
                    }
                  }
                  return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                         site.key.schemaPreorder, zc::none, site.node,
                                         site.key.sourceSpan.clone(), factPath(site.primaryGroup));
                }
              }
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(checked::CheckedArgumentFact{
                  argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            if (receiverFieldType != zc::none) {
              // The receiver-field node-type fact is produced in a later stage;
              // its type was resolved from the field shape above. This slice
              // admits an exact-type scalar copy out of the receiver place, so a
              // parameter disagreement is an ordinary type error rather than a
              // coercion.
              if (argumentTypeId != value.parameters[index]) {
                ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
                  ZC_IF_SOME(callOwnerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
                    return attachRecoveryLedger(
                        rejectTypeMismatch(site, callOwnerOrdinal, value.parameters[index],
                                           argumentTypeId),
                        input, factStoreBrands);
                  }
                }
                return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(checked::CheckedArgumentFact{
                  argument, argumentTypeId, value.parameters[index], zc::mv(noAdjustment)});
              continue;
            }
            ZC_IF_SOME(type, argumentType) {
              if (type.value != value.parameters[index]) {
                // A concrete argument coerces to an erasable dyn parameter via
                // a concrete-to-dyn DynErase, mirroring the annotated
                // initializer decision. The adjustment is attached after the
                // witness store is frozen; here we only select the plan.
                auto parameterExistential =
                    erasableExistentialType(input.semanticTypes, value.parameters[index]);
                bool argumentErased = false;
                ZC_IF_SOME(existential, parameterExistential) {
                  ZC_IF_SOME(impl, selectDynEraseImpl(input, type.value, existential)) {
                    zc::Vector<checked::AssociatedTypeBindingData> bindings;
                    for (const auto& binding : existential.associatedBindings) {
                      bindings.add(
                          checked::AssociatedTypeBindingData{binding.associated, binding.type});
                    }
                    dynErases.add(SelectedDynErase{argument, type.value, value.parameters[index],
                                                   existential.principal.definition, impl,
                                                   zc::mv(bindings),
                                                   checked::CoercionSite::Argument});
                    argumentErased = true;
                  }
                }
                if (!argumentErased) {
                  const auto argumentSite = productionSite(
                      input.requirements.impl->productionSiteValues.asPtr(), argument);
                  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, argument)) {
                    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                      if (parameterExistential != zc::none) {
                        const auto& existentialValue = ZC_ASSERT_NONNULL(parameterExistential);
                        if (argumentSite != zc::none &&
                            hasImplForErasureOutsideSlice(input, type.value, existentialValue)) {
                          return attachRecoveryLedger(
                              rejectGenericErasureUnsupported(
                                  ZC_ASSERT_NONNULL(argumentSite), ownerOrdinal, type.value,
                                  existentialValue.principal.definition),
                              input, factStoreBrands);
                        }
                        if (argumentSite != zc::none) {
                          return attachRecoveryLedger(
                              rejectTraitNotImplemented(ZC_ASSERT_NONNULL(argumentSite),
                                                        ownerOrdinal, type.value,
                                                        existentialValue.principal.definition),
                              input, factStoreBrands);
                        }
                      }
                    }
                  }
                  // A concrete argument that does not unify with the declared
                  // parameter is an ordinary type error (ZOM4009), not a
                  // checker invariant.
                  ZC_IF_SOME(callOwner, enclosingBodyOwner(input.boundModule, site.node)) {
                    ZC_IF_SOME(callOwnerOrdinal, definitionPreorder(input.boundModule, callOwner)) {
                      return attachRecoveryLedger(
                          rejectTypeMismatch(site, callOwnerOrdinal, value.parameters[index],
                                             type.value),
                          input, factStoreBrands);
                    }
                  }
                  return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                         site.key.schemaPreorder, zc::none, site.node,
                                         site.key.sourceSpan.clone(), factPath(site.primaryGroup));
                }
              }
              if (isLiteralArgument) {
                ZC_IF_SOME(literalFact, literal) {
                  if (literalFact.value.node != argument || literalFact.value.type != type.value) {
                    return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                           site.key.schemaPreorder, zc::none, site.node,
                                           site.key.sourceSpan.clone(),
                                           factPath(site.primaryGroup));
                  }
                }
              }
              zc::Maybe<checked::CoercionAdjustment> noAdjustment;
              checkedArguments.add(checked::CheckedArgumentFact{
                  argument, type.value, value.parameters[index], zc::mv(noAdjustment)});
            }
          }
          if (!genericCarrierAdmitted) {
            // A type-correct generic call whose substituted carrier set is
            // outside the RFC 0056 first slice (e.g. identity<u8>) reaches
            // here only after ordinary argument conformance, so narrowing
            // (ZOM4077) and mismatch (ZOM4009) already took precedence.
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
          zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
          const identity::SemanticTypeId resultType =
              raisingResultType != zc::none ? ZC_ASSERT_NONNULL(raisingResultType) : value.success;
          calls.add(checked::CallFactMap::Entry{
              site.node,
              checked::TypedCallFact{
                  site.node,
                  checked::CheckedCallEnvelope{
                      checked::SelectedCallable(checked::DirectCallable{value.callee}),
                      value.calleeType, zc::mv(noReceiver), zc::mv(noReceiverMode),
                      zc::mv(noReceiverAdjustment), zc::mv(checkedArguments), value.success,
                      resultType, zc::mv(noSubstitutions), zc::mv(noWitnesses), value.raises},
                  site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
          // A raising call produces an ErrorUnionShapeFact so the error
          // operator checker can validate `?!` and `!!` against the call's
          // success and residual types.
          ZC_IF_SOME(raises, value.raises) {
            ZC_IF_SOME(unionType, raisingResultType) {
              errorUnionShapes.add(checked::ErrorUnionShapeFactMap::Entry{
                  site.node,
                  checked::ErrorUnionShapeFact{site.node, unionType, value.success, raises,
                                               checked::ErrorUnionShapeOrigin::RaisingCall,
                                               site.key.sourceSpan.clone()},
                  zc::Array<uint8_t>()});
            }
          }
        }
      } else if (site.production == BodyProductionKind::ReadIndex) {
        auto shape = readIndexShape(input, site.node, nodeTypes.asPtr());
        if (shape == zc::none) {
          // An index expression whose shape the read-index slice does not
          // admit (e.g. indexing a string) is legal source the body slice
          // cannot lower yet. Drain it as ZOM4099/ZOM4125 rather than a
          // missing-fact invariant.
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) {
          auto evidence = copyEvidence(input, value.elementType);
          if (evidence == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::MarkerObligation));
          }
          ZC_IF_SOME(copy, evidence) {
            producedType = value.elementType;
            zc::Maybe<checked::CoercionAdjustment> noBaseAdjustment;
            zc::Maybe<checked::CheckedArgumentFact> receiver;
            receiver = checked::CheckedArgumentFact{value.baseNode, value.collectionType,
                                                    value.collectionType, zc::mv(noBaseAdjustment)};
            zc::Maybe<signature::ReceiverMode> receiverMode = signature::ReceiverMode::Shared;
            zc::Vector<checked::ReceiverAdjustmentStep> adjustmentSteps;
            adjustmentSteps.add(checked::ReceiverAdjustmentStep::BorrowShared);
            zc::Maybe<checked::ReceiverAdjustment> receiverAdjustment;
            receiverAdjustment =
                checked::ReceiverAdjustment{value.collectionType, value.collectionType,
                                            zc::mv(adjustmentSteps), site.key.sourceSpan.clone()};
            zc::Vector<checked::CheckedArgumentFact> arguments;
            zc::Maybe<checked::CoercionAdjustment> noIndexAdjustment;
            arguments.add(checked::CheckedArgumentFact{value.indexNode, value.indexType,
                                                       value.indexType, zc::mv(noIndexAdjustment)});
            zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
            zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
            zc::Maybe<identity::SemanticTypeId> noRaises;
            calls.add(checked::CallFactMap::Entry{
                site.node,
                checked::TypedCallFact{
                    site.node,
                    checked::CheckedCallEnvelope{
                        checked::SelectedCallable(
                            checked::PrimitiveCallable{PrimitiveOperation::Index}),
                        value.collectionType, zc::mv(receiver), zc::mv(receiverMode),
                        zc::mv(receiverAdjustment), zc::mv(arguments), value.elementType,
                        value.elementType, zc::mv(noSubstitutions), zc::mv(noWitnesses),
                        zc::mv(noRaises)},
                    site.key.sourceSpan.clone()},
                zc::Array<uint8_t>()});
            zc::Vector<checked::PlaceProjection> projections;
            projections.add(checked::PlaceProjection(checked::IndexProjection{value.indexNode}));
            places.add(checked::PlaceFactMap::Entry{
                site.node,
                checked::CheckedPlaceFact{
                    site.node, checked::PlaceRoot(checked::CallableParameterPlaceRoot{value.base}),
                    zc::mv(projections), value.elementType, false, false},
                zc::Array<uint8_t>()});
            indexes.add(checked::IndexFactMap::Entry{
                site.node,
                checked::CheckedIndexFact{site.node, value.collectionType, value.indexType,
                                          value.elementType, checked::IndexAccessMode::Read,
                                          value.elementType},
                zc::Array<uint8_t>()});
            markerObligations.add(checked::MarkerObligationFactMap::Entry{
                site.node,
                checked::MarkerObligationFact{
                    site.node, value.elementType,
                    input.standardMarkers.definition(source::core::CoreSemanticRole::Copy),
                    checked::Polarity::Positive, zc::mv(copy)},
                zc::Array<uint8_t>()});
          }
        }
      } else if (site.production == BodyProductionKind::PrimitiveBinaryOperation) {
        auto shape =
            primitiveBinaryOperationShape(input, site.node, nodeTypes.asPtr(), literals.asPtr());
        if (shape == zc::none) {
          // The shape validator refuses both forms this slice cannot lower yet
          // and operations the operator is not defined for. Only the second is
          // a user error; report it as ZOM4029 for a comparison or ZOM4028 for
          // an arithmetic operation instead of a compiler invariant. Everything
          // else keeps the existing fail-closed rejection.
          auto invalidOperands = invalidBinaryOperandTypes(input, site.node, nodeTypes.asPtr());
          ZC_IF_SOME(operands, invalidOperands) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectInvalidBinaryOperands(site, ownerOrdinal, operands), input,
                    factStoreBrands);
              }
            }
          }
          // A binary whose operands are well-typed but whose result disagrees
          // with the annotation of the local it initializes (`let x: bool = a + b`)
          // is likewise a user error, and the same mismatch as the
          // bare-identifier form, so it reports ZOM4009.
          auto initializerMismatch =
              binaryInitializerTypeMismatch(input, site.node, nodeTypes.asPtr());
          ZC_IF_SOME(mismatch, initializerMismatch) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectTypeMismatch(site, ownerOrdinal, mismatch.declaredType,
                                       mismatch.producedType),
                    input, factStoreBrands);
              }
            }
          }
          // An operator the checker does not implement yet is specified language
          // syntax, not a compiler invariant, so it reports ZOM4103.
          ZC_IF_SOME(operation, unsupportedBinaryOperator(input, site.node)) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectUnsupportedBinaryOperator(site, ownerOrdinal, operation), input,
                    factStoreBrands);
              }
            }
          }
          // A supported operator with no operand the local-binary slice can
          // resolve (e.g. a module-level function used as a value, `g + 1`) is a
          // capability gap, not an invariant: drain it as ZOM4099.
          if (primitiveBinaryLacksReferenceOperand(input, site.node, nodeTypes.asPtr())) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input,
                    factStoreBrands);
              }
            }
          }
          // A well-typed binary whose shape the lowering slice cannot emit
          // (e.g. an arithmetic operation in a condition position) is a
          // capability gap, not an invariant. Drain it as ZOM4099/ZOM4125
          // rather than a missing-fact invariant.
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) {
          producedType = value.resultType;
          zc::Maybe<checked::CheckedArgumentFact> noReceiver;
          zc::Maybe<signature::ReceiverMode> noReceiverMode;
          zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
          zc::Vector<checked::CheckedArgumentFact> arguments;
          zc::Maybe<checked::CoercionAdjustment> noLeftAdjustment;
          zc::Maybe<checked::CoercionAdjustment> noRightAdjustment;
          arguments.add(checked::CheckedArgumentFact{value.leftNode, value.operandType,
                                                     value.operandType, zc::mv(noLeftAdjustment)});
          arguments.add(checked::CheckedArgumentFact{value.rightNode, value.operandType,
                                                     value.operandType, zc::mv(noRightAdjustment)});
          zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
          zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
          zc::Maybe<identity::SemanticTypeId> noRaises;
          calls.add(checked::CallFactMap::Entry{
              site.node,
              checked::TypedCallFact{
                  site.node,
                  checked::CheckedCallEnvelope{
                      checked::SelectedCallable(checked::PrimitiveCallable{value.operation}),
                      value.operandType, zc::mv(noReceiver), zc::mv(noReceiverMode),
                      zc::mv(noReceiverAdjustment), zc::mv(arguments), value.resultType,
                      value.resultType, zc::mv(noSubstitutions), zc::mv(noWitnesses),
                      zc::mv(noRaises)},
                  site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::PrimitiveUnaryOperation) {
        auto shape = primitiveUnaryOperationShape(input, site.node, nodeTypes.asPtr());
        if (shape == zc::none) {
          // The shape validator refuses both forms this slice cannot lower yet
          // and operands the operator is not defined for. Only the second is a
          // user error; report it as ZOM4132 instead of a compiler invariant.
          // Everything else keeps the existing fail-closed rejection.
          auto invalidOperands = invalidUnaryOperandTypes(input, site.node, nodeTypes.asPtr());
          ZC_IF_SOME(operands, invalidOperands) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectInvalidUnaryOperands(site, ownerOrdinal, operands), input,
                    factStoreBrands);
              }
            }
          }
          // A primitive unary operator whose operand type cannot be resolved
          // (e.g. a bare literal with no reference anchor) is a capability
          // gap, not a type error. Drain it as ZOM4099/ZOM4125 rather than a
          // missing-fact invariant.
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) {
          producedType = value.resultType;
          zc::Maybe<checked::CheckedArgumentFact> noReceiver;
          zc::Maybe<signature::ReceiverMode> noReceiverMode;
          zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
          zc::Vector<checked::CheckedArgumentFact> arguments;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          arguments.add(checked::CheckedArgumentFact{value.operandNode, value.operandType,
                                                     value.operandType, zc::mv(noAdjustment)});
          zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
          zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
          zc::Maybe<identity::SemanticTypeId> noRaises;
          calls.add(checked::CallFactMap::Entry{
              site.node,
              checked::TypedCallFact{
                  site.node,
                  checked::CheckedCallEnvelope{
                      checked::SelectedCallable(checked::PrimitiveCallable{value.operation}),
                      value.operandType, zc::mv(noReceiver), zc::mv(noReceiverMode),
                      zc::mv(noReceiverAdjustment), zc::mv(arguments), value.resultType,
                      value.resultType, zc::mv(noSubstitutions), zc::mv(noWitnesses),
                      zc::mv(noRaises)},
                  site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::PostfixIncrement) {
        // A postfix increment/decrement on a mutable owner local or callable
        // parameter reference. The HIR builder desugars the write to
        // `x = x + 1` (or `x = x - 1`), reusing the binary-write path. The
        // call fact records the primitive operation for downstream
        // verification; the result type is the operand type. A non-numeric
        // operand is a type error (ZOM4031); a numeric parameter that the
        // HIR builder cannot write yet stays a capability-gap drain.
        const auto& postfix = input.boundModule.tree().node(site.node);
        const auto postfixOperator = static_cast<ast::PostfixOperatorKind>(
            postfix.payload.words[ast::kPostfixExpressionOpWord]);
        const ast::NodeId operand(postfix.payload.words[ast::kPostfixExpressionOperandWord]);
        auto operandType = ownerLocalReferenceType(input, operand, nodeTypes.asPtr());
        if (operandType == zc::none) {
          operandType = callableParameterReferenceType(input, operand);
        }
        if (operandType == zc::none) {
          // A postfix increment/decrement whose operand type cannot be
          // resolved is legal source the body slice cannot lower yet. Drain
          // it as ZOM4099/ZOM4125 rather than a missing-fact invariant.
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        if (integerPrimitiveKind(input.semanticTypes, ZC_ASSERT_NONNULL(operandType)) == zc::none) {
          // The operand is not an integer primitive. Float operands are a
          // capability gap (the desugaring uses integer literal 1, not 1.0)
          // and keep the drain. Non-numeric operands (bool, char, str, unit,
          // aggregate) are a type error: report ZOM4031.
          const auto kind = primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(operandType));
          const bool isFloat =
              kind != zc::none && (ZC_ASSERT_NONNULL(kind) == type::semantic::PrimitiveKind::F32 ||
                                   ZC_ASSERT_NONNULL(kind) == type::semantic::PrimitiveKind::F64);
          if (isFloat) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(rejectPostfixUpdateRequiresNumeric(
                                              site, ownerOrdinal, ZC_ASSERT_NONNULL(operandType)),
                                          input, factStoreBrands);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        // An integer operand on a parameter (not a mutable owner local) is a
        // capability gap: the HIR binary-write path cannot write to
        // parameters yet. Drain as ZOM4099 rather than admitting a write the
        // backend cannot lower.
        if (!isMutableOwnerLocal(input.boundModule, operand)) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, operandType) {
          producedType = value;
          const auto primitiveOperation = postfixOperator == ast::PostfixOperatorKind::Increment
                                              ? PrimitiveOperation::PostIncrement
                                              : PrimitiveOperation::PostDecrement;
          zc::Maybe<checked::CheckedArgumentFact> noReceiver;
          zc::Maybe<signature::ReceiverMode> noReceiverMode;
          zc::Maybe<checked::ReceiverAdjustment> noReceiverAdjustment;
          zc::Vector<checked::CheckedArgumentFact> arguments;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          arguments.add(checked::CheckedArgumentFact{operand, value, value, zc::mv(noAdjustment)});
          zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
          zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
          zc::Maybe<identity::SemanticTypeId> noRaises;
          calls.add(checked::CallFactMap::Entry{
              site.node,
              checked::TypedCallFact{
                  site.node,
                  checked::CheckedCallEnvelope{
                      checked::SelectedCallable(checked::PrimitiveCallable{primitiveOperation}),
                      value, zc::mv(noReceiver), zc::mv(noReceiverMode),
                      zc::mv(noReceiverAdjustment), zc::mv(arguments), value, value,
                      zc::mv(noSubstitutions), zc::mv(noWitnesses), zc::mv(noRaises)},
                  site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::IntegerCast) {
        // An integer `as` cast over a scalar literal inner expression. The
        // literal adopts the cast target type, so the cast is a widening or
        // identity conversion that lowers to a no-op. The cast fact records
        // the source/target/result types for downstream verification.
        const auto& castNode = input.boundModule.tree().node(site.node);
        const ast::NodeId castExpr(castNode.payload.words[ast::kCastExpressionExprWord]);
        const ast::NodeId castTy(castNode.payload.words[ast::kCastExpressionTyWord]);
        auto targetType = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                          castTy, &input.importedSignatures);
        auto sourceType = factEntry(nodeTypes.asPtr(), castExpr);
        if (targetType == zc::none || sourceType == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto source = ZC_ASSERT_NONNULL(sourceType).value;
        const auto target = ZC_ASSERT_NONNULL(targetType);
        auto sourceKind = integerPrimitiveKind(input.semanticTypes, source);
        auto targetKind = integerPrimitiveKind(input.semanticTypes, target);
        if (sourceKind == zc::none) {
          // A non-integer scalar source (bool, string, char) cast to an integer
          // primitive is a genuine type error (ZOM4013), not a compiler
          // invariant. The admission gate already validated the target type.
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(rejectInvalidCast(site, ownerOrdinal, source, target),
                                          input, factStoreBrands);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        if (targetKind == zc::none) {
          // The admission gate (line ~7141) already validated that the target
          // resolves to an integer primitive. Reaching here with a non-integer
          // target is a compiler bug, not a user error.
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto castKind = ZC_ASSERT_NONNULL(sourceKind) <= ZC_ASSERT_NONNULL(targetKind)
                                  ? checked::CastKind::IntegerWiden
                                  : checked::CastKind::IntegerNarrowChecked;
        producedType = target;
        zc::Maybe<identity::ImplId> noImpl;
        zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
        zc::Vector<identity::DefId> noDynPath;
        casts.add(checked::CastFactMap::Entry{
            site.node,
            checked::CheckedCastFact{site.node, checked::CastMode::Guaranteed, castKind, source,
                                     target, target, zc::mv(noImpl), zc::mv(noWitnesses),
                                     zc::mv(noDynPath), checked::UnsafeRequirement::None,
                                     site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::ConditionalExpression) {
        // A ternary conditional expression `cond ? then : else`. The condition
        // is a bool literal or reference; both branches are scalar literals of
        // the same type. The result type is the branch type.
        const auto& condNode = input.boundModule.tree().node(site.node);
        const ast::NodeId condExpr(condNode.payload.words[ast::kConditionalExprCondWord]);
        const ast::NodeId thenExpr(condNode.payload.words[ast::kConditionalExprThenExprWord]);
        const ast::NodeId elseExpr(condNode.payload.words[ast::kConditionalExprElseExprWord]);
        auto condType = factEntry(nodeTypes.asPtr(), condExpr);
        auto thenType = factEntry(nodeTypes.asPtr(), thenExpr);
        auto elseType = factEntry(nodeTypes.asPtr(), elseExpr);
        if (condType == zc::none || thenType == zc::none || elseType == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto cond = ZC_ASSERT_NONNULL(condType).value;
        const auto then = ZC_ASSERT_NONNULL(thenType).value;
        const auto elseTy = ZC_ASSERT_NONNULL(elseType).value;
        auto condKind = primitiveKindOf(input.semanticTypes, cond);
        if (condKind == zc::none ||
            ZC_ASSERT_NONNULL(condKind) != type::semantic::PrimitiveKind::Bool) {
          // A ternary whose condition is not bool (e.g. an integer reference)
          // is a type error: the condition must have type bool. Report it as
          // ZOM4045 instead of a compiler invariant.
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(rejectConditionMustBeBool(site, ownerOrdinal, cond),
                                          input, factStoreBrands);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        if (then != elseTy) {
          // A ternary whose two branches carry different types is a type
          // error. Report it as ZOM4009 instead of a compiler invariant.
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, elseTy, then),
                                          input, factStoreBrands);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = then;
      } else if (site.production == BodyProductionKind::MatchExpression) {
        // A boolean match expression. The scrutinee is bool; all arm bodies
        // are scalar literals of the same type. The result type is the arm
        // body type.
        const auto& matchNode = input.boundModule.tree().node(site.node);
        const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchExprScrutineeWord]);
        const ast::NodeList arms{matchNode.payload.words[ast::kMatchExprArmsFirstWord],
                                 matchNode.payload.words[ast::kMatchExprArmsSizeWord]};
        auto scrutineeType = factEntry(nodeTypes.asPtr(), scrutinee);
        if (scrutineeType == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto scrutineeKind =
            primitiveKindOf(input.semanticTypes, ZC_ASSERT_NONNULL(scrutineeType).value);
        if (scrutineeKind == zc::none ||
            ZC_ASSERT_NONNULL(scrutineeKind) != type::semantic::PrimitiveKind::Bool) {
          // A match expression whose scrutinee is not bool (e.g. an integer or
          // enum reference) with bool literal patterns is a type error: the
          // scrutinee type must match the pattern type. The surface admission
          // confirms every arm carries a bool literal pattern, so the pattern
          // type is always bool. Report it as ZOM4133 instead of a compiler
          // invariant.
          auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
          ZC_IF_SOME(patternType, boolType) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectMatchScrutineePatternMismatch(
                        site, ownerOrdinal, ZC_ASSERT_NONNULL(scrutineeType).value, patternType),
                    input, factStoreBrands);
              }
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        zc::Maybe<identity::SemanticTypeId> firstArmType;
        for (size_t index = 0; index < arms.size; ++index) {
          const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
          const auto& arm = input.boundModule.tree().node(armId);
          const ast::NodeId body(arm.payload.words[ast::kMatchArmExprBodyWord]);
          auto bodyType = factEntry(nodeTypes.asPtr(), body);
          if (bodyType == zc::none) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          if (firstArmType == zc::none) {
            firstArmType = ZC_ASSERT_NONNULL(bodyType).value;
          } else if (ZC_ASSERT_NONNULL(firstArmType) != ZC_ASSERT_NONNULL(bodyType).value) {
            // A match expression whose arms carry different types is a type
            // error. Report it as ZOM4009 instead of a compiler invariant.
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectTypeMismatch(site, ownerOrdinal, ZC_ASSERT_NONNULL(firstArmType),
                                       ZC_ASSERT_NONNULL(bodyType).value),
                    input, factStoreBrands);
              }
            }
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
        }
        producedType = ZC_ASSERT_NONNULL(firstArmType);
      } else if (site.production == BodyProductionKind::LocalWrite) {
        const auto& assignment = input.boundModule.tree().node(site.node);
        const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
        producedType = ownerLocalReferenceType(input, target, nodeTypes.asPtr());
        if (producedType == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
      } else if (site.production == BodyProductionKind::OwnerLocalFieldWrite) {
        const auto& assignment = input.boundModule.tree().node(site.node);
        const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
        auto targetType = factEntry(nodeTypes.asPtr(), target);
        auto targetPlace = factEntry(places.asPtr(), target);
        if (targetType == zc::none || targetPlace == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(type, targetType) {
          ZC_IF_SOME(place, targetPlace) {
            if (place.value.type != type.value) {
              return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            if (!place.value.mutablePlace) {
              // ZOM4024: a write to a non-mut field through a mut owner local
              auto fieldName =
                  identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                      ast::IdentId(input.boundModule.tree()
                                       .node(target)
                                       .payload.words[ast::kMemberExpressionPropertyWord])));
              ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                  return attachRecoveryLedger(
                      rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)),
                      input, factStoreBrands);
                }
              }
              return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            producedType = type.value;
          }
        }
      } else if (site.production == BodyProductionKind::ReceiverFieldWrite) {
        const auto& assignment = input.boundModule.tree().node(site.node);
        const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
        auto targetShape = thisReceiverFieldShape(input, target);
        auto destructorTargetShape = targetShape != zc::none
                                         ? zc::Maybe<DestructorFieldShape>{zc::none}
                                         : destructorFieldShape(input, target);
        if (targetShape == zc::none && destructorTargetShape == zc::none) {
          return rejectMethodCallCapability(site, input, factStoreBrands,
                                            unsupportedThisFieldAccess(input, target));
        }
        if (targetShape != zc::none && !ZC_ASSERT_NONNULL(targetShape).receiverMutable) {
          // A field write through a shared receiver is the same mutation error
          // as writing an immutable variable, naming the implicit receiver.
          zc::Maybe<uint32_t> ownerOrdinal;
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ownerOrdinal = definitionPreorder(input.boundModule, owner);
          }
          if (ownerOrdinal == zc::none) {
            return rejectMethodCallCapability(site, input, factStoreBrands,
                                              unsupportedThisFieldAccess(input, target));
          }
          return attachRecoveryLedger(
              rejectCannotMutateSharedReceiver(site, ZC_ASSERT_NONNULL(ownerOrdinal)), input,
              factStoreBrands);
        }
        auto targetType = factEntry(nodeTypes.asPtr(), target);
        auto targetPlace = factEntry(places.asPtr(), target);
        if (targetType == zc::none || targetPlace == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(type, targetType) {
          ZC_IF_SOME(place, targetPlace) {
            if (place.value.type != type.value || !place.value.mutablePlace) {
              return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            producedType = type.value;
          }
        }
      } else if (site.production == BodyProductionKind::RawPointerWrite) {
        const auto& assignment = input.boundModule.tree().node(site.node);
        const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
        const ast::NodeId operand(
            input.boundModule.tree().node(target).payload.words[ast::kUnaryExpressionOperandWord]);
        auto pointerType = callableParameterReferenceType(input, operand);
        if (pointerType == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(type, pointerType) {
          auto lookup = input.semanticTypes.get(type);
          if (!lookup.is<type::SemanticTypeLookup>()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          const auto& data = lookup.get<type::SemanticTypeLookup>().data();
          if (!data.is<type::semantic::RawPointerTypeData>()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          const auto& rawPointer = data.get<type::semantic::RawPointerTypeData>();
          if (rawPointer.mutability != type::semantic::Mutability::Mutable) {
            zc::Maybe<uint32_t> ownerOrdinal;
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ownerOrdinal = definitionPreorder(input.boundModule, owner);
            }
            if (ownerOrdinal == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            auto operandName =
                identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                    ast::IdentId(input.boundModule.tree()
                                     .node(operand)
                                     .payload.words[ast::kIdentExprNameWord])));
            return attachRecoveryLedger(
                rejectCannotMutateImmutableVariable(site, ZC_ASSERT_NONNULL(ownerOrdinal),
                                                    zc::mv(operandName)),
                input, factStoreBrands);
          }
          // The unsafe-operation fact is produced by the ReferenceDereference
          // production on the deref node; the write site only needs to
          // contribute its node-type fact (the pointee type) so the
          // assignment type-match check and the enclosing unsafe-block
          // tail-expression lookup can resolve it.
          producedType = rawPointer.pointee;
        }
      } else if (site.production == BodyProductionKind::ArrayElementWrite) {
        // A constant-index array element write (`a[0] = <literal>`) on a
        // mutable fixed-size array local. The write is dead when the
        // enclosing return folds from the same array: the read folds to a
        // constant and the write elides at the HIR level. The site only
        // contributes its node-type fact (the element type) so the
        // assignment type-match check can resolve it. No Place fact is
        // required: the fold path adds only a Literal requirement for
        // IndexExpression nodes.
        const auto& tree = input.boundModule.tree();
        const auto& assignment = tree.node(site.node);
        const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
        const auto& indexSyntax = tree.node(target);
        const ast::NodeId base(indexSyntax.payload.words[ast::kIndexExpressionObjectWord]);
        const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), base);
        if (binding == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto initializer =
            ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(binding));
        if (initializer == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto declared = ownerLocalInitializerDeclaredType(
            input.boundModule, input.identities, input.semanticTypes,
            ZC_ASSERT_NONNULL(initializer), &input.importedSignatures);
        if (declared == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto arrayLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declared));
        if (!arrayLookup.is<type::SemanticTypeLookup>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& arrayData = arrayLookup.get<type::SemanticTypeLookup>().data();
        if (!arrayData.is<type::semantic::FixedArrayTypeData>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = arrayData.get<type::semantic::FixedArrayTypeData>().element;
      } else if (site.production == BodyProductionKind::OwnerLocalFieldReference) {
        auto thisShape = thisReceiverFieldShape(input, site.node);
        auto destructorShape = thisShape != zc::none ? zc::Maybe<DestructorFieldShape>{zc::none}
                                                     : destructorFieldShape(input, site.node);
        auto shape = (thisShape != zc::none || destructorShape != zc::none)
                         ? zc::none
                         : ownerLocalFieldShape(input, site.node, nodeTypes.asPtr());
        auto parameterShape =
            (thisShape != zc::none || destructorShape != zc::none || shape != zc::none)
                ? zc::none
                : parameterFieldShape(input, site.node, nodeTypes.asPtr());
        if (thisShape == zc::none && destructorShape == zc::none && shape == zc::none &&
            parameterShape == zc::none) {
          auto unsupportedThisField = unsupportedThisFieldAccess(input, site.node);
          if (unsupportedThisField != zc::none) {
            return rejectMethodCallCapability(site, input, factStoreBrands,
                                              zc::mv(unsupportedThisField));
          }
          // A member read on a primitive receiver (such as `str.length`) or an
          // unknown member of a closed nominal receiver is legal source the
          // body slice cannot lower. Inside an inherent method it drains with
          // the method capability code exactly like an unresolvable identifier
          // reference; in a free function body it is ZOM4099.
          if (isUnsupportedResolvedMemberRead(input, nodeTypes.asPtr(), site.node)) {
            ZC_IF_SOME(method, enclosingMethodName(input, site.node)) {
              return rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(method));
            }
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input,
                    factStoreBrands);
              }
            }
          }
          return rejectMethodCallCapability(site, input, factStoreBrands,
                                            unsupportedThisFieldAccess(input, site.node));
        }
        ZC_IF_SOME(value, thisShape) {
          producedType = value.fieldType;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          members.add(checked::MemberFactMap::Entry{
              site.node,
              checked::CheckedMemberFact{site.node, value.receiverType, value.field,
                                         value.fieldType, zc::mv(noAdjustment)},
              zc::Array<uint8_t>()});
          zc::Vector<checked::PlaceProjection> projections;
          projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
          // A place reached through a mutable receiver is itself mutable; the
          // receiver field-write arm requires that bit on its target.
          places.add(checked::PlaceFactMap::Entry{
              site.node,
              checked::CheckedPlaceFact{
                  site.node,
                  checked::PlaceRoot(checked::CallableParameterPlaceRoot{value.receiverParameter}),
                  zc::mv(projections), value.fieldType, value.receiverMutable, true},
              zc::Array<uint8_t>()});
        }
        ZC_IF_SOME(value, destructorShape) {
          producedType = value.fieldType;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          members.add(checked::MemberFactMap::Entry{
              site.node,
              checked::CheckedMemberFact{site.node, value.receiverType, value.field,
                                         value.fieldType, zc::mv(noAdjustment)},
              zc::Array<uint8_t>()});
          zc::Vector<checked::PlaceProjection> projections;
          projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
          // The destruction place is represented as a temporary root keyed by
          // the `this` expression node. The HIR builder dead-folds the store
          // when the destructor is never called, so the root is only used for
          // checker-internal place validation.
          const ast::NodeId object(input.boundModule.tree()
                                       .node(site.node)
                                       .payload.words[ast::kMemberExpressionObjectWord]);
          places.add(checked::PlaceFactMap::Entry{
              site.node,
              checked::CheckedPlaceFact{site.node,
                                        checked::PlaceRoot(checked::TemporaryPlaceRoot{object}),
                                        zc::mv(projections), value.fieldType, true, true},
              zc::Array<uint8_t>()});
        }
        ZC_IF_SOME(value, shape) {
          producedType = value.fieldType;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          members.add(checked::MemberFactMap::Entry{
              site.node,
              checked::CheckedMemberFact{site.node, value.receiverType, value.field,
                                         value.fieldType, zc::mv(noAdjustment)},
              zc::Array<uint8_t>()});
          zc::Vector<checked::PlaceProjection> projections;
          projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
          places.add(checked::PlaceFactMap::Entry{
              site.node,
              checked::CheckedPlaceFact{
                  site.node, checked::PlaceRoot(checked::OwnerLocalPlaceRoot{value.binding}),
                  zc::mv(projections), value.fieldType, value.mutablePlace, true},
              zc::Array<uint8_t>()});
        }
        ZC_IF_SOME(value, parameterShape) {
          producedType = value.fieldType;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          members.add(checked::MemberFactMap::Entry{
              site.node,
              checked::CheckedMemberFact{site.node, value.receiverType, value.field,
                                         value.fieldType, zc::mv(noAdjustment)},
              zc::Array<uint8_t>()});
          zc::Vector<checked::PlaceProjection> projections;
          projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
          places.add(checked::PlaceFactMap::Entry{
              site.node,
              checked::CheckedPlaceFact{
                  site.node,
                  checked::PlaceRoot(checked::CallableParameterPlaceRoot{value.parameter}),
                  zc::mv(projections), value.fieldType, false, true},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::OwnerLocalMethodReference) {
        ast::NodeId callNode;
        ast::visitTreePreOrder(
            input.boundModule.tree(), input.boundModule.tree().root(),
            [&](ast::NodeId node, const ast::Node& syntax) {
              if (syntax.kind == ast::SyntaxKind::CallExpression &&
                  ast::NodeId(syntax.payload.words[ast::kCallExpressionCalleeWord]) == site.node) {
                callNode = node;
              }
            });
        zc::Maybe<ast::NodeId> immutableReceiver;
        auto shape =
            concreteMethodCallShape(input, callNode, nodeTypes.asPtr(), &immutableReceiver);
        if (shape == zc::none) { shape = thisReceiverMethodCallShape(input, callNode); }
        if (shape == zc::none) { shape = destructorSelfCallShape(input, callNode); }
        if (shape == zc::none) {
          shape = devirtualizedMethodCallShape(input, callNode, nodeTypes.asPtr());
        }
        if (shape == zc::none) { shape = dynMethodCallShape(input, callNode, nodeTypes.asPtr()); }
        if (shape == zc::none) {
          shape =
              concreteImplMethodCallShape(input, callNode, nodeTypes.asPtr(), &immutableReceiver);
        }
        if (shape == zc::none) {
          if (immutableReceiver != zc::none) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, callNode)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                auto receiverName =
                    identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                        ast::IdentId(input.boundModule.tree()
                                         .node(ZC_ASSERT_NONNULL(immutableReceiver))
                                         .payload.words[ast::kIdentExprNameWord])));
                return attachRecoveryLedger(
                    rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(receiverName)),
                    input, factStoreBrands);
              }
            }
          }
          // Resolve the callee name without the lowering shape's gates so a
          // wrong argument count is ZOM4036 and an unknown or unlowered method
          // drains ZOM4125 instead of an invariant.
          const auto& referenceTree = input.boundModule.tree();
          const ast::NodeList referenceArguments{
              referenceTree.node(callNode).payload.words[ast::kCallExpressionArgsFirstWord],
              referenceTree.node(callNode).payload.words[ast::kCallExpressionArgsSizeWord]};
          auto referenceName = receiverMethodCallName(input, nodeTypes.asPtr(), callNode);
          ZC_IF_SOME(resolved, referenceName) {
            if (resolved.methodResolved && referenceTree.contains(referenceArguments) &&
                referenceArguments.size != resolved.parameterCount) {
              ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, callNode)) {
                ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                  return attachRecoveryLedger(
                      rejectCallArgumentCount(site, ownerOrdinal, resolved.parameterCount,
                                              referenceArguments.size),
                      input, factStoreBrands);
                }
              }
            }
            return rejectMethodCallCapability(site, input, factStoreBrands,
                                              zc::mv(ZC_ASSERT_NONNULL(referenceName).name));
          }
          if (auto spelled = memberCallName(input, callNode); spelled != zc::none) {
            return rejectMethodCallCapability(site, input, factStoreBrands, zc::mv(spelled));
          }
          return rejectMethodCallCapability(
              site, input, factStoreBrands,
              unsupportedSharedReceiverInherentMethodCall(input, nodeTypes.asPtr(), callNode));
        }
        ZC_IF_SOME(value, shape) {
          producedType = value.calleeType;
          zc::Maybe<checked::CoercionAdjustment> noAdjustment;
          members.add(checked::MemberFactMap::Entry{
              site.node,
              checked::CheckedMemberFact{site.node, value.receiverSourceType, value.method,
                                         value.calleeType, zc::mv(noAdjustment)},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::ReferenceDereference) {
        const auto& syntax = input.boundModule.tree().node(site.node);
        const ast::NodeId source(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
        auto sourceType = referenceSourceType(input, source, nodeTypes.asPtr());
        if (sourceType == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(type, sourceType) {
          auto lookup = input.semanticTypes.get(type);
          if (!lookup.is<type::SemanticTypeLookup>()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          const auto& data = lookup.get<type::SemanticTypeLookup>().data();
          if (data.is<type::semantic::ReferenceTypeData>()) {
            producedType = data.get<type::semantic::ReferenceTypeData>().referent;
          } else if (data.is<type::semantic::RawPointerTypeData>()) {
            const auto& rawPointer = data.get<type::semantic::RawPointerTypeData>();
            // A raw-pointer dereference is an unsafe operation. Find the
            // nearest enclosing unsafe block (if any) to decide whether the
            // operation is acknowledged.
            auto enclosing = enclosingUnsafeBlock(input.boundModule.tree(),
                                                  input.boundModule.tree().root(), site.node);
            const bool acknowledged = enclosing != zc::none;
            unsafeOperations.add(checked::UnsafeOperationFactMap::Entry{
                site.node,
                checked::UnsafeScopeFact{site.node, checked::UnsafeOperation::RawDereference,
                                         zc::mv(enclosing), acknowledged},
                zc::Array<uint8_t>()});
            producedType = rawPointer.pointee;
          } else {
            // A dereference whose source is neither a reference nor a raw
            // pointer is an ordinary user type error (ZOM4030), not a
            // compiler invariant.
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(rejectDereferenceNonReference(site, ownerOrdinal, type),
                                            input, factStoreBrands);
              }
            }
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
        }
      } else if (site.production == BodyProductionKind::ReferenceReborrow) {
        auto shape = referenceReborrowShape(input, site.node, nodeTypes.asPtr());
        if (shape == zc::none) {
          // A plain `&param` or `&mut param` borrow is legal source the body
          // slice cannot lower yet (only the `&*x` reborrow shape is admitted).
          // Drain it as ZOM4099/ZOM4125 rather than a missing-fact invariant.
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) { producedType = value.sourceType; }
      } else if (site.production == BodyProductionKind::LocalBorrow) {
        auto shape = localBorrowShape(input, site.node, nodeTypes.asPtr());
        if (shape == zc::none) {
          // A borrow of an owner local whose initializer type cannot be
          // resolved at the borrow's stage is legal source the body slice
          // cannot lower yet. Drain it as ZOM4099/ZOM4125 rather than a
          // missing-fact invariant.
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) { producedType = value.type; }
      } else if (site.production == BodyProductionKind::StructLiteral) {
        // Struct literals are processed in the reverse-order pre-pass above so
        // nested literals have their types available. When the pre-pass already
        // produced the type, reuse it and skip re-building the aggregate facts.
        // The return-value erasure check below still runs in the main loop.
        ZC_IF_SOME(existing, factEntry(nodeTypes.asPtr(), site.node)) {
          producedType = existing.value;
        } else {
          auto built = buildStructLiteral(input, site.node, nodeTypes.asPtr());
          if (built == zc::none) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::Aggregate));
          }
          ZC_IF_SOME(result, built) {
            if (result.is<StructLiteralRejection>()) {
              const auto& rejection = result.get<StructLiteralRejection>();
              // Mirrors the pre-pass drain: a field value whose NodeType fact
              // is produced in a later stage drains as a capability rejection
              // rather than an invariant.
              if (rejection.kind == StructLiteralRejection::Kind::UnsupportedFieldValue) {
                ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
                  return zc::mv(drained);
                }
              }
              ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                  switch (rejection.kind) {
                    case StructLiteralRejection::Kind::UnknownField:
                    case StructLiteralRejection::Kind::DuplicateField: {
                      ZC_IF_SOME(name, rejection.name) {
                        zc::Vector<checked::CheckerDisplayArgument> arguments;
                        arguments.add(checked::CheckerDisplayArgument(
                            checked::IdentifierDisplayArg{name.clone()}));
                        const auto diagnostic =
                            rejection.kind == StructLiteralRejection::Kind::UnknownField
                                ? checked::CheckerErrorId::UnknownStructField()
                                : checked::CheckerErrorId::DuplicateStructField();
                        return attachRecoveryLedger(
                            rejectAggregateLiteralField(site, ownerOrdinal, diagnostic,
                                                        zc::mv(arguments)),
                            input, factStoreBrands);
                      }
                      break;
                    }
                    case StructLiteralRejection::Kind::MissingField: {
                      ZC_IF_SOME(field, rejection.field) {
                        zc::Vector<checked::CheckerDisplayArgument> arguments;
                        arguments.add(
                            checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{field}));
                        return attachRecoveryLedger(
                            rejectAggregateLiteralField(
                                site, ownerOrdinal, checked::CheckerErrorId::MissingStructField(),
                                zc::mv(arguments)),
                            input, factStoreBrands);
                      }
                      break;
                    }
                    case StructLiteralRejection::Kind::UnsupportedIntegerField:
                      return attachRecoveryLedger(
                          rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal), input,
                          factStoreBrands);
                    case StructLiteralRejection::Kind::UnsupportedFieldValue:
                      // Already drained above via drainUnsupportedBodyConstruct;
                      // if that returned none the fallthrough invariant stands.
                      break;
                    case StructLiteralRejection::Kind::TypeMismatch:
                      ZC_IF_SOME(expected, rejection.expectedType) {
                        ZC_IF_SOME(actual, rejection.actualType) {
                          return attachRecoveryLedger(
                              rejectTypeMismatch(site, ownerOrdinal, expected, actual), input,
                              factStoreBrands);
                        }
                      }
                      break;
                  }
                }
              }
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(),
                                     factPath(CheckedFactGroup::Aggregate));
            }
            auto& value = result.get<StructLiteralShape>();
            producedType = value.type;
            // Per-field concrete-to-existential erasures participate in witness
            // store construction; their AggregateElementFact.adjustment is
            // patched after the witness store freezes.
            for (auto& fe : value.fieldErasures) {
              zc::Vector<checked::AssociatedTypeBindingData> bindings;
              dynErases.add(SelectedDynErase{fe.valueNode, fe.sourceType, fe.targetType,
                                             fe.interface, fe.impl, zc::mv(bindings),
                                             checked::CoercionSite::AggregateField});
            }
            aggregates.add(checked::AggregateFactMap::Entry{
                site.node,
                checked::CheckedAggregateFact{
                    site.node, checked::AggregateKind(checked::NominalAggregate{value.definition}),
                    value.type, zc::mv(value.elements), site.key.sourceSpan.clone()},
                zc::Array<uint8_t>()});
            // A concrete struct literal assigned to an annotated dyn existential
            // is a concrete-to-dyn coercion, not a mismatch, when a unique
            // applicable impl exists. Mirrors the identifier-reference erasure
            // decision so `let a: dyn Animal = Dog { ... }` records the erase.
            ZC_IF_SOME(produced, producedType) {
              ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(
                                       input.boundModule, input.identities, input.semanticTypes,
                                       site.node, &input.importedSignatures)) {
                if (declared != produced) {
                  auto existentialRef = erasableExistentialType(input.semanticTypes, declared);
                  bool erased = false;
                  ZC_IF_SOME(existential, existentialRef) {
                    ZC_IF_SOME(impl, selectDynEraseImpl(input, produced, existential)) {
                      zc::Vector<checked::AssociatedTypeBindingData> bindings;
                      for (const auto& binding : existential.associatedBindings) {
                        bindings.add(
                            checked::AssociatedTypeBindingData{binding.associated, binding.type});
                      }
                      dynErases.add(SelectedDynErase{
                          site.node, produced, declared, existential.principal.definition, impl,
                          zc::mv(bindings), checked::CoercionSite::AnnotatedInitializer});
                      erased = true;
                    }
                  }
                  if (!erased) {
                    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                      ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                        if (existentialRef != zc::none) {
                          const auto& existentialValue = ZC_ASSERT_NONNULL(existentialRef);
                          if (hasImplForErasureOutsideSlice(input, produced, existentialValue)) {
                            return attachRecoveryLedger(rejectGenericErasureUnsupported(
                                                            site, ownerOrdinal, produced,
                                                            existentialValue.principal.definition),
                                                        input, factStoreBrands);
                          }
                          return attachRecoveryLedger(
                              rejectTraitNotImplemented(site, ownerOrdinal, produced,
                                                        existentialValue.principal.definition),
                              input, factStoreBrands);
                        }
                        return attachRecoveryLedger(
                            rejectTypeMismatch(site, ownerOrdinal, declared, produced), input,
                            factStoreBrands);
                      }
                    }
                  }
                }
              }
            }
          }
        }
      } else if (site.production == BodyProductionKind::ArrayLiteral) {
        // The array pre-pass has already built the aggregate and type facts.
        auto existing = factEntry(nodeTypes.asPtr(), site.node);
        if (existing == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Aggregate));
        }
        producedType = ZC_ASSERT_NONNULL(existing).value;
      } else if (site.production == BodyProductionKind::TupleLiteral) {
        // Tuple literals are processed in the reverse-order pre-pass above so
        // nested literals have their types available. When the pre-pass already
        // produced the type, reuse it and skip re-building the aggregate facts.
        ZC_IF_SOME(existing, factEntry(nodeTypes.asPtr(), site.node)) {
          producedType = existing.value;
        } else {
          auto built = buildTupleLiteral(input, site.node, nodeTypes.asPtr());
          if (built == zc::none) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::Aggregate));
          }
          ZC_IF_SOME(value, built) {
            producedType = value.type;
            aggregates.add(checked::AggregateFactMap::Entry{
                site.node,
                checked::CheckedAggregateFact{
                    site.node, checked::AggregateKind(checked::TupleAggregate{}), value.type,
                    zc::mv(value.elements), site.key.sourceSpan.clone()},
                zc::Array<uint8_t>()});
          }
        }
      } else if (site.production == BodyProductionKind::ErrorOperator) {
        const auto& postfix = input.boundModule.tree().node(site.node);
        const auto operation = static_cast<ast::PostfixOperatorKind>(
            postfix.payload.words[ast::kPostfixExpressionOpWord]);
        const ast::NodeId operand(postfix.payload.words[ast::kPostfixExpressionOperandWord]);
        auto operandFact = factEntry(nodeTypes.asPtr(), operand);
        if (operandFact == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(operandType, operandFact) {
          auto owner = enclosingBodyOwner(input.boundModule, site.node);
          if (owner == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          ZC_IF_SOME(ownerDef, owner) {
            auto ownerPreorder = definitionPreorder(input.boundModule, ownerDef);
            if (ownerPreorder == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, ownerDef, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
              // Look up the ErrorUnionShapeFact produced by the operand (a
              // raising call). A missing shape means the operand is not an
              // error union, which is a user error (ZOM4032 or ZOM4026).
              auto shapeFact = factEntry(errorUnionShapes.asPtr(), operand);
              if (shapeFact == zc::none) {
                return attachRecoveryLedger(
                    rejectNonUnionErrorOperator(site, ownerOrdinal, operandType.value, operation),
                    input, factStoreBrands);
              }
              ZC_IF_SOME(shape, shapeFact) {
                // A degenerate union (fewer than two alternatives) is a user
                // error (ZOM4033).
                auto unionLookup = input.semanticTypes.get(shape.value.valueType);
                if (!unionLookup.is<type::SemanticTypeLookup>()) {
                  return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                         site.key.schemaPreorder, zc::none, site.node,
                                         site.key.sourceSpan.clone(), factPath(site.primaryGroup));
                }
                const auto& unionData = unionLookup.get<type::SemanticTypeLookup>().data();
                if (!unionData.is<type::semantic::UnionTypeData>() ||
                    unionData.get<type::semantic::UnionTypeData>().alternatives.size() < 2) {
                  return attachRecoveryLedger(rejectErrorUnionEmpty(site, ownerOrdinal), input,
                                              factStoreBrands);
                }
                zc::Maybe<identity::SemanticTypeId> enclosingRaises;
                if (operation == ast::PostfixOperatorKind::ErrorPropagate) {
                  // `?!` requires the enclosing function to declare a raises
                  // clause that accepts the residual type.
                  enclosingRaises = callableRaises(input.signatureFacts, ownerDef);
                  if (enclosingRaises == zc::none) {
                    // The enclosing function has no raises clause at all.
                    // Use the residual type as the "produced" type for the
                    // diagnostic since there is no enclosing raises to compare
                    // against.
                    return attachRecoveryLedger(
                        rejectErrorPropagateOutsideRaises(
                            site, ownerOrdinal, shape.value.residualType, shape.value.residualType),
                        input, factStoreBrands);
                  }
                  ZC_IF_SOME(raises, enclosingRaises) {
                    bool accepted =
                        residualAcceptedByRaises(input, shape.value.residualType, raises);
                    if (!accepted) {
                      return attachRecoveryLedger(
                          rejectErrorPropagateOutsideRaises(site, ownerOrdinal,
                                                            shape.value.residualType, raises),
                          input, factStoreBrands);
                    }
                  }
                }
                // The operator is valid. Produce the ErrorOperatorFact and set
                // the produced type to the success type.
                producedType = shape.value.successType;
                const auto opKind = operation == ast::PostfixOperatorKind::ErrorPropagate
                                        ? checked::ErrorOperatorKind::Propagate
                                        : checked::ErrorOperatorKind::ForcedUnwrap;
                errorOperators.add(checked::ErrorOperatorFactMap::Entry{
                    site.node,
                    checked::ErrorOperatorFact{site.node, opKind, shape.value.valueType,
                                               shape.value.successType, shape.value.residualType,
                                               enclosingRaises, site.key.sourceSpan.clone()},
                    zc::Array<uint8_t>()});
              }
            }
          }
        }
      } else if (site.production == BodyProductionKind::EnumVariantValue) {
        // A qualified enum variant access `Enum::Variant`. The variant must be
        // a unit variant (empty payload); the enum type is the produced type.
        // The variant discriminant is emitted as an integer literal fact so the
        // HIR builder can lower it to a scalar constant.
        auto shape = enumVariantValueShape(input, site.node);
        if (shape == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) {
          producedType = value.enumType;
          // Build the big-endian magnitude of the discriminant, stripping
          // leading zero bytes so zero is an empty magnitude.
          zc::Vector<uint8_t> bytes;
          uint64_t remaining = value.discriminant;
          while (remaining != 0) {
            bytes.add(static_cast<uint8_t>(remaining & 0xff));
            remaining >>= 8;
          }
          auto magnitude = zc::heapArray<uint8_t>(bytes.size());
          for (size_t index = 0; index < bytes.size(); ++index) {
            magnitude[index] = bytes[bytes.size() - index - 1];
          }
          literals.add(checked::LiteralFactMap::Entry{
              site.node,
              checked::CheckedLiteralFact{
                  site.node,
                  signature::CanonicalConstValue::integer(signature::CanonicalInteger{
                      signature::IntegerSign::NonNegative, zc::mv(magnitude)}),
                  value.enumType, site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
          // A concrete enum variant value assigned to an annotated dyn
          // existential is a concrete-to-dyn coercion, not a mismatch, when a
          // unique applicable impl exists. Mirrors the struct-literal and
          // identifier-reference erasure decisions so
          // `let c: dyn RedCheck = Color::Red;` records the erase.
          ZC_IF_SOME(produced, producedType) {
            ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(
                                     input.boundModule, input.identities, input.semanticTypes,
                                     site.node, &input.importedSignatures)) {
              if (declared != produced) {
                auto existentialRef = erasableExistentialType(input.semanticTypes, declared);
                bool erased = false;
                ZC_IF_SOME(existential, existentialRef) {
                  ZC_IF_SOME(impl, selectDynEraseImpl(input, produced, existential)) {
                    zc::Vector<checked::AssociatedTypeBindingData> bindings;
                    for (const auto& binding : existential.associatedBindings) {
                      bindings.add(
                          checked::AssociatedTypeBindingData{binding.associated, binding.type});
                    }
                    dynErases.add(SelectedDynErase{
                        site.node, produced, declared, existential.principal.definition, impl,
                        zc::mv(bindings), checked::CoercionSite::AnnotatedInitializer});
                    erased = true;
                  }
                }
                if (!erased) {
                  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
                    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                      if (existentialRef != zc::none) {
                        const auto& existentialValue = ZC_ASSERT_NONNULL(existentialRef);
                        if (hasImplForErasureOutsideSlice(input, produced, existentialValue)) {
                          return attachRecoveryLedger(rejectGenericErasureUnsupported(
                                                          site, ownerOrdinal, produced,
                                                          existentialValue.principal.definition),
                                                      input, factStoreBrands);
                        }
                        return attachRecoveryLedger(
                            rejectTraitNotImplemented(site, ownerOrdinal, produced,
                                                      existentialValue.principal.definition),
                            input, factStoreBrands);
                      }
                      return attachRecoveryLedger(
                          rejectTypeMismatch(site, ownerOrdinal, declared, produced), input,
                          factStoreBrands);
                    }
                  }
                }
              }
            }
          }
        }
      } else if (site.production == BodyProductionKind::StringLengthFold) {
        // A `s.length` read on a string-literal-initialized local folds to the
        // string's UTF-8 byte length at compile time. The classification
        // precondition (the local initializer is a string literal) guarantees
        // the receiver type is Str, so no node-type lookup is needed. The
        // folded value is emitted as an i32 integer literal fact so the HIR
        // builder lowers it to a scalar constant.
        const auto& tree = input.boundModule.tree();
        const auto& member = tree.node(site.node);
        const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
        const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), object);
        const auto initializer =
            binding == zc::none
                ? zc::none
                : ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(binding));
        if (initializer == zc::none || !tree.contains(ZC_ASSERT_NONNULL(initializer)) ||
            tree.node(ZC_ASSERT_NONNULL(initializer)).kind != ast::SyntaxKind::StringLiteralExpr) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& literalSyntax = tree.node(ZC_ASSERT_NONNULL(initializer));
        zc::Maybe<zc::StringPtr> text;
        try {
          text = tree.string(
              ast::StringId(literalSyntax.payload.words[ast::kStringLiteralExprValueWord]));
        } catch (const zc::Exception&) { text = zc::none; }
        if (text == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto i32Type = internPrimitiveKind(input, type::semantic::PrimitiveKind::I32);
        if (i32Type == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = ZC_ASSERT_NONNULL(i32Type);
        // Build the big-endian magnitude of the byte length, stripping leading
        // zero bytes so zero is an empty magnitude.
        zc::Vector<uint8_t> bytes;
        uint64_t remaining = ZC_ASSERT_NONNULL(text).size();
        while (remaining != 0) {
          bytes.add(static_cast<uint8_t>(remaining & 0xff));
          remaining >>= 8;
        }
        auto magnitude = zc::heapArray<uint8_t>(bytes.size());
        for (size_t index = 0; index < bytes.size(); ++index) {
          magnitude[index] = bytes[bytes.size() - index - 1];
        }
        literals.add(checked::LiteralFactMap::Entry{
            site.node,
            checked::CheckedLiteralFact{
                site.node,
                signature::CanonicalConstValue::integer(signature::CanonicalInteger{
                    signature::IntegerSign::NonNegative, zc::mv(magnitude)}),
                ZC_ASSERT_NONNULL(i32Type), site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::ArrayIndexFold) {
        // A constant-index read `a[i]` on an array-literal-initialized local
        // folds to the selected element at compile time. The classification
        // precondition (the local initializer is an array literal and the
        // index is an integer literal) guarantees the receiver is a fixed
        // array. The folded value reuses the selected element's literal fact
        // so the HIR builder lowers it to a scalar constant.
        const auto& tree = input.boundModule.tree();
        const auto& indexSyntax = tree.node(site.node);
        const ast::NodeId base(indexSyntax.payload.words[ast::kIndexExpressionObjectWord]);
        const ast::NodeId indexNode(indexSyntax.payload.words[ast::kIndexExpressionIndexWord]);
        const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), base);
        const auto initializer =
            binding == zc::none
                ? zc::none
                : ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(binding));
        if (initializer == zc::none || !tree.contains(ZC_ASSERT_NONNULL(initializer)) ||
            tree.node(ZC_ASSERT_NONNULL(initializer)).kind != ast::SyntaxKind::ArrayLiteral) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        // Resolve the array type from the binding annotation to validate the
        // index is in bounds and to obtain the element type.
        auto declared = ownerLocalInitializerDeclaredType(
            input.boundModule, input.identities, input.semanticTypes,
            ZC_ASSERT_NONNULL(initializer), &input.importedSignatures);
        if (declared == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto arrayLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declared));
        if (!arrayLookup.is<type::SemanticTypeLookup>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& arrayData = arrayLookup.get<type::SemanticTypeLookup>().data();
        if (!arrayData.is<type::semantic::FixedArrayTypeData>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& array = arrayData.get<type::semantic::FixedArrayTypeData>();
        // Extract the constant index from the index literal fact.
        auto indexFact = factEntry(literals.asPtr(), indexNode);
        if (indexFact == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto indexInteger = ZC_ASSERT_NONNULL(indexFact).value.literal.integerValue();
        if (indexInteger == zc::none ||
            ZC_ASSERT_NONNULL(indexInteger).sign != signature::IntegerSign::NonNegative) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        // Decode the big-endian magnitude into a uint64_t, rejecting indices
        // that do not fit (they cannot be in bounds for any supported array).
        uint64_t indexValue = 0;
        for (uint8_t byte : ZC_ASSERT_NONNULL(indexInteger).magnitude) {
          if (indexValue > (uint64_t(-1) >> 8)) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          indexValue = (indexValue << 8) | byte;
        }
        if (indexValue >= array.length) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        // A preceding constant-index write to the same element folds the read
        // to the written value instead of the initializer element. Scan the
        // production sites for ArrayElementWrite sites whose target resolves
        // to the same binding and index; the latest preceding write wins.
        zc::Maybe<ast::NodeId> writtenValueNode;
        {
          uint64_t bestWriteStart = 0;
          const uint64_t readStart = site.key.sourceSpan.byteStart();
          for (const auto& writeSite : input.requirements.impl->productionSiteValues) {
            if (writeSite.production != BodyProductionKind::ArrayElementWrite) continue;
            const auto& writeAssignment = tree.node(writeSite.node);
            const ast::NodeId writeTarget(
                writeAssignment.payload.words[ast::kAssignmentExprLhsWord]);
            const ast::NodeId writeValue(
                writeAssignment.payload.words[ast::kAssignmentExprRhsWord]);
            if (!tree.contains(writeTarget) ||
                tree.node(writeTarget).kind != ast::SyntaxKind::IndexExpression) {
              continue;
            }
            const auto& writeIndexSyntax = tree.node(writeTarget);
            const ast::NodeId writeBase(
                writeIndexSyntax.payload.words[ast::kIndexExpressionObjectWord]);
            const ast::NodeId writeIndexNode(
                writeIndexSyntax.payload.words[ast::kIndexExpressionIndexWord]);
            const auto writeBinding = resolvedOwnerLocal(input.boundModule.bindings(), writeBase);
            if (writeBinding == zc::none || binding == zc::none ||
                ZC_ASSERT_NONNULL(writeBinding) != ZC_ASSERT_NONNULL(binding)) {
              continue;
            }
            const auto writeIndex = decodeNonNegativeLiteralIndex(literals.asPtr(), writeIndexNode);
            if (writeIndex == zc::none || ZC_ASSERT_NONNULL(writeIndex) != indexValue) { continue; }
            // A write affects the read only when it precedes it. The write
            // target's own fold site shares its parent assignment's start, so
            // a strict comparison excludes the self-match.
            const uint64_t writeStart = writeSite.key.sourceSpan.byteStart();
            if (writeStart >= readStart) continue;
            if (factEntry(literals.asPtr(), writeValue) == zc::none) continue;
            if (writtenValueNode == zc::none || writeStart >= bestWriteStart) {
              writtenValueNode = writeValue;
              bestWriteStart = writeStart;
            }
          }
        }
        if (writtenValueNode != zc::none) {
          const auto& writeLiteral =
              ZC_ASSERT_NONNULL(factEntry(literals.asPtr(), ZC_ASSERT_NONNULL(writtenValueNode)))
                  .value;
          producedType = array.element;
          literals.add(checked::LiteralFactMap::Entry{
              site.node,
              checked::CheckedLiteralFact{site.node, writeLiteral.literal.clone(), array.element,
                                          site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        } else {
          // Select the element AST node and look up its literal fact.
          const auto& literalSyntax = tree.node(ZC_ASSERT_NONNULL(initializer));
          const ast::NodeList elems{literalSyntax.payload.words[ast::kArrayLiteralElemsFirstWord],
                                    literalSyntax.payload.words[ast::kArrayLiteralElemsSizeWord]};
          if (!tree.contains(elems) || indexValue >= elems.size) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          const auto element = tree.list(elems)[static_cast<uint32_t>(indexValue)];
          auto elementFact = factEntry(literals.asPtr(), element);
          if (elementFact == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          const auto& selected = ZC_ASSERT_NONNULL(elementFact).value;
          if (selected.type != array.element) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          producedType = array.element;
          literals.add(checked::LiteralFactMap::Entry{
              site.node,
              checked::CheckedLiteralFact{site.node, selected.literal.clone(), array.element,
                                          site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::ArrayLengthFold) {
        // An `a.length` read on an array-literal-initialized local folds to the
        // array length at compile time. The classification precondition (the
        // local initializer is an array literal) guarantees the receiver is a
        // fixed array. The folded value is emitted as an i32 integer literal
        // fact so the HIR builder lowers it to a scalar constant.
        const auto& tree = input.boundModule.tree();
        const auto& member = tree.node(site.node);
        const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
        const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), object);
        const auto initializer =
            binding == zc::none
                ? zc::none
                : ownerLocalInitializer(input.boundModule, ZC_ASSERT_NONNULL(binding));
        if (initializer == zc::none || !tree.contains(ZC_ASSERT_NONNULL(initializer)) ||
            tree.node(ZC_ASSERT_NONNULL(initializer)).kind != ast::SyntaxKind::ArrayLiteral) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        // Resolve the array type from the binding annotation to obtain the
        // fixed array length.
        auto declared = ownerLocalInitializerDeclaredType(
            input.boundModule, input.identities, input.semanticTypes,
            ZC_ASSERT_NONNULL(initializer), &input.importedSignatures);
        if (declared == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto arrayLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(declared));
        if (!arrayLookup.is<type::SemanticTypeLookup>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& arrayData = arrayLookup.get<type::SemanticTypeLookup>().data();
        if (!arrayData.is<type::semantic::FixedArrayTypeData>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& array = arrayData.get<type::semantic::FixedArrayTypeData>();
        auto i32Type = internPrimitiveKind(input, type::semantic::PrimitiveKind::I32);
        if (i32Type == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = ZC_ASSERT_NONNULL(i32Type);
        auto magnitude = magnitudeBytes(array.length);
        literals.add(checked::LiteralFactMap::Entry{
            site.node,
            checked::CheckedLiteralFact{
                site.node,
                signature::CanonicalConstValue::integer(signature::CanonicalInteger{
                    signature::IntegerSign::NonNegative, zc::mv(magnitude)}),
                ZC_ASSERT_NONNULL(i32Type), site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::StringConcatFold) {
        // A `"a" + "b"` binary folds to the concatenation of its two
        // string-literal operands at compile time. The classification
        // precondition (both operands are string literals) guarantees the
        // operand types are Str, so no node-type lookup is needed. The folded
        // value is emitted as a string literal fact so the HIR builder lowers
        // it to a scalar constant.
        const auto& tree = input.boundModule.tree();
        const auto& binary = tree.node(site.node);
        const ast::NodeId left(binary.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId right(binary.payload.words[ast::kBinaryExprRhsWord]);
        if (!tree.contains(left) || !tree.contains(right) ||
            tree.node(left).kind != ast::SyntaxKind::StringLiteralExpr ||
            tree.node(right).kind != ast::SyntaxKind::StringLiteralExpr) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto& leftSyntax = tree.node(left);
        const auto& rightSyntax = tree.node(right);
        zc::Maybe<zc::StringPtr> leftText;
        zc::Maybe<zc::StringPtr> rightText;
        try {
          leftText = tree.string(
              ast::StringId(leftSyntax.payload.words[ast::kStringLiteralExprValueWord]));
          rightText = tree.string(
              ast::StringId(rightSyntax.payload.words[ast::kStringLiteralExprValueWord]));
        } catch (const zc::Exception&) {
          leftText = zc::none;
          rightText = zc::none;
        }
        if (leftText == zc::none || rightText == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto strType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Str);
        if (strType == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = ZC_ASSERT_NONNULL(strType);
        const auto& leftValue = ZC_ASSERT_NONNULL(leftText);
        const auto& rightValue = ZC_ASSERT_NONNULL(rightText);
        auto bytes = zc::heapArray<uint8_t>(leftValue.size() + rightValue.size());
        for (size_t index = 0; index < leftValue.size(); ++index) {
          bytes[index] = static_cast<uint8_t>(leftValue[index]);
        }
        for (size_t index = 0; index < rightValue.size(); ++index) {
          bytes[leftValue.size() + index] = static_cast<uint8_t>(rightValue[index]);
        }
        literals.add(checked::LiteralFactMap::Entry{
            site.node,
            checked::CheckedLiteralFact{site.node,
                                        signature::CanonicalConstValue::string(zc::mv(bytes)),
                                        ZC_ASSERT_NONNULL(strType), site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::FloatToIntCastFold) {
        // A `1.5 as i32` cast folds to the truncated integer at compile time.
        // The classification precondition (inner is a float literal, target is
        // an integer primitive) guarantees the fold is well-defined. The
        // folded value is emitted as an integer literal fact so the HIR
        // builder lowers it to a scalar constant, reusing the literal-return
        // path. The conversion truncates toward zero with saturation, matching
        // Rust's `as` cast semantics.
        const auto& tree = input.boundModule.tree();
        const auto& castNode = tree.node(site.node);
        const ast::NodeId castExpr(castNode.payload.words[ast::kCastExpressionExprWord]);
        const ast::NodeId castTy(castNode.payload.words[ast::kCastExpressionTyWord]);
        auto targetType = probeSourceType(input.boundModule, input.identities, input.semanticTypes,
                                          castTy, &input.importedSignatures);
        if (targetType == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto target = ZC_ASSERT_NONNULL(targetType);
        auto targetKind = integerPrimitiveKind(input.semanticTypes, target);
        if (targetKind == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        if (!tree.contains(castExpr) ||
            tree.node(castExpr).kind != ast::SyntaxKind::FloatLiteralExpr) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        zc::Maybe<zc::StringPtr> text;
        try {
          text = tree.floatLiteral(
              ast::FloatId(tree.node(castExpr).payload.words[ast::kFloatLiteralExprValueWord]));
        } catch (const zc::Exception&) { text = zc::none; }
        if (text == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto parsed = ZC_ASSERT_NONNULL(text).tryParseAs<double>();
        if (parsed == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto magnitude =
            floatToIntMagnitude(ZC_ASSERT_NONNULL(parsed), ZC_ASSERT_NONNULL(targetKind));
        if (magnitude == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = target;
        literals.add(checked::LiteralFactMap::Entry{
            site.node,
            checked::CheckedLiteralFact{
                site.node,
                signature::CanonicalConstValue::integer(zc::mv(ZC_ASSERT_NONNULL(magnitude))),
                target, site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::LiteralUnaryFold) {
        // A unary operation over one literal folds to the constant at compile
        // time. The integer spellings (`-1`, `+42`, `~5`) keep the operand's
        // integer type; a logical-not over a bool literal (`!false`) yields the
        // negated bool constant. The folded value is emitted as a literal fact
        // so the HIR builder lowers the unary to a scalar constant.
        const auto& tree = input.boundModule.tree();
        const auto& unaryNode = tree.node(site.node);
        const ast::NodeId operand(unaryNode.payload.words[ast::kUnaryExpressionOperandWord]);
        if (!tree.contains(operand)) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto unaryOperation = OperatorKind::fromUnary(static_cast<ast::UnaryOperatorKind>(
            unaryNode.payload.words[ast::kUnaryExpressionOpWord]));
        if (unaryOperation == zc::none ||
            !ZC_ASSERT_NONNULL(unaryOperation).variant().is<PrimitiveOperation>()) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto unaryPrimitive =
            ZC_ASSERT_NONNULL(unaryOperation).variant().get<PrimitiveOperation>();
        identity::SemanticTypeId resultType;
        zc::Maybe<signature::CanonicalConstValue> foldedValue;
        if (unaryPrimitive == PrimitiveOperation::LogicalNot) {
          if (tree.node(operand).kind != ast::SyntaxKind::BoolLiteral) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          zc::Maybe<identity::SemanticTypeId> operandType;
          for (const auto& entry : nodeTypes) {
            if (entry.key == operand) operandType = entry.value;
          }
          auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
          if (operandType == zc::none || boolType == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          const bool operandValue =
              tree.node(operand).payload.words[ast::kBoolLiteralValueWord] != 0;
          resultType = ZC_ASSERT_NONNULL(boolType);
          foldedValue = signature::CanonicalConstValue::boolean(!operandValue);
        } else {
          auto operandValue = scalar_literal::integerLiteralNodeValue(tree, operand);
          zc::Maybe<identity::SemanticTypeId> operandType;
          for (const auto& entry : nodeTypes) {
            if (entry.key == operand) operandType = entry.value;
          }
          if (operandValue == zc::none || operandType == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          auto operandKind =
              integerPrimitiveKind(input.semanticTypes, ZC_ASSERT_NONNULL(operandType));
          if (operandKind == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          auto folded = foldIntegerUnary(unaryPrimitive, ZC_ASSERT_NONNULL(operandValue),
                                         ZC_ASSERT_NONNULL(operandKind));
          if (folded == zc::none) {
            // An operation the fold refuses (an unsigned negation) is not a
            // constant this slice can emit. It stays a capability drain rather
            // than being folded to a wrong value.
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          resultType = ZC_ASSERT_NONNULL(operandType);
          foldedValue = signature::CanonicalConstValue::integer(zc::mv(ZC_ASSERT_NONNULL(folded)));
        }
        producedType = resultType;
        literals.add(checked::LiteralFactMap::Entry{
            site.node,
            checked::CheckedLiteralFact{site.node, zc::mv(ZC_ASSERT_NONNULL(foldedValue)),
                                        resultType, site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::LiteralArithmeticFold) {
        // A binary over two integer literals (`40 + 2`) folds to the constant
        // at compile time. The classification precondition guarantees both
        // operands are integer literals and the operator is arithmetic or
        // bitwise, so the result type is the operands' shared type. The folded
        // value is emitted as an integer literal fact so the HIR builder lowers
        // the binary to a scalar constant through the literal-return path.
        const auto& tree = input.boundModule.tree();
        const auto& binaryNode = tree.node(site.node);
        const ast::NodeId left(binaryNode.payload.words[ast::kBinaryExprLhsWord]);
        const ast::NodeId right(binaryNode.payload.words[ast::kBinaryExprRhsWord]);
        if (!tree.contains(left) || !tree.contains(right)) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        auto leftValue = scalar_literal::integerLiteralNodeValue(tree, left);
        auto rightValue = scalar_literal::integerLiteralNodeValue(tree, right);
        zc::Maybe<identity::SemanticTypeId> leftType;
        zc::Maybe<identity::SemanticTypeId> rightType;
        for (const auto& entry : nodeTypes) {
          if (entry.key == left) leftType = entry.value;
          if (entry.key == right) rightType = entry.value;
        }
        if (leftValue == zc::none || rightValue == zc::none || leftType == zc::none ||
            rightType == zc::none || ZC_ASSERT_NONNULL(leftType) != ZC_ASSERT_NONNULL(rightType)) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto operandType = ZC_ASSERT_NONNULL(leftType);
        auto operandKind = integerPrimitiveKind(input.semanticTypes, operandType);
        if (operandKind == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        const auto syntax =
            static_cast<ast::BinaryOperatorKind>(binaryNode.payload.words[ast::kBinaryExprOpWord]);
        auto folded =
            foldIntegerBinary(syntax, ZC_ASSERT_NONNULL(leftValue), ZC_ASSERT_NONNULL(rightValue),
                              ZC_ASSERT_NONNULL(operandKind));
        if (folded == zc::none) {
          if ((syntax == ast::BinaryOperatorKind::Div || syntax == ast::BinaryOperatorKind::Mod) &&
              ZC_ASSERT_NONNULL(rightValue).magnitude.size() == 0) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectConstantArithmeticFailure(site, ownerOrdinal,
                                                    syntax == ast::BinaryOperatorKind::Div
                                                        ? PrimitiveOperation::Div
                                                        : PrimitiveOperation::Rem),
                    input, factStoreBrands);
              }
            }
          }
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        producedType = operandType;
        literals.add(checked::LiteralFactMap::Entry{
            site.node,
            checked::CheckedLiteralFact{
                site.node,
                signature::CanonicalConstValue::integer(zc::mv(ZC_ASSERT_NONNULL(folded))),
                operandType, site.key.sourceSpan.clone()},
            zc::Array<uint8_t>()});
      } else if (site.production == BodyProductionKind::EnumVariantConstruction) {
        // An enum tuple-variant construction `Enum::Variant(args)`. The variant
        // must carry a non-empty payload; each argument's type must match the
        // corresponding payload field. The enum type is the produced type. No
        // Call fact is produced because no callable is invoked.
        auto shape = enumVariantConstructionShape(input, site.node);
        if (shape == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) {
          const auto& callSyntax = input.boundModule.tree().node(site.node);
          const ast::NodeList arguments{callSyntax.payload.words[ast::kCallExpressionArgsFirstWord],
                                        callSyntax.payload.words[ast::kCallExpressionArgsSizeWord]};
          const auto argumentNodes = input.boundModule.tree().list(arguments);
          if (argumentNodes.size() != value.payload.size()) {
            auto owner = enclosingBodyOwner(input.boundModule, site.node);
            if (owner == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            auto ownerPreorder = definitionPreorder(input.boundModule, ZC_ASSERT_NONNULL(owner));
            if (ownerPreorder == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, zc::none, site.node,
                                     site.key.sourceSpan.clone(), factPath(site.primaryGroup));
            }
            return attachRecoveryLedger(
                rejectCallArgumentCount(site, ZC_ASSERT_NONNULL(ownerPreorder),
                                        value.payload.size(), argumentNodes.size()),
                input, factStoreBrands);
          }
          for (size_t index = 0; index < argumentNodes.size(); ++index) {
            auto argumentType = factEntry(nodeTypes.asPtr(), argumentNodes[index]);
            if (argumentType == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                     site.key.schemaPreorder, zc::none, argumentNodes[index],
                                     site.key.sourceSpan.clone(),
                                     factPath(CheckedFactGroup::NodeType));
            }
            if (ZC_ASSERT_NONNULL(argumentType).value != value.payload[index]) {
              auto owner = enclosingBodyOwner(input.boundModule, site.node);
              if (owner == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              auto ownerPreorder = definitionPreorder(input.boundModule, ZC_ASSERT_NONNULL(owner));
              if (ownerPreorder == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                       site.key.schemaPreorder, zc::none, site.node,
                                       site.key.sourceSpan.clone(), factPath(site.primaryGroup));
              }
              return attachRecoveryLedger(
                  rejectTypeMismatch(site, ZC_ASSERT_NONNULL(ownerPreorder), value.payload[index],
                                     ZC_ASSERT_NONNULL(argumentType).value),
                  input, factStoreBrands);
            }
          }
          producedType = value.enumType;
          // Emit the discriminant as an i32 literal fact keyed by the call
          // node, and an aggregate fact with [discriminant, payload...]
          // elements so the HIR builder can lower a live construction to a
          // nominal aggregate. The discriminant element carries the variant
          // definition as its field; each payload element carries the enum
          // definition. The two are distinct, satisfying the LIR field-dedup
          // constraint for single-field payloads.
          auto discriminantType = internPrimitiveKind(input, type::semantic::PrimitiveKind::I32);
          if (discriminantType == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(), factPath(site.primaryGroup));
          }
          zc::Vector<uint8_t> discriminantBytes;
          uint64_t remaining = value.discriminant;
          while (remaining != 0) {
            discriminantBytes.add(static_cast<uint8_t>(remaining & 0xff));
            remaining >>= 8;
          }
          auto discriminantMagnitude = zc::heapArray<uint8_t>(discriminantBytes.size());
          for (size_t index = 0; index < discriminantBytes.size(); ++index) {
            discriminantMagnitude[index] = discriminantBytes[discriminantBytes.size() - index - 1];
          }
          literals.add(checked::LiteralFactMap::Entry{
              site.node,
              checked::CheckedLiteralFact{
                  site.node,
                  signature::CanonicalConstValue::integer(signature::CanonicalInteger{
                      signature::IntegerSign::NonNegative, zc::mv(discriminantMagnitude)}),
                  ZC_ASSERT_NONNULL(discriminantType), site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
          zc::Vector<checked::AggregateElementFact> elements;
          elements.add(checked::AggregateElementFact{
              site.node, value.variant, 0, ZC_ASSERT_NONNULL(discriminantType),
              ZC_ASSERT_NONNULL(discriminantType), zc::none});
          for (size_t index = 0; index < argumentNodes.size(); ++index) {
            elements.add(checked::AggregateElementFact{
                argumentNodes[index], value.enumDefinition, static_cast<uint32_t>(index + 1),
                value.payload[index], value.payload[index], zc::none});
          }
          aggregates.add(checked::AggregateFactMap::Entry{
              site.node,
              checked::CheckedAggregateFact{
                  site.node,
                  checked::AggregateKind(checked::NominalAggregate{value.enumDefinition}),
                  value.enumType, zc::mv(elements), site.key.sourceSpan.clone()},
              zc::Array<uint8_t>()});
        }
      } else if (site.production == BodyProductionKind::ClosureValue) {
        // RFC 0057 slice 1: a non-capturing annotated closure literal produces
        // its structural function type. A generic/raising/capturing lambda
        // fails the shape and drains as a capability.
        auto shape = closureValueShape(input, site.node);
        if (shape == zc::none) {
          ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
            return zc::mv(drained);
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(site.primaryGroup));
        }
        ZC_IF_SOME(value, shape) { producedType = value.functionType; }
      } else if (site.production == BodyProductionKind::ScopeValue) {
        // RFC 0062: a scope's value is its block's trailing expression type, or
        // unit when the block has no trailing expression. scopeValueType
        // resolves the tail directly instead of reading the fact map, because
        // the tail site is a child and the stage loop reaches the scope first.
        auto scopeValue = scopeValueType(input, site.node, nodeTypes.asPtr());
        ZC_IF_SOME(value, scopeValue) { producedType = value; }
      } else {
        // Scalar literals inside struct-literal fields are produced by the
        // pre-pass so their types are available when buildStructLiteral runs.
        // Reuse the existing entry here; only emit when the pre-pass did not
        // cover this site.
        if (isScalarLiteralProduction(site.production)) {
          ZC_IF_SOME(existing, factEntry(nodeTypes.asPtr(), site.node)) {
            producedType = existing.value;
          }
        }
        if (producedType == zc::none) {
          auto emitted = scalar_literal::FactEmitter::emit(scalar_literal::FactEmissionInput{
              context, module, input.boundModule.tree(), site.node, site.key,
              input.boundModule.parsedModule().source(), input.identities, input.semanticTypes,
              expectedLiteralType(input, site.node, nodeTypes.asPtr(), writeRegistry,
                                  input.requirements.impl->productionSiteValues.asPtr())});
          if (emitted.is<checked::CheckedFactsInvariantRejected>()) {
            return zc::mv(emitted).get<checked::CheckedFactsInvariantRejected>();
          }
          if (emitted.is<checked::CheckedFactsSourceRejected>()) {
            return attachRecoveryLedger(zc::mv(emitted).get<checked::CheckedFactsSourceRejected>(),
                                        input, factStoreBrands);
          }
          auto facts = zc::mv(emitted).get<scalar_literal::EmittedFacts>();
          producedType = facts.nodeType.value;
          literals.add(zc::mv(facts.literal));
        }
      }
      auto callable = returnValueOwner(input.boundModule, site.node);
      ZC_IF_SOME(owner, callable) {
        auto expected = callableSuccess(input.signatureFacts, owner);
        auto ownerPreorder = definitionPreorder(input.boundModule, owner);
        if (expected == zc::none || ownerPreorder == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, owner, site.node,
                                 site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
        }
        ZC_IF_SOME(expectedType, expected) {
          ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
            if (producedType == zc::none || ZC_ASSERT_NONNULL(producedType) != expectedType) {
              // A concrete return value coerces to an erasable dyn return type
              // via a concrete-to-dyn DynErase, mirroring the annotated
              // initializer decision. The adjustment is attached after the
              // witness store is frozen; here we only select the plan.
              bool returnErased = false;
              if (producedType != zc::none) {
                auto returnExistential = erasableExistentialType(input.semanticTypes, expectedType);
                ZC_IF_SOME(existential, returnExistential) {
                  ZC_IF_SOME(impl, selectDynEraseImpl(input, ZC_ASSERT_NONNULL(producedType),
                                                      existential)) {
                    zc::Vector<checked::AssociatedTypeBindingData> bindings;
                    for (const auto& binding : existential.associatedBindings) {
                      bindings.add(
                          checked::AssociatedTypeBindingData{binding.associated, binding.type});
                    }
                    dynErases.add(SelectedDynErase{site.node, ZC_ASSERT_NONNULL(producedType),
                                                   expectedType, existential.principal.definition,
                                                   impl, zc::mv(bindings),
                                                   checked::CoercionSite::Return});
                    returnErased = true;
                  }
                }
                if (!returnErased && returnExistential != zc::none) {
                  // An erasable existential with no selected impl is either a
                  // genuine missing obligation (no impl exists -> ZOM4018) or
                  // an impl that the non-generic erasure slice cannot lower
                  // yet (generic concrete or generic impl -> ZOM4124).
                  const auto& existentialValue = ZC_ASSERT_NONNULL(returnExistential);
                  if (hasImplForErasureOutsideSlice(input, ZC_ASSERT_NONNULL(producedType),
                                                    existentialValue)) {
                    return attachRecoveryLedger(
                        rejectGenericErasureUnsupported(site, ownerOrdinal,
                                                        ZC_ASSERT_NONNULL(producedType),
                                                        existentialValue.principal.definition),
                        input, factStoreBrands);
                  }
                  return attachRecoveryLedger(
                      rejectTraitNotImplemented(site, ownerOrdinal, ZC_ASSERT_NONNULL(producedType),
                                                existentialValue.principal.definition),
                      input, factStoreBrands);
                }
              }
              if (!returnErased) {
                return attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, expectedType,
                                                               ZC_ASSERT_NONNULL(producedType)),
                                            input, factStoreBrands);
              }
            }
          }
        }
      }
      ZC_IF_SOME(value, producedType) {
        // Scalar literals, struct literals, array literals, and tuple literals
        // produced in the pre-pass already have a nodeTypes entry; skip to
        // avoid a duplicate.
        if ((isScalarLiteralProduction(site.production) ||
             site.production == BodyProductionKind::StructLiteral ||
             site.production == BodyProductionKind::ArrayLiteral ||
             site.production == BodyProductionKind::TupleLiteral) &&
            factEntry(nodeTypes.asPtr(), site.node) != zc::none) {
          // Entry already exists from the pre-pass.
        } else {
          nodeTypes.add(checked::NodeTypeMap::Entry{site.node, value, zc::Array<uint8_t>()});
        }
      }
    }
  }

  for (const auto& site : input.requirements.impl->productionSiteValues) {
    if (site.production != BodyProductionKind::LocalWrite &&
        site.production != BodyProductionKind::OwnerLocalFieldWrite &&
        site.production != BodyProductionKind::ReceiverFieldWrite &&
        site.production != BodyProductionKind::RawPointerWrite &&
        site.production != BodyProductionKind::ArrayElementWrite) {
      continue;
    }
    const auto& assignment = input.boundModule.tree().node(site.node);
    const ast::NodeId target(assignment.payload.words[ast::kAssignmentExprLhsWord]);
    const ast::NodeId value(assignment.payload.words[ast::kAssignmentExprRhsWord]);
    auto targetType = factEntry(nodeTypes.asPtr(), target);
    auto valueType = factEntry(nodeTypes.asPtr(), value);
    if (targetType == zc::none || valueType == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
    }
    ZC_IF_SOME(targetTypeEntry, targetType) {
      ZC_IF_SOME(valueTypeEntry, valueType) {
        if (targetTypeEntry.value != valueTypeEntry.value) {
          // A write value whose type differs from the target place is an
          // ordinary user type error (ZOM4009), covering local writes,
          // owner-local field writes, and receiver field writes.
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return attachRecoveryLedger(
                  rejectTypeMismatch(site, ownerOrdinal, targetTypeEntry.value,
                                     valueTypeEntry.value),
                  input, factStoreBrands);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
        }
      }
    }
    // RFC 0055: a write to an immutable (let) owner local that is already
    // initialized on the straight-line path is ZOM4024. This runs after the
    // ZOM4009 type-equality block so a type mismatch outranks the mutability
    // error, matching the field-write path. A first initialization of an
    // initializer-less let (FirstInitialization) is not rejected here.
    if (site.production == BodyProductionKind::LocalWrite &&
        writeRegistry.classify(site.node) == LocalWriteClass::ImmutableReinit) {
      auto fieldName =
          identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(ast::IdentId(
              input.boundModule.tree().node(target).payload.words[ast::kIdentExprNameWord])));
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          return attachRecoveryLedger(
              rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)), input,
              factStoreBrands);
        }
      }
      return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
    }
    if (site.production == BodyProductionKind::OwnerLocalFieldWrite ||
        site.production == BodyProductionKind::ReceiverFieldWrite) {
      auto targetPlace = factEntry(places.asPtr(), target);
      if (targetPlace == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Place));
      }
      ZC_IF_SOME(place, targetPlace) {
        if (!place.value.mutablePlace) {
          if (site.production == BodyProductionKind::OwnerLocalFieldWrite) {
            // ZOM4024: a write to a non-mut field through a mut owner local
            auto fieldName =
                identity::SemanticIdentifier::fromSource(input.boundModule.tree().ident(
                    ast::IdentId(input.boundModule.tree()
                                     .node(target)
                                     .payload.words[ast::kMemberExpressionPropertyWord])));
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                return attachRecoveryLedger(
                    rejectCannotMutateImmutableVariable(site, ownerOrdinal, zc::mv(fieldName)),
                    input, factStoreBrands);
              }
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Place));
        }
      }
    }
  }

  // Unsafe block tail expressions depend on the tail expression's type, which
  // may itself be an unsafe block (nested). Process in reverse source order so
  // inner blocks are resolved before their enclosing block.
  for (size_t idx = input.requirements.impl->productionSiteValues.size(); idx > 0; --idx) {
    const auto& site = input.requirements.impl->productionSiteValues[idx - 1];
    if (site.production != BodyProductionKind::UnsafeBlock) { continue; }
    const auto& unsafeBlock = input.boundModule.tree().node(site.node);
    const ast::NodeId body(unsafeBlock.payload.words[ast::kUnsafeBlockExprBodyWord]);
    if (!input.boundModule.tree().contains(body) ||
        input.boundModule.tree().node(body).kind != ast::SyntaxKind::BlockStmt) {
      return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(site.primaryGroup));
    }
    const auto& blockNode = input.boundModule.tree().node(body);
    const ast::NodeList statements{blockNode.payload.words[ast::kBlockStmtStmtsFirstWord],
                                   blockNode.payload.words[ast::kBlockStmtStmtsSizeWord]};
    if (!input.boundModule.tree().contains(statements) || statements.empty()) {
      return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(site.primaryGroup));
    }
    ast::NodeId tailStatement = input.boundModule.tree().list(statements)[statements.size - 1];
    if (input.boundModule.tree().node(tailStatement).kind == ast::SyntaxKind::StatementListItem) {
      tailStatement = ast::NodeId(input.boundModule.tree()
                                      .node(tailStatement)
                                      .payload.words[ast::kStatementListItemItemWord]);
    }
    if (!input.boundModule.tree().contains(tailStatement) ||
        input.boundModule.tree().node(tailStatement).kind != ast::SyntaxKind::ExpressionStatement) {
      return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(site.primaryGroup));
    }
    const ast::NodeId tailExpression(input.boundModule.tree()
                                         .node(tailStatement)
                                         .payload.words[ast::kExpressionStatementExpressionWord]);
    auto tailType = factEntry(nodeTypes.asPtr(), tailExpression);
    if (tailType == zc::none) {
      // An unsafe block tail whose expression type is produced by a later
      // production stage is legal source the body slice cannot lower yet.
      // Drain it as ZOM4099/ZOM4125 rather than a missing-fact invariant.
      ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
        return zc::mv(drained);
      }
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(site.primaryGroup));
    }
    ZC_IF_SOME(value, tailType) {
      nodeTypes.add(checked::NodeTypeMap::Entry{site.node, value.value, zc::Array<uint8_t>()});
    }
  }

  // A local initializer must match its resolved annotation or have a selected
  // concrete-to-dyn erasure at the initializer site.
  for (const auto& annotation : annotations) {
    const auto& declarator = annotationTree.node(annotation.declarator);
    const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
    if (!annotationTree.contains(initializer)) continue;
    const auto declaredType = annotation.type;
    auto initializerType = factEntry(nodeTypes.asPtr(), initializer);
    if (initializerType == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             initializer.value, zc::none, initializer, zc::none,
                             factPath(CheckedFactGroup::NodeType));
    }
    if (declaredType == ZC_ASSERT_NONNULL(initializerType).value) continue;
    bool erasedHere = false;
    for (const auto& erase : dynErases) {
      if (erase.node == initializer && erase.existential == declaredType &&
          erase.concrete == ZC_ASSERT_NONNULL(initializerType).value) {
        erasedHere = true;
        break;
      }
    }
    if (erasedHere) continue;
    return rejectInitializer(initializer, declaredType, ZC_ASSERT_NONNULL(initializerType).value);
  }

  const auto& tree = input.boundModule.tree();
  const auto definitionInventory = binder::DefinitionInventory::collect(tree);
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (!hasDefinitionRequirement(input.requirements.definitionRequirements(),
                                  definition.definition)) {
      continue;
    }
    auto bindingSite = patternBindingSite(definitionInventory, definition);
    if (bindingSite == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                             definition.definition, definition.node, definition.source.clone(),
                             factPath(CheckedFactGroup::DefinitionType));
    }
    ZC_IF_SOME(site, bindingSite) {
      // For-in pattern binding: the introducer is the ForInStatement, not a
      // VariableDeclarator. The definition type is the array element type,
      // read from the first element's NodeType fact. The pattern fact is
      // produced on the IdentifierPattern node.
      if (site.patternPath.size() == 0 && tree.contains(site.introducer) &&
          tree.node(site.introducer).kind == ast::SyntaxKind::ForInStatement) {
        const auto& forIn = tree.node(site.introducer);
        const ast::NodeId collection(forIn.payload.words[ast::kForInStatementExpressionWord]);
        if (!tree.contains(collection) ||
            tree.node(collection).kind != ast::SyntaxKind::ArrayLiteral) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, definition.node, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        const auto& arrayLit = tree.node(collection);
        const ast::NodeList elems{arrayLit.payload.words[ast::kArrayLiteralElemsFirstWord],
                                  arrayLit.payload.words[ast::kArrayLiteralElemsSizeWord]};
        if (!tree.contains(elems) || elems.size == 0) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, definition.node, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        const auto firstElem = tree.list(elems)[0];
        auto elemType = factEntry(nodeTypes.asPtr(), firstElem);
        if (elemType == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, firstElem, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        auto declaredType = valueType(input.signatureFacts, definition.definition);
        auto ownerPreorder = definitionPreorder(input.boundModule, definition.definition);
        if (declaredType == zc::none || ownerPreorder == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, definition.node, definition.source.clone(),
                                 factPath(CheckedFactGroup::DefinitionType));
        }
        ZC_IF_SOME(expectedType, declaredType) {
          ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
            if (ZC_ASSERT_NONNULL(elemType).value != expectedType) {
              const auto productionSiteValue =
                  productionSite(input.requirements.impl->productionSiteValues.asPtr(), firstElem);
              if (productionSiteValue == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                       0, definition.definition, firstElem,
                                       definition.source.clone(),
                                       factPath(CheckedFactGroup::DefinitionType));
              }
              ZC_IF_SOME(ps, productionSiteValue) {
                return attachRecoveryLedger(rejectTypeMismatch(ps, ownerOrdinal, expectedType,
                                                               ZC_ASSERT_NONNULL(elemType).value),
                                            input, factStoreBrands);
              }
            }
          }
        }
        definitionTypes.add(checked::DefinitionTypeMap::Entry{
            definition.definition, ZC_ASSERT_NONNULL(elemType).value, zc::Array<uint8_t>()});
        // Produce the pattern fact on the IdentifierPattern node.
        const ast::NodeId bindingPattern(forIn.payload.words[ast::kForInStatementBindingWord]);
        if (tree.contains(bindingPattern) &&
            tree.node(bindingPattern).kind == ast::SyntaxKind::IdentifierPattern) {
          auto patternProduction =
              productionSite(input.requirements.impl->productionSiteValues.asPtr(), bindingPattern);
          if (patternProduction != zc::none) {
            ZC_IF_SOME(patternSite, patternProduction) {
              auto pattern = identifierPatternFact(patternSite, definition.definition,
                                                   ZC_ASSERT_NONNULL(elemType).value);
              if (pattern == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                       module, 0, definition.definition, definition.node,
                                       definition.source.clone(),
                                       factPath(CheckedFactGroup::Pattern));
              }
              ZC_IF_SOME(value, pattern) { patterns.add(zc::mv(value)); }
            }
          }
        }
        continue;
      }
      if (site.patternPath.size() != 0 || !tree.contains(site.introducer) ||
          tree.node(site.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition.definition, definition.node, definition.source.clone(),
                               factPath(CheckedFactGroup::Pattern));
      }
      const auto& declarator = tree.node(site.introducer);
      const ast::NodeId pattern(declarator.payload.words[ast::kVariableDeclaratorPatternWord]);
      const ast::NodeId initializer(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
      if (!tree.contains(pattern) ||
          tree.node(pattern).kind != ast::SyntaxKind::IdentifierPattern ||
          !tree.contains(initializer)) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition.definition, site.introducer, definition.source.clone(),
                               factPath(CheckedFactGroup::DefinitionType));
      }
      auto initializerType = factEntry(nodeTypes.asPtr(), initializer);
      auto initializerLiteral = factEntry(literals.asPtr(), initializer);
      auto initializerAggregate = factEntry(aggregates.asPtr(), initializer);
      auto initializerCast = factEntry(casts.asPtr(), initializer);
      auto bindingProduction =
          productionSite(input.requirements.impl->productionSiteValues.asPtr(), pattern);
      auto declaredType = valueType(input.signatureFacts, definition.definition);
      auto ownerPreorder = definitionPreorder(input.boundModule, definition.definition);
      if (initializerType == zc::none ||
          (initializerLiteral == zc::none && initializerAggregate == zc::none &&
           initializerCast == zc::none) ||
          bindingProduction == zc::none || declaredType == zc::none || ownerPreorder == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                               definition.definition, initializer, definition.source.clone(),
                               factPath(CheckedFactGroup::DefinitionType));
      }

      ZC_IF_SOME(typeEntry, initializerType) {
        ZC_IF_SOME(expectedType, declaredType) {
          ZC_IF_SOME(ownerOrdinal, ownerPreorder) {
            if (typeEntry.value != expectedType) {
              bool erasedHere = false;
              for (const auto& erase : dynErases) {
                if (erase.node == initializer && erase.existential == expectedType &&
                    erase.concrete == typeEntry.value) {
                  erasedHere = true;
                  break;
                }
              }
              if (!erasedHere) {
                const auto site = productionSite(
                    input.requirements.impl->productionSiteValues.asPtr(), initializer);
                if (site == zc::none) {
                  return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                                         module, 0, definition.definition, initializer,
                                         definition.source.clone(),
                                         factPath(CheckedFactGroup::DefinitionType));
                }
                ZC_IF_SOME(value, site) {
                  return attachRecoveryLedger(
                      rejectTypeMismatch(value, ownerOrdinal, expectedType, typeEntry.value), input,
                      factStoreBrands);
                }
              }
            }
            definitionTypes.add(checked::DefinitionTypeMap::Entry{
                definition.definition, expectedType, zc::Array<uint8_t>()});
            ZC_IF_SOME(patternSite, bindingProduction) {
              auto pattern =
                  identifierPatternFact(patternSite, definition.definition, expectedType);
              if (pattern == zc::none) {
                return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                       module, 0, definition.definition, definition.node,
                                       definition.source.clone(),
                                       factPath(CheckedFactGroup::Pattern));
              }
              ZC_IF_SOME(value, pattern) { patterns.add(zc::mv(value)); }
            }
          }
        }
      }
      if (definition.record.kind() == identity::DefinitionKind::Constant) {
        if (initializerLiteral == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0,
                                 definition.definition, initializer, definition.source.clone(),
                                 factPath(CheckedFactGroup::Constant));
        }
        ZC_IF_SOME(literalEntry, initializerLiteral) {
          constants.add(scalarConstantFact(definition.definition, initializer, literalEntry));
        }
      }
    }
  }

  // Produce exhaustiveness facts for admitted matches. The scrutinee type is
  // already in nodeTypes from the main production loop. A bool scrutinee
  // produces a Closed domain with the two bool literal constructors; an
  // integer scrutinee produces an OpenRequiresCatchAll domain with the
  // integer literal constructors read from each literal arm's pattern.
  for (const auto& site : input.requirements.impl->productionSiteValues) {
    if (site.primaryGroup != CheckedFactGroup::Exhaustiveness) continue;
    const auto& matchNode = input.boundModule.tree().node(site.node);
    const ast::NodeId scrutinee(matchNode.payload.words[ast::kMatchStmtScrutineeWord]);
    auto scrutineeType = factEntry(nodeTypes.asPtr(), scrutinee);
    if (scrutineeType == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             site.key.schemaPreorder, zc::none, site.node,
                             site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
    }
    identity::SemanticTypeId scrutineeTypeId;
    ZC_IF_SOME(entry, scrutineeType) { scrutineeTypeId = entry.value; }
    auto scrutineeKind = primitiveKindOf(input.semanticTypes, scrutineeTypeId);
    zc::Maybe<identity::DefId> enumDef;
    if (scrutineeKind == zc::none) {
      // A non-primitive scrutinee is admitted only when it is a closed nominal
      // enum type whose definition is visible in this module.
      auto lookup = input.semanticTypes.get(scrutineeTypeId);
      if (lookup.is<type::SemanticTypeLookup>()) {
        const auto& data = lookup.get<type::SemanticTypeLookup>().data();
        if (data.is<type::semantic::NominalTypeData>()) {
          const auto& nominal = data.get<type::semantic::NominalTypeData>();
          // The enum may be declared in another module, so its kind comes from
          // the session-wide identity authority rather than this module's
          // declaration scan.
          auto record = input.identities.definition(nominal.definition);
          if (record == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::NodeType));
          }
          ZC_IF_SOME(entry, record) {
            if (entry.record().kind() == identity::DefinitionKind::Enum) {
              enumDef = nominal.definition;
            }
          }
        }
      }
      if (enumDef == zc::none) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(), factPath(CheckedFactGroup::NodeType));
      }
    }
    bool isBool = false;
    if (enumDef == zc::none) {
      ZC_IF_SOME(kind, scrutineeKind) { isBool = kind == type::semantic::PrimitiveKind::Bool; }
    }
    if (enumDef != zc::none) {
      // Enum scrutinee: resolve each EnumPattern arm to its variant definition
      // and discriminant, produce NodeType + Literal facts on the pattern node,
      // and emit a Closed domain with the N EnumVariantPattern constructors.
      const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                               matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
      if (!input.boundModule.tree().contains(arms) || arms.size < 2) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      zc::Vector<checked::PatternConstructor> covered;
      for (size_t index = 0; index < arms.size; ++index) {
        const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
        if (!input.boundModule.tree().contains(armId)) continue;
        const auto& arm = input.boundModule.tree().node(armId);
        if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
        if (!input.boundModule.tree().contains(pattern) ||
            input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::EnumPattern) {
          continue;
        }
        auto resolution = resolveEnumPatternVariant(input, pattern);
        if (resolution.shape == zc::none) {
          // A qualifier or member that names nothing is a source error the user
          // can fix, so it is reported as a name-resolution diagnostic at the
          // stage that performed the lookup instead of reaching the
          // missing-fact invariant.
          if (resolution.miss == EnumPatternMiss::kUnknownQualifier ||
              resolution.miss == EnumPatternMiss::kUnknownMember) {
            ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, pattern)) {
              ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
                auto patternSpan = input.boundModule.parsedModule().spanFor(
                    input.boundModule.tree().node(pattern).range);
                if (patternSpan == zc::none) { patternSpan = site.key.sourceSpan.clone(); }
                return attachRecoveryLedger(
                    rejectEnumPatternName(site, ownerOrdinal, resolution, pattern,
                                          zc::mv(ZC_ASSERT_NONNULL(patternSpan))),
                    input, factStoreBrands);
              }
            }
          }
          // A qualified path of three or more segments is legal source the
          // variant resolver cannot name, and a wrong name with no resolvable
          // body owner cannot carry a diagnostic. Drain both as a capability
          // gap: ZOM4125 inside an inherent method, ZOM4099 otherwise. Every
          // other miss is a disagreement between resolved facts and stays on
          // the missing-fact invariant.
          const bool sourceError = resolution.miss != EnumPatternMiss::kContract;
          if (sourceError || enumPatternPathIsOverQualified(input.boundModule.tree(), pattern)) {
            ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
              return zc::mv(drained);
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, pattern,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        ZC_IF_SOME(value, resolution.shape) {
          // Produce the NodeType fact on the EnumPattern node so the HIR
          // builder and verifier can validate the comparison operand types.
          nodeTypes.add(checked::NodeTypeMap::Entry{pattern, value.enumType, zc::Array<uint8_t>()});
          // Produce the Literal fact carrying the variant discriminant as an
          // integer constant so the HIR builder synthesizes
          // `scrutinee == discriminant` through the equality path.
          zc::Vector<uint8_t> bytes;
          uint64_t remaining = value.discriminant;
          while (remaining != 0) {
            bytes.add(static_cast<uint8_t>(remaining & 0xff));
            remaining >>= 8;
          }
          auto magnitude = zc::heapArray<uint8_t>(bytes.size());
          for (size_t byteIndex = 0; byteIndex < bytes.size(); ++byteIndex) {
            magnitude[byteIndex] = bytes[bytes.size() - byteIndex - 1];
          }
          auto patternSpan = input.boundModule.parsedModule().spanFor(
              input.boundModule.tree().node(pattern).range);
          if (patternSpan == zc::none) {
            return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                   site.key.schemaPreorder, zc::none, pattern,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::Exhaustiveness));
          }
          literals.add(checked::LiteralFactMap::Entry{
              pattern,
              checked::CheckedLiteralFact{
                  pattern,
                  signature::CanonicalConstValue::integer(signature::CanonicalInteger{
                      signature::IntegerSign::NonNegative, zc::mv(magnitude)}),
                  value.enumType, ZC_ASSERT_NONNULL(patternSpan).clone()},
              zc::Array<uint8_t>()});
          covered.add(checked::PatternConstructor(checked::EnumVariantPattern{value.variant}));
        }
      }
      if (covered.size() != arms.size) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      // The canonical codec requires covered constructors in ascending encoded
      // order. EnumVariantPattern records sort by their variant DefinitionKey,
      // which may differ from source arm order. Insertion-sort the entries by
      // their variant key.
      for (size_t i = 1; i < covered.size(); ++i) {
        for (size_t j = i; j > 0; --j) {
          const auto& prevVariant =
              covered[j - 1].variant().get<checked::EnumVariantPattern>().variant;
          const auto& curVariant = covered[j].variant().get<checked::EnumVariantPattern>().variant;
          auto prevEntry = input.identities.definition(prevVariant);
          auto curEntry = input.identities.definition(curVariant);
          if (prevEntry == zc::none || curEntry == zc::none ||
              !(ZC_ASSERT_NONNULL(curEntry).key() < ZC_ASSERT_NONNULL(prevEntry).key())) {
            break;
          }
          auto temporary = zc::mv(covered[j - 1]);
          covered[j - 1] = zc::mv(covered[j]);
          covered[j] = zc::mv(temporary);
        }
      }
      // Enumerate every variant of the closed enum domain and diff against the
      // covered set. A match that leaves a variant uncovered is unsound: the
      // scrutinee can reach a variant with no arm.
      zc::Vector<checked::PatternConstructor> missing;
      zc::Maybe<const signature::NominalSignature&> scrutineeSignature;
      for (const auto& signature : input.signatureFacts.signatures()) {
        if (signature.definition != ZC_ASSERT_NONNULL(enumDef) ||
            !signature.payload.variant().is<signature::NominalSignature>()) {
          continue;
        }
        if (scrutineeSignature != zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        scrutineeSignature = signature.payload.variant().get<signature::NominalSignature>();
      }
      if (scrutineeSignature == zc::none) {
        // A foreign enum's variant list is part of its published signature, the
        // same record `resolveEnumPatternVariant` resolved the arm patterns from.
        ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(enumDef))) {
          if (!imported.payload.variant().is<signature::NominalSignature>()) {
            return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                   site.key.schemaPreorder, zc::none, site.node,
                                   site.key.sourceSpan.clone(),
                                   factPath(CheckedFactGroup::Exhaustiveness));
          }
          scrutineeSignature = imported.payload.variant().get<signature::NominalSignature>();
        }
      }
      if (scrutineeSignature == zc::none) {
        // Without the variant list the closed domain is unknown, so the match
        // cannot be admitted as exhaustive.
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(),
                               factPath(CheckedFactGroup::Exhaustiveness));
      }
      ZC_IF_SOME(nominal, scrutineeSignature) {
        for (const auto candidate : nominal.variants) {
          bool isCovered = false;
          for (const auto& constructor : covered) {
            if (constructor.variant().get<checked::EnumVariantPattern>().variant == candidate) {
              isCovered = true;
              break;
            }
          }
          if (!isCovered) {
            missing.add(checked::PatternConstructor(checked::EnumVariantPattern{candidate}));
          }
        }
      }
      if (missing.size() > 0) {
        // Sort missing by variant key for deterministic diagnostic output.
        for (size_t i = 1; i < missing.size(); ++i) {
          for (size_t j = i; j > 0; --j) {
            const auto& prevVariant =
                missing[j - 1].variant().get<checked::EnumVariantPattern>().variant;
            const auto& curVariant =
                missing[j].variant().get<checked::EnumVariantPattern>().variant;
            auto prevEntry = input.identities.definition(prevVariant);
            auto curEntry = input.identities.definition(curVariant);
            if (prevEntry == zc::none || curEntry == zc::none ||
                !(ZC_ASSERT_NONNULL(curEntry).key() < ZC_ASSERT_NONNULL(prevEntry).key())) {
              break;
            }
            auto temporary = zc::mv(missing[j - 1]);
            missing[j - 1] = zc::mv(missing[j]);
            missing[j] = zc::mv(temporary);
          }
        }
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
            return rejectNonExhaustiveMatch(site, ownerOrdinal, zc::mv(missing));
          }
        }
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                               site.key.schemaPreorder, zc::none, site.node,
                               site.key.sourceSpan.clone(),
                               factPath(CheckedFactGroup::Exhaustiveness));
      }
      exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
          site.node,
          checked::ExhaustivenessFact{
              site.node, scrutineeTypeId, checked::ExhaustivenessDomain::Closed, zc::mv(covered),
              zc::Vector<checked::PatternConstructor>(), zc::Vector<ast::NodeId>()},
          zc::Array<uint8_t>()});
    } else if (isBool) {
      // Bool scrutinee: read each literal arm to determine which of the two
      // closed-domain constructors (false, true) are covered. A default arm
      // covers the remainder. A match that leaves a constructor uncovered is
      // unsound: the scrutinee can reach a value with no arm.
      const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                               matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
      if (!input.boundModule.tree().contains(arms) || arms.size < 1) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      bool sawTrue = false;
      bool sawFalse = false;
      bool sawDefault = false;
      for (size_t index = 0; index < arms.size; ++index) {
        const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
        if (!input.boundModule.tree().contains(armId)) continue;
        const auto& arm = input.boundModule.tree().node(armId);
        if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
        if (!input.boundModule.tree().contains(pattern)) continue;
        if (input.boundModule.tree().node(pattern).kind == ast::SyntaxKind::WildcardPattern) {
          sawDefault = true;
          continue;
        }
        if (input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::LiteralPattern) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        const ast::NodeId literal(
            input.boundModule.tree().node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
        if (!input.boundModule.tree().contains(literal) ||
            input.boundModule.tree().node(literal).kind != ast::SyntaxKind::BoolLiteral) {
          return rejectInvariant(signature::CheckerInvariantKind::InvalidFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
        if (input.boundModule.tree().node(literal).payload.words[ast::kBoolLiteralValueWord] != 0) {
          sawTrue = true;
        } else {
          sawFalse = true;
        }
      }
      zc::Vector<checked::PatternConstructor> covered;
      covered.add(checked::PatternConstructor(
          checked::LiteralPattern{checked::CanonicalLiteral::boolean(false)}));
      covered.add(checked::PatternConstructor(
          checked::LiteralPattern{checked::CanonicalLiteral::boolean(true)}));
      if (!sawDefault) {
        zc::Vector<checked::PatternConstructor> missing;
        if (!sawFalse) {
          missing.add(checked::PatternConstructor(
              checked::LiteralPattern{checked::CanonicalLiteral::boolean(false)}));
        }
        if (!sawTrue) {
          missing.add(checked::PatternConstructor(
              checked::LiteralPattern{checked::CanonicalLiteral::boolean(true)}));
        }
        if (missing.size() > 0) {
          ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
            ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
              return rejectNonExhaustiveMatch(site, ownerOrdinal, zc::mv(missing));
            }
          }
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, site.node,
                                 site.key.sourceSpan.clone(),
                                 factPath(CheckedFactGroup::Exhaustiveness));
        }
      }
      exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
          site.node,
          checked::ExhaustivenessFact{
              site.node, scrutineeTypeId, checked::ExhaustivenessDomain::Closed, zc::mv(covered),
              zc::Vector<checked::PatternConstructor>(), zc::Vector<ast::NodeId>()},
          zc::Array<uint8_t>()});
    } else {
      // Integer scrutinee: find each literal arm's pattern and read its checked
      // literal fact. The open integer domain requires the default arm.
      const ast::NodeList arms{matchNode.payload.words[ast::kMatchStmtArmsFirstWord],
                               matchNode.payload.words[ast::kMatchStmtArmsSizeWord]};
      if (!input.boundModule.tree().contains(arms) || arms.size < 2) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      zc::Vector<checked::CanonicalLiteral> integerLiterals;
      for (size_t index = 0; index < arms.size; ++index) {
        const ast::NodeId armId = input.boundModule.tree().list(arms)[index];
        if (!input.boundModule.tree().contains(armId)) continue;
        const auto& arm = input.boundModule.tree().node(armId);
        if (arm.kind != ast::SyntaxKind::MatchArmStmt) continue;
        const ast::NodeId pattern(arm.payload.words[ast::kMatchArmStmtPatternWord]);
        if (!input.boundModule.tree().contains(pattern) ||
            input.boundModule.tree().node(pattern).kind != ast::SyntaxKind::LiteralPattern) {
          continue;
        }
        const ast::NodeId literal(
            input.boundModule.tree().node(pattern).payload.words[ast::kLiteralPatternLiteralWord]);
        if (!input.boundModule.tree().contains(literal) ||
            input.boundModule.tree().node(literal).kind != ast::SyntaxKind::IntLiteral) {
          continue;
        }
        auto literalFact = factEntry(literals.asPtr(), literal);
        if (literalFact == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                                 site.key.schemaPreorder, zc::none, literal,
                                 site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Literal));
        }
        ZC_IF_SOME(fact, literalFact) { integerLiterals.add(fact.value.literal.clone()); }
      }
      if (integerLiterals.size() == 0) {
        return rejectInvariant(
            signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
            site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Exhaustiveness));
      }
      zc::Vector<checked::PatternConstructor> covered;
      for (size_t literalIndex = 0; literalIndex < integerLiterals.size(); ++literalIndex) {
        covered.add(checked::PatternConstructor(
            checked::LiteralPattern{zc::mv(integerLiterals[literalIndex])}));
      }
      exhaustiveness.add(checked::ExhaustivenessFactMap::Entry{
          site.node,
          checked::ExhaustivenessFact{site.node, scrutineeTypeId,
                                      checked::ExhaustivenessDomain::OpenRequiresCatchAll,
                                      zc::mv(covered), zc::Vector<checked::PatternConstructor>(),
                                      zc::Vector<ast::NodeId>()},
          zc::Array<uint8_t>()});
    }
  }

  for (const auto& requirement : input.requirements.nodeRequirements()) {
    if (requirement.group != CheckedFactGroup::NodeType &&
        requirement.group != CheckedFactGroup::Literal &&
        requirement.group != CheckedFactGroup::Aggregate &&
        requirement.group != CheckedFactGroup::Call &&
        requirement.group != CheckedFactGroup::Place &&
        requirement.group != CheckedFactGroup::Coercion &&
        requirement.group != CheckedFactGroup::Cast &&
        requirement.group != CheckedFactGroup::Member &&
        requirement.group != CheckedFactGroup::Index &&
        requirement.group != CheckedFactGroup::MarkerObligation &&
        requirement.group != CheckedFactGroup::Pattern &&
        requirement.group != CheckedFactGroup::Exhaustiveness &&
        requirement.group != CheckedFactGroup::UnsafeOperation &&
        requirement.group != CheckedFactGroup::ErrorUnionShape &&
        requirement.group != CheckedFactGroup::ErrorOperator &&
        requirement.group != CheckedFactGroup::Spawn &&
        requirement.group != CheckedFactGroup::Join) {
      return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module,
                             requirement.key.schemaPreorder, zc::none, requirement.node,
                             requirement.key.sourceSpan.clone(), factPath(requirement.group));
    }
  }
  // Only annotated-initializer erasures occupy the top-level Coercion fact
  // Top-level coercions (annotated initializer and return site) each occupy a
  // node requirement in the Coercion group; argument-position erasures ride
  // inside their call's argument adjustments and are validated through the
  // call fact instead.
  size_t topLevelEraseCount = 0;
  for (const auto& erase : dynErases) {
    if (erase.site == checked::CoercionSite::AnnotatedInitializer ||
        erase.site == checked::CoercionSite::Return) {
      ++topLevelEraseCount;
    }
  }
  if (nodeTypes.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::NodeType) ||
      literals.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Literal) ||
      aggregates.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Aggregate) ||
      casts.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Cast) ||
      calls.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Call) ||
      places.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Place) ||
      topLevelEraseCount !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Coercion) ||
      members.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Member) ||
      indexes.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Index) ||
      markerObligations.size() != requirementCount(input.requirements.nodeRequirements(),
                                                   CheckedFactGroup::MarkerObligation) ||
      patterns.size() !=
          requirementCount(input.requirements.nodeRequirements(), CheckedFactGroup::Pattern) ||
      exhaustiveness.size() != requirementCount(input.requirements.nodeRequirements(),
                                                CheckedFactGroup::Exhaustiveness) ||
      errorOperators.size() != requirementCount(input.requirements.nodeRequirements(),
                                                CheckedFactGroup::ErrorOperator) ||
      definitionTypes.size() !=
          definitionRequirementCount(input.requirements.definitionRequirements(),
                                     CheckedFactGroup::DefinitionType) ||
      constants.size() != definitionRequirementCount(input.requirements.definitionRequirements(),
                                                     CheckedFactGroup::Constant)) {
    return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0);
  }
  auto substitutionBrand = factStoreBrands.issue();
  auto witnessBrand = factStoreBrands.issue();
  if (substitutionBrand == zc::none || witnessBrand == zc::none) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle, module, 0);
  }
  zc::Maybe<checked::FrozenSubstitutionStore> substitutions;
  zc::Maybe<checked::FrozenWitnessStore> witnesses;
  ZC_IF_SOME(brand, substitutionBrand) {
    zc::Vector<checked::FrozenSubstitutionStore::Record> records;
    // RFC 0056: one record per distinct generic-call substitution, in site
    // order. Canonical bytes are filled by writeCanonicalRecords below.
    for (const auto& pending : pendingGenericCalls) {
      bool duplicate = false;
      for (const auto& existing : records) {
        if (existing.value.parameters.size() != pending.parameters.size()) continue;
        bool same = true;
        for (size_t index = 0; index < existing.value.parameters.size(); ++index) {
          if (existing.value.parameters[index] != pending.parameters[index] ||
              existing.value.arguments[index] != pending.arguments[index]) {
            same = false;
            break;
          }
        }
        if (same) {
          duplicate = true;
          break;
        }
      }
      if (duplicate) { continue; }
      zc::Vector<identity::GenericParameterKey> parameters;
      zc::Vector<identity::SemanticTypeId> arguments;
      for (const auto& parameter : pending.parameters) { parameters.add(parameter.clone()); }
      for (const auto argument : pending.arguments) { arguments.add(argument); }
      records.add(checked::FrozenSubstitutionStore::Record{
          checked::SubstitutionData{zc::mv(parameters), zc::mv(arguments)},
          zc::heapArray<uint8_t>(1, uint8_t{0xa1})});
    }
    substitutions = checked::FrozenSubstitutionStore::from(context, brand, zc::mv(records));
  }
  ZC_IF_SOME(brand, witnessBrand) {
    zc::Vector<checked::FrozenWitnessStore::Record> records;
    if (dynErases.size() != 0) {
      // One witness argument set per distinct (subject, interface, impl)
      // triple, in site order. Every in-slice erasure shares one witness set;
      // dedupe repeated erasures through the same impl.
      // One witness argument set per distinct (subject, interface, impl)
      // triple, in site order. The interface participates in the key: although
      // one impl currently satisfies exactly one principal, two erasures of
      // the same subject through different interface instantiations must not
      // collapse into one witness set.
      zc::Vector<checked::WitnessEntry> entries;
      for (const auto& erase : dynErases) {
        bool duplicate = false;
        for (const auto& existing : entries) {
          if (existing.subject == erase.concrete &&
              existing.interface.interface == erase.interface && existing.impl == erase.impl) {
            duplicate = true;
            break;
          }
        }
        if (duplicate) { continue; }
        zc::Vector<checked::AssociatedTypeBindingData> bindings;
        for (const auto& binding : erase.bindings) {
          bindings.add(checked::AssociatedTypeBindingData{binding.associated, binding.type});
        }
        entries.add(checked::WitnessEntry{
            erase.concrete,
            signature::InterfaceInstantiation{erase.interface,
                                              zc::Vector<identity::SemanticTypeId>()},
            erase.impl, zc::mv(bindings), zc::Vector<checked::WitnessArgumentsId>()});
      }
      checked::WitnessArgumentsData data;
      for (auto& entry : entries) { data.entries.add(zc::mv(entry)); }
      // The store canonical-order gate requires a non-empty record; with a
      // single record the byte content is not compared here. Field validity is
      // independently checked when a coercion references this witness set.
      records.add(checked::FrozenWitnessStore::Record{zc::mv(data),
                                                      zc::heapArray<uint8_t>(1, uint8_t{0xa1})});
    }
    // RFC 0056: generic calls (slice 1) share one canonical empty witness set,
    // appended after dyn-erase records so it never shifts the erase idAt(0).
    if (pendingGenericCalls.size() != 0) {
      records.add(checked::FrozenWitnessStore::Record{
          checked::WitnessArgumentsData{zc::Vector<checked::WitnessEntry>()},
          zc::heapArray<uint8_t>(1, uint8_t{0xa0})});
    }
    witnesses = checked::FrozenWitnessStore::from(context, brand, zc::mv(records));
  }
  if (substitutions == zc::none || witnesses == zc::none) {
    return rejectInvariant(signature::CheckerInvariantKind::InferenceLifecycle, module, 0);
  }

  // RFC 0056: attach the frozen substitution and empty-witness record ids to
  // each admitted generic call's checked envelope. Dispatch facts copy these
  // fields during dispatch-fact construction.
  zc::Maybe<checked::WitnessArgumentsId> genericWitnessId;
  if (pendingGenericCalls.size() != 0) {
    ZC_IF_SOME(substitutionView, substitutions) {
      ZC_IF_SOME(witnessView, witnesses) {
        // The generic empty witness record is the last witness record.
        if (witnessView.records().size() == 0) {
          return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module,
                                 0);
        }
        genericWitnessId = witnessView.idAt(witnessView.records().size() - 1);
        if (genericWitnessId == zc::none) {
          return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module,
                                 0);
        }
        auto findSubstitutionId = [&](zc::ArrayPtr<const identity::GenericParameterKey> parameters,
                                      zc::ArrayPtr<const identity::SemanticTypeId> arguments)
            -> zc::Maybe<checked::CanonicalSubstitutionId> {
          const auto& storeRecords = substitutionView.records();
          for (uint32_t index = 0; index < storeRecords.size(); ++index) {
            const auto& candidate = storeRecords[index].value;
            if (candidate.parameters.size() != parameters.size()) continue;
            bool same = true;
            for (size_t field = 0; field < parameters.size(); ++field) {
              if (candidate.parameters[field] != parameters[field] ||
                  candidate.arguments[field] != arguments[field]) {
                same = false;
                break;
              }
            }
            if (same) { return substitutionView.idAt(index); }
          }
          return zc::none;
        };
        for (auto& callEntry : calls) {
          for (const auto& pending : pendingGenericCalls) {
            if (callEntry.key != pending.node) continue;
            auto substitutionId =
                findSubstitutionId(pending.parameters.asPtr(), pending.arguments.asPtr());
            if (substitutionId == zc::none || genericWitnessId == zc::none) {
              return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch,
                                     module, 0);
            }
            callEntry.value.invocation.substitutions = zc::mv(substitutionId);
            callEntry.value.invocation.witnesses = genericWitnessId;
            break;
          }
        }
      }
    }
  }

  // Build the concrete-to-dyn coercion facts once the witness store is frozen,
  // since each DynErase step references the frozen witness set id.
  zc::Maybe<checked::WitnessArgumentsId> eraseWitnessId;
  if (dynErases.size() != 0) {
    ZC_IF_SOME(witnessView, witnesses) { eraseWitnessId = witnessView.idAt(0); }
    if (eraseWitnessId == zc::none) {
      return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
    }
  }
  zc::Vector<checked::CoercionFactMap::Entry> coercionEntries;
  if (dynErases.size() != 0) {
    ZC_IF_SOME(witnessId, eraseWitnessId) {
      for (const auto& erase : dynErases) {
        // Argument-position erasures ride inside the call's CheckedArgumentFact
        // adjustment rather than the top-level coercion map.
        if (erase.site != checked::CoercionSite::AnnotatedInitializer &&
            erase.site != checked::CoercionSite::Return) {
          continue;
        }
        zc::Vector<checked::CoercionStep> steps;
        steps.add(checked::CoercionStep(
            checked::DynEraseStep{signature::InterfaceInstantiation{
                                      erase.interface, zc::Vector<identity::SemanticTypeId>()},
                                  erase.impl, witnessId}));
        auto eraseSpan = input.boundModule.parsedModule().spanFor(
            input.boundModule.tree().node(erase.node).range);
        coercionEntries.add(checked::CoercionFactMap::Entry{
            erase.node,
            checked::CoercionAdjustment{erase.site, erase.concrete, erase.existential,
                                        zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(eraseSpan))},
            zc::Array<uint8_t>()});
      }
      // Attach the argument-position DynErase adjustments to their enclosing
      // call facts. Each adjustment source/destination must equal the argument
      // fact's source/parameter types, which the verifier re-checks.
      if (eraseWitnessId != zc::none) {
        for (auto& callEntry : calls) {
          zc::Vector<checked::CheckedArgumentFact> adjustedArguments;
          for (auto& argument : callEntry.value.invocation.arguments) {
            zc::Maybe<checked::CoercionAdjustment> adjustment = zc::mv(argument.adjustment);
            if (adjustment == zc::none) {
              for (const auto& erase : dynErases) {
                if (erase.site != checked::CoercionSite::Argument ||
                    erase.node != argument.sourceNode || erase.concrete != argument.sourceType ||
                    erase.existential != argument.parameterType) {
                  continue;
                }
                zc::Vector<checked::CoercionStep> steps;
                steps.add(checked::CoercionStep(checked::DynEraseStep{
                    signature::InterfaceInstantiation{erase.interface,
                                                      zc::Vector<identity::SemanticTypeId>()},
                    erase.impl, ZC_ASSERT_NONNULL(eraseWitnessId)}));
                auto span = input.boundModule.parsedModule().spanFor(
                    input.boundModule.tree().node(erase.node).range);
                adjustment = checked::CoercionAdjustment{
                    checked::CoercionSite::Argument, erase.concrete, erase.existential,
                    zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(span))};
                break;
              }
            }
            adjustedArguments.add(
                checked::CheckedArgumentFact{argument.sourceNode, argument.sourceType,
                                             argument.parameterType, zc::mv(adjustment)});
          }
          callEntry.value.invocation.arguments = zc::mv(adjustedArguments);
        }
        // Attach the aggregate-field DynErase adjustments to their enclosing
        // aggregate element facts. Each adjustment source/destination must
        // equal the element's source/destination types, which the verifier
        // re-checks.
        for (auto& aggEntry : aggregates) {
          for (auto& elem : aggEntry.value.elements) {
            if (elem.adjustment != zc::none) continue;
            for (const auto& erase : dynErases) {
              if (erase.site != checked::CoercionSite::AggregateField ||
                  erase.node != elem.sourceNode || erase.concrete != elem.sourceType ||
                  erase.existential != elem.destinationType) {
                continue;
              }
              zc::Vector<checked::CoercionStep> steps;
              steps.add(checked::CoercionStep(checked::DynEraseStep{
                  signature::InterfaceInstantiation{erase.interface,
                                                    zc::Vector<identity::SemanticTypeId>()},
                  erase.impl, ZC_ASSERT_NONNULL(eraseWitnessId)}));
              auto span = input.boundModule.parsedModule().spanFor(
                  input.boundModule.tree().node(erase.node).range);
              elem.adjustment = checked::CoercionAdjustment{
                  checked::CoercionSite::AggregateField, erase.concrete, erase.existential,
                  zc::mv(steps), zc::mv(ZC_ASSERT_NONNULL(span))};
              break;
            }
          }
        }
      }
    }
  }

  ZC_IF_SOME(substitutionStore, substitutions) {
    ZC_IF_SOME(witnessStore, witnesses) {
      // RFC 0066 G3: produce node-keyed Spawn/Join facts for task intrinsic
      // calls, matching the inventory's Spawn/Join requirements.
      zc::Vector<checked::TaskSpawnFactMap::Entry> taskSpawns;
      zc::Vector<checked::TaskJoinFactMap::Entry> taskJoins;
      if (!buildTaskIntrinsicFacts(input, nodeTypes.asPtr(), taskSpawns, taskJoins)) {
        return rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact, module, 0);
      }
      checked::CheckedFactsCandidate candidate{
          context,
          input.boundModule.semanticFingerprint().clone(),
          module,
          parsedModule.contentDigest(),
          parsedModule.receipt(),
          input.signatureFacts.revision(),
          input.importedSignatures.revision(),
          input.coherence.revision(),
          input.semanticOptions,
          zc::mv(substitutionStore),
          zc::mv(witnessStore),
          checked::NodeTypeMap::fromEntries(zc::mv(nodeTypes)),
          checked::DefinitionTypeMap::fromEntries(zc::mv(definitionTypes)),
          checked::LiteralFactMap::fromEntries(zc::mv(literals)),
          checked::ConstantFactMap::fromEntries(zc::mv(constants)),
          checked::AggregateFactMap::fromEntries(zc::mv(aggregates)),
          checked::PlaceFactMap::fromEntries(zc::mv(places)),
          checked::CoercionFactMap::fromEntries(zc::mv(coercionEntries)),
          checked::CastFactMap::fromEntries(zc::mv(casts)),
          checked::CallFactMap::fromEntries(zc::mv(calls)),
          emptyFactMap<checked::CompoundAssignmentFactMap>(),
          checked::MemberFactMap::fromEntries(zc::mv(members)),
          checked::IndexFactMap::fromEntries(zc::mv(indexes)),
          checked::PatternFactMap::fromEntries(zc::mv(patterns)),
          emptyFactMap<checked::ObservedOperationFactMap>(),
          checked::CaptureFactMap::fromEntries(zc::mv(captures)),
          checked::MarkerObligationFactMap::fromEntries(zc::mv(markerObligations)),
          checked::ExhaustivenessFactMap::fromEntries(zc::mv(exhaustiveness)),
          checked::UnsafeOperationFactMap::fromEntries(zc::mv(unsafeOperations)),
          emptyFactMap<checked::ProjectionFactMap>(),
          emptyFactMap<checked::ObligationFactMap>(),
          checked::ErrorUnionShapeFactMap::fromEntries(zc::mv(errorUnionShapes)),
          checked::ErrorOperatorFactMap::fromEntries(zc::mv(errorOperators)),
          checked::TaskSpawnFactMap::fromEntries(zc::mv(taskSpawns)),
          checked::TaskJoinFactMap::fromEntries(zc::mv(taskJoins)),
          zc::Vector<checked::FrozenRecoveryLedger>(),
          zc::Vector<checked::CheckerFailureRef>(),
          zc::Vector<checked::CheckerAdvisoryRef>()};

      zc::Vector<identity::DefId> importedDefinitions;
      for (const auto& importedModule : input.importedSignatures.modules()) {
        for (const auto& definition : importedModule.lookupDefinitions()) {
          bool duplicate = false;
          for (const auto existing : importedDefinitions) {
            if (existing == definition.definition) {
              duplicate = true;
              break;
            }
          }
          if (!duplicate) importedDefinitions.add(definition.definition);
        }
      }
      zc::Vector<identity::ImplId> coherentImpls(input.coherence.implHeads().size());
      for (const auto& implementation : input.coherence.implHeads()) {
        coherentImpls.add(implementation.impl);
      }
      const checked::CheckedFactsVerificationInput codecInput{
          context,
          input.boundModule.semanticFingerprint(),
          module,
          parsedModule.source(),
          parsedModule.contentDigest(),
          parsedModule.receipt(),
          input.signatureFacts.revision(),
          input.importedSignatures.revision(),
          input.coherence.revision(),
          input.semanticOptions,
          input.requirements.nodeRequirements(),
          input.requirements.definitionRequirements(),
          input.requirements.captureRequirements(),
          importedDefinitions.asPtr(),
          coherentImpls.asPtr(),
          candidate.sourceFailures.asPtr(),
          input.boundModule.definitions().ownerLocalBindings(),
          input.boundModule.definitions().anonymousEntities(),
          input.identities,
          input.semanticTypes};
      if (!checked::CheckedFactsCanonicalCodec::writeCanonicalRecords(candidate, codecInput)) {
        return rejectInvariant(signature::CheckerInvariantKind::CanonicalCodecMismatch, module, 0);
      }
      return zc::mv(candidate);
    }
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::body
