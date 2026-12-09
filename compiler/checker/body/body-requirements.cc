// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/body-requirements-impl.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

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
    // (`x = x + 1`) in the HIR builder. The admitted compound operators are
    // gated by isSimpleLocalWrite and the surface admission boundary.
    return true;
  }
  return false;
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

constexpr BodyFactFamilyCoverage kBodyFactCoverage[] = {
    {CheckedFactGroup::NodeType, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::DefinitionType, BodyFactRequirementOrigin::Binding},
    {CheckedFactGroup::Literal, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Constant, BodyFactRequirementOrigin::Binding},
    {CheckedFactGroup::Aggregate, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Place, BodyFactRequirementOrigin::SemanticAnalysis},
    {CheckedFactGroup::Coercion, BodyFactRequirementOrigin::SemanticAnalysis},
    {CheckedFactGroup::Cast, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Call, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Member, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Index, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Pattern, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Capture, BodyFactRequirementOrigin::Binding},
    {CheckedFactGroup::MarkerObligation, BodyFactRequirementOrigin::SemanticAnalysis},
    {CheckedFactGroup::Exhaustiveness, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::UnsafeOperation, BodyFactRequirementOrigin::SemanticAnalysis},
    {CheckedFactGroup::ErrorUnionShape, BodyFactRequirementOrigin::SemanticAnalysis},
    {CheckedFactGroup::ErrorOperator, BodyFactRequirementOrigin::Syntax},
    {CheckedFactGroup::Spawn, BodyFactRequirementOrigin::SemanticAnalysis},
    {CheckedFactGroup::Join, BodyFactRequirementOrigin::SemanticAnalysis},
};

bool hasCompleteFamilyCoverage(zc::ArrayPtr<const BodyFactFamilyCoverage> coverage) {
  if (coverage.size() != zc::size(kBodyFactCoverage)) return false;
  for (size_t index = 0; index < coverage.size(); ++index) {
    if (coverage[index].group != kBodyFactCoverage[index].group ||
        coverage[index].origin != kBodyFactCoverage[index].origin)
      return false;
  }
  return true;
}

}  // namespace zomlang::compiler::checker::body::detail

namespace zomlang::compiler::checker::body {

using namespace detail;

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

static bool isBarePlaceOperand(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node)) return false;
  const auto& syntax = tree.node(node);
  return syntax.kind == ast::SyntaxKind::UnaryExpression &&
         isPlaceUnary(static_cast<ast::UnaryOperatorKind>(
             syntax.payload.words[ast::kUnaryExpressionOpWord]));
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

  zc::Vector<BodyFactFamilyCoverage> coverage(zc::size(kBodyFactCoverage));
  for (const auto& entry : kBodyFactCoverage) { coverage.add(entry); }

  zc::Vector<checked::NodeFactRequirement> nodeRequirements;
  zc::Vector<checked::DefinitionFactRequirement> definitionRequirements;
  zc::Vector<checked::CaptureFactRequirement> captureRequirements;
  zc::Vector<BodyProductionSite> productionSites;
  zc::Maybe<checked::CheckedFactsInvariantRejected> failure;
  uint32_t schemaPreorder = 0;
  enum BodyNodeRole : uint8_t {
    QualifiedMemberBase = 1 << 0,
    EnumDiscriminant = 1 << 1,
    ConstructionCallee = 1 << 2,
    ReborrowDereference = 1 << 3,
    ForInCollection = 1 << 4,
    ExcludedSubtree = 1 << 5,
  };
  zc::Vector<uint8_t> roles;
  roles.resize(tree.nodeCount() + 1);
  for (auto& role : roles) { role = 0; }
  const auto mark = [&](ast::NodeId node, BodyNodeRole role) {
    roles[node.value] |= static_cast<uint8_t>(role);
  };
  const auto hasRole = [&](ast::NodeId node, BodyNodeRole role) {
    return tree.contains(node) && (roles[node.value] & static_cast<uint8_t>(role)) != 0;
  };
  // Pre-compute return value nodes whose enclosing function returns an erasable
  // dyn existential. The visitor below adds a Coercion requirement for each
  // such node (except identity returns), matching the coercion fact the body
  // checker records at the same site.
  zc::HashMap<uint32_t, identity::SemanticTypeId> erasableReturnValues;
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
    if (singlePrincipalExistentialType(buildInput.semanticTypes, ZC_ASSERT_NONNULL(returnType)) ==
        zc::none) {
      return;
    }
    if (erasableReturnValues.find(value.value) == zc::none) {
      erasableReturnValues.insert(value.value, ZC_ASSERT_NONNULL(returnType));
    }
  });
  // Collect IdentExpr nodes that are the base of a qualified member access
  // (`Color` in `Color::Red`). These are type-namespace references resolved by
  // the binder, not value references; the body checker must not classify them
  // as IdentifierReference production sites or require NodeType facts for them.
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind != ast::SyntaxKind::MemberExpression) return;
    if (static_cast<ast::MemberAccessKind>(
            syntax.payload.words[ast::kMemberExpressionAccessWord]) !=
        ast::MemberAccessKind::Qualified) {
      return;
    }
    const ast::NodeId object(syntax.payload.words[ast::kMemberExpressionObjectWord]);
    if (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr) {
      mark(object, QualifiedMemberBase);
    }
  });
  // Collect discriminant expression nodes of enum variants with explicit
  // discriminants (`Red = 10`). These are part of the variant signature, not
  // the function body; the signature facts builder encodes them in the variant
  // signature. The body checker must not produce node-type or literal facts
  // for them, since the HIR count equations only cover function bodies and
  // value-declaration initializers.
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::UnitVariant) {
      const ast::NodeId discriminant(syntax.payload.words[ast::kUnitVariantDiscriminantWord]);
      if (tree.contains(discriminant)) { mark(discriminant, EnumDiscriminant); }
    } else if (syntax.kind == ast::SyntaxKind::TupleVariant) {
      const ast::NodeId discriminant(syntax.payload.words[ast::kTupleVariantDiscriminantWord]);
      if (tree.contains(discriminant)) { mark(discriminant, EnumDiscriminant); }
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
        mark(callee, ConstructionCallee);
      }
      break;
    }
  });
  // Collect Deref nodes that are the direct operand of a Ref/RefMut unary
  // expression (the `*p` inside `&*p`).  The ReferenceReborrow production
  // handles the outer node and produces no UnsafeOperation fact on the inner
  // deref, so the operator-requirement pass must not register one for it.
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
      mark(operand, ReborrowDereference);
    }
  });
  // Collect for-in collection nodes: an ArrayLiteral that is the collection
  // of a ForInStatement has no declared type and needs no NodeType fact; the
  // for-in binding's type is resolved from the first element's NodeType fact.
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::ForInStatement) {
      const ast::NodeId collection(syntax.payload.words[ast::kForInStatementExpressionWord]);
      if (tree.contains(collection)) { mark(collection, ForInCollection); }
    }
  });
  // Field defaults and attributes are checked by signature and binding
  // producers. Visit each excluded node once, including shared syntax.
  zc::Vector<ast::NodeId> pending;
  ast::visitTreePreOrder(tree, tree.root(), [&](ast::NodeId node, const ast::Node& syntax) {
    if (syntax.kind == ast::SyntaxKind::FieldDecl) {
      node = ast::NodeId(syntax.payload.words[ast::kFieldDeclInitWord]);
    } else if (syntax.kind != ast::SyntaxKind::Attribute) {
      return;
    }
    if (!tree.contains(node)) { return; }
    pending.add(node);
    while (!pending.empty()) {
      const auto current = pending.back();
      pending.removeLast();
      if (hasRole(current, ExcludedSubtree)) { continue; }
      mark(current, ExcludedSubtree);
      ast::visitChildNodeIds(tree, tree.node(current),
                             [&](ast::NodeId child) { pending.add(child); });
    }
  });
  zc::Maybe<zc::HashSet<uint32_t>> referencedLocals;
  const auto hasCheckedReference = [&](binder::OwnerLocalBindingId local) {
    if (referencedLocals == zc::none) {
      zc::HashSet<uint32_t> bindings;
      for (const auto& resolution : boundModule.bindings().nodeBindings()) {
        const auto node = resolution.node;
        if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::IdentExpr ||
            hasRole(node, ExcludedSubtree) || hasRole(node, QualifiedMemberBase) ||
            hasRole(node, ConstructionCallee) ||
            !resolution.value.is<binder::BoundNameResolution>()) {
          continue;
        }
        const auto& target =
            resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
        if (!target.is<binder::OwnerLocalBindingTarget>()) continue;
        const auto binding = target.get<binder::OwnerLocalBindingTarget>().binding;
        bindings.findOrCreate(binding.index(), [&] { return binding.index(); });
      }
      referencedLocals = zc::mv(bindings);
    }
    return ZC_ASSERT_NONNULL(referencedLocals).contains(local.index());
  };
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
    if (hasRole(node, ExcludedSubtree)) { return; }
    // EnumPattern nodes inside match arms are skipped by the bodyNode check
    // below (match-arm patterns are covered by the arm's exhaustiveness fact),
    // but the exhaustiveness loop produces NodeType and Literal facts on them
    // so the HIR builder can synthesize `scrutinee == discriminant`. Add the
    // requirements here, before the skip, so the count gate admits the facts.
    if (syntax.kind == ast::SyntaxKind::EnumPattern && tree.isMatchArmPattern(node)) {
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
    if (syntax.kind == ast::SyntaxKind::IdentifierPattern && tree.isMatchArmPattern(node)) {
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
                          !(isPattern(syntax.kind) && tree.isMatchArmPattern(node));
    if (!bodyNode) return;
    if ((syntax.kind == ast::SyntaxKind::ArrayLiteral && hasRole(node, ForInCollection)) ||
        hasRole(node, EnumDiscriminant) || hasRole(node, QualifiedMemberBase) ||
        hasRole(node, ConstructionCallee)) {
      return;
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
        if (!hasRole(node, ForInCollection)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::NodeType, node, key);
        }
      }
      // A checked reference already carries the declared type of an owner local.
      bool isLateLocalPattern = false;
      if (syntax.kind == ast::SyntaxKind::IdentifierPattern &&
          isOwnerLocalPattern(boundModule, node)) {
        const auto declarator = tree.parentOf(node);
        if (tree.contains(declarator) &&
            tree.node(declarator).kind == ast::SyntaxKind::VariableDeclarator) {
          const auto& binding = tree.node(declarator);
          if (!tree.contains(
                  ast::NodeId(binding.payload.words[ast::kVariableDeclaratorInitWord])) &&
              tree.contains(ast::NodeId(binding.payload.words[ast::kVariableDeclaratorTyWord]))) {
            ZC_IF_SOME(local, boundModule.definitions().ownerLocalBindingAt(node)) {
              isLateLocalPattern = !hasCheckedReference(local);
            }
          }
          if (isLateLocalPattern)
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
          if (singlePrincipalExistentialType(buildInput.semanticTypes, declared) != zc::none &&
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
          if (singlePrincipalExistentialType(buildInput.semanticTypes, declared) != zc::none) {
            addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
          }
        }
      }
      if (dynLiteralOrCallInitializerTarget(boundModule, buildInput.identities,
                                            buildInput.semanticTypes, node,
                                            buildInput.importedSignatures) != zc::none) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
      }
      // A return expression whose enclosing function returns an erasable dyn
      // existential drives a concrete-to-dyn coercion, except when the return
      // expression already carries that exact existential type: a dyn-to-dyn
      // identity return needs no DynErase. The identity test statically
      // mirrors the producer's return type resolution so this requirement and
      // the produced coercion fact always agree.
      ZC_IF_SOME(expectedType, erasableReturnValues.find(node.value)) {
        if (!isIdentityExistentialReturn(boundModule, buildInput.identities,
                                         buildInput.semanticTypes, node, expectedType, 0,
                                         buildInput.importedSignatures)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
        }
      }
      const auto parent = tree.parentOf(node);
      if (tree.contains(parent) && tree.node(parent).kind == ast::SyntaxKind::AssignmentExpr &&
          node == ast::NodeId(tree.node(parent).payload.words[ast::kAssignmentExprRhsWord])) {
        ZC_IF_SOME(target,
                   dynAssignmentTarget(boundModule, buildInput.identities, buildInput.semanticTypes,
                                       parent, buildInput.importedSignatures)) {
          if (!isIdentityExistentialReturn(boundModule, buildInput.identities,
                                           buildInput.semanticTypes, node, target, 0,
                                           buildInput.importedSignatures)) {
            addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
          }
        }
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
        if (!hasRole(node, ForInCollection)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Aggregate, node, key);
        }
      } else if (syntax.kind == ast::SyntaxKind::CastExpression) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Cast, node, key);
      } else if (syntax.kind == ast::SyntaxKind::CallExpression ||
                 syntax.kind == ast::SyntaxKind::ImportCallExpression) {
        bool isConstruction = false;
        if (syntax.kind == ast::SyntaxKind::CallExpression) {
          const ast::NodeId callCallee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
          isConstruction = hasRole(callCallee, ConstructionCallee);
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
        if (isEnumVariant) {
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
              if (singlePrincipalExistentialType(buildInput.semanticTypes, declared) != zc::none) {
                addNodeRequirement(nodeRequirements, CheckedFactGroup::Coercion, node, key);
              }
            }
          }
        } else if (!isStaticLengthMember(boundModule, node)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::Member, node, key);
          if (!isMethodCallCallee(tree, node)) {
            addNodeRequirement(nodeRequirements, CheckedFactGroup::Place, node, key);
          }
        }
      } else if (syntax.kind == ast::SyntaxKind::IndexExpression) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Call, node, key);
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Place, node, key);
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Index, node, key);
        if (!isIndexAssignmentTarget(tree, node) && !isUpdateOperand(tree, node)) {
          addNodeRequirement(nodeRequirements, CheckedFactGroup::MarkerObligation, node, key);
        }
      } else if (isPattern(syntax.kind) && !((syntax.kind == ast::SyntaxKind::IdentifierPattern ||
                                              syntax.kind == ast::SyntaxKind::TuplePattern) &&
                                             isOwnerLocalPattern(boundModule, node))) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Pattern, node, key);
      } else if (syntax.kind == ast::SyntaxKind::MatchStmt) {
        addNodeRequirement(nodeRequirements, CheckedFactGroup::Exhaustiveness, node, key);

      } else if (syntax.kind == ast::SyntaxKind::UnaryExpression ||
                 syntax.kind == ast::SyntaxKind::BinaryExpr ||
                 syntax.kind == ast::SyntaxKind::PostfixExpression ||
                 syntax.kind == ast::SyntaxKind::AssignmentExpr) {
        if (syntax.kind == ast::SyntaxKind::UnaryExpression &&
            static_cast<ast::UnaryOperatorKind>(
                syntax.payload.words[ast::kUnaryExpressionOpWord]) ==
                ast::UnaryOperatorKind::Deref) {
          // A deref inside a reborrow (`&*p`) is handled by the
          // ReferenceReborrow production on the outer node, which produces no
          // UnsafeOperation fact.  Skip the operator requirement so the count
          // gate does not demand a fact that will never arrive.
          if (!hasRole(node, ReborrowDereference) &&
              !addOperatorRequirements(syntax, node, key, nodeRequirements)) {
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
        case ast::SyntaxKind::BoolLiteral:
        case ast::SyntaxKind::IntLiteral:
        case ast::SyntaxKind::FloatLiteralExpr:
        case ast::SyntaxKind::BigIntLiteral:
        case ast::SyntaxKind::StringLiteralExpr:
        case ast::SyntaxKind::UnitLiteral:
        case ast::SyntaxKind::CharacterLiteralExpr:
        case ast::SyntaxKind::NoSubstitutionTemplateLiteralExpr:
          production = BodyProductionKind::ScalarLiteral;
          break;
        case ast::SyntaxKind::CallExpression: {
          const ast::NodeId callCallee(syntax.payload.words[ast::kCallExpressionCalleeWord]);
          if (hasRole(callCallee, ConstructionCallee)) {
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
        case ast::SyntaxKind::AssignmentExpr: {
          const ast::NodeId rhs(syntax.payload.words[ast::kAssignmentExprRhsWord]);
          const bool dynStructWrite =
              tree.contains(rhs) && tree.node(rhs).kind == ast::SyntaxKind::StructLiteralExpr &&
              dynAssignmentTarget(boundModule, buildInput.identities, buildInput.semanticTypes,
                                  node, buildInput.importedSignatures) != zc::none;
          if (dynStructWrite || isSimpleLocalWrite(boundModule, node)) {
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
        }
        case ast::SyntaxKind::MemberExpression: {
          if (isStaticLengthMember(boundModule, node)) {
            production = BodyProductionKind::StaticLength;
            break;
          }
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
          if (production == BodyProductionKind::Unsupported) {
            production = isMethodCallCallee(tree, node)
                             ? BodyProductionKind::OwnerLocalMethodReference
                             : BodyProductionKind::OwnerLocalFieldReference;
          }
          break;
        }
        case ast::SyntaxKind::IndexExpression:
          production = BodyProductionKind::ReadIndex;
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
          production = BodyProductionKind::PrimitiveBinaryOperation;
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
            const ast::NodeId operand(syntax.payload.words[ast::kUnaryExpressionOperandWord]);
            const bool writesOperand = operation == ast::UnaryOperatorKind::PreIncrement ||
                                       operation == ast::UnaryOperatorKind::PreDecrement;
            if (tree.contains(operand) &&
                (!writesOperand || tree.node(operand).kind == ast::SyntaxKind::IdentExpr ||
                 tree.node(operand).kind == ast::SyntaxKind::MemberExpression ||
                 tree.node(operand).kind == ast::SyntaxKind::IndexExpression)) {
              production = BodyProductionKind::PrimitiveUnaryOperation;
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
            if (!tree.contains(operand)) break;
            const auto operandKind = tree.node(operand).kind;
            if (operandKind == ast::SyntaxKind::MemberExpression ||
                operandKind == ast::SyntaxKind::IndexExpression ||
                (operandKind == ast::SyntaxKind::IdentExpr &&
                 (isMutableOwnerLocal(boundModule, operand) ||
                  resolvedCallableParameter(boundModule.bindings(), operand) != zc::none))) {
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
          const ast::NodeId castExpr(syntax.payload.words[ast::kCastExpressionExprWord]);
          const ast::NodeId castTy(syntax.payload.words[ast::kCastExpressionTyWord]);
          if (!tree.contains(castExpr) || !tree.contains(castTy)) break;
          const auto& operand = tree.node(castExpr);
          const bool isValueReference =
              operand.kind == ast::SyntaxKind::IdentExpr &&
              (resolvedCallableParameter(boundModule.bindings(), castExpr) != zc::none ||
               resolvedOwnerLocal(boundModule.bindings(), castExpr) != zc::none);
          ZC_IF_SOME(target,
                     probeSourceType(boundModule, buildInput.identities, buildInput.semanticTypes,
                                     castTy, buildInput.importedSignatures)) {
            if ((isScalarLiteral(operand.kind) || isValueReference) &&
                integerPrimitiveKind(buildInput.semanticTypes, target) != zc::none) {
              production = BodyProductionKind::IntegerCast;
              break;
            }
            if (syntax.payload.words[ast::kCastExpressionModeWord] != 0 ||
                existentialType(buildInput.semanticTypes, target) == zc::none) {
              break;
            }
            if (isValueReference || operand.kind == ast::SyntaxKind::CastExpression) {
              production = BodyProductionKind::DynUpcast;
            } else if (operand.kind == ast::SyntaxKind::CallExpression) {
              const ast::NodeId callee(operand.payload.words[ast::kCallExpressionCalleeWord]);
              if (tree.contains(callee) && !hasRole(callee, ConstructionCallee) &&
                  tree.node(callee).kind != ast::SyntaxKind::MemberExpression) {
                production = BodyProductionKind::DynUpcast;
              }
            }
          }
          break;
        }
        case ast::SyntaxKind::ConditionalExpr:
          if (!isBarePlaceOperand(
                  tree, ast::NodeId(syntax.payload.words[ast::kConditionalExprThenExprWord])) &&
              !isBarePlaceOperand(
                  tree, ast::NodeId(syntax.payload.words[ast::kConditionalExprElseExprWord]))) {
            production = BodyProductionKind::ConditionalExpression;
          }
          break;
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
        case ast::SyntaxKind::IdentifierPattern:
          if (isLateLocalPattern) production = BodyProductionKind::LateLocalDeclaration;
          break;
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
      if (isPattern(syntax.kind) && !isLateLocalPattern) primary = CheckedFactGroup::Pattern;
      if (syntax.kind == ast::SyntaxKind::MatchStmt) primary = CheckedFactGroup::Exhaustiveness;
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

}  // namespace zomlang::compiler::checker::body
