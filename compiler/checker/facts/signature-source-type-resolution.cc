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

zc::Maybe<InterfaceInstantiation> SourceTypeBuilder::buildInterface(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::DynTypeExpr) {
    // A bound must name an interface; `dyn I` is the existential value type,
    // not an interface, and is equally invalid as a generic bound, a where
    // predicate bound, an associated type bound, or a heritage parent.
    auto failure = signatureSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
                                          boundModule, node, node);
    if (failure != zc::none) { sink.add(zc::mv(ZC_ASSERT_NONNULL(failure))); }
    return zc::none;
  }
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
  auto definition =
      resolvedDefinition(ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
  if (definition == zc::none) return zc::none;
  identity::DefId interface;
  ZC_IF_SOME(value, definition) { interface = value; }
  ZC_IF_SOME(record, identities.definition(interface)) {
    if (record.record().kind() != identity::DefinitionKind::Interface) return zc::none;
  } else {
    return zc::none;
  }
  const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
  if (!tree.contains(arguments)) return zc::none;
  zc::Vector<identity::SemanticTypeId> argumentTypes(arguments.size);
  for (const auto argument : tree.list(arguments)) {
    auto built = build(argument);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) { argumentTypes.add(value.type); }
  }
  return InterfaceInstantiation{interface, zc::mv(argumentTypes)};
}

/// \brief Build one interface bound in a generic-parameter position (inline
/// `T: B` or a `where T: B` predicate). Unlike buildInterface this classifies
/// every rejected bound as a registered source failure, so a typo, a
/// primitive type, or a resolved non-interface definition drains with a
/// ZOM code instead of reaching a MissingRequiredFact invariant.
zc::Maybe<InterfaceInstantiation> SourceTypeBuilder::buildGenericBound(ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind == ast::SyntaxKind::PredefinedTypeExpr) {
    auto primitive = primitiveKindForWord(syntax.payload.words[ast::kPredefinedTypeExprKindWord]);
    if (primitive != zc::none) {
      auto failure = signatureSourceFailure(
          SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported, boundModule, node, node);
      if (failure != zc::none) {
        ZC_IF_SOME(value, failure) {
          ZC_IF_SOME(kind, primitive) {
            value.arguments.add(SignatureSourceArgument(SignaturePrimitiveTypeDisplayArg{kind}));
          }
          sink.add(zc::mv(value));
        }
      }
    }
    return zc::none;
  }
  auto built = buildInterface(node);
  if (built != zc::none) return built;
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) {
    // DynTypeExpr records its own failure inside buildInterface. Any other
    // shape (a function-type bound, for example) has no interface meaning at
    // all, so record it here: this function promises every rejected bound is
    // a registered source failure, and a silent zc::none would surface as a
    // MissingRequiredFact invariant in the caller.
    if (syntax.kind != ast::SyntaxKind::DynTypeExpr) {
      ZC_IF_SOME(failure, signatureSourceFailure(
                              SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
                              boundModule, node, node)) {
        sink.add(zc::mv(failure));
      }
    }
    return zc::none;
  }
  const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
  auto definition = resolvedDefinition(path);
  if (definition == zc::none) {
    recordUnresolvedTypeName(node);
    return zc::none;
  }
  ZC_IF_SOME(interface, definition) {
    ZC_IF_SOME(record, identities.definition(interface)) {
      if (record.record().kind() != identity::DefinitionKind::Interface) {
        auto failure = signatureSourceFailure(SignatureSourceDiagnostic::GenericBoundNotInterface,
                                              boundModule, node, node);
        if (failure != zc::none) {
          ZC_IF_SOME(value, failure) {
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{record.handle()}));
            sink.add(zc::mv(value));
          }
        }
      }
    }
  }
  return zc::none;
}

zc::Maybe<PatternInterfaceInstantiation> SourceTypeBuilder::buildPatternInterface(
    ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node)) return zc::none;
  const auto& syntax = tree.node(node);
  if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
  auto definition =
      resolvedDefinition(ast::NodeId(syntax.payload.words[ast::kNamedTypeExprPathWord]));
  if (definition == zc::none) return zc::none;
  identity::DefId interface;
  ZC_IF_SOME(value, definition) { interface = value; }
  ZC_IF_SOME(record, identities.definition(interface)) {
    if (record.record().kind() != identity::DefinitionKind::Interface) return zc::none;
  } else {
    return zc::none;
  }
  const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
  if (!tree.contains(arguments)) return zc::none;
  zc::Vector<TypeKeyPattern> patterns(arguments.size);
  for (const auto argument : tree.list(arguments)) {
    auto built = build(argument);
    if (built == zc::none) return zc::none;
    ZC_IF_SOME(value, built) { patterns.add(zc::mv(value.pattern)); }
  }
  return PatternInterfaceInstantiation{interface, zc::mv(patterns)};
}

zc::Maybe<identity::DefId> SourceTypeBuilder::definitionAtPath(ast::NodeId node) const {
  return resolvedDefinition(node);
}

/// \brief Record ZOM4120 for a marker implementation's `AttributePath` that
/// names no definition.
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
/// left to the ordinary unresolved-name path. Only the return- and
/// field-position builders carry a handle type, so every other position is
/// untouched.
bool SourceTypeBuilder::namesTaskHandle(ast::NodeId node) {
  if (taskHandleType == zc::none || importedSignatures == nullptr) return false;
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeId path(syntax.payload.words[ast::kNamedTypeExprPathWord]);
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath ||
      tree.node(path).payload.words[ast::kModulePathRootWord] != 0) {
    return false;
  }
  const ast::IdentList segments{tree.node(path).payload.words[ast::kModulePathSegmentsFirstWord],
                                tree.node(path).payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return false;
  const auto name = tree.ident(tree.identList(segments)[0]);
  zc::Maybe<identity::DefId> imported;
  for (const auto& fact : boundModule.resolvedImports()) {
    if (fact.binding.localNamespace() != identity::DefinitionNamespace::Type ||
        fact.binding.localName().text() != name) {
      continue;
    }
    if (!fact.canonicalTarget.value().is<binder::DefinitionBindingTarget>()) continue;
    // The handle is reachable only through an import the requester's verified
    // imported view authorizes, so an unverified binding cannot name it.
    if (importedSignatures->authorization(
            binder::BindingTarget::semanticImport(fact.binding.clone())) == zc::none) {
      continue;
    }
    // Two definitions under one local name cannot identify the handle.
    if (imported != zc::none) return false;
    imported = fact.canonicalTarget.value().get<binder::DefinitionBindingTarget>().definition;
  }
  if (imported == zc::none) return false;
  identity::DefId definition;
  ZC_IF_SOME(value, imported) { definition = value; }
  const ast::NodeList arguments{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
  if (!tree.contains(arguments)) return false;
  auto built = buildNamedDefinition(definition, arguments, node);
  if (built == zc::none) return false;
  bool matches = false;
  ZC_IF_SOME(value, built) {
    ZC_IF_SOME(expected, taskHandleType) { matches = value.type == expected; }
  }
  return matches;
}

zc::Maybe<const binder::BindingTargetValue&> SourceTypeBuilder::resolvedTarget(
    ast::NodeId node) const {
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
  if (syntax.kind != ast::SyntaxKind::ModulePath ||
      syntax.payload.words[ast::kModulePathRootWord] != 0) {
    return zc::none;
  }
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return zc::none;
  const auto name = tree.ident(tree.identList(segments)[0]);
  zc::Maybe<identity::DefId> result;
  for (const auto& definition : boundModule.bindings().definitions()) {
    const auto kind = definition.kind;
    const bool isNamedType =
        kind == identity::DefinitionKind::Class || kind == identity::DefinitionKind::Struct ||
        kind == identity::DefinitionKind::Enum || kind == identity::DefinitionKind::Error ||
        kind == identity::DefinitionKind::Interface || kind == identity::DefinitionKind::TypeAlias;
    if (!isNamedType || definition.nameSpace != binder::Namespace::Type ||
        definition.name.text() != name || result != zc::none) {
      continue;
    }
    result = definition.identity;
  }
  if (result != zc::none) return result;
  return resolvedImportedDefinition(node);
}

/// \brief Resolve a bare relative single-segment type path through this
/// module's verified import bindings.
///
/// The binder records node bindings only inside detached declaration and
/// member bodies, so a callable signature header has no node binding for an
/// imported type name and no local definition to fall back to. The import
/// binding is then the only authority, and it is consulted under the same
/// terms the task-handle rail established: the name must be introduced by a
/// single Type-namespace import, its canonical target must be a definition,
/// and the requester's verified imported view must authorize that binding.
/// Anything else stays unresolved and reports ZOM4120 through the caller.
zc::Maybe<identity::DefId> SourceTypeBuilder::resolvedImportedDefinition(ast::NodeId node) const {
  if (importedSignatures == nullptr) return zc::none;
  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::IdentList segments{syntax.payload.words[ast::kModulePathSegmentsFirstWord],
                                syntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.size != 1) return zc::none;
  const auto name = tree.ident(tree.identList(segments)[0]);
  zc::Maybe<identity::DefId> result;
  for (const auto& fact : boundModule.resolvedImports()) {
    if (fact.binding.localNamespace() != identity::DefinitionNamespace::Type ||
        fact.binding.localName().text() != name) {
      continue;
    }
    if (!fact.canonicalTarget.value().is<binder::DefinitionBindingTarget>()) continue;
    // An import the requester's verified imported view does not authorize
    // cannot name the type, so it is skipped rather than trusted.
    if (importedSignatures->authorization(
            binder::BindingTarget::semanticImport(fact.binding.clone())) == zc::none) {
      continue;
    }
    const auto definition =
        fact.canonicalTarget.value().get<binder::DefinitionBindingTarget>().definition;
    // Two imports cannot share one local name, but a resolved inventory that
    // shows two distinct targets for the name is ambiguous, not a winner.
    ZC_IF_SOME(existing, result) {
      if (existing != definition) return zc::none;
    }
    result = definition;
  }
  return result;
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
  if (lexicalTypeScope) return lexicalGenericParameter(name, syntax.range);
  zc::Maybe<identity::GenericParameterId> result;
  for (const auto& entry : boundModule.definitions().genericParameters()) {
    if (entry.bindingName.text() != name) continue;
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
    if (lexicalTypeScope) recordTypeArgumentCount(site, 0, arguments.size);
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
  if (arguments.size == 0 && contextualInterface != zc::none && isBareSelfPath(tree, path)) {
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
    auto localDefinition = resolvedDefinition(path);
    if (localDefinition == zc::none) {
      recordUnresolvedTypeName(node);
      return zc::none;
    }
    ZC_IF_SOME(value, localDefinition) { return buildNamedDefinition(value, arguments, node); }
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
  if (lexicalTypeScope && !checkNamedTypeArgumentCount(definition, arguments.size, site)) {
    return zc::none;
  }
  // Alias expansion currently resolves the target syntax directly. A
  // parameterized target requires substitution before its type can escape
  // the alias declaration's scope.
  if (lexicalTypeScope && kind == identity::DefinitionKind::TypeAlias && arguments.size != 0) {
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site, {});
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
  if (kind == identity::DefinitionKind::Interface) {
    InterfaceInstantiation interface{definition, zc::mv(argumentTypes)};
    return intern(
        type::semantic::TypeData(type::semantic::InterfaceBoundTypeData{zc::mv(interface)}),
        TypeKeyPattern::interfaceBound(
            PatternInterfaceInstantiation{definition, zc::mv(argumentPatterns)}));
  }
  if (kind == identity::DefinitionKind::TypeAlias) {
    // Resolve the alias target on demand from the AST. This avoids a
    // dependency on the alias's own signature being built first and
    // supports aliases that reference other aliases. A recursive alias
    // cycle (A = B, B = A) is detected through the visiting stack and
    // reported as ZOM4052.
    auto aliasNode = localDefinitionNode(definition);
    if (aliasNode == zc::none) return zc::none;
    ZC_IF_SOME(node, aliasNode) {
      const auto& aliasTree = boundModule.tree();
      if (!aliasTree.contains(node) || aliasTree.node(node).kind != ast::SyntaxKind::AliasDecl) {
        return zc::none;
      }
      for (const auto visiting : visitingAliases) {
        if (visiting == definition) {
          auto failure = signatureSourceFailure(SignatureSourceDiagnostic::RecursiveTypeAliasCycle,
                                                boundModule, node, node);
          if (failure != zc::none) { sink.add(zc::mv(ZC_ASSERT_NONNULL(failure))); }
          return zc::none;
        }
      }
      visitingAliases.add(definition);
      const ast::NodeId target(aliasTree.node(node).payload.words[ast::kAliasDeclTargetWord]);
      auto result = build(target);
      visitingAliases.removeLast();
      return result;
    }
    return zc::none;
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
                                                    ast::NodeId site) {
  size_t total = 0;
  size_t required = 0;
  bool known = false;
  const auto countParameters = [&](const auto& parameters) {
    known = true;
    total = parameters.size();
    for (const auto& parameter : parameters) {
      if (parameter.defaultType == zc::none) ++required;
    }
  };
  if (importedSignatures != nullptr) {
    ZC_IF_SOME(imported, importedSignatures->lookupDefinition(definition)) {
      const auto& payload = imported.payload.variant();
      if (payload.is<NominalSignature>()) {
        countParameters(payload.get<NominalSignature>().genericParameters);
      } else if (payload.is<InterfaceSignature>()) {
        countParameters(payload.get<InterfaceSignature>().genericParameters);
      } else if (payload.is<TypeAliasSignature>()) {
        countParameters(payload.get<TypeAliasSignature>().genericParameters);
      }
    }
  }
  if (!known) {
    const auto& inventory = boundModule.definitions();
    ZC_IF_SOME(entry, inventory.definition(definition)) {
      const auto& tree = boundModule.tree();
      known = true;
      for (const auto& parameter : inventory.genericParameters()) {
        ZC_IF_SOME(owner, parameter.record.owner().definitionKey()) {
          if (owner != entry.key()) continue;
          ++total;
          if (!tree.contains(ast::NodeId(
                  tree.node(parameter.node).payload.words[ast::kGenericTypeParamDefaultTyWord]))) {
            ++required;
          }
        }
      }
    }
  }
  if (!known || actual == total) return true;
  if (actual < required || actual > total) {
    recordTypeArgumentCount(site, actual < required ? required : total, actual);
  } else {
    // An omitted default needs substitution of earlier arguments before
    // the nominal or interface instantiation can be interned.
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site, {});
  }
  return false;
}

/// \brief Resolve a local definition to its declaration node, or none when it
/// is not declared in the bound module (an imported definition).
zc::Maybe<ast::NodeId> SourceTypeBuilder::localDefinitionNode(identity::DefId definition) const {
  for (const auto& candidate : boundModule.definitions().definitions()) {
    if (candidate.definition == definition) return candidate.node;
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
