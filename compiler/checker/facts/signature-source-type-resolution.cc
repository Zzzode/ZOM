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

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

bool isNamedTypeDefinition(identity::DefinitionKind kind) {
  return kind == identity::DefinitionKind::Class || kind == identity::DefinitionKind::Struct ||
         kind == identity::DefinitionKind::Enum || kind == identity::DefinitionKind::Error ||
         kind == identity::DefinitionKind::Interface || kind == identity::DefinitionKind::TypeAlias;
}

struct SelectedTypeImport final {
  zc::Maybe<identity::DefId> definition;
  bool ambiguous;
};

SelectedTypeImport lookupImportedType(const CheckerBoundModuleView& boundModule,
                                      const cross_module::ImportedSignatureView& importedSignatures,
                                      zc::StringPtr name) {
  zc::Maybe<identity::DefId> result;
  for (const auto& fact : boundModule.resolvedImports()) {
    const auto& target = fact.canonicalTarget.value();
    if (fact.binding.localNamespace() != identity::DefinitionNamespace::Type ||
        fact.binding.localName().text() != name || !target.is<binder::DefinitionBindingTarget>()) {
      continue;
    }
    if (importedSignatures.authorization(
            binder::BindingTarget::semanticImport(fact.binding.clone())) == zc::none) {
      continue;
    }
    const auto definition = target.get<binder::DefinitionBindingTarget>().definition;
    ZC_IF_SOME(existing, result) {
      if (existing != definition) return {zc::none, true};
    }
    result = definition;
  }
  return {result, false};
}

bool isSelectedTypeExport(const CheckerBoundModuleView& requester,
                          const cross_module::ImportedSignatureModule& module, zc::StringPtr name,
                          identity::DefId definition) {
  for (const auto& fact : requester.resolvedImports()) {
    if (fact.sourceModule != module.sourceModule() ||
        fact.binding.sourceNamespace() != identity::DefinitionNamespace::Type ||
        fact.binding.sourceName().text() != name) {
      continue;
    }
    ZC_IF_SOME(root,
               module.authorization(binder::BindingTarget::semanticImport(fact.binding.clone()))) {
      if (root.canonicalDefinition == definition) return true;
    }
  }
  return false;
}

zc::Maybe<identity::DefId> lookupExportedType(const CheckerBoundModuleView& requester,
                                              const binder::VerifiedExportSurface& surface,
                                              const cross_module::ImportedSignatureModule& module,
                                              zc::StringPtr name, bool implicitPrelude) {
  if (surface.revision().digest() != module.bindingSurfaceRevision().variant().value.digest()) {
    return zc::none;
  }
  zc::Maybe<identity::DefId> result;
  // Only an authorized root supplies a source name. Support definitions are
  // available to materialize the types reached through such a root.
  for (const auto& exported : surface.exports()) {
    const auto& target = exported.canonicalTarget.value();
    if (exported.name.nameSpace() != binder::Namespace::Type ||
        exported.name.name().text() != name || !target.is<binder::DefinitionBindingTarget>()) {
      continue;
    }
    const auto definition = target.get<binder::DefinitionBindingTarget>().definition;
    if (module.authorization(exported.bindingIdentity) == zc::none &&
        (implicitPrelude || !isSelectedTypeExport(requester, module, name, definition))) {
      continue;
    }
    ZC_IF_SOME(signature, module.lookupDefinition(definition)) {
      if (!isNamedTypeDefinition(signature.definitionKind)) continue;
      ZC_IF_SOME(previous, result) {
        if (previous != definition) return zc::none;
      }
      result = definition;
    }
  }
  return result;
}

bool matchesModulePath(zc::ArrayPtr<const identity::ModulePathSegment> modulePath,
                       zc::ArrayPtr<const identity::SemanticIdentifier> sourcePath) {
  if (modulePath.size() != sourcePath.size()) return false;
  for (size_t index = 0; index < sourcePath.size(); ++index) {
    if (modulePath[index].text() != sourcePath[index].text()) return false;
  }
  return true;
}

bool matchesModuleSubpath(const identity::ModuleKey& candidate, const identity::ModuleKey& base,
                          zc::ArrayPtr<const identity::SemanticIdentifier> suffix) {
  const auto basePath = base.path();
  const auto candidatePath = candidate.path();
  return candidate.crate() == base.crate() && candidatePath.startsWith(basePath) &&
         matchesModulePath(candidatePath.slice(basePath.size()), suffix);
}

zc::Maybe<zc::Vector<identity::SemanticIdentifier>> typePathNames(const ast::Tree& tree,
                                                                  ast::IdentList segments) {
  if (!tree.contains(segments) || segments.size == 0) return zc::none;
  zc::Vector<identity::SemanticIdentifier> names(segments.size);
  for (const auto segment : tree.identList(segments)) {
    if (!tree.contains(segment)) return zc::none;
    ZC_IF_SOME(name, identity::SemanticIdentifier::fromSource(tree.ident(segment))) {
      names.add(zc::mv(name));
    } else {
      return zc::none;
    }
  }
  return zc::mv(names);
}

zc::Maybe<identity::DefId> lookupQualifiedImportedType(
    const CheckerBoundModuleView& requester, const CheckerIdentityAuthority& identities,
    const cross_module::ImportedSignatureView& importedSignatures,
    zc::ArrayPtr<const identity::SemanticIdentifier> prefix, zc::StringPtr name, bool rooted) {
  if (prefix.size() == 0) return zc::none;
  zc::Maybe<identity::ModuleId> aliasTarget;
  if (!rooted) {
    auto aliasName = identity::DeclaredDefinitionName::fromCanonical(prefix[0].text());
    if (aliasName == zc::none) return zc::none;
    auto aliasKey = binder::BindingNameKey::from(binder::Namespace::Module,
                                                 zc::mv(ZC_ASSERT_NONNULL(aliasName)));
    if (aliasKey == zc::none) return zc::none;
    for (const auto& module : importedSignatures.modules()) {
      ZC_IF_SOME(target, module.moduleTarget(ZC_ASSERT_NONNULL(aliasKey))) {
        ZC_IF_SOME(previous, aliasTarget) {
          if (previous != target.module) return zc::none;
        }
        aliasTarget = target.module;
      }
    }
  }
  zc::Maybe<const identity::ModuleKey&> aliasModule;
  ZC_IF_SOME(target, aliasTarget) {
    ZC_IF_SOME(entry, identities.module(target)) { aliasModule = entry.key(); }
  }
  zc::Maybe<const cross_module::ImportedSignatureModule&> selected;
  for (const auto& module : importedSignatures.modules()) {
    ZC_IF_SOME(entry, identities.module(module.sourceModule())) {
      bool matchesAlias = false;
      ZC_IF_SOME(base, aliasModule) {
        matchesAlias = matchesModuleSubpath(entry.key(), base, prefix.slice(1));
      }
      if (!matchesModulePath(entry.key().path(), prefix) && !matchesAlias) continue;
      if (selected != zc::none) return zc::none;
      selected = module;
    }
  }
  ZC_IF_SOME(module, selected) {
    ZC_IF_SOME(source, identities.boundModule(module.sourceModule())) {
      return lookupExportedType(requester, source.bindingSurface(), module, name, false);
    }
  }
  return zc::none;
}

}  // namespace

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildInterfaceType(
    ast::NodeId node, zc::Maybe<identity::DefId> resolved, bool rejectExistentialBound) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::DynTypeExpr && rejectExistentialBound) {
    recordSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound, node, {});
    return zc::none;
  }
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
  if (resolved == zc::none) {
    resolved = resolvedDefinition(ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
  }
  if (resolved == zc::none) return zc::none;
  const auto definition = ZC_ASSERT_NONNULL(resolved);
  auto record = identities.definition(definition);
  if (record == zc::none) return zc::none;
  const auto kind = ZC_ASSERT_NONNULL(record).record().kind();
  if (kind != identity::DefinitionKind::Interface && kind != identity::DefinitionKind::TypeAlias) {
    return zc::none;
  }
  const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
  if (!tree.contains(arguments)) return zc::none;
  auto built = buildNamedDefinition(definition, arguments, node);
  if (built == zc::none) return zc::none;
  const auto lookup = semanticTypes.get(ZC_ASSERT_NONNULL(built).type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto tag = lookup.get<type::SemanticTypeLookup>().data().tag();
  if (tag == type::semantic::TypeDataTag::InterfaceBound) return built;
  if (tag == type::semantic::TypeDataTag::Existential && rejectExistentialBound) {
    recordSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound, node, {});
  }
  return zc::none;
}

zc::Maybe<const InterfaceInstantiation&> SourceTypeBuilder::interfaceOf(
    identity::SemanticTypeId type) const {
  const auto lookup = semanticTypes.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::InterfaceBoundTypeData>()) return zc::none;
  return data.get<type::semantic::InterfaceBoundTypeData>().interface;
}

zc::Maybe<InterfaceInstantiation> SourceTypeBuilder::buildInterface(
    ast::NodeId node, zc::Maybe<identity::DefId> resolved, bool rejectExistentialBound) {
  auto built = buildInterfaceType(node, resolved, rejectExistentialBound);
  if (built == zc::none) return zc::none;
  ZC_IF_SOME(interface, interfaceOf(ZC_ASSERT_NONNULL(built).type)) {
    zc::Vector<identity::SemanticTypeId> arguments(interface.arguments.size());
    arguments.addAll(interface.arguments.asPtr());
    return InterfaceInstantiation{interface.interface, zc::mv(arguments)};
  }
  return zc::none;
}

/// \brief Build one inline or `where` generic parameter bound.
zc::Maybe<InterfaceInstantiation> SourceTypeBuilder::buildGenericBound(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::PredefinedTypeExpr) {
    ZC_IF_SOME(primitive,
               primitiveKindForWord(syntax.payload.words[ast::kPredefinedTypeExprKindWord])) {
      zc::Vector<SignatureSourceArgument> arguments;
      arguments.add(SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{primitive}));
      recordSourceFailure(SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported, node,
                          zc::mv(arguments));
    }
    return zc::none;
  }
  const auto failureCount = sink.size();
  auto built = buildInterface(node);
  if (built == zc::none && sink.size() == failureCount) recordInvalidInterfaceBound(node);
  return built;
}

void SourceTypeBuilder::recordInvalidInterfaceBound(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) {
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node, {});
    return;
  }
  const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
  ZC_IF_SOME(definition, resolvedDefinition(path)) {
    zc::Vector<SignatureSourceArgument> arguments;
    arguments.add(definitionArg(definition));
    recordSourceFailure(SignatureSourceDiagnostic::GenericBoundNotInterface, node,
                        zc::mv(arguments));
  } else {
    recordUnresolvedTypeName(node);
  }
}

zc::Maybe<PatternInterfaceInstantiation> SourceTypeBuilder::buildPatternInterface(
    ast::NodeId node) {
  auto built = buildInterfaceType(node, zc::none, true);
  if (built == zc::none) return zc::none;
  ZC_IF_SOME(interface, interfaceOf(ZC_ASSERT_NONNULL(built).type)) {
    zc::Vector<TypeKeyPattern> patterns(interface.arguments.size());
    for (const auto argument : interface.arguments) {
      auto pattern = patternForSemanticType(argument);
      if (pattern == zc::none) return zc::none;
      patterns.add(zc::mv(ZC_ASSERT_NONNULL(pattern)));
    }
    return PatternInterfaceInstantiation{interface.interface, zc::mv(patterns)};
  }
  return zc::none;
}

zc::Maybe<identity::DefId> SourceTypeBuilder::buildMarkerImplInterface(ast::NodeId path) {
  auto definition = resolveDynMarkerPath(path);
  if (definition == zc::none) {
    recordUnresolvedMarkerPath(path);
    return zc::none;
  }
  const auto named = ZC_ASSERT_NONNULL(definition);
  auto record = identities.definition(named);
  if (record == zc::none) return zc::none;
  const auto kind = ZC_ASSERT_NONNULL(record).record().kind();
  if (kind == identity::DefinitionKind::Interface || kind == identity::DefinitionKind::TypeAlias) {
    auto built = buildNamedDefinition(named, ast::NodeList{}, path);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(interface, interfaceOf(ZC_ASSERT_NONNULL(built).type)) {
      if (interface.arguments.empty()) return interface.interface;
    }
  }
  zc::Vector<SignatureSourceArgument> arguments;
  arguments.add(definitionArg(named));
  recordSourceFailure(SignatureSourceDiagnostic::GenericBoundNotInterface, path, zc::mv(arguments));
  return zc::none;
}

zc::Maybe<identity::DefId> SourceTypeBuilder::definitionAtPath(ast::NodeId node) const {
  return resolvedDefinition(node);
}

zc::Maybe<identity::DefId> SourceTypeBuilder::resolveDynMarkerPath(
    ast::NodeId markerPathNode) const {
  ZC_IF_SOME(target, resolvedTarget(markerPathNode)) {
    if (target.is<binder::DefinitionBindingTarget>()) {
      return target.get<binder::DefinitionBindingTarget>().definition;
    }
  }

  const auto& tree = boundModule.tree();
  if (!tree.contains(markerPathNode)) return zc::none;
  const auto& syntax = tree.node(markerPathNode);
  if (syntax.kind != ast::SyntaxKind::AttributePath) return zc::none;
  const bool rooted = syntax.payload.words[ast::kAttributePathLeadingWord] != 0;
  const ast::IdentList segments{syntax.payload.words[ast::kAttributePathSegmentsFirstWord],
                                syntax.payload.words[ast::kAttributePathSegmentsSizeWord]};
  auto pathNames = typePathNames(tree, segments);
  if (pathNames == zc::none) return zc::none;
  const auto& names = ZC_ASSERT_NONNULL(pathNames);
  const auto prefix = names.first(names.size() - 1);
  const auto name = names.back().text();
  bool selfQualified = false;
  ZC_IF_SOME(module, identities.module(boundModule.module())) {
    selfQualified = matchesModulePath(module.key().path(), prefix);
  }
  if (rooted && prefix.size() == 0) return zc::none;
  if (!rooted && (prefix.size() == 0 || selfQualified)) {
    zc::Maybe<identity::DefId> result;
    for (const auto& definition : boundModule.bindings().definitions()) {
      if (definition.nameSpace != binder::Namespace::Type ||
          !isNamedTypeDefinition(definition.kind) || definition.name.text() != name) {
        continue;
      }
      ZC_IF_SOME(entry, identities.definition(definition.identity)) {
        if (entry.record().owners().size() != 0) continue;
        if (result != zc::none) return zc::none;
        result = definition.identity;
      }
    }
    if (result != zc::none || selfQualified || importedSignatures == nullptr) return result;
    auto selected = lookupImportedType(boundModule, *importedSignatures, name);
    if (selected.ambiguous || selected.definition != zc::none) return selected.definition;
    ZC_IF_SOME(prelude, boundModule.preludeSurface()) {
      ZC_IF_SOME(module, importedSignatures->source(prelude.module)) {
        return lookupExportedType(boundModule, prelude.surface, module, name, true);
      }
    }
    return zc::none;
  }
  if (importedSignatures == nullptr) return zc::none;
  return lookupQualifiedImportedType(boundModule, identities, *importedSignatures, prefix, name,
                                     rooted);
}

/// \brief Record ZOM4120 for a marker `AttributePath` that names no definition.
///
/// `impl !std::marker::Shared for T` writes its trait as an attribute path,
/// which `resolvedDefinition` never resolves: it reads module paths and
/// recorded node bindings only, and the binder records no binding for a
/// marker path. Recording the failure here keeps the marker branch on the
/// "declined with a diagnostic" contract every other signature type position
/// honours, instead of surfacing as a MissingRequiredFact invariant.
void SourceTypeBuilder::recordUnresolvedMarkerPath(ast::NodeId path) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::AttributePath) { return; }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kAttributePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kAttributePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size == 0) { return; }
  const auto firstName = tree.identList(segments)[0];
  if (!tree.contains(firstName)) { return; }
  auto failure = signatureSourceFailure(SignatureSourceDiagnostic::TypeNameUnresolved, boundModule,
                                        path, path);
  if (failure == zc::none) { return; }
  ZC_IF_SOME(value, failure) {
    auto name = identity::SemanticIdentifier::fromSource(tree.ident(firstName));
    if (name == zc::none) { return; }
    value.arguments.add(
        SignatureSourceArgument(SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(name))}));
    sink.add(zc::mv(value));
  }
}

/// \brief True when `path` is a single-segment, relative `Self` module path.
bool SourceTypeBuilder::isBareSelfPath(const ast::Tree& tree, ast::NodeId path) {
  if (!tree.contains(path)) return false;
  const auto& syntax = tree.node(path);
  if (syntax.kind != ast::SyntaxKind::ModulePath ||
      syntax.payload.words[ast::kModulePathRootWord] != 0) {
    return false;
  }
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return false;
  return tree.ident(tree.identList(segments)[0]) == "Self"_zc;
}

/// \brief Record ZOM4120 for a named type whose path resolves to neither a
/// binding target, a generic parameter, nor a local definition. This is the
/// single funnel for every signature type position, so none of them fall
/// through to a MissingRequiredFact invariant.
void SourceTypeBuilder::recordUnresolvedTypeName(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::NamedTypeExpr) { return; }
  const ast::NodeId path(tree.node(node).payload.words[ast::kNamedTypeExprPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) { return; }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size == 0) { return; }
  const auto firstName = tree.identList(segments)[0];
  if (!tree.contains(firstName)) { return; }
  if (rejectTaskHandleInSignature(node)) { return; }
  auto failure = signatureSourceFailure(SignatureSourceDiagnostic::TypeNameUnresolved, boundModule,
                                        node, node);
  if (failure == zc::none) { return; }
  ZC_IF_SOME(value, failure) {
    auto name = identity::SemanticIdentifier::fromSource(tree.ident(firstName));
    if (name == zc::none) { return; }
    value.arguments.add(
        SignatureSourceArgument(SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(name))}));
    sink.add(zc::mv(value));
  }
}

/// \brief Emit ZOM4095 when a signature position names the task handle, and
/// report whether it did.
///
/// The i64-only task slice admits the handle only in the positions the
/// spawn/join rail produces, so a signature that spells it must be declined
/// as unavailable rather than resolved as an ordinary nominal type. Every
/// position that can reach the name runs this gate before resolution, which
/// is what keeps an imported `Task<i64>` out of the general import rail
/// below.
bool SourceTypeBuilder::rejectTaskHandleInSignature(ast::NodeId node) {
  if (!namesTaskHandle(node)) { return false; }
  ZC_IF_SOME(failure,
             signatureSourceFailure(SignatureSourceDiagnostic::ConcurrencySemanticsUnavailable,
                                    boundModule, node, node)) {
    sink.add(zc::mv(failure));
  }
  return true;
}

/// \brief True when `node` instantiates the task handle the core intrinsic
/// introduced.
///
/// An imported type annotation has no node-level binding target, so the name
/// is resolved through this module's recorded import bindings. The
/// instantiated nominal type is then compared with the spawn intrinsic's
/// ground handle type; anything that does not resolve to that exact type is
/// left to ordinary type resolution.
bool SourceTypeBuilder::namesTaskHandle(ast::NodeId node) {
  if (taskHandleType == zc::none) return false;
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
  auto imported = resolvedImportedDefinition(path);
  if (imported == zc::none) return false;
  const auto definition = ZC_ASSERT_NONNULL(imported);
  const auto expected = ZC_ASSERT_NONNULL(taskHandleType);
  const auto lookup = semanticTypes.get(expected);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>() ||
      data.get<type::semantic::NominalTypeData>().definition != definition) {
    return false;
  }
  const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
  if (!tree.contains(arguments)) return false;
  auto built = buildNamedDefinition(definition, arguments, node);
  return built != zc::none && ZC_ASSERT_NONNULL(built).type == expected;
}

zc::Maybe<const binder::BindingTargetValue&> SourceTypeBuilder::resolvedTarget(
    ast::NodeId node) const {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::ModulePath &&
      (syntax.payload.words[ast::kModulePathRootWord] != 0 ||
       syntax.payload.words[ast::kModulePathSegmentsSizeWord] != 1)) {
    // A detached body binds only the first segment of a qualified path.
    return zc::none;
  }
  zc::Maybe<const binder::BindingTargetValue&> result;
  for (const auto& resolution : boundModule.bindings().nodeBindings()) {
    if (resolution.node != node || !resolution.value.is<binder::BoundNameResolution>()) {
      continue;
    }
    const auto& target =
        resolution.value.get<binder::BoundNameResolution>().canonicalTarget.value();
    if (result != zc::none) return zc::none;
    result = target;
  }
  return result;
}

zc::Maybe<identity::DefId> SourceTypeBuilder::resolvedDefinition(ast::NodeId node) const {
  auto target = resolvedTarget(node);
  ZC_IF_SOME(value, target) {
    if (value.is<binder::DefinitionBindingTarget>()) {
      return value.get<binder::DefinitionBindingTarget>().definition;
    }
  }
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::ModulePath) return zc::none;
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  return resolveTypePath(segments, syntax.payload.words[ast::kModulePathRootWord] != 0);
}

zc::Maybe<identity::DefId> SourceTypeBuilder::resolveTypePath(ast::IdentList segments,
                                                              bool rooted) const {
  const auto& tree = boundModule.tree();
  if (!tree.contains(segments) || segments.empty()) return zc::none;
  if (!rooted && segments.size == 1) {
    auto name = identity::SemanticIdentifier::fromSource(tree.ident(tree.identList(segments)[0]));
    if (name == zc::none) return zc::none;
    for (const auto& definition : boundModule.bindings().definitions()) {
      if (isNamedTypeDefinition(definition.kind) &&
          definition.nameSpace == binder::Namespace::Type &&
          definition.name.text() == ZC_ASSERT_NONNULL(name).text()) {
        return definition.identity;
      }
    }
  }
  return resolveImportedTypePath(segments, rooted);
}

zc::Maybe<identity::DefId> SourceTypeBuilder::resolvedImportedDefinition(ast::NodeId node) const {
  if (importedSignatures == nullptr) return zc::none;
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::ModulePath) return zc::none;
  const bool rooted = syntax.payload.words[ast::kModulePathRootWord] != 0;
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  return resolveImportedTypePath(segments, rooted);
}

zc::Maybe<identity::DefId> SourceTypeBuilder::resolveImportedTypePath(ast::IdentList segments,
                                                                      bool rooted) const {
  if (importedSignatures == nullptr) return zc::none;
  const auto& tree = boundModule.tree();
  if (!tree.contains(segments) || segments.size == 0) return zc::none;
  if (segments.size == 1) {
    if (rooted) return zc::none;
    const auto ident = tree.identList(segments)[0];
    if (!tree.contains(ident)) return zc::none;
    auto identifier = identity::SemanticIdentifier::fromSource(tree.ident(ident));
    if (identifier == zc::none) return zc::none;
    const auto name = ZC_ASSERT_NONNULL(identifier).text();
    auto selected = lookupImportedType(boundModule, *importedSignatures, name);
    if (selected.ambiguous || selected.definition != zc::none) return selected.definition;
    ZC_IF_SOME(prelude, boundModule.preludeSurface()) {
      ZC_IF_SOME(module, importedSignatures->source(prelude.module)) {
        return lookupExportedType(boundModule, prelude.surface, module, name, true);
      }
    }
    return zc::none;
  }
  auto pathNames = typePathNames(tree, segments);
  if (pathNames == zc::none) return zc::none;
  const auto& names = ZC_ASSERT_NONNULL(pathNames);
  return lookupQualifiedImportedType(boundModule, identities, *importedSignatures,
                                     names.first(names.size() - 1), names.back().text(), rooted);
}

zc::Maybe<identity::GenericParameterId> SourceTypeBuilder::resolvedCurrentGenericParameter(
    ast::NodeId node) const {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::ModulePath ||
      syntax.payload.words[ast::kModulePathRootWord] != 0) {
    return zc::none;
  }
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return zc::none;
  const auto name = tree.ident(tree.identList(segments)[0]);
  return currentGenericParameter(name, syntax.range);
}

zc::Maybe<identity::GenericParameterId> SourceTypeBuilder::currentGenericParameter(
    zc::StringPtr name, source::SourceRange use) const {
  auto identifier = identity::SemanticIdentifier::fromSource(name);
  if (identifier == zc::none) return zc::none;
  const auto canonical = ZC_ASSERT_NONNULL(identifier).text();
  if (lexicalTypeScope) return lexicalGenericParameter(canonical, use);
  zc::Maybe<identity::GenericParameterId> result;
  for (const auto& entry : boundModule.definitions().genericParameters()) {
    if (entry.bindingName.text() != canonical) continue;
    bool current = false;
    for (const auto parameter : genericParameters) {
      if (parameter == entry.parameter) {
        current = true;
        break;
      }
    }
    if (!current) continue;
    if (result != zc::none) return zc::none;
    result = entry.parameter;
  }
  return result;
}

zc::Maybe<identity::GenericParameterId> SourceTypeBuilder::lexicalGenericParameter(
    zc::StringPtr name, source::SourceRange use) const {
  const auto& definitions = boundModule.definitions();
  const auto& tree = boundModule.tree();
  zc::Maybe<identity::GenericParameterId> result;
  unsigned bestWidth = 0;
  const auto consider = [&](ast::NodeId owner, identity::GenericParameterId parameter) {
    const auto range = tree.node(owner).range;
    if (!range.contains(use.getStart()) || !range.contains(use.getEnd())) return;
    if (result == zc::none || range.getLength() < bestWidth) {
      result = parameter;
      bestWidth = range.getLength();
    }
  };
  for (const auto& entry : definitions.genericParameters()) {
    if (entry.bindingName.text() != name) continue;
    ZC_IF_SOME(key, entry.record.owner().definitionKey()) {
      for (const auto& definition : definitions.definitions()) {
        if (definition.key == key) consider(definition.node, entry.parameter);
      }
    }
    ZC_IF_SOME(key, entry.record.owner().implKey()) {
      for (const auto& implementation : definitions.implAuthorities()) {
        if (implementation.key != key) continue;
        for (const auto& occurrence : definitions.impls()) {
          if (occurrence.authority == implementation.implementation) {
            consider(occurrence.node, entry.parameter);
          }
        }
      }
    }
  }
  return result;
}

void SourceTypeBuilder::recordTypeArgumentCount(ast::NodeId site, size_t expected, size_t actual) {
  ZC_IF_SOME(failure,
             signatureSourceFailure(SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch,
                                    boundModule, site, site)) {
    failure.arguments.add(SignatureSourceArgument(SignatureCountDisplayArg{expected}));
    failure.arguments.add(SignatureSourceArgument(SignatureCountDisplayArg{actual}));
    sink.add(zc::mv(failure));
  }
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildGenericParameter(
    identity::GenericParameterId parameter, const ast::NodeList& arguments, ast::NodeId site) {
  if (arguments.size != 0) {
    recordTypeArgumentCount(site, 0, arguments.size);
    return zc::none;
  }
  if (lexicalTypeScope) {
    for (const auto& entry : boundModule.definitions().genericParameters()) {
      if (entry.parameter != parameter) continue;
      auto key = materializedGenericParameterKey(identities, entry);
      ZC_IF_SOME(value, key) {
        return intern(
            type::semantic::TypeData(type::semantic::TypeParameterTypeData{value.clone()}),
            TypeKeyPattern::typeParameter(zc::mv(value)));
      }
    }
    return zc::none;
  }
  for (size_t index = 0; index < genericParameters.size(); ++index) {
    if (genericParameters[index] != parameter) continue;
    zc::Maybe<const binder::MaterializedGenericParameterInventoryEntry&> inventoryEntry;
    for (const auto& entry : boundModule.definitions().genericParameters()) {
      if (entry.parameter != parameter) continue;
      if (inventoryEntry != zc::none) return zc::none;
      inventoryEntry = entry;
    }
    ZC_IF_SOME(entry, inventoryEntry) {
      auto key = materializedGenericParameterKey(identities, entry);
      if (key == zc::none) return zc::none;
      ZC_IF_SOME(value, key) {
        return intern(
            type::semantic::TypeData(type::semantic::TypeParameterTypeData{value.clone()}),
            TypeKeyPattern::parameter(static_cast<uint32_t>(index)));
      }
    }
    return zc::none;
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildNamed(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
  if (!tree.contains(arguments)) return zc::none;
  const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
  // Contextual `Self` inside an interface method signature has no ordinary
  // name resolution (the binder suppresses it for interface bodies, which are
  // declarations rather than scoped value bodies). A bare single-segment
  // `Self` path resolves to the interface-Self type; object safety decides
  // whether a bare-Self return is admissible behind `dyn`.
  if (arguments.size == 0 && isBareSelfPath(tree, path)) {
    if (associatedSelf != zc::none) return buildAssociatedSelf();
    ZC_IF_SOME(interface, contextualInterface) {
      return intern(type::semantic::TypeData(type::semantic::InterfaceSelfTypeData{interface}),
                    TypeKeyPattern::interfaceSelf(interface));
    }
  }
  // The task-handle capability gate runs before resolution: once an imported
  // name resolves, the handle would otherwise be admitted as an ordinary
  // nominal type instead of being declined as unavailable.
  if (rejectTaskHandleInSignature(node)) return zc::none;
  auto resolved = resolvedTarget(path);
  if (resolved == zc::none) {
    ZC_IF_SOME(parameter, resolvedCurrentGenericParameter(path)) {
      return buildGenericParameter(parameter, arguments, node);
    }
    ZC_IF_SOME(definition, resolvedDefinition(path)) {
      return buildNamedDefinition(definition, arguments, node);
    }
    if (tree.contains(path) && tree.node(path).kind == ast::SyntaxKind::ModulePath) {
      const auto& written = tree.node(path);
      const ast::IdentList segments{written.payload.words[ast::kModulePathSegmentsFirstWord],
                                    written.payload.words[ast::kModulePathSegmentsSizeWord]};
      if (segments.size > 1 && tree.contains(segments)) {
        const bool rooted = written.payload.words[ast::kModulePathRootWord] != 0;
        const auto separator = 2 * (segments.size - 2) + 1 + static_cast<uint32_t>(rooted);
        // ModulePath preserves the segments of both dotted and scoped paths.
        // The retained token distinguishes an associated type projection.
        if (boundModule.parsedModule().retainedTokenSpan(path, separator,
                                                         ast::SyntaxKind::ColonColon) != zc::none) {
          return buildNamedProjection(node, ast::IdentList{segments.first, segments.size - 1},
                                      tree.identList(segments).back(), rooted, arguments);
        }
      }
    }
    recordUnresolvedTypeName(node);
    return zc::none;
  }
  ZC_IF_SOME(target, resolved) {
    if (target.is<binder::GenericParameterBindingTarget>()) {
      return buildGenericParameter(target.get<binder::GenericParameterBindingTarget>().parameter,
                                   arguments, node);
    }
    if (!target.is<binder::DefinitionBindingTarget>()) {
      if (lexicalTypeScope) {
        ZC_IF_SOME(definition, resolvedImportedDefinition(path)) {
          return buildNamedDefinition(definition, arguments, node);
        }
        recordUnresolvedTypeName(node);
      }
      return zc::none;
    }
    return buildNamedDefinition(target.get<binder::DefinitionBindingTarget>().definition, arguments,
                                node);
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildNamedDefinition(identity::DefId definition,
                                                                   const ast::NodeList& arguments,
                                                                   ast::NodeId site) {
  const auto& tree = boundModule.tree();
  auto record = identities.definition(definition);
  if (record == zc::none) return zc::none;
  identity::DefinitionKind kind = identity::DefinitionKind::Local;
  ZC_IF_SOME(value, record) { kind = value.record().kind(); }
  if (kind == identity::DefinitionKind::TypeParameter ||
      kind == identity::DefinitionKind::Parameter) {
    return zc::none;
  }
  if (kind == identity::DefinitionKind::TypeAlias) {
    return buildAliasType(definition, arguments, site);
  }
  const bool isInterface = kind == identity::DefinitionKind::Interface;
  if ((lexicalTypeScope || isInterface) &&
      !checkNamedTypeArgumentCount(definition, arguments.size, site, isInterface)) {
    return zc::none;
  }
  zc::Vector<identity::SemanticTypeId> argumentTypes(arguments.size);
  zc::Vector<TypeKeyPattern> argumentPatterns(arguments.size);
  for (const auto argument : tree.list(arguments)) {
    auto built = build(argument);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) {
      argumentTypes.add(value.type);
      argumentPatterns.add(zc::mv(value.pattern));
    }
  }
  if (isInterface) {
    if (!appendInterfaceDefaults(definition, site, argumentTypes, argumentPatterns)) {
      return zc::none;
    }
    InterfaceInstantiation interface{definition, zc::mv(argumentTypes)};
    return intern(
        type::semantic::TypeData(type::semantic::InterfaceBoundTypeData{zc::mv(interface)}),
        TypeKeyPattern::interfaceBound(
            PatternInterfaceInstantiation{definition, zc::mv(argumentPatterns)}));
  }
  if (kind != identity::DefinitionKind::Class && kind != identity::DefinitionKind::Struct &&
      kind != identity::DefinitionKind::Enum && kind != identity::DefinitionKind::Error) {
    return zc::none;
  }
  return intern(
      type::semantic::TypeData(type::semantic::NominalTypeData{definition, zc::mv(argumentTypes)}),
      TypeKeyPattern::nominal(definition, zc::mv(argumentPatterns)));
}

bool SourceTypeBuilder::checkNamedTypeArgumentCount(identity::DefId definition, size_t actual,
                                                    ast::NodeId site, bool acceptsOmittedDefaults) {
  size_t total = 0;
  size_t required = 0;
  bool known = false;
  const auto countParameters = [&](const auto& parameters) {
    known = true;
    total = parameters.size();
    for (size_t index = 0; index < parameters.size(); ++index) {
      if (parameters[index].defaultType == zc::none) required = index + 1;
    }
  };
  ZC_IF_SOME(imported, importedTypeSignature(definition)) {
    const auto& payload = imported.payload.variant();
    if (payload.is<NominalSignature>()) {
      countParameters(payload.get<NominalSignature>().genericParameters);
    } else if (payload.is<InterfaceSignature>()) {
      countParameters(payload.get<InterfaceSignature>().genericParameters);
    }
  }
  if (!known) {
    const auto& inventory = boundModule.definitions();
    const auto& tree = boundModule.tree();
    ZC_IF_SOME(parameters, localInterfaceParameters(definition)) {
      known = true;
      total = parameters.size;
      size_t index = 0;
      for (const auto parameter : tree.list(parameters)) {
        ++index;
        if (!tree.contains(ast::NodeId(
                tree.node(parameter).payload.words[ast::kGenericTypeParamDefaultTyWord]))) {
          required = index;
        }
      }
    } else ZC_IF_SOME(entry, materializedDefinition(inventory, definition)) {
      known = true;
      for (const auto& parameter : inventory.genericParameters()) {
        ZC_IF_SOME(owner, parameter.record.owner().definitionKey()) {
          if (owner != entry.key) continue;
          ++total;
          if (!tree.contains(ast::NodeId(
                  tree.node(parameter.node).payload.words[ast::kGenericTypeParamDefaultTyWord]))) {
            const auto minimum = static_cast<size_t>(parameter.record.ordinal()) + 1;
            if (minimum > required) required = minimum;
          }
        }
      }
    }
  }
  if (!known || actual == total) return true;
  if (actual < required || actual > total) {
    recordTypeArgumentCount(site, actual < required ? required : total, actual);
  } else if (acceptsOmittedDefaults) {
    return true;
  } else {
    // An omitted default needs substitution of earlier arguments before
    // the nominal instantiation can be interned.
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site, {});
  }
  return false;
}

zc::Maybe<ast::NodeList> SourceTypeBuilder::localInterfaceParameters(
    identity::DefId definition) const {
  const auto& tree = boundModule.tree();
  ZC_IF_SOME(declaration, localDefinitionNode(definition)) {
    const auto& syntax = tree.node(declaration);
    if (syntax.kind != ast::SyntaxKind::InterfaceDecl) return zc::none;
    const ast::NodeId generics(syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
    if (!generics) return ast::NodeList{};
    if (!tree.contains(generics) || tree.node(generics).kind != ast::SyntaxKind::GenericParams) {
      return zc::none;
    }
    const auto& genericSyntax = tree.node(generics);
    const ast::NodeList parameters{genericSyntax.payload.words[ast::kGenericParamsParamsFirstWord],
                                   genericSyntax.payload.words[ast::kGenericParamsParamsSizeWord]};
    if (tree.contains(parameters)) return parameters;
  }
  return zc::none;
}

zc::Maybe<const SemanticSignature&> SourceTypeBuilder::importedTypeSignature(
    identity::DefId definition) const {
  if (importedSignatures == nullptr) return zc::none;
  auto signature = importedSignatures->lookupDefinition(definition);
  if (signature == zc::none) signature = importedSignatures->supportDefinition(definition);
  return signature;
}

/// \brief Resolve a local definition to its declaration node, or none when it
/// is not declared in the bound module (an imported definition).
zc::Maybe<ast::NodeId> SourceTypeBuilder::localDefinitionNode(identity::DefId definition) const {
  ZC_IF_SOME(candidate, materializedDefinition(boundModule.definitions(), definition)) {
    return candidate.node;
  }
  return zc::none;
}

/// \brief Emit one source failure into the owning build's failure sink.
void SourceTypeBuilder::recordSourceFailure(SignatureSourceDiagnostic diagnostic, ast::NodeId site,
                                            zc::Vector<SignatureSourceArgument>&& arguments) {
  auto failure = signatureSourceFailure(diagnostic, boundModule, site, site);
  if (failure == zc::none) return;
  ZC_IF_SOME(value, failure) {
    for (auto& argument : arguments) { value.arguments.add(zc::mv(argument)); }
    sink.add(zc::mv(value));
  }
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
