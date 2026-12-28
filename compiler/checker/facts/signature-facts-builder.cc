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

#include "compiler/ast/generated/node-accessors.h"
#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

identity::IdentityInvariant invalidContextInvariant(uint32_t ordinal) {
  zc::Maybe<zc::Array<uint8_t>> noStructural;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto result = identity::IdentityInvariant::from(
      identity::IdentityInvariantKind::InvalidHandle, identity::IdentityAllocationPhase::Context,
      zc::mv(noStructural), zc::mv(noRange), identity::IdentityApiSite::HandleLookup, ordinal);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_UNREACHABLE
}

CheckerInvariantFact checkerInvariant(CheckerInvariantKind kind, identity::ModuleId module,
                                      uint32_t ordinal, uint32_t field) {
  zc::Maybe<identity::DefId> noOwner;
  zc::Maybe<ast::NodeId> noNode;
  zc::Maybe<identity::SourceSpan> noSpan;
  zc::Vector<uint32_t> path;
  if (field != 0) { path.add(field); }
  zc::Maybe<identity::Sha256Digest> noExpected;
  zc::Maybe<identity::Sha256Digest> noActual;
  return CheckerInvariantFact{kind,
                              CheckerInvariantStage::Signature,
                              module,
                              zc::mv(noOwner),
                              zc::mv(noNode),
                              zc::mv(noSpan),
                              zc::mv(path),
                              zc::mv(noExpected),
                              zc::mv(noActual),
                              ordinal};
}

/// \brief Zero-based source index of `variant` among its enum's variants.
///
/// The declaring module owns the variant list, so only it can map a variant to
/// the position that decides an implicit discriminant.
zc::Maybe<uint64_t> enumVariantSourceIndex(const ast::Tree& tree,
                                           const binder::ImmutableDefinitionInventory& definitions,
                                           identity::DefId owner, identity::DefId variant) {
  zc::Maybe<ast::NodeId> ownerNode;
  for (const auto& candidate : definitions.definitions()) {
    if (candidate.definition == owner) {
      ownerNode = candidate.node;
      break;
    }
  }
  if (ownerNode == zc::none) return zc::none;
  ZC_IF_SOME(node, ownerNode) {
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::EnumDeclaration) {
      return zc::none;
    }
    const ast::NodeId variantListId(
        tree.node(node).payload.words[ast::kEnumDeclarationVariantsIdWord]);
    if (!tree.contains(variantListId)) return zc::none;
    const auto& variantList = tree.node(variantListId);
    if (variantList.kind != ast::SyntaxKind::EnumVariantList) return zc::none;
    const ast::NodeList variants{variantList.payload.words[ast::kEnumVariantListVariantsFirstWord],
                                 variantList.payload.words[ast::kEnumVariantListVariantsSizeWord]};
    if (!tree.contains(variants)) return zc::none;
    for (size_t index = 0; index < variants.size; ++index) {
      auto definition = definitions.definitionAt(tree.list(variants)[index]);
      if (definition == zc::none) continue;
      ZC_IF_SOME(value, definition) {
        if (value == variant) return static_cast<uint64_t>(index);
      }
    }
  }
  return zc::none;
}

zc::Maybe<identity::DefId> enclosingDefinitionOwner(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities) {
  const auto owners = definition.record.owners();
  for (size_t remaining = owners.size(); remaining > 0; --remaining) {
    const auto& owner = owners[remaining - 1];
    if (owner.kind() != identity::EnclosingStableOwnerKind::Definition) { continue; }
    auto ownerKey = owner.definitionKey();
    ZC_IF_SOME(key, ownerKey) {
      ZC_IF_SOME(local, definitions.namedDefinition(key)) { return local; }
      ZC_IF_SOME(entry, identities.definition(key)) { return entry.handle(); }
    }
    return zc::none;
  }
  return zc::none;
}

zc::Maybe<SignatureSourceFailureRef> signatureSourceFailure(SignatureSourceDiagnostic diagnostic,
                                                            const CheckerBoundModuleView& input,
                                                            ast::NodeId owner, ast::NodeId primary,
                                                            uint32_t itemOrdinal) {
  const auto& tree = input.tree();
  if (!tree.contains(owner) || !tree.contains(primary)) return zc::none;
  auto ownerOrdinal = tree.lastSchemaPreorder(owner);
  auto siteOrdinal = tree.lastSchemaPreorder(primary);
  auto span = input.parsedModule().spanFor(tree.node(primary).range);
  if (ownerOrdinal == zc::none || siteOrdinal == zc::none || span == zc::none) return zc::none;
  uint32_t ownerValue = 0;
  uint32_t siteValue = 0;
  ZC_IF_SOME(value, ownerOrdinal) { ownerValue = value; }
  ZC_IF_SOME(value, siteOrdinal) { siteValue = value; }
  ZC_IF_SOME(value, span) {
    return SignatureSourceFailureRef{diagnostic, primary, zc::mv(value),
                                     zc::Vector<SignatureSourceArgument>(),
                                     SignatureEmitterOrdinal{ownerValue, siteValue, itemOrdinal}};
  }
  return zc::none;
}

SignatureFactsInvariantRejected buildReject(CheckerInvariantFact&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

SignatureFactsInvariantRejected buildReject(identity::IdentityInvariant&& fact) {
  zc::Vector<CheckerVerificationFailure> failures;
  failures.add(CheckerVerificationFailure(zc::mv(fact)));
  return SignatureFactsInvariantRejected{zc::mv(failures)};
}

zc::Maybe<const binder::MaterializedDefinitionInventoryEntry&> materializedDefinition(
    const binder::ImmutableDefinitionInventory& definitions, identity::DefId definition) {
  ZC_IF_SOME(index, definitions.indexOf(definition)) { return definitions.definitions()[index]; }
  return zc::none;
}

// An associated type assignment nested in a standalone impl block is consumed
// by the impl head and gets no standalone definition signature, so the
// signature census and the build loop must exclude it together. An associated
// type declared by an interface is a signature-bearing member and gets its own
// AssociatedTypeSignature.
bool isImplOwnedAssociatedType(const binder::MaterializedDefinitionInventoryEntry& entry) {
  if (entry.record.kind() != identity::DefinitionKind::AssociatedType) return false;
  for (const auto& owner : entry.record.owners()) {
    if (owner.kind() == identity::EnclosingStableOwnerKind::Implementation) { return true; }
  }
  return false;
}

namespace {

bool sameDefinitionSite(const binder::DefinitionSite& left, const binder::DefinitionSite& right) {
  const auto& leftValue = left.value();
  const auto& rightValue = right.value();
  if (leftValue.is<binder::DeclarationDefinitionSite>()) {
    return rightValue.is<binder::DeclarationDefinitionSite>() &&
           leftValue.get<binder::DeclarationDefinitionSite>().node ==
               rightValue.get<binder::DeclarationDefinitionSite>().node;
  }
  if (!rightValue.is<binder::PatternBindingSite>()) { return false; }
  const auto& leftPattern = leftValue.get<binder::PatternBindingSite>();
  const auto& rightPattern = rightValue.get<binder::PatternBindingSite>();
  if (leftPattern.introducer != rightPattern.introducer ||
      leftPattern.patternPath.size() != rightPattern.patternPath.size()) {
    return false;
  }
  for (size_t index = 0; index < leftPattern.patternPath.size(); ++index) {
    if (leftPattern.patternPath[index] != rightPattern.patternPath[index]) { return false; }
  }
  return true;
}

}  // namespace

bool bindingInventoryMatches(const CheckerBoundModuleView& input,
                             const binder::ImmutableBindingMetadata& metadata) {
  const auto frozenDefinitions = input.definitions().definitions();
  const auto boundDefinitions = metadata.definitions();
  if (frozenDefinitions.size() != boundDefinitions.size()) { return false; }
  for (const auto& frozen : frozenDefinitions) {
    zc::Maybe<const binder::DefinitionFact&> match;
    for (const auto& bound : boundDefinitions) {
      if (bound.identity == frozen.definition) {
        if (match != zc::none) { return false; }
        match = bound;
      }
    }
    if (match == zc::none) { return false; }
    ZC_IF_SOME(bound, match) {
      if (bound.kind != frozen.record.kind() || !sameDefinitionSite(bound.site, frozen.site) ||
          bound.source != frozen.source) {
        return false;
      }
    }
  }

  const auto frozenImpls = input.definitions().impls();
  const auto boundImpls = metadata.implementations();
  if (frozenImpls.size() != boundImpls.size()) { return false; }
  for (const auto& frozen : frozenImpls) {
    zc::Maybe<const binder::ImplBindingFact&> match;
    for (const auto& bound : boundImpls) {
      if (bound.occurrence == frozen.occurrence) {
        if (match != zc::none) { return false; }
        match = bound;
      }
    }
    if (match == zc::none) { return false; }
    ZC_IF_SOME(bound, match) {
      if (bound.authority != frozen.authority || bound.node != frozen.node ||
          bound.source != frozen.source) {
        return false;
      }
    }
  }
  return true;
}

namespace {

bool isSignatureBearingDefinition(identity::DefinitionKind kind) {
  switch (kind) {
    case identity::DefinitionKind::Function:
    case identity::DefinitionKind::Method:
    case identity::DefinitionKind::Constructor:
    case identity::DefinitionKind::Destructor:
    case identity::DefinitionKind::Class:
    case identity::DefinitionKind::Struct:
    case identity::DefinitionKind::Interface:
    case identity::DefinitionKind::Enum:
    case identity::DefinitionKind::Error:
    case identity::DefinitionKind::TypeAlias:
    case identity::DefinitionKind::AssociatedType:
    case identity::DefinitionKind::Field:
    case identity::DefinitionKind::EnumVariant:
    case identity::DefinitionKind::Constant:
    case identity::DefinitionKind::Static:
      return true;
    // An annotated zero-capture closure publishes the same callable signature
    // as a function from its parameter list and return type. Its admission gate
    // stays in the body checker; a capturing closure is rejected there
    // regardless of its signature. Closure must NOT share a fall-through group
    // with the kinds below: those stay non-signature-bearing.
    case identity::DefinitionKind::Closure:
      return true;
    case identity::DefinitionKind::ModuleAlias:
    case identity::DefinitionKind::Parameter:
    case identity::DefinitionKind::TypeParameter:
    case identity::DefinitionKind::Local:
    case identity::DefinitionKind::PatternBinding:
      return false;
  }
  ZC_UNREACHABLE
}

zc::Maybe<const binder::DefinitionFact&> findDefinitionFact(
    const binder::ImmutableBindingMetadata& metadata, identity::DefId definition) {
  zc::Maybe<const binder::DefinitionFact&> result;
  for (const auto& fact : metadata.definitions()) {
    if (fact.identity != definition) { continue; }
    if (result != zc::none) { return zc::none; }
    result = fact;
  }
  return result;
}

zc::Maybe<const binder::ScopeRecord&> findScope(const binder::ImmutableBindingMetadata& metadata,
                                                binder::ScopeId scope) {
  for (const auto& value : metadata.scopes()) {
    if (value.id == scope) return value;
  }
  return zc::none;
}

zc::Maybe<SignatureScope> implementationSignatureScope(const CheckerBoundModuleView& input,
                                                       binder::ImplOccurrenceId occurrence) {
  for (const auto& impl : input.definitions().impls()) {
    if (impl.occurrence != occurrence || !input.tree().contains(impl.node)) continue;
    const auto& syntax = input.tree().node(impl.node);
    if (syntax.kind != ast::SyntaxKind::StandaloneImplDecl) return zc::none;
    return SignatureScope(ModuleDefinitionSignatureScope{});
  }
  return zc::none;
}

zc::Maybe<binder::ImplOccurrenceId> implementationOccurrence(
    const binder::ImmutableDefinitionInventory& definitions,
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const CheckerIdentityAuthority& identities) {
  const auto owners = definition.record.owners();
  for (size_t remaining = owners.size(); remaining > 0; --remaining) {
    const auto& owner = owners[remaining - 1];
    if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) continue;
    ZC_IF_SOME(key, owner.implKey()) {
      ZC_IF_SOME(entry, identities.implementation(key)) {
        for (const auto& impl : definitions.impls()) {
          if (impl.authority == entry.handle()) return impl.occurrence;
        }
      }
    }
    return zc::none;
  }
  return zc::none;
}

zc::Maybe<SignatureScope> signatureScope(const CheckerBoundModuleView& input,
                                         const binder::ImmutableBindingMetadata& metadata,
                                         const binder::DefinitionFact& definition,
                                         identity::ModuleId module,
                                         const CheckerIdentityAuthority& identities) {
  if (definition.kind == identity::DefinitionKind::Method ||
      definition.kind == identity::DefinitionKind::Field ||
      definition.kind == identity::DefinitionKind::AssociatedType) {
    auto materialized = materializedDefinition(input.definitions(), definition.identity);
    if (materialized == zc::none) return zc::none;
    ZC_IF_SOME(entry, materialized) {
      auto owner = enclosingDefinitionOwner(entry, input.definitions(), identities);
      MemberVisibility visibility = MemberVisibility::Private;
      ZC_IF_SOME(source, definition.memberVisibility) {
        switch (source) {
          case binder::MemberVisibility::Public:
            visibility = MemberVisibility::Public;
            break;
          case binder::MemberVisibility::Protected:
            visibility = MemberVisibility::Protected;
            break;
          case binder::MemberVisibility::Private:
            visibility = MemberVisibility::Private;
            break;
        }
      }
      ZC_IF_SOME(ownerDefinition, owner) {
        return SignatureScope(MemberSignatureScope{ownerDefinition, visibility});
      }
      ZC_IF_SOME(occurrence, implementationOccurrence(input.definitions(), entry, identities)) {
        return implementationSignatureScope(input, occurrence);
      }
    }
  }
  auto scope = findScope(metadata, definition.declaringScope);
  if (scope == zc::none) return zc::none;
  ZC_IF_SOME(value, scope) {
    const auto& owner = value.owner.value();
    if (value.kind == binder::ScopeKind::Module && owner.is<binder::ModuleScopeOwner>() &&
        owner.get<binder::ModuleScopeOwner>().module == module) {
      return SignatureScope(ModuleDefinitionSignatureScope{});
    }
    if (owner.is<binder::DefinitionScopeOwner>()) {
      const auto ownerDefinition = owner.get<binder::DefinitionScopeOwner>().definition;
      return SignatureScope(EnclosedSignatureScope{ownerDefinition});
    }
    if (value.kind == binder::ScopeKind::ImplBody && owner.is<binder::ImplScopeOwner>()) {
      return implementationSignatureScope(input, owner.get<binder::ImplScopeOwner>().occurrence);
    }
  }
  return zc::none;
}

}  // namespace

DefinitionSignatureBuilder::DefinitionSignatureBuilder(
    const SignatureFactsBuildInput& input, zc::Vector<SignatureSourceFailureRef>& sourceFailures,
    const ValidatedInterfaceHeritage& heritage, zc::Vector<identity::DefId>& failedInterfaces,
    IntrinsicRoleRegistry& roleRegistry, zc::Vector<BuiltSignature>& built)
    : input(input),
      tree(input.boundModule.tree()),
      module(input.boundModule.module()),
      genericIndex(input.boundModule.definitions()),
      definitionInventory(binder::DefinitionInventory::collect(tree)),
      sourceFailures(sourceFailures),
      heritage(heritage),
      failedInterfaces(failedInterfaces),
      roleRegistry(roleRegistry),
      built(built) {}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::build(
    const binder::MaterializedDefinitionInventoryEntry& definition) {
  for (const auto& entry : built) {
    if (entry.signature.definition == definition.definition) return zc::none;
  }
  for (const auto attempted : attemptedDefinitions) {
    if (attempted == definition.definition) return zc::none;
  }
  for (const auto active : activeDefinitions) {
    if (active == definition.definition) return zc::none;
  }
  activeDefinitions.add(definition.definition);
  auto rejected = buildDefinition(definition);
  activeDefinitions.removeLast();
  bool hasSignature = false;
  for (const auto& entry : built) {
    if (entry.signature.definition == definition.definition) {
      hasSignature = true;
      break;
    }
  }
  if (!hasSignature) attemptedDefinitions.add(definition.definition);
  return rejected;
}

zc::Maybe<const SemanticSignature&> DefinitionSignatureBuilder::ensureSignatureBuilt(
    identity::DefId definition) {
  for (const auto& entry : built) {
    if (entry.signature.definition == definition) return entry.signature;
  }
  for (const auto attempted : attemptedDefinitions) {
    if (attempted == definition) return zc::none;
  }
  const binder::MaterializedDefinitionInventoryEntry* target = nullptr;
  for (const auto& entry : input.boundModule.definitions().definitions()) {
    if (entry.definition != definition) continue;
    target = &entry;
    break;
  }
  if (target == nullptr || !isSignatureBearingDefinition(target->record.kind())) return zc::none;
  for (const auto active : activeDefinitions) {
    if (active == definition) return zc::none;
  }
  auto rejected = build(*target);
  if (rejected != zc::none) {
    pendingInvariant = zc::mv(rejected);
    return zc::none;
  }
  for (const auto& entry : built) {
    if (entry.signature.definition == definition) return entry.signature;
  }
  return zc::none;
}

bool DefinitionSignatureBuilder::hasFailedSignature(identity::DefId definition) const noexcept {
  for (const auto attempted : attemptedDefinitions) {
    if (attempted == definition) return true;
  }
  return false;
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::takePendingInvariant() {
  return zc::mv(pendingInvariant);
}

zc::Maybe<SignatureFactsInvariantRejected> DefinitionSignatureBuilder::buildDefinition(
    const binder::MaterializedDefinitionInventoryEntry& definition) {
  const auto definitionKind = definition.record.kind();
  auto fact = findDefinitionFact(input.boundModule.bindings(), definition.definition);
  if (fact == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  const auto& bound = ZC_ASSERT_NONNULL(fact);
  auto scope = signatureScope(input.boundModule, input.boundModule.bindings(), bound, module,
                              input.identities);
  if (scope == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, definition.node.value));
  }
  if (definitionKind == identity::DefinitionKind::Constant ||
      definitionKind == identity::DefinitionKind::Static) {
    return buildBinding(definition, bound, zc::mv(ZC_ASSERT_NONNULL(scope)));
  }
  if (definitionKind == identity::DefinitionKind::TypeAlias) {
    return buildAlias(definition, bound, zc::mv(ZC_ASSERT_NONNULL(scope)));
  }
  if (definitionKind == identity::DefinitionKind::AssociatedType) {
    return buildAssociatedType(definition, bound, zc::mv(ZC_ASSERT_NONNULL(scope)));
  }
  if (isNominalDefinition(definitionKind)) {
    return buildNominal(definition, bound, zc::mv(ZC_ASSERT_NONNULL(scope)));
  }
  if (definitionKind == identity::DefinitionKind::Field) { return buildField(definition, bound); }
  if (definitionKind == identity::DefinitionKind::EnumVariant) {
    return buildEnumVariant(definition, bound);
  }
  if (definitionKind == identity::DefinitionKind::Interface) {
    return buildInterface(definition, bound, zc::mv(ZC_ASSERT_NONNULL(scope)));
  }
  return buildCallable(definition, bound, zc::mv(ZC_ASSERT_NONNULL(scope)));
}

}  // namespace detail

using detail::bindingInventoryMatches;
using detail::buildReject;
using detail::BuiltSignature;
using detail::BuiltSignatureCensusEntry;
using detail::checkerInvariant;
using detail::invalidContextInvariant;
using detail::isImplOwnedAssociatedType;
using detail::isSignatureBearingDefinition;
using detail::lessBytes;
using detail::signatureSourceFailure;

SignatureFactsBuildResult SignatureFactsBuilder::build(const SignatureFactsBuildInput& input) {
  const auto context = input.identities.semanticContext();
  const auto module = input.boundModule.module();
  if (!context.isValid()) { return buildReject(invalidContextInvariant(0)); }

  if (input.identities.compilationUnit(input.boundModule.compilationUnit()) == zc::none ||
      input.identities.crate(input.boundModule.crate()) == zc::none ||
      input.identities.module(module) == zc::none ||
      input.identities.sourceFile(input.boundModule.sourceFile()) == zc::none) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }
  for (size_t index = 0; index < input.boundModule.bindings().definitions().size(); ++index) {
    if (input.identities.definition(input.boundModule.bindings().definitions()[index].identity) ==
        zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          static_cast<uint32_t>(index)));
    }
  }
  for (size_t index = 0; index < input.boundModule.bindings().implementations().size(); ++index) {
    if (input.identities.implementation(
            input.boundModule.bindings().implementations()[index].authority) == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                          static_cast<uint32_t>(index)));
    }
  }

  if (input.boundModule.semanticContext() != context ||
      input.boundModule.bindings().semanticContext() != context ||
      input.semanticTypes.context() != context ||
      input.boundModule.bindingSurface().sourceModule() != module ||
      input.boundModule.bindingSurface().sourceCompilationUnit() !=
          input.boundModule.compilationUnit()) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }

  auto moduleEntry = input.identities.module(module);
  auto sourceEntry = input.identities.sourceFile(input.boundModule.sourceFile());
  if (moduleEntry == zc::none || sourceEntry == zc::none) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }
  const auto& moduleKey = ZC_ASSERT_NONNULL(moduleEntry).key();
  ZC_IF_SOME(moduleValue, moduleEntry) {
    ZC_IF_SOME(sourceValue, sourceEntry) {
      const auto& owner = moduleValue.key();
      const auto& source = sourceValue.key();
      if (input.boundModule.parsedModule().source() != source || !source.belongsTo(owner.crate()) ||
          !input.boundModule.parsedModule().rootSpan().belongsTo(source)) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
      }
    }
  }

  if (!bindingInventoryMatches(input.boundModule, input.boundModule.bindings())) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }

  if (input.markerShapes.semanticContext() != context ||
      input.markerShapes.contextFingerprint().digest() !=
          input.boundModule.semanticFingerprint().digest() ||
      input.markerPolicies.semanticContext() != context ||
      input.markerPolicies.contextFingerprint().digest() !=
          input.boundModule.semanticFingerprint().digest() ||
      input.markerPolicies.shapeInventoryRevision().digest() !=
          input.markerShapes.revision().digest()) {
    return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
  }

  zc::Vector<SignatureSourceFailureRef> sourceFailures;
  zc::Vector<SignatureAdvisoryRef> advisories;
  zc::Vector<identity::DefId> failedInterfaces;

  // Validate interface heritage once for the module on the source rail. The
  // production session runs the same validator as a pre-gate; doing it here
  // too keeps direct SignatureFactsBuilder callers (ztests) off the invariant
  // rail for malformed heritage.
  auto heritageResult = InterfaceHeritageValidator::validate(input.boundModule, input.identities);
  if (heritageResult.is<SignatureFactsInvariantRejected>()) {
    return zc::mv(heritageResult.get<SignatureFactsInvariantRejected>());
  }
  auto& heritage = heritageResult.get<ValidatedInterfaceHeritage>();
  for (auto& failure : heritage.failures) { sourceFailures.add(zc::mv(failure)); }
  const auto isLocalDefinition =
      [&](const binder::MaterializedDefinitionInventoryEntry& definition) {
        return definition.record.module().encode().asPtr() == moduleKey.encode().asPtr();
      };
  zc::Vector<BuiltSignature> built;
  built.reserve(input.boundModule.definitions().definitions().size() * 2 +
                input.boundModule.definitions().closureDefinitions().size() + 16);
  const auto& tree = input.boundModule.tree();
  // RFC 0066 D281 conflict detection: one role may be occupied by at most one
  // declaration across the whole session. The session owns a shared registry
  // so the second occupant in another module is still a source-level
  // IntrinsicRoleConflict. Standalone callers get a builder-local table, which
  // preserves the per-module conflict contract.
  IntrinsicRoleRegistry localRoleRegistry;
  IntrinsicRoleRegistry& roleRegistry =
      input.intrinsicRoleRegistry != nullptr ? *input.intrinsicRoleRegistry : localRoleRegistry;
  // Module scope admits declarations, import/export/module items, and
  // `let`/`const` binding statements, all of which have a producer. An
  // executable statement kind (an assignment, `if`/`while`/`return`, a bare
  // call, ...) has no constant-evaluation producer, so the body fact inventory
  // would register requirements nothing satisfies and report an internal
  // compiler error. Walk the module's top-level items and refuse any executable
  // statement on the source rail.
  {
    const ast::NodeId root = tree.root();
    if (tree.contains(root) && tree.node(root).kind == ast::SyntaxKind::SourceFile) {
      const auto& rootNode = tree.node(root);
      const ast::NodeList moduleStatements{
          rootNode.payload.words[ast::kSourceFileStatementsFirstWord],
          rootNode.payload.words[ast::kSourceFileStatementsSizeWord]};
      if (tree.contains(moduleStatements)) {
        for (const ast::NodeId item : tree.list(moduleStatements)) {
          if (!tree.contains(item) || tree.node(item).kind != ast::SyntaxKind::StatementListItem) {
            continue;
          }
          const ast::NodeId entry(tree.node(item).payload.words[ast::kStatementListItemItemWord]);
          // A module item is a declaration, an import/export/module node, or a
          // `let`/`const` binding statement; those all have a producer. An
          // executable statement kind (an assignment, `if`/`while`/`return`, a
          // bare call, ...) -- anything in the statement range other than a
          // binding `let` -- has none.
          if (!tree.contains(entry) || tree.node(entry).kind == ast::SyntaxKind::LetStmt ||
              !ast::isStatementKind(tree.node(entry).kind)) {
            continue;
          }
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ModuleStatementSemanticsUnavailable,
                                     input.boundModule, root, entry);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, entry.value));
          }
          ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        }
      }
    }
  }

  zc::Vector<BuiltSignatureCensusEntry> builtSignatureCensus;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (isLocalDefinition(definition) && isSignatureBearingDefinition(definition.record.kind()) &&
        !isImplOwnedAssociatedType(definition)) {
      builtSignatureCensus.add(BuiltSignatureCensusEntry{
          SignatureDefinitionCensusEntry{definition.definition, definition.record.kind()},
          definition.key.encode()});
    }
  }

  struct BuiltImplCensusEntry final {
    ImplAuthorityCensusEntry entry;
    zc::Array<uint8_t> key;
  };
  zc::Vector<BuiltImplCensusEntry> builtImplCensus;
  for (const auto& authority : input.boundModule.definitions().implAuthorities()) {
    zc::Maybe<ImplAuthorityKind> expectedKind;
    for (const auto& occurrence : input.boundModule.definitions().impls()) {
      if (occurrence.authority != authority.implementation) continue;
      if (!tree.contains(occurrence.node)) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, occurrence.node.value));
      }
      const auto syntaxKind = tree.node(occurrence.node).kind;
      zc::Maybe<ImplAuthorityKind> occurrenceKind;
      if (syntaxKind == ast::SyntaxKind::StandaloneImplDecl) {
        occurrenceKind = ImplAuthorityKind::Behavior;
      } else if (syntaxKind == ast::SyntaxKind::MarkerImpl) {
        occurrenceKind = ImplAuthorityKind::Marker;
      } else {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, occurrence.node.value));
      }
      ZC_IF_SOME(value, occurrenceKind) {
        if (expectedKind != zc::none) {
          ZC_IF_SOME(expected, expectedKind) {
            if (expected != value) {
              return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                                  occurrence.node.value));
            }
          }
        } else {
          expectedKind = value;
        }
      }
    }
    if (expectedKind == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, 0));
    }
    ZC_IF_SOME(kind, expectedKind) {
      builtImplCensus.add(BuiltImplCensusEntry{
          ImplAuthorityCensusEntry{authority.implementation, kind}, authority.key.encode()});
    }
  }
  basic::stableSort(builtImplCensus.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.asPtr(), right.key.asPtr());
  });
  zc::Vector<ImplAuthorityCensusEntry> sourceImplCensus(builtImplCensus.size());
  for (auto& value : builtImplCensus) { sourceImplCensus.add(zc::mv(value.entry)); }

  detail::DefinitionSignatureBuilder definitionBuilder(input, sourceFailures, heritage,
                                                       failedInterfaces, roleRegistry, built);
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (!isLocalDefinition(definition) || !isSignatureBearingDefinition(definition.record.kind())) {
      continue;
    }
    ZC_IF_SOME(rejected, definitionBuilder.build(definition)) { return zc::mv(rejected); }
  }

  zc::Vector<BuiltSignatureCensusEntry> closureCensus;
  ZC_IF_SOME(rejected,
             detail::buildClosureSignatures(input, sourceFailures, built, closureCensus)) {
    return zc::mv(rejected);
  }
  // Fold admitted closures into the signature census so the verifier's
  // published-vs-expected signature-set comparison accounts for the closure
  // rows appended on the closure rail. Both census and signature rows are
  // content-addressed and are sorted by key below.
  for (auto& entry : closureCensus) { builtSignatureCensus.add(zc::mv(entry)); }
  basic::stableSort(builtSignatureCensus.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.key.asPtr(), right.key.asPtr());
  });
  zc::Vector<SignatureDefinitionCensusEntry> sourceSignatureCensus(builtSignatureCensus.size());
  for (auto& value : builtSignatureCensus) { sourceSignatureCensus.add(zc::mv(value.entry)); }

  basic::stableSort(built.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.definitionKey.asPtr(), right.definitionKey.asPtr());
  });

  zc::Vector<SemanticSignature> signatures(built.size());
  zc::Vector<SignatureDefinitionRequirement> requirements(built.size());
  for (auto& value : built) {
    auto record = SignatureFactsCanonicalCodec::encodeSignature(
        value.signature, module, input.identities, input.semanticTypes);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module, 0));
    }
    ZC_IF_SOME(bytes, record) { value.requirement.canonicalRecord = zc::mv(bytes); }
    signatures.add(zc::mv(value.signature));
    requirements.add(zc::mv(value.requirement));
  }

  zc::Vector<detail::BuiltImplHead> builtImplHeads;
  zc::Vector<detail::BuiltMarkerFact> builtMarkerFacts;
  ZC_IF_SOME(rejected,
             detail::buildImplementationSignatures(input, failedInterfaces.asPtr(), sourceFailures,
                                                   builtImplHeads, builtMarkerFacts)) {
    return zc::mv(rejected);
  }

  const auto lessFailure = [](const SignatureSourceFailureRef& left,
                              const SignatureSourceFailureRef& right) {
    if (left.emitterOrdinal.ownerSchemaPreorder != right.emitterOrdinal.ownerSchemaPreorder) {
      return left.emitterOrdinal.ownerSchemaPreorder < right.emitterOrdinal.ownerSchemaPreorder;
    }
    if (left.emitterOrdinal.siteSchemaPreorder != right.emitterOrdinal.siteSchemaPreorder) {
      return left.emitterOrdinal.siteSchemaPreorder < right.emitterOrdinal.siteSchemaPreorder;
    }
    if (left.emitterOrdinal.itemOrdinal != right.emitterOrdinal.itemOrdinal) {
      return left.emitterOrdinal.itemOrdinal < right.emitterOrdinal.itemOrdinal;
    }
    return static_cast<uint16_t>(left.diagnostic) < static_cast<uint16_t>(right.diagnostic);
  };
  basic::stableSort(sourceFailures.asPtr(), lessFailure);
  if (!sourceFailures.empty()) {
    return SignatureFactsSourceRejected{zc::mv(sourceFailures), zc::mv(advisories)};
  }

  basic::stableSort(builtImplHeads.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.record.asPtr(), right.record.asPtr());
  });
  basic::stableSort(builtMarkerFacts.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.record.asPtr(), right.record.asPtr());
  });
  zc::Vector<ImplHead> implHeads(builtImplHeads.size());
  zc::Vector<ImplHeadRequirement> implRequirements(builtImplHeads.size());
  for (auto& value : builtImplHeads) {
    implRequirements.add(ImplHeadRequirement{value.head.impl, zc::heapArray(value.record.asPtr())});
    implHeads.add(zc::mv(value.head));
  }
  zc::Vector<MarkerFact> markerFacts(builtMarkerFacts.size());
  zc::Vector<MarkerFactRequirement> markerRequirements(builtMarkerFacts.size());
  for (auto& value : builtMarkerFacts) {
    markerRequirements.add(
        MarkerFactRequirement{value.fact.key, zc::heapArray(value.record.asPtr())});
    markerFacts.add(zc::mv(value.fact));
  }
  auto candidate = SignatureFactsCandidate{context,
                                           input.boundModule.semanticFingerprint().clone(),
                                           module,
                                           input.boundModule.parsedModule().contentDigest(),
                                           input.boundModule.parsedModule().receipt(),
                                           input.boundModule.bindingSurface().revision(),
                                           input.markerPolicies.revision(),
                                           zc::mv(signatures),
                                           zc::mv(implHeads),
                                           zc::mv(markerFacts)};
  return SignatureFactsVerifier::verify(
      zc::mv(candidate),
      SignatureFactsVerificationInput{
          context, input.boundModule.semanticFingerprint(), module,
          input.boundModule.parsedModule().source(),
          input.boundModule.parsedModule().contentDigest(),
          input.boundModule.parsedModule().receipt(), input.boundModule.bindingSurface().revision(),
          input.markerPolicies.revision(), sourceSignatureCensus.asPtr(), sourceImplCensus.asPtr(),
          requirements.asPtr(), implRequirements.asPtr(), markerRequirements.asPtr(),
          input.semanticTypes, input.identities, &input.boundModule.tree(),
          &input.boundModule.definitions()});
}

}  // namespace zomlang::compiler::checker::signature
