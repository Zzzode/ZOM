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
#include "compiler/basic/sort.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"

namespace zomlang::compiler::checker::signature {

namespace detail {

namespace {

bool isNamedType(identity::DefinitionKind kind) {
  return kind == identity::DefinitionKind::Class || kind == identity::DefinitionKind::Struct ||
         kind == identity::DefinitionKind::Enum || kind == identity::DefinitionKind::Error ||
         kind == identity::DefinitionKind::Interface || kind == identity::DefinitionKind::TypeAlias;
}

struct DefinitionLookup final {
  identity::DefId definition;
  bool ambiguous = false;

  void select(identity::DefId candidate) {
    ambiguous |= definition.isValid() && definition != candidate;
    definition = candidate;
  }
};

struct LocalTypeIndex final {
  explicit LocalTypeIndex(const binder::ImmutableBindingMetadata& metadata) {
    for (const auto& definition : metadata.definitions()) {
      if (definition.nameSpace == binder::Namespace::Type && isNamedType(definition.kind)) {
        names.add(NamedDefinition{definition.name.text(), definition.identity});
      }
    }
    basic::stableSort(names.asPtr(),
                      [](const auto& left, const auto& right) { return left.name < right.name; });
    for (const auto& binding : metadata.nodeBindings()) {
      if (!binding.value.is<binder::BoundNameResolution>()) continue;
      const auto& target = binding.value.get<binder::BoundNameResolution>().canonicalTarget.value();
      if (!target.is<binder::DefinitionBindingTarget>()) continue;
      bindings
          .findOrCreate(binding.node.value,
                        [&] { return decltype(bindings)::Entry{binding.node.value, {}}; })
          .select(target.get<binder::DefinitionBindingTarget>().definition);
    }
  }

  DefinitionLookup find(zc::StringPtr name) const {
    size_t first = 0;
    size_t last = names.size();
    while (first < last) {
      const size_t middle = first + (last - first) / 2;
      if (names[middle].name < name) {
        first = middle + 1;
      } else {
        last = middle;
      }
    }
    if (first == names.size() || names[first].name != name) return {};
    return {names[first].definition, first + 1 < names.size() && names[first + 1].name == name};
  }

  struct NamedDefinition final {
    zc::StringPtr name;
    identity::DefId definition;
  };
  zc::Vector<NamedDefinition> names;
  zc::HashMap<uint32_t, DefinitionLookup> bindings;
};

struct TypePath final {
  bool rooted;
  zc::ArrayPtr<const ast::IdentId> segments;
};

zc::Maybe<TypePath> typePath(const ast::Tree& tree, ast::NodeId path) {
  if (!tree.contains(path) || tree.node(path).kind != ast::SyntaxKind::ModulePath) return zc::none;
  const auto& words = tree.node(path).payload.words;
  const ast::IdentList segments{words[ast::kModulePathSegmentsFirstWord],
                                words[ast::kModulePathSegmentsSizeWord]};
  if (!tree.contains(segments) || segments.empty()) return zc::none;
  return TypePath{words[ast::kModulePathRootWord] != 0, tree.identList(segments)};
}

zc::Maybe<zc::ArrayPtr<const ast::NodeId>> typeParameters(const ast::Tree& tree, ast::NodeId list) {
  if (!list) return zc::ArrayPtr<const ast::NodeId>();
  if (!tree.contains(list) || tree.node(list).kind != ast::SyntaxKind::GenericParams) {
    return zc::none;
  }
  const auto& words = tree.node(list).payload.words;
  const ast::NodeList parameters{words[ast::kGenericParamsParamsFirstWord],
                                 words[ast::kGenericParamsParamsSizeWord]};
  if (!tree.contains(parameters)) return zc::none;
  return tree.list(parameters);
}

zc::Maybe<size_t> parameterIndex(const ast::Tree& tree, zc::ArrayPtr<const ast::NodeId> parameters,
                                 zc::StringPtr name) {
  for (size_t index = 0; index < parameters.size(); ++index) {
    const auto& parameter = tree.node(parameters[index]);
    if (tree.ident(ast::IdentId(parameter.payload.words[ast::kGenericTypeParamNameWord])) == name) {
      return index;
    }
  }
  return zc::none;
}

bool matchesPath(zc::ArrayPtr<const identity::ModulePathSegment> path, const ast::Tree& tree,
                 zc::ArrayPtr<const ast::IdentId> prefix) {
  if (path.size() != prefix.size()) return false;
  for (size_t index = 0; index < path.size(); ++index) {
    if (path[index].text() != tree.ident(prefix[index])) return false;
  }
  return true;
}

zc::StringPtr moduleAliasName(const CheckerBoundModuleView& module,
                              const binder::ModuleAliasBindingFact& alias) {
  const auto& tree = module.tree();
  const auto& syntax = tree.node(alias.node);
  return tree.ident(ast::IdentId(syntax.payload.words[ast::kModuleDeclarationDeclaredNameWord]));
}

DefinitionLookup exportedType(const CheckerBoundModuleView& requester,
                              const binder::MaterializedDependencyExportSurface& dependency,
                              zc::StringPtr name, bool namespaceSelected) {
  DefinitionLookup result;
  for (const auto& exported : dependency.surface.exports()) {
    const auto& target = exported.canonicalTarget.value();
    if (exported.name.nameSpace() != binder::Namespace::Type ||
        exported.name.name().text() != name || !target.is<binder::DefinitionBindingTarget>()) {
      continue;
    }
    const auto definition = target.get<binder::DefinitionBindingTarget>().definition;
    bool selected = namespaceSelected;
    if (!selected) {
      for (const auto& import : requester.resolvedImports()) {
        const auto& imported = import.canonicalTarget.value();
        if (import.sourceModule == dependency.module &&
            import.sourceRevision.digest() == dependency.surface.revision().digest() &&
            import.binding.sourceNamespace() == identity::DefinitionNamespace::Type &&
            import.binding.sourceName().text() == name &&
            imported.is<binder::DefinitionBindingTarget>() &&
            imported.get<binder::DefinitionBindingTarget>().definition == definition) {
          selected = true;
          break;
        }
      }
    }
    if (selected) result.select(definition);
  }
  return result;
}

bool matchesModule(const identity::ModuleKey& candidate, const identity::ModuleKey& requester,
                   const ast::Tree& tree, zc::ArrayPtr<const ast::IdentId> prefix, bool rooted) {
  const auto path = candidate.path();
  if (matchesPath(path, tree, prefix)) return true;
  return !rooted && path.size() != 0 && candidate.crate() == requester.crate() &&
         matchesPath(path.slice(1), tree, prefix);
}

DefinitionLookup importedType(const CheckerBoundModuleView& module, zc::StringPtr name) {
  DefinitionLookup result;
  for (const auto& import : module.resolvedImports()) {
    const auto& target = import.canonicalTarget.value();
    if (import.binding.localNamespace() == identity::DefinitionNamespace::Type &&
        import.binding.localName().text() == name && target.is<binder::DefinitionBindingTarget>()) {
      result.select(target.get<binder::DefinitionBindingTarget>().definition);
    }
  }
  if (result.definition.isValid()) return result;
  ZC_IF_SOME(prelude, module.preludeSurface()) { return exportedType(module, prelude, name, true); }
  return {};
}

DefinitionLookup qualifiedType(const CheckerBoundModuleView& module,
                               const identity::ModuleKey& requester,
                               zc::ArrayPtr<const ast::IdentId> prefix, zc::StringPtr name,
                               bool rooted) {
  const auto& tree = module.tree();
  DefinitionLookup result;
  const auto consider = [&](const binder::MaterializedDependencyExportSurface& dependency,
                            bool namespaceSelected) {
    bool matches = matchesModule(dependency.moduleKey, requester, tree, prefix, rooted);
    for (const auto& alias : module.resolvedModuleAliases()) {
      if (alias.canonicalTarget != dependency.module) continue;
      namespaceSelected = true;
      matches |=
          !rooted && prefix.size() == 1 && moduleAliasName(module, alias) == tree.ident(prefix[0]);
    }
    for (const auto& import : module.resolvedImports()) {
      const auto& target = import.canonicalTarget.value();
      if (!target.is<binder::ModuleBindingTarget>() ||
          target.get<binder::ModuleBindingTarget>().module != dependency.module) {
        continue;
      }
      const bool isAlias = !rooted && prefix.size() == 1 &&
                           import.binding.localName().text() == tree.ident(prefix[0]);
      matches |= isAlias;
      namespaceSelected |= import.kind == binder::ImportBindingKind::Import &&
                           import.sourceModule == dependency.module &&
                           import.sourceRevision.digest() == dependency.surface.revision().digest();
    }
    if (!matches) return;
    const auto candidate = exportedType(module, dependency, name, namespaceSelected);
    if (candidate.definition.isValid()) result.select(candidate.definition);
    result.ambiguous |= candidate.ambiguous;
  };
  for (const auto& dependency : module.dependencySurfaces()) { consider(dependency, false); }
  ZC_IF_SOME(prelude, module.preludeSurface()) { consider(prelude, true); }
  return result;
}

struct AliasArguments;

struct AliasVisit final {
  identity::DefId definition;
  zc::Maybe<const AliasVisit&> previous;
};

struct TypeUse final {
  const CheckerBoundModuleView& module;
  ast::NodeId syntax;
  zc::Maybe<const AliasArguments&> arguments;
  zc::Maybe<const AliasVisit&> activeAliases;
  size_t visibleParameters = 0;
};

struct AliasArguments final {
  zc::ArrayPtr<const ast::NodeId> parameters;
  zc::ArrayPtr<const ast::NodeId> explicitArguments;
  const TypeUse& caller;
};

}  // namespace

struct HeritageParentResolver::Impl final {
  explicit Impl(const CheckerIdentityAuthority& identities) : identities(identities) {}

  DefinitionLookup lookup(const CheckerBoundModuleView& module, ast::NodeId node,
                          const TypePath& path) {
    const auto moduleId = module.module();
    const auto& localIndex = indices.findOrCreate(moduleId, [&] {
      return decltype(indices)::Entry{moduleId, LocalTypeIndex(module.bindings())};
    });
    const auto& tree = module.tree();
    const auto name = tree.ident(path.segments.back());
    if (path.segments.size() == 1) {
      if (path.rooted) return {};
      ZC_IF_SOME(bound, localIndex.bindings.find(node.value)) { return bound; }
      const auto local = localIndex.find(name);
      if (local.definition.isValid()) return local;
      return importedType(module, name);
    }
    ZC_IF_SOME(requester, identities.module(moduleId)) {
      const auto prefix = path.segments.first(path.segments.size() - 1);
      if (matchesModule(requester.key(), requester.key(), tree, prefix, path.rooted)) {
        return localIndex.find(name);
      }
      return qualifiedType(module, requester.key(), prefix, name, path.rooted);
    }
    return {};
  }

  zc::Maybe<HeritageParentResolution> resolveHead(
      const TypeUse& use, zc::ArrayPtr<const ast::NodeId> declarationParameters,
      identity::DefId writtenDefinition, identity::ModuleId requester) {
    const auto& tree = use.module.tree();
    if (!tree.contains(use.syntax)) return zc::none;
    const auto& syntax = tree.node(use.syntax);
    if (syntax.kind == ast::SyntaxKind::DynTypeExpr) {
      return HeritageParentResolution{
          RejectedHeritageParent{SignatureSourceDiagnostic::DynTypeNotAllowedAsBound, {}}};
    }
    if (syntax.kind != ast::SyntaxKind::NamedTypeExpr) {
      const auto diagnostic = writtenDefinition.isValid()
                                  ? SignatureSourceDiagnostic::HeritageParentNotInterface
                                  : SignatureSourceDiagnostic::HeritageParentNotFound;
      return HeritageParentResolution{RejectedHeritageParent{diagnostic, writtenDefinition}};
    }

    const ast::NodeId pathNode(syntax.payload.words[ast::kNamedTypeExprPathWord]);
    const auto parsedPath = typePath(tree, pathNode);
    if (parsedPath == zc::none) return zc::none;
    const auto& path = ZC_ASSERT_NONNULL(parsedPath);
    const ast::NodeList argumentList{syntax.payload.words[ast::kNamedTypeExprArgsFirstWord],
                                     syntax.payload.words[ast::kNamedTypeExprArgsSizeWord]};
    if (!tree.contains(argumentList)) return zc::none;
    const auto arguments = tree.list(argumentList);
    if (!path.rooted && path.segments.size() == 1) {
      const auto name = tree.ident(path.segments[0]);
      ZC_IF_SOME(alias, use.arguments) {
        ZC_IF_SOME(index,
                   parameterIndex(tree, alias.parameters.first(use.visibleParameters), name)) {
          if (index < alias.explicitArguments.size()) {
            const auto& caller = alias.caller;
            return resolveHead(
                TypeUse{caller.module, alias.explicitArguments[index], caller.arguments,
                        caller.activeAliases, caller.visibleParameters},
                declarationParameters, writtenDefinition, requester);
          }
          const auto& parameter = tree.node(alias.parameters[index]);
          const ast::NodeId fallback(parameter.payload.words[ast::kGenericTypeParamDefaultTyWord]);
          return resolveHead(TypeUse{use.module, fallback, alias, use.activeAliases, index},
                             declarationParameters, writtenDefinition, requester);
        }
      } else {
        if (use.module.module() == requester &&
            parameterIndex(tree, declarationParameters, name) != zc::none) {
          const auto diagnostic = writtenDefinition.isValid()
                                      ? SignatureSourceDiagnostic::HeritageParentNotInterface
                                      : SignatureSourceDiagnostic::HeritageParentIsTypeParameter;
          return HeritageParentResolution{RejectedHeritageParent{diagnostic, writtenDefinition}};
        }
      }
    }
    const auto selected = lookup(use.module, pathNode, path);
    if (selected.ambiguous || !selected.definition.isValid()) {
      if (writtenDefinition.isValid() && use.module.module() == requester) {
        return HeritageParentResolution{RejectedHeritageParent{
            SignatureSourceDiagnostic::TypeNameUnresolved, writtenDefinition, 0, 0, use.syntax}};
      }
      return HeritageParentResolution{
          RejectedHeritageParent{SignatureSourceDiagnostic::HeritageParentNotFound, {}}};
    }
    ZC_IF_SOME(record, identities.definition(selected.definition)) {
      const auto head = writtenDefinition.isValid() ? writtenDefinition : record.handle();
      const auto kind = record.record().kind();
      if (kind != identity::DefinitionKind::Interface &&
          kind != identity::DefinitionKind::TypeAlias) {
        return HeritageParentResolution{
            RejectedHeritageParent{SignatureSourceDiagnostic::HeritageParentNotInterface, head}};
      }

      auto owner = identities.module(record.record().module());
      if (owner == zc::none) return zc::none;
      auto declarationModule = identities.boundModule(ZC_ASSERT_NONNULL(owner).handle());
      if (declarationModule == zc::none) return zc::none;
      const auto& source = ZC_ASSERT_NONNULL(declarationModule);
      const auto& sourceTree = source.tree();
      auto definition = materializedDefinition(source.definitions(), record.handle());
      if (definition == zc::none || !sourceTree.contains(ZC_ASSERT_NONNULL(definition).node)) {
        return zc::none;
      }
      const auto& declaration = sourceTree.node(ZC_ASSERT_NONNULL(definition).node);
      const auto arityWord = kind == identity::DefinitionKind::Interface
                                 ? ast::kInterfaceDeclTypeParamsIdWord
                                 : ast::kAliasDeclTypeParamsIdWord;
      auto parsedParameters =
          typeParameters(sourceTree, ast::NodeId(declaration.payload.words[arityWord]));
      if (parsedParameters == zc::none) return zc::none;
      const auto parameters = ZC_ASSERT_NONNULL(parsedParameters);
      size_t required = 0;
      for (size_t index = 0; index < parameters.size(); ++index) {
        const auto& parameter = sourceTree.node(parameters[index]);
        const ast::NodeId fallback(parameter.payload.words[ast::kGenericTypeParamDefaultTyWord]);
        if (!fallback) required = index + 1;
      }
      if (arguments.size() < required || arguments.size() > parameters.size()) {
        return HeritageParentResolution{RejectedHeritageParent{
            SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch, head,
            arguments.size() < required ? required : parameters.size(), arguments.size()}};
      }
      if (kind == identity::DefinitionKind::Interface) {
        return HeritageParentResolution{ResolvedHeritageParent{head, record.handle()}};
      }
      auto active = use.activeAliases;
      while (active != zc::none) {
        const auto& visit = ZC_ASSERT_NONNULL(active);
        if (visit.definition == record.handle()) {
          return HeritageParentResolution{
              RejectedHeritageParent{SignatureSourceDiagnostic::RecursiveTypeAliasCycle, head}};
        }
        active = visit.previous;
      }
      const AliasVisit visit{record.handle(), use.activeAliases};
      const AliasArguments alias{parameters, arguments, use};
      const ast::NodeId target(declaration.payload.words[ast::kAliasDeclTargetWord]);
      return resolveHead(TypeUse{source, target, alias, visit, parameters.size()},
                         declarationParameters, head, requester);
    }
    return zc::none;
  }

  const CheckerIdentityAuthority& identities;
  zc::HashMap<identity::ModuleId, LocalTypeIndex> indices;
};

HeritageParentResolver::HeritageParentResolver(const CheckerIdentityAuthority& identities)
    : impl(zc::heap<Impl>(identities)) {}

HeritageParentResolver::~HeritageParentResolver() noexcept(false) = default;

zc::Maybe<HeritageParentResolution> HeritageParentResolver::resolve(
    const CheckerBoundModuleView& module, ast::NodeId declaration, ast::NodeId parent) {
  const auto& tree = module.tree();
  if (!tree.contains(declaration) ||
      tree.node(declaration).kind != ast::SyntaxKind::InterfaceDecl) {
    return zc::none;
  }
  const auto& words = tree.node(declaration).payload.words;
  auto parameters = typeParameters(tree, ast::NodeId(words[ast::kInterfaceDeclTypeParamsIdWord]));
  if (parameters == zc::none) return zc::none;
  return impl->resolveHead(TypeUse{module, parent, zc::none, zc::none},
                           ZC_ASSERT_NONNULL(parameters), {}, module.module());
}

}  // namespace detail

namespace {

using detail::buildReject;
using detail::checkerInvariant;
using detail::HeritageParentResolver;
using detail::RejectedHeritageParent;
using detail::ResolvedHeritageParent;
using detail::signatureSourceFailure;

bool appendHeritageFailure(ValidatedInterfaceHeritage& output, const CheckerBoundModuleView& module,
                           ast::NodeId declaration, ast::NodeId parent,
                           const RejectedHeritageParent& rejection) {
  const auto primary = rejection.argument ? rejection.argument : parent;
  const auto emit = [&](zc::Maybe<SignatureSourceFailureRef> failure, auto... arguments) {
    if (failure == zc::none) return false;
    auto& value = ZC_ASSERT_NONNULL(failure);
    (value.arguments.add(SignatureSourceArgument(zc::mv(arguments))), ...);
    output.failures.add(zc::mv(value));
    return true;
  };
  switch (rejection.diagnostic) {
    case SignatureSourceDiagnostic::HeritageParentNotFound:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentNotFound, module,
                                         declaration, primary));
    case SignatureSourceDiagnostic::HeritageParentNotInterface:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentNotInterface,
                                         module, declaration, primary),
                  SignatureDefinitionDisplayArg{rejection.writtenDefinition});
    case SignatureSourceDiagnostic::HeritageDuplicateParent:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::HeritageDuplicateParent, module,
                                         declaration, primary),
                  SignatureDefinitionDisplayArg{rejection.writtenDefinition});
    case SignatureSourceDiagnostic::HeritageParentIsTypeParameter:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::HeritageParentIsTypeParameter,
                                         module, declaration, primary));
    case SignatureSourceDiagnostic::HeritageCycle:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::HeritageCycle, module,
                                         declaration, primary));
    case SignatureSourceDiagnostic::DynTypeNotAllowedAsBound:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
                                         module, declaration, primary));
    case SignatureSourceDiagnostic::RecursiveTypeAliasCycle:
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::RecursiveTypeAliasCycle, module,
                                         declaration, primary));
    case SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch:
      return emit(
          signatureSourceFailure(SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch,
                                 module, declaration, primary),
          SignatureCountDisplayArg{rejection.expected}, SignatureCountDisplayArg{rejection.actual});
    case SignatureSourceDiagnostic::TypeNameUnresolved: {
      const auto& tree = module.tree();
      const ast::NodeId path(tree.node(primary).payload.words[ast::kNamedTypeExprPathWord]);
      auto parsed = detail::typePath(tree, path);
      if (parsed == zc::none) return false;
      auto name = identity::SemanticIdentifier::fromSource(
          tree.ident(ZC_ASSERT_NONNULL(parsed).segments[0]));
      if (name == zc::none) return false;
      return emit(signatureSourceFailure(SignatureSourceDiagnostic::TypeNameUnresolved, module,
                                         declaration, primary),
                  SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(name))});
    }
    default:
      return false;
  }
}

struct InterfaceHeritage final {
  ast::NodeId declaration;
  zc::Vector<identity::DefId> parents;
};

struct HeritageCycleFrame final {
  size_t index;
  size_t nextParent = 0;
};

bool validateHeritageCycles(ValidatedInterfaceHeritage& output,
                            const CheckerBoundModuleView& module,
                            zc::ArrayPtr<const InterfaceHeritage> interfaces,
                            const zc::HashMap<identity::DefId, size_t>& localIndices) {
  enum class Visit : uint8_t { Unvisited, Active, Complete };
  zc::Vector<Visit> visits(interfaces.size());
  zc::Vector<bool> reported(interfaces.size());
  for (size_t index = 0; index < interfaces.size(); ++index) {
    visits.add(Visit::Unvisited);
    reported.add(false);
  }
  zc::Vector<HeritageCycleFrame> stack;
  for (size_t root = 0; root < interfaces.size(); ++root) {
    if (visits[root] != Visit::Unvisited) continue;
    visits[root] = Visit::Active;
    stack.add(HeritageCycleFrame{root});
    while (!stack.empty()) {
      auto& frame = stack.back();
      const auto& interface = interfaces[frame.index];
      if (frame.nextParent == interface.parents.size()) {
        visits[frame.index] = Visit::Complete;
        stack.removeLast();
        continue;
      }
      // Imported parents are taken from the dependency graph. Only the
      // current module contributes edges to the local inheritance cycle check.
      auto child = localIndices.find(interface.parents[frame.nextParent++]);
      if (child == zc::none) continue;
      const auto next = ZC_ASSERT_NONNULL(child);
      if (visits[next] == Visit::Active && !reported[frame.index]) {
        if (!appendHeritageFailure(output, module, interface.declaration, interface.declaration,
                                   {SignatureSourceDiagnostic::HeritageCycle, {}})) {
          return false;
        }
        output.failedDeclarations.add(interface.declaration);
        reported[frame.index] = true;
      }
      if (visits[next] == Visit::Unvisited) {
        visits[next] = Visit::Active;
        stack.add(HeritageCycleFrame{next});
      }
    }
  }
  return true;
}

}  // namespace

zc::OneOf<ValidatedInterfaceHeritage, SignatureFactsInvariantRejected>
InterfaceHeritageValidator::validate(const CheckerBoundModuleView& boundModule,
                                     const CheckerIdentityAuthority& identities) {
  const auto& tree = boundModule.tree();
  HeritageParentResolver resolver(identities);
  ValidatedInterfaceHeritage result;
  zc::Vector<InterfaceHeritage> interfaces;
  zc::HashMap<identity::DefId, size_t> localIndices;
  const auto invalid = [&](ast::NodeId node) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InvalidFact, boundModule.module(), node.value));
  };

  for (const auto& definition : boundModule.definitions().definitions()) {
    if (definition.record.kind() != identity::DefinitionKind::Interface) continue;
    if (!tree.contains(definition.node) ||
        tree.node(definition.node).kind != ast::SyntaxKind::InterfaceDecl ||
        localIndices.find(definition.definition) != zc::none) {
      return invalid(definition.node);
    }
    localIndices.insert(definition.definition, interfaces.size());
    InterfaceHeritage interface{definition.node, {}};
    const ast::NodeId clause(
        tree.node(definition.node).payload.words[ast::kInterfaceDeclIfacesIdWord]);
    if (clause) {
      if (!tree.contains(clause) || tree.node(clause).kind != ast::SyntaxKind::ImplIfaceList) {
        return invalid(clause);
      }
      const auto& words = tree.node(clause).payload.words;
      const ast::NodeList parents{words[ast::kImplIfaceListIfacesFirstWord],
                                  words[ast::kImplIfaceListIfacesSizeWord]};
      if (!tree.contains(parents)) return invalid(clause);
      const auto failuresBefore = result.failures.size();
      zc::HashSet<identity::DefId> seen;
      for (const auto parent : tree.list(parents)) {
        auto resolution = resolver.resolve(boundModule, definition.node, parent);
        if (resolution == zc::none) return invalid(parent);
        const auto& resolved = ZC_ASSERT_NONNULL(resolution);
        if (resolved.is<RejectedHeritageParent>()) {
          if (!appendHeritageFailure(result, boundModule, definition.node, parent,
                                     resolved.get<RejectedHeritageParent>())) {
            return invalid(parent);
          }
          continue;
        }
        const auto& value = resolved.get<ResolvedHeritageParent>();
        if (seen.contains(value.interface)) {
          if (!appendHeritageFailure(
                  result, boundModule, definition.node, parent,
                  {SignatureSourceDiagnostic::HeritageDuplicateParent, value.interface})) {
            return invalid(parent);
          }
          continue;
        }
        seen.insert(value.interface);
        result.writtenParents.insert(parent.value, value.writtenDefinition);
        interface.parents.add(value.interface);
      }
      if (failuresBefore != result.failures.size()) result.failedDeclarations.add(definition.node);
    }
    interfaces.add(zc::mv(interface));
  }

  if (!validateHeritageCycles(result, boundModule, interfaces.asPtr(), localIndices)) {
    return invalid(tree.root());
  }
  return result;
}

}  // namespace zomlang::compiler::checker::signature
