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

#pragma once

#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/immutable-binding-metadata.h"
#include "compiler/checker/facts/signature-facts-internal.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::signature::detail {

zc::Maybe<SignatureSourceFailureRef> signatureSourceFailure(SignatureSourceDiagnostic diagnostic,
                                                            const CheckerBoundModuleView& input,
                                                            ast::NodeId owner, ast::NodeId primary,
                                                            uint32_t itemOrdinal = 0);

SignatureFactsInvariantRejected buildReject(CheckerInvariantFact&& fact);

SignatureFactsInvariantRejected buildReject(identity::IdentityInvariant&& fact);

zc::Maybe<const binder::MaterializedDefinitionInventoryEntry&> materializedDefinition(
    const binder::ImmutableDefinitionInventory& definitions, identity::DefId definition);

bool bindingInventoryMatches(const CheckerBoundModuleView& input,
                             const binder::ImmutableBindingMetadata& metadata);

bool isImplOwnedAssociatedType(const binder::MaterializedDefinitionInventoryEntry& entry);

zc::Maybe<identity::GenericParameterKey> materializedGenericParameterKey(
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedGenericParameterInventoryEntry& parameter);

zc::Maybe<identity::CallableParameterKey> materializedCallableParameterKey(
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedCallableParameterInventoryEntry& parameter);

struct ResolvedHeritageParent final {
  identity::DefId writtenDefinition;
  identity::DefId interface;
};

struct RejectedHeritageParent final {
  SignatureSourceDiagnostic diagnostic;
  identity::DefId writtenDefinition;
  size_t expected = 0;
  size_t actual = 0;
  ast::NodeId argument{};
};

using HeritageParentResolution = zc::OneOf<ResolvedHeritageParent, RejectedHeritageParent>;

class HeritageParentResolver final {
public:
  explicit HeritageParentResolver(const CheckerIdentityAuthority& identities);
  ~HeritageParentResolver() noexcept(false);
  ZC_DISALLOW_COPY_AND_MOVE(HeritageParentResolver);

  zc::Maybe<HeritageParentResolution> resolve(const CheckerBoundModuleView& module,
                                              ast::NodeId declaration, ast::NodeId parent);

private:
  struct Impl;
  zc::Own<Impl> impl;
};

struct BuiltSourceType final {
  identity::SemanticTypeId type;
  TypeKeyPattern pattern;
  bool containsAlias = false;
};

zc::Maybe<zc::Vector<TypeKeyPattern>> sortSetPatterns(zc::Vector<TypeKeyPattern>&& patterns,
                                                      const CheckerIdentityAuthority& identities);

class SourceTypeBuilder final {
public:
  SourceTypeBuilder(const CheckerBoundModuleView& boundModule,
                    const CheckerIdentityAuthority& identities,
                    type::SemanticTypeStore& semanticTypes,
                    zc::ArrayPtr<const identity::GenericParameterId> genericParameters,
                    zc::Vector<SignatureSourceFailureRef>& sink,
                    zc::Maybe<identity::DefId> contextualInterface = zc::none,
                    zc::Maybe<identity::SemanticTypeId> taskHandleType = zc::none,
                    const cross_module::ImportedSignatureView* importedSignatures = nullptr,
                    bool lexicalTypeScope = false,
                    const VerifiedMarkerShapeInventory* markerShapes = nullptr,
                    zc::Maybe<zc::ArrayPtr<const SemanticSignature>> localSignatures = zc::none,
                    zc::Maybe<zc::Vector<identity::DefId>&> aliasStack = zc::none,
                    zc::Maybe<zc::Vector<ast::NodeId>&> projectionStack = zc::none);
  ZC_DISALLOW_COPY_AND_MOVE(SourceTypeBuilder);

  static zc::Maybe<PrimitiveKind> primitiveKindForWord(uint32_t kind);
  void seedAlias(identity::DefId definition);
  zc::Maybe<BuiltSourceType> build(ast::NodeId node);
  zc::Maybe<BuiltSourceType> buildAssociatedBinding(ast::NodeId node,
                                                    identity::SemanticTypeId subject);
  zc::Maybe<BuiltSourceType> buildAliasDefault(ast::NodeId node, size_t precedingCount);
  zc::Maybe<InterfaceInstantiation> buildInterface(ast::NodeId node,
                                                   zc::Maybe<identity::DefId> resolved = zc::none,
                                                   bool rejectExistentialBound = true);
  zc::Maybe<InterfaceInstantiation> buildGenericBound(ast::NodeId node);
  zc::Maybe<PatternInterfaceInstantiation> buildPatternInterface(ast::NodeId node);
  zc::Maybe<identity::DefId> buildMarkerImplInterface(ast::NodeId path);
  zc::Maybe<identity::DefId> definitionAtPath(ast::NodeId node) const;
  void recordInvalidInterfaceBound(ast::NodeId node);
  void recordUnresolvedMarkerPath(ast::NodeId path);
  zc::Maybe<zc::Vector<ObjectSafetyCause>> analyzeInterfaceObjectSafety(
      ast::NodeId interfaceNode,
      zc::ArrayPtr<const identity::GenericParameterId> interfaceGenerics);

private:
  friend class ProjectionResolver;

  struct AssociatedBinding {
    identity::DefId associated;
    identity::SemanticTypeId type;
    TypeKeyPattern pattern;
  };
  struct DynInterfaceFacts {
    zc::Vector<identity::DefId> parents;
    zc::Vector<identity::DefId> associatedTypes;
    zc::Vector<ObjectSafetyCause> objectSafetyCauses;
  };
  struct BuiltSetMember final {
    BuiltSourceType value;
    zc::Array<uint8_t> key;
  };

  template <typename DataBuilder, typename PatternBuilder>
  zc::Maybe<BuiltSourceType> buildUnary(ast::NodeId child, DataBuilder dataBuilder,
                                        PatternBuilder patternBuilder);

  static bool isBareSelfPath(const ast::Tree& tree, ast::NodeId path);
  static bool isBareSelfTypeExpr(const ast::Tree& tree, ast::NodeId type);
  void recordUnresolvedTypeName(ast::NodeId node);
  bool rejectTaskHandleInSignature(ast::NodeId node);
  bool namesTaskHandle(ast::NodeId node);
  zc::Maybe<BuiltSourceType> intern(type::semantic::TypeData&& data, TypeKeyPattern&& pattern);
  zc::Maybe<BuiltSourceType> buildPrimitive(uint32_t kind);
  zc::Maybe<const binder::BindingTargetValue&> resolvedTarget(ast::NodeId node) const;
  zc::Maybe<identity::DefId> resolvedDefinition(ast::NodeId node) const;
  zc::Maybe<identity::DefId> resolvedImportedDefinition(ast::NodeId node) const;
  zc::Maybe<identity::GenericParameterId> resolvedCurrentGenericParameter(ast::NodeId node) const;
  zc::Maybe<identity::GenericParameterId> lexicalGenericParameter(zc::StringPtr name,
                                                                  source::SourceRange use) const;
  void recordTypeArgumentCount(ast::NodeId site, size_t expected, size_t actual);
  zc::Maybe<BuiltSourceType> buildGenericParameter(identity::GenericParameterId parameter,
                                                   const ast::NodeList& arguments,
                                                   ast::NodeId site);
  zc::Maybe<BuiltSourceType> buildNamed(ast::NodeId node);
  zc::Maybe<BuiltSourceType> buildProjection(ast::NodeId node);
  zc::Maybe<BuiltSourceType> buildNamedProjection(ast::NodeId node, ast::IdentList prefix,
                                                  ast::IdentId name, bool rooted,
                                                  const ast::NodeList& arguments);
  zc::Maybe<BuiltSourceType> buildProjectionSelf(ast::NodeId node);
  zc::Maybe<BuiltSourceType> buildAssociatedSelf() const;
  zc::Maybe<identity::DefId> resolveTypePath(ast::IdentList segments, bool rooted) const;
  zc::Maybe<identity::DefId> resolveImportedTypePath(ast::IdentList segments, bool rooted) const;
  zc::Maybe<identity::GenericParameterId> currentGenericParameter(zc::StringPtr name,
                                                                  source::SourceRange use) const;
  zc::Maybe<BuiltSourceType> buildNamedDefinition(identity::DefId definition,
                                                  const ast::NodeList& arguments, ast::NodeId site);
  zc::Maybe<BuiltSourceType> buildInterfaceType(ast::NodeId node,
                                                zc::Maybe<identity::DefId> resolved,
                                                bool rejectExistentialBound);
  zc::Maybe<const InterfaceInstantiation&> interfaceOf(identity::SemanticTypeId type) const;
  bool appendInterfaceDefaults(identity::DefId definition, ast::NodeId site,
                               zc::Vector<identity::SemanticTypeId>& types,
                               zc::Vector<TypeKeyPattern>& patterns);
  zc::Maybe<BuiltSourceType> buildAliasType(identity::DefId definition,
                                            const ast::NodeList& arguments, ast::NodeId site);
  zc::Maybe<TypeKeyPattern> patternForSemanticType(identity::SemanticTypeId type) const;
  zc::Maybe<identity::SemanticTypeId> expandLocalAlias(identity::DefId definition,
                                                       ast::NodeId alias,
                                                       const ast::NodeList& arguments,
                                                       ast::NodeId site);
  zc::Maybe<identity::SemanticTypeId> expandImportedAlias(identity::DefId definition,
                                                          const ast::NodeList& arguments,
                                                          ast::NodeId site);
  bool checkAliasTypeArgumentCount(size_t actual, size_t required, size_t total, ast::NodeId site);
  zc::Maybe<zc::Vector<identity::SemanticTypeId>> buildAliasArguments(
      const ast::NodeList& arguments);
  bool checkNamedTypeArgumentCount(identity::DefId definition, size_t actual, ast::NodeId site,
                                   bool acceptsOmittedDefaults = false);
  zc::Maybe<ast::NodeList> localInterfaceParameters(identity::DefId definition) const;
  zc::Maybe<const SemanticSignature&> importedTypeSignature(identity::DefId definition) const;
  zc::Maybe<ast::NodeId> localDefinitionNode(identity::DefId definition) const;
  zc::Maybe<zc::Vector<identity::DefId>> directSuperInterfaces(ast::NodeId interfaceNode,
                                                               HeritageParentResolver& resolver);
  zc::Maybe<zc::Vector<identity::DefId>> directAssociatedDefinitions(ast::NodeId interfaceNode);
  void recordSourceFailure(SignatureSourceDiagnostic diagnostic, ast::NodeId site,
                           zc::Vector<SignatureSourceArgument>&& arguments);
  static SignatureSourceArgument definitionArg(identity::DefId definition);
  static SignatureSourceArgument identifierArg(identity::SemanticIdentifier identifier);
  static SignatureSourceArgument typeArg(identity::SemanticTypeId type);
  bool emitDynFailure(SignatureSourceDiagnostic diagnostic, ast::NodeId site, identity::DefId first,
                      zc::Maybe<identity::DefId> second = zc::none);
  bool selectIntrinsicCause(ast::NodeId site, identity::DefId interface,
                            zc::ArrayPtr<const ObjectSafetyCause> causes);
  void recordNonInterfacePrincipal(ast::NodeId principalNode);
  zc::Maybe<BuiltSourceType> buildDyn(ast::NodeId node);
  zc::Maybe<const InterfaceSignature&> importedInterface(identity::DefId definition) const;
  zc::Maybe<DynInterfaceFacts> readDynInterface(identity::DefId definition,
                                                HeritageParentResolver& resolver);
  zc::Maybe<zc::Vector<identity::DefId>> gatherDynInheritedAssociatedTypes(
      ast::NodeId site, identity::DefId principal, zc::ArrayPtr<const identity::DefId> parents,
      HeritageParentResolver& resolver);
  bool hasAssociatedBindingList(const ast::Node& dynSyntax) const;
  zc::Maybe<identity::DefId> findDynAssociatedType(
      zc::ArrayPtr<const identity::DefId> associatedTypes, zc::StringPtr name) const;
  zc::Vector<AssociatedBinding> readAssociatedBindings(
      ast::NodeId dynNode, identity::DefId interfaceDef,
      zc::ArrayPtr<const identity::DefId> ownAssociated,
      zc::ArrayPtr<const identity::DefId> inheritedAssociated);
  zc::Maybe<identity::DefId> resolveDynMarkerPath(ast::NodeId markerPathNode) const;
  bool classifyDynMarkerInterface(identity::DefId definition);
  bool hasMarkerShapeFromHeritage(identity::DefId definition, HeritageParentResolver& resolver,
                                  zc::Vector<identity::DefId>& active,
                                  zc::Vector<identity::DefId>& verified);
  zc::Maybe<zc::Vector<identity::DefId>> readDynMarkers(const ast::Node& syntax);
  zc::Maybe<BuiltSourceType> internExistential(identity::DefId interfaceDef,
                                               zc::Vector<identity::SemanticTypeId>&& interfaceArgs,
                                               zc::Vector<TypeKeyPattern>&& interfaceArgPatterns,
                                               zc::Vector<AssociatedBinding>&& bindings,
                                               zc::Vector<identity::DefId>&& markers);
  zc::Maybe<BuiltSourceType> buildTuple(const ast::Node& syntax);
  zc::Maybe<uint64_t> arrayLength(ast::NodeId expression) const;
  zc::Maybe<BuiltSourceType> buildFixedArray(uint32_t elementWord, uint32_t lengthWord);
  zc::Maybe<BuiltSourceType> buildArray(const ast::Node& syntax);
  zc::Maybe<BuiltSourceType> buildReference(const ast::Node& syntax, bool raw);
  zc::Maybe<BuiltSourceType> buildFunction(const ast::Node& syntax);
  zc::Maybe<BuiltSourceType> canonicalizeSet(zc::Vector<BuiltSetMember>&& members, bool isUnion);
  zc::Maybe<BuiltSourceType> buildPrimitiveType(PrimitiveKind kind);
  zc::Maybe<BuiltSetMember> wrapMember(BuiltSourceType&& value);
  zc::Maybe<BuiltSetMember> buildSetMember(ast::NodeId node);
  zc::Maybe<BuiltSourceType> buildSet(ast::NodeList nodes, bool isUnion);
  zc::Maybe<BuiltSourceType> buildObject(const ast::Node& syntax);
  zc::Maybe<BuiltSourceType> buildOptional(const ast::Node& syntax);
  static zc::Maybe<ast::NodeList> methodParameterList(const ast::Tree& tree,
                                                      ast::NodeId methodNode);
  static zc::Maybe<ast::NodeId> receiverParameter(const ast::Tree& tree,
                                                  const ast::NodeList& parameters);
  zc::Maybe<identity::CallableParameterKey> parameterKeyForNode(ast::NodeId parameterNode);
  void analyzeMethodObjectSafety(ast::NodeId methodNode,
                                 zc::ArrayPtr<const identity::GenericParameterId> interfaceGenerics,
                                 zc::Vector<ObjectSafetyCause>& causes);

  const CheckerBoundModuleView& boundModule;
  const CheckerIdentityAuthority& identities;
  type::SemanticTypeStore& semanticTypes;
  zc::ArrayPtr<const identity::GenericParameterId> genericParameters;
  zc::Vector<SignatureSourceFailureRef>& sink;
  zc::Maybe<identity::DefId> contextualInterface;
  zc::Maybe<identity::SemanticTypeId> associatedSelf;
  /// \brief Ground success type of the core task-spawn intrinsic when the caller
  /// has one. Only the return- and field-position builders receive it, so a task
  /// handle reaching either position is reported as a concurrency gap while
  /// every other position keeps the unresolved-name diagnostic.
  zc::Maybe<identity::SemanticTypeId> taskHandleType;
  /// \brief Requester-scoped imported signature view used to authorize the
  /// import binding that names the handle. Null means no cross-module
  /// resolution on this builder.
  const cross_module::ImportedSignatureView* importedSignatures;
  bool lexicalTypeScope;
  const VerifiedMarkerShapeInventory* markerShapes;
  zc::Maybe<zc::ArrayPtr<const SemanticSignature>> localSignatures;
  // Nested alias builders share the outer builder's active declarations.
  zc::Vector<identity::DefId> ownedVisitingAliases;
  zc::Vector<identity::DefId>& visitingAliases;
  zc::Vector<ast::NodeId> ownedVisitingProjections;
  zc::Vector<ast::NodeId>& visitingProjections;
};

struct BuiltSourceGenericParameters final {
  zc::Vector<identity::GenericParameterId> identities;
  zc::Vector<GenericParameterSignature> signatures;
};

/// Source-level failure arm for a list (generic/parameter) build: the list is
/// parser-valid but names a malformed dyn type or another source-rejected type.
struct SourceListRejected final {
  zc::Vector<SignatureSourceFailureRef> failures;
};

using SourceGenericParametersBuildResult =
    zc::OneOf<BuiltSourceGenericParameters, SourceListRejected>;

/// \brief Extract the built arm of a list-build result. A rejected arm moves
/// its failures into the build sink and sets `rejected`; a structural none
/// leaves `rejected` false. The caller skips the definition when rejected and
/// keeps its invariant handling on a structural none.
template <typename Built>
zc::Maybe<Built> takeListBuildValue(zc::Maybe<zc::OneOf<Built, SourceListRejected>>& result,
                                    zc::Vector<SignatureSourceFailureRef>& sink, bool& rejected) {
  rejected = false;
  if (result == zc::none) { return zc::none; }
  auto& value = ZC_ASSERT_NONNULL(result);
  if (value.template is<SourceListRejected>()) {
    rejected = true;
    for (auto& failure : value.template get<SourceListRejected>().failures) {
      sink.add(zc::mv(failure));
    }
    return zc::none;
  }
  return zc::mv(value.template get<Built>());
}

class SourceGenericParameterIndex final {
public:
  explicit SourceGenericParameterIndex(const binder::ImmutableDefinitionInventory& inventory);

  ZC_NODISCARD bool isValid() const noexcept { return valid; }
  ZC_NODISCARD zc::ArrayPtr<const size_t> parameters(
      const identity::DefinitionKey& owner) const noexcept;

private:
  zc::HashMap<zc::ArrayPtr<const uint8_t>, zc::Vector<size_t>> byOwner;
  bool valid = true;
};

using SourceCallableParametersBuildResult =
    zc::OneOf<zc::Vector<ParameterSignature>, SourceListRejected>;

zc::Maybe<SourceGenericParametersBuildResult> buildSourceGenericParameters(
    const SignatureFactsBuildInput& input, const SourceGenericParameterIndex& genericIndex,
    identity::DefId owner);

zc::Maybe<SourceCallableParametersBuildResult> buildCallableParameters(
    const SignatureFactsBuildInput& input, identity::DefId owner, ast::NodeList parameterNodes,
    zc::ArrayPtr<const identity::GenericParameterId> genericParameters,
    zc::Maybe<identity::DefId> contextualInterface = zc::none);

zc::Maybe<ReceiverSignature> buildCallableReceiver(const SignatureFactsBuildInput& input,
                                                   identity::DefId owner);

struct BuiltSignature final {
  SemanticSignature signature;
  SignatureDefinitionRequirement requirement;
  zc::Array<uint8_t> definitionKey;
};

struct BuiltSignatureCensusEntry final {
  SignatureDefinitionCensusEntry entry;
  zc::Array<uint8_t> key;
};

class DefinitionSignatureBuilder final {
public:
  DefinitionSignatureBuilder(const SignatureFactsBuildInput& input,
                             zc::Vector<SignatureSourceFailureRef>& sourceFailures,
                             const ValidatedInterfaceHeritage& heritage,
                             zc::Vector<identity::DefId>& failedInterfaces,
                             IntrinsicRoleRegistry& roleRegistry,
                             zc::Vector<BuiltSignature>& built);
  zc::Maybe<SignatureFactsInvariantRejected> build(
      const binder::MaterializedDefinitionInventoryEntry& definition);
  zc::Maybe<const SemanticSignature&> ensureSignatureBuilt(identity::DefId definition);
  ZC_NODISCARD bool hasFailedSignature(identity::DefId definition) const noexcept;
  zc::Maybe<SignatureFactsInvariantRejected> takePendingInvariant();

private:
  zc::Maybe<SignatureFactsInvariantRejected> buildDefinition(
      const binder::MaterializedDefinitionInventoryEntry& definition);
  zc::Maybe<SignatureFactsInvariantRejected> buildBinding(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound, SignatureScope&& scope);
  zc::Maybe<SignatureFactsInvariantRejected> buildAlias(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound, SignatureScope&& scope);
  zc::Maybe<SignatureFactsInvariantRejected> buildAssociatedType(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound, SignatureScope&& scope);
  zc::Maybe<SignatureFactsInvariantRejected> buildNominal(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound, SignatureScope&& scope);
  zc::Maybe<SignatureFactsInvariantRejected> buildField(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound);
  zc::Maybe<SignatureFactsInvariantRejected> buildEnumVariant(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound);
  zc::Maybe<SignatureFactsInvariantRejected> buildInterface(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound, SignatureScope&& scope);
  zc::Maybe<SignatureFactsInvariantRejected> buildCallable(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      const binder::DefinitionFact& bound, SignatureScope&& scope);

  const SignatureFactsBuildInput& input;
  const ast::Tree& tree;
  const identity::ModuleId module;
  SourceGenericParameterIndex genericIndex;
  binder::DefinitionInventory definitionInventory;
  zc::Vector<SignatureSourceFailureRef>& sourceFailures;
  const ValidatedInterfaceHeritage& heritage;
  zc::Vector<identity::DefId>& failedInterfaces;
  IntrinsicRoleRegistry& roleRegistry;
  zc::Vector<BuiltSignature>& built;
  // Each destructuring declarator is diagnosed once across its leaf definitions.
  zc::Vector<ast::NodeId> reportedDestructuringIntroducers;
  zc::Vector<identity::DefId> activeDefinitions;
  zc::Vector<identity::DefId> attemptedDefinitions;
  zc::Maybe<SignatureFactsInvariantRejected> pendingInvariant;
  zc::Maybe<identity::SemanticTypeId> unitType;
};

zc::Maybe<SignatureFactsInvariantRejected> buildClosureSignatures(
    const SignatureFactsBuildInput& input, zc::Vector<SignatureSourceFailureRef>& sourceFailures,
    zc::Vector<BuiltSignature>& built, zc::Vector<BuiltSignatureCensusEntry>& closureCensus);

struct BuiltImplHead final {
  ImplHead head;
  zc::Array<uint8_t> record;
};
struct BuiltMarkerFact final {
  MarkerFact fact;
  zc::Array<uint8_t> record;
};

zc::Maybe<SignatureFactsInvariantRejected> buildImplementationSignatures(
    const SignatureFactsBuildInput& input, zc::ArrayPtr<const identity::DefId> failedInterfaces,
    zc::Vector<SignatureSourceFailureRef>& sourceFailures,
    zc::Vector<BuiltImplHead>& builtImplHeads, zc::Vector<BuiltMarkerFact>& builtMarkerFacts);

}  // namespace zomlang::compiler::checker::signature::detail
