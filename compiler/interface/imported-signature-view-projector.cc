// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/interface/imported-signature-view-projector.h"

#include "compiler/binder/metadata/binding-metadata.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-identity-authority.h"

namespace zomlang::compiler::interface {
namespace {

using checker::cross_module::ImportedDefinitionBindingSelection;
using checker::cross_module::ImportedModuleTargetSelection;
using checker::cross_module::SignatureViewOrigin;

bool sameName(const binder::BindingNameKey& left, const binder::BindingNameKey& right) {
  return left.nameSpace() == right.nameSpace() && left.name() == right.name();
}

zc::Maybe<binder::Namespace> bindingNamespace(identity::DefinitionNamespace value) {
  switch (value) {
    case identity::DefinitionNamespace::Value:
      return binder::Namespace::Value;
    case identity::DefinitionNamespace::Type:
      return binder::Namespace::Type;
    case identity::DefinitionNamespace::Module:
      return binder::Namespace::Module;
  }
  ZC_UNREACHABLE
}

zc::Maybe<binder::BindingNameKey> importName(const identity::ImportBindingKey& binding,
                                             bool local) {
  auto nameSpace = bindingNamespace(local ? binding.localNamespace() : binding.sourceNamespace());
  if (nameSpace == zc::none) { return zc::none; }
  return binder::BindingNameKey::from(
      ZC_ASSERT_NONNULL(nameSpace),
      local ? binding.localName().clone() : binding.sourceName().clone());
}

}  // namespace

namespace detail {

bool isDirectModuleImport(const binder::ImportBindingFact& import,
                          const binder::VerifiedExportSurface& source) {
  const auto& target = import.canonicalTarget.value();
  return import.kind == binder::ImportBindingKind::Import &&
         import.sourceModule == source.sourceModule() &&
         import.sourceRevision.digest() == source.revision().digest() &&
         target.is<binder::ModuleBindingTarget>() &&
         target.get<binder::ModuleBindingTarget>().module == source.sourceModule();
}

bool importsConfiguredPrelude(const ownership::AdmittedBoundModule& requester,
                              const binder::VerifiedExportSurface& source) {
  ZC_IF_SOME(prelude, requester.preludeSurface()) {
    return prelude.module == source.sourceModule() &&
           prelude.surface.revision().digest() == source.revision().digest();
  }
  return false;
}

zc::Maybe<binder::BindingNameKey> moduleAliasName(const checker::CheckerBoundModuleView& requester,
                                                  const binder::ModuleAliasBindingFact& alias) {
  const auto& tree = requester.tree();
  if (!tree.contains(alias.node)) { return zc::none; }
  const auto& syntax = tree.node(alias.node);
  if (syntax.kind != ast::SyntaxKind::ModuleDeclaration ||
      static_cast<ast::ModuleDeclarationForm>(
          syntax.payload.words[ast::kModuleDeclarationFormWord]) !=
          ast::ModuleDeclarationForm::Alias) {
    return zc::none;
  }
  const ast::IdentId identifier(syntax.payload.words[ast::kModuleDeclarationDeclaredNameWord]);
  if (!identifier) { return zc::none; }
  auto name = identity::DeclaredDefinitionName::fromCanonical(tree.ident(identifier));
  if (name == zc::none) { return zc::none; }
  return binder::BindingNameKey::from(binder::Namespace::Module, zc::mv(ZC_ASSERT_NONNULL(name)));
}

}  // namespace detail

namespace {

zc::Maybe<binder::BindingTarget> signatureRootBinding(const ExportedBinding& binding) {
  if (!checker::module_interface::isSignatureRootBinding(binding.bindingIdentity) ||
      !binding.target.variant().is<DefinitionTypeEnrichedTarget>()) {
    return zc::none;
  }
  return binding.bindingIdentity.clone();
}

zc::Maybe<identity::DefId> canonicalDefinition(const ExportedBinding& binding) {
  if (!binding.target.variant().is<DefinitionTypeEnrichedTarget>()) { return zc::none; }
  return binding.target.variant().get<DefinitionTypeEnrichedTarget>().definition;
}

bool hasDefinitionSelection(zc::ArrayPtr<const ImportedDefinitionBindingSelection> selections,
                            const binder::BindingTarget& requesterBinding) {
  for (const auto& selection : selections) {
    if (checker::module_interface::sameSignatureRootBinding(selection.requesterBinding,
                                                            requesterBinding)) {
      return true;
    }
  }
  return false;
}

bool hasTargetSelection(zc::ArrayPtr<const ImportedModuleTargetSelection> selections,
                        const binder::BindingNameKey& requesterName) {
  for (const auto& selection : selections) {
    if (sameName(selection.requesterName, requesterName)) return true;
  }
  return false;
}

zc::Maybe<const ExportedBinding&> exactDefinitionExport(
    const VerifiedModuleInterface& source, identity::DefId canonical,
    zc::Maybe<const binder::BindingNameKey&> requestedName) {
  zc::Maybe<const ExportedBinding&> selected;
  for (const auto& binding : source.exportedBindings()) {
    auto definition = canonicalDefinition(binding);
    if (definition == zc::none) continue;
    ZC_IF_SOME(value, definition) {
      if (value != canonical) continue;
    }
    ZC_IF_SOME(name, requestedName) {
      if (!sameName(binding.name, name)) continue;
    }
    if (selected != zc::none) { return zc::none; }
    selected = binding;
  }
  return selected;
}

zc::Maybe<const ExportedBinding&> exactModuleExport(
    const VerifiedModuleInterface& source, identity::ModuleId canonical,
    zc::Maybe<const binder::BindingNameKey&> requestedName) {
  zc::Maybe<const ExportedBinding&> selected;
  for (const auto& binding : source.exportedBindings()) {
    const auto& target = binding.target.variant();
    if (!target.is<ModuleTypeEnrichedTarget>() ||
        target.get<ModuleTypeEnrichedTarget>().module != canonical) {
      continue;
    }
    ZC_IF_SOME(name, requestedName) {
      if (!sameName(binding.name, name)) continue;
    }
    if (selected != zc::none) { return zc::none; }
    selected = binding;
  }
  return selected;
}

void retainStrongest(SignatureViewOrigin candidate, SignatureViewOrigin& current, bool& hasOrigin) {
  if (!hasOrigin || static_cast<uint8_t>(candidate) < static_cast<uint8_t>(current)) {
    current = candidate;
    hasOrigin = true;
  }
}

}  // namespace

zc::Maybe<checker::cross_module::ImportedSignatureView> ImportedSignatureViewProjector::build(
    const ownership::AdmittedBoundModule& requester,
    zc::ArrayPtr<const VerifiedInterfaceSource> dependencyInterfaces,
    const type::SemanticTypeStore& semanticTypes,
    const checker::CheckerIdentityAuthority& identities) {
  if (requester.semanticContext() != identities.semanticContext() ||
      requester.semanticContext() != semanticTypes.context()) {
    return zc::none;
  }

  zc::Vector<checker::cross_module::ImportedSignatureModule> modules;
  for (const auto& interfaceSource : dependencyInterfaces) {
    const auto& source = interfaceSource.interface;
    if (source.module() == requester.module() ||
        source.semanticContext() != requester.semanticContext()) {
      return zc::none;
    }

    zc::Vector<ImportedDefinitionBindingSelection> definitions;
    zc::Vector<ImportedModuleTargetSelection> moduleTargets;
    SignatureViewOrigin origin = SignatureViewOrigin::Prelude;
    bool hasOrigin = false;
    bool importsModuleNamespace = false;

    const auto selectExportedDefinitions = [&](SignatureViewOrigin authorization, bool typesOnly) {
      for (const auto& binding : source.exportedBindings()) {
        if (typesOnly && binding.name.nameSpace() != binder::Namespace::Type) continue;
        ZC_IF_SOME(value, signatureRootBinding(binding)) {
          if (!hasDefinitionSelection(definitions.asPtr(), value)) {
            definitions.add(
                ImportedDefinitionBindingSelection{value.clone(), zc::mv(value), authorization});
          }
        }
      }
    };

    for (const auto& import : requester.resolvedImports()) {
      if (import.sourceModule != source.module() ||
          import.sourceRevision.digest() != source.bindingSurface().revision().digest()) {
        continue;
      }
      const auto& target = import.canonicalTarget.value();
      auto requestedName = importName(import.binding, false);
      auto localName = importName(import.binding, true);
      if (requestedName == zc::none || localName == zc::none) { return zc::none; }
      if (target.is<binder::DefinitionBindingTarget>()) {
        auto exported =
            exactDefinitionExport(source, target.get<binder::DefinitionBindingTarget>().definition,
                                  ZC_ASSERT_NONNULL(requestedName));
        if (exported == zc::none) { return zc::none; }
        ZC_IF_SOME(binding, exported) {
          auto sourceBinding = signatureRootBinding(binding);
          if (sourceBinding == zc::none) { return zc::none; }
          ZC_IF_SOME(value, sourceBinding) {
            auto requesterBinding = binder::BindingTarget::semanticImport(import.binding.clone());
            if (hasDefinitionSelection(definitions.asPtr(), requesterBinding)) { return zc::none; }
            definitions.add(ImportedDefinitionBindingSelection{
                zc::mv(requesterBinding), value.clone(), SignatureViewOrigin::ExplicitImport});
          }
        }
      } else {
        const auto targetModule = target.get<binder::ModuleBindingTarget>().module;
        if (hasTargetSelection(moduleTargets.asPtr(), ZC_ASSERT_NONNULL(localName))) {
          return zc::none;
        }
        if (targetModule == source.module()) {
          moduleTargets.add(ImportedModuleTargetSelection{ZC_ASSERT_NONNULL(localName).clone(),
                                                          ZC_ASSERT_NONNULL(localName).clone(),
                                                          SignatureViewOrigin::ExplicitImport});
          importsModuleNamespace |= detail::isDirectModuleImport(import, source.bindingSurface());
        } else {
          auto exported = exactModuleExport(source, targetModule, ZC_ASSERT_NONNULL(requestedName));
          if (exported == zc::none) { return zc::none; }
          ZC_IF_SOME(binding, exported) {
            moduleTargets.add(ImportedModuleTargetSelection{ZC_ASSERT_NONNULL(localName).clone(),
                                                            binding.name.clone(),
                                                            SignatureViewOrigin::ExplicitImport});
          }
        }
      }
      retainStrongest(SignatureViewOrigin::ExplicitImport, origin, hasOrigin);
    }

    for (const auto& alias : requester.resolvedModuleAliases()) {
      if (alias.canonicalTarget != source.module()) { continue; }
      auto localName = detail::moduleAliasName(requester, alias);
      if (localName == zc::none ||
          hasTargetSelection(moduleTargets.asPtr(), ZC_ASSERT_NONNULL(localName))) {
        return zc::none;
      }
      moduleTargets.add(ImportedModuleTargetSelection{ZC_ASSERT_NONNULL(localName).clone(),
                                                      ZC_ASSERT_NONNULL(localName).clone(),
                                                      SignatureViewOrigin::NamespaceImport});
      selectExportedDefinitions(SignatureViewOrigin::NamespaceImport, false);
      retainStrongest(SignatureViewOrigin::NamespaceImport, origin, hasOrigin);
    }

    if (importsModuleNamespace) {
      selectExportedDefinitions(SignatureViewOrigin::NamespaceImport, true);
    }
    if (detail::importsConfiguredPrelude(requester, source.bindingSurface())) {
      selectExportedDefinitions(SignatureViewOrigin::Prelude, true);
      retainStrongest(SignatureViewOrigin::Prelude, origin, hasOrigin);
    }

    if (!hasOrigin) { continue; }
    auto projected = source.projectImportedSignatures(
        requester, origin, definitions.asPtr(), moduleTargets.asPtr(), semanticTypes, identities);
    if (projected == zc::none) { return zc::none; }
    ZC_IF_SOME(module, projected) {
      // The module record already includes the interface revision that seals these heads.
      module.retainProjectionImplHeads(source.coherenceImplHeads());
      modules.add(zc::mv(module));
    }
  }

  return checker::cross_module::ImportedSignatureViewBuilder::build(
      requester.semanticContext(), requester.semanticFingerprint(), requester.module(),
      zc::mv(modules), identities);
}

}  // namespace zomlang::compiler::interface
