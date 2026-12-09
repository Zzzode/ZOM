// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-module.h"

#include <cstdint>

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-verify.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/encoding.h"

namespace zomlang::compiler::hir {
using namespace detail;
namespace {

void append(zc::Vector<char>& output, zc::StringPtr text) { output.addAll(text); }

void appendDigest(zc::Vector<char>& output, const identity::Sha256Digest& digest) {
  append(output, zc::encodeHex(digest.bytes()));
}

void appendInterfaceRevision(zc::Vector<char>& output,
                             const checker::module_interface::ImportedInterfaceRevision& revision) {
  append(output, "user:"_zc);
  appendDigest(output, revision.variant().value.digest());
}

}  // namespace

HirVisibility HirVisibility::module(identity::ModuleId module) noexcept {
  return HirVisibility(ModuleHirVisibility{module});
}

HirVisibility HirVisibility::external() noexcept { return HirVisibility(ExternalHirVisibility{}); }

HirVisibility HirVisibility::clone() const noexcept {
  if (value.is<ModuleHirVisibility>()) { return module(value.get<ModuleHirVisibility>().module); }
  return external();
}

HirVisibilityKind HirVisibility::kind() const noexcept {
  return value.is<ModuleHirVisibility>() ? HirVisibilityKind::Module : HirVisibilityKind::External;
}

zc::Maybe<identity::ModuleId> HirVisibility::visibleModule() const noexcept {
  if (!value.is<ModuleHirVisibility>()) return zc::none;
  return value.get<ModuleHirVisibility>().module;
}

struct VerifiedHirModule::Impl final {
  Impl(VerifiedCheckedModule&& admittedCheckedModule, ownership::AdmittedBoundModule&& boundModule,
       checker::CheckerIdentityAuthority&& identities,
       const checker::checked::CheckedFactsRepository& checkedRepository,
       interface::borrow_evidence::BorrowEvidenceRepositoryCapability&& borrowEvidenceCapability,
       const type::SemanticTypeStore& semanticTypes, HirNodeTable&& nodes,
       ir::SourceFileTable&& sourceFiles) noexcept
      : admittedCheckedModule(zc::mv(admittedCheckedModule)),
        boundModule(zc::mv(boundModule)),
        identities(zc::mv(identities)),
        semanticContext(this->admittedCheckedModule.semanticContext()),
        contextFingerprint(this->admittedCheckedModule.contextFingerprint().clone()),
        compilationUnit(this->admittedCheckedModule.compilationUnit()),
        crate(this->admittedCheckedModule.crate()),
        module(this->admittedCheckedModule.module()),
        sourceContentDigest(this->admittedCheckedModule.sourceContentDigest()),
        parsedModuleReceipt(this->admittedCheckedModule.parsedModuleReceipt().digest()),
        checkedFactsRevision(this->admittedCheckedModule.checkedFactsRevision()),
        dispatchFactsRevision(this->admittedCheckedModule.dispatchFactsRevision()),
        borrowEvidenceRevision(this->admittedCheckedModule.borrowEvidenceRevision()),
        ownInterface(
            ModuleInterfaceLineage{this->admittedCheckedModule.ownInterface().module,
                                   this->admittedCheckedModule.ownInterface().revision.clone()}),
        checkedRepository(checkedRepository),
        borrowEvidenceCapability(zc::mv(borrowEvidenceCapability)),
        semanticTypes(semanticTypes),
        nodes(zc::mv(nodes)),
        sourceFileTable(zc::mv(sourceFiles)) {
    for (const auto& interface : this->admittedCheckedModule.visibleImportedInterfaces()) {
      visibleImportedInterfaces.add(
          ModuleInterfaceLineage{interface.module, interface.revision.clone()});
    }
  }

  VerifiedCheckedModule admittedCheckedModule;
  ownership::AdmittedBoundModule boundModule;
  checker::CheckerIdentityAuthority identities;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::CompilationUnitId compilationUnit;
  identity::CrateId crate;
  identity::ModuleId module;
  identity::Sha256Digest sourceContentDigest;
  identity::Sha256Digest parsedModuleReceipt;
  checker::checked::CheckedFactsRevision checkedFactsRevision;
  checker::dispatch::DispatchFactsRevision dispatchFactsRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  ModuleInterfaceLineage ownInterface;
  zc::Vector<ModuleInterfaceLineage> visibleImportedInterfaces;
  const checker::checked::CheckedFactsRepository& checkedRepository;
  interface::borrow_evidence::BorrowEvidenceRepositoryCapability borrowEvidenceCapability;
  const type::SemanticTypeStore& semanticTypes;
  HirNodeTable nodes;
  ir::SourceFileTable sourceFileTable;
};

VerifiedHirModule::VerifiedHirModule(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedHirModule::~VerifiedHirModule() noexcept(false) = default;
VerifiedHirModule::VerifiedHirModule(VerifiedHirModule&&) noexcept = default;
VerifiedHirModule& VerifiedHirModule::operator=(VerifiedHirModule&&) noexcept = default;

const ir::SourceFileTable& VerifiedHirModule::sourceFiles() const noexcept {
  return impl->sourceFileTable;
}

identity::SemanticContextBrand VerifiedHirModule::semanticContext() const noexcept {
  return impl->semanticContext;
}

const identity::ContextFingerprint& VerifiedHirModule::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}

identity::CompilationUnitId VerifiedHirModule::compilationUnit() const noexcept {
  return impl->compilationUnit;
}
identity::CrateId VerifiedHirModule::crate() const noexcept { return impl->crate; }
identity::ModuleId VerifiedHirModule::module() const noexcept { return impl->module; }

const identity::Sha256Digest& VerifiedHirModule::sourceContentDigest() const noexcept {
  return impl->sourceContentDigest;
}

const identity::Sha256Digest& VerifiedHirModule::parsedModuleReceiptDigest() const noexcept {
  return impl->parsedModuleReceipt;
}

const checker::checked::CheckedFactsRevision& VerifiedHirModule::checkedFactsRevision()
    const noexcept {
  return impl->checkedFactsRevision;
}

const checker::dispatch::DispatchFactsRevision& VerifiedHirModule::dispatchFactsRevision()
    const noexcept {
  return impl->dispatchFactsRevision;
}

const interface::borrow_evidence::BorrowEvidenceRevision&
VerifiedHirModule::borrowEvidenceRevision() const noexcept {
  return impl->borrowEvidenceRevision;
}

const ModuleInterfaceLineage& VerifiedHirModule::ownInterface() const noexcept {
  return impl->ownInterface;
}

zc::ArrayPtr<const ModuleInterfaceLineage> VerifiedHirModule::visibleImportedInterfaces()
    const noexcept {
  return impl->visibleImportedInterfaces.asPtr();
}

ownership::AdmittedBoundModule VerifiedHirModule::retainAdmittedBoundModule() const {
  return impl->boundModule.retain();
}

checker::CheckerIdentityAuthority VerifiedHirModule::retainIdentityAuthority() const {
  return impl->identities.clone();
}

const checker::checked::CheckedEvidenceLease& VerifiedHirModule::checkedEvidenceLease()
    const noexcept {
  return impl->admittedCheckedModule.checkedEvidenceLease();
}

const interface::borrow_evidence::VerifiedBorrowEvidenceLease&
VerifiedHirModule::borrowEvidenceLease() const noexcept {
  return impl->admittedCheckedModule.borrowEvidenceLease();
}

const VerifiedCheckedModule& VerifiedHirModule::admittedCheckedModule() const noexcept {
  return impl->admittedCheckedModule;
}

interface::borrow_evidence::BorrowEvidenceRepositoryCapability
VerifiedHirModule::borrowEvidenceCapability() const noexcept {
  return impl->borrowEvidenceCapability.clone();
}

const type::SemanticTypeStore& VerifiedHirModule::semanticTypes() const noexcept {
  return impl->semanticTypes;
}

zc::Maybe<HirNodeKind> VerifiedHirModule::lookupHirNodeKind(HirNodeId node) const noexcept {
  ZC_IF_SOME(slot, impl->nodes.entry(node)) { return slot.kind; }
  return zc::none;
}

#define ZOM_HIR_NODE(kind, record, accessor)                                            \
  zc::ArrayPtr<const record> VerifiedHirModule::accessor() const noexcept {             \
    return impl->nodes.accessor();                                                      \
  }                                                                                     \
  zc::Maybe<const record&> VerifiedHirModule::accessor(HirNodeId node) const noexcept { \
    return impl->nodes.accessor(node);                                                  \
  }
#include "compiler/hir/hir-node-records.def"
#undef ZOM_HIR_NODE

zc::Maybe<zc::String> VerifiedHirModule::dump() const {
  auto moduleKey = impl->identities.module(impl->module);
  const auto& checkedLease = impl->admittedCheckedModule.checkedEvidenceLease();
  const auto& borrowLease = impl->admittedCheckedModule.borrowEvidenceLease();
  const auto borrowCapability = borrowEvidenceCapability();
  const auto borrowEvidence = borrowCapability.lookup(borrowLease);
  if (moduleKey == zc::none || impl->checkedRepository.lookup(checkedLease) == zc::none ||
      !borrowEvidence.isResolved() ||
      borrowEvidence.evidence().revision().digest() != impl->borrowEvidenceRevision.digest() ||
      borrowLease.key().revision.digest() != impl->borrowEvidenceRevision.digest()) {
    return zc::none;
  }
  zc::Vector<char> output;
  append(output, "zom.hir\nmodule "_zc);
  ZC_IF_SOME(key, moduleKey) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
  append(output, "\ncontext "_zc);
  appendDigest(output, impl->contextFingerprint.digest());
  append(output, "\nchecked "_zc);
  appendDigest(output, impl->checkedFactsRevision.digest());
  append(output, "\nsource "_zc);
  appendDigest(output, impl->sourceContentDigest);
  append(output, "\nparsed "_zc);
  appendDigest(output, impl->parsedModuleReceipt);
  append(output, "\ndispatch "_zc);
  appendDigest(output, impl->dispatchFactsRevision.digest());
  append(output, "\nborrow-evidence "_zc);
  appendDigest(output, impl->borrowEvidenceRevision.digest());
  append(output, "\ninterface "_zc);
  appendInterfaceRevision(output, impl->ownInterface.revision);
  append(output, "\n"_zc);
  for (const auto& imported : impl->visibleImportedInterfaces) {
    auto importedModule = impl->identities.module(imported.module);
    if (importedModule == zc::none) { return zc::none; }
    append(output, "import-interface "_zc);
    ZC_IF_SOME(key, importedModule) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, " "_zc);
    appendInterfaceRevision(output, imported.revision);
    append(output, "\n"_zc);
  }

  for (const auto& declaration : declarations()) {
    auto definition = impl->identities.definition(declaration.definition);
    auto semanticType = impl->semanticTypes.get(declaration.inferredType);
    if (definition == zc::none || !semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "decl h"_zc);
    append(output, zc::str(declaration.node.ordinal()));
    append(output, " def="_zc);
    ZC_IF_SOME(key, definition) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " pattern=h"_zc);
    append(output, zc::str(declaration.pattern.ordinal()));
    append(output, " initializer=h"_zc);
    append(output, zc::str(declaration.initializer.ordinal()));
    append(output, "\n"_zc);
  }
  for (const auto& pattern : patterns()) {
    append(output, "pattern h"_zc);
    append(output, zc::str(pattern.node.ordinal()));
    append(output, " binding="_zc);
    auto definition = impl->identities.definition(pattern.binding);
    if (definition == zc::none) return zc::none;
    ZC_IF_SOME(key, definition) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, "\n"_zc);
  }
  const auto appendErasure = [&](const zc::Maybe<HirErasureRecord>& adjustment) {
    ZC_IF_SOME(erasure, adjustment) {
      const auto source = impl->semanticTypes.get(erasure.sourceType);
      const auto target = impl->semanticTypes.get(erasure.targetType);
      if (!source.is<type::SemanticTypeLookup>() || !target.is<type::SemanticTypeLookup>())
        return false;
      append(output, " erase-from="_zc);
      append(output, zc::encodeHex(source.get<type::SemanticTypeLookup>().key().bytes()));
      append(output, " erase-to="_zc);
      append(output, zc::encodeHex(target.get<type::SemanticTypeLookup>().key().bytes()));
    }
    return true;
  };
  for (const auto& function : functions()) {
    auto definition = impl->identities.definition(function.definition);
    auto resultType = impl->semanticTypes.get(function.resultType);
    if (definition == zc::none || !resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "function h"_zc);
    append(output, zc::str(function.node.ordinal()));
    append(output, " def="_zc);
    ZC_IF_SOME(key, definition) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " body=h"_zc);
    append(output, zc::str(function.body.ordinal()));
    if (!appendErasure(function.returnErasure)) return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& block : blocks()) {
    append(output, "block h"_zc);
    append(output, zc::str(block.node.ordinal()));
    for (const auto statement : block.statements) {
      append(output, " statement=h"_zc);
      append(output, zc::str(statement.ordinal()));
    }
    append(output, "\n"_zc);
  }
  const auto appendScope = [&](zc::StringPtr kind, const auto& scope) {
    append(output, kind);
    append(output, zc::str(scope.node.ordinal()));
    for (const auto statement : scope.statements) {
      append(output, " statement=h"_zc);
      append(output, zc::str(statement.ordinal()));
    }
  };
  for (const auto& scope : scopeStatements()) {
    appendScope("scope-statement h"_zc, scope);
    append(output, "\n"_zc);
  }
  for (const auto& scope : scopeExpressions()) {
    appendScope("scope-expression h"_zc, scope);
    append(output, " value=h"_zc);
    append(output, zc::str(scope.value.ordinal()));
    append(output, "\n"_zc);
  }
  for (const auto& statement : returns()) {
    append(output, "return h"_zc);
    append(output, zc::str(statement.node.ordinal()));
    append(output, " value=h"_zc);
    append(output, zc::str(statement.value.ordinal()));
    append(output, "\n"_zc);
  }
  for (const auto& expression : expressions()) {
    append(output, "literal h"_zc);
    append(output, zc::str(expression.node.ordinal()));
    append(output, " value="_zc);
    auto encoded =
        checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
            expression.value, impl->module, impl->identities, impl->semanticTypes);
    if (encoded == zc::none) return zc::none;
    ZC_IF_SOME(bytes, encoded) { append(output, zc::encodeHex(bytes.asPtr())); }
    append(output, "\n"_zc);
  }
  for (const auto& local : locals()) {
    auto semanticType = impl->semanticTypes.get(local.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local h"_zc);
    append(output, zc::str(local.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(local.local.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " initializer="_zc);
    ZC_IF_SOME(initializer, local.initializer) {
      append(output, "h"_zc);
      append(output, zc::str(initializer.ordinal()));
    } else {
      append(output, "none"_zc);
    }
    append(output, "\n"_zc);
  }
  for (const auto& reference : localReferences()) {
    auto semanticType = impl->semanticTypes.get(reference.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local-ref h"_zc);
    append(output, zc::str(reference.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(reference.local.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& reference : localIndexProjections()) {
    auto semanticType = impl->semanticTypes.get(reference.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local-index h"_zc);
    append(output, zc::str(reference.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(reference.local.ordinal()));
    append(output, " index=h"_zc);
    append(output, zc::str(reference.index.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(semanticType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& write : localWrites()) {
    auto semanticType = impl->semanticTypes.get(write.type);
    if (!semanticType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "local-write h"_zc);
    append(output, zc::str(write.node.ordinal()));
    append(output, " l"_zc);
    append(output, zc::str(write.local.ordinal()));
    append(output, " value=h"_zc);
    append(output, zc::str(write.value.ordinal()));
    append(output, " kind="_zc);
    append(output, write.kind == HirLocalWriteKind::Initialize ? "initialize"_zc : "overwrite"_zc);
    // A field write (`cell.a = 7`) carries the projected field definition; a
    // whole-local write leaves it empty. Print the field key so the dump shows
    // which projection the write initializes or overwrites.
    ZC_IF_SOME(fieldDef, write.field) {
      auto fieldDefinition = impl->identities.definition(fieldDef);
      if (fieldDefinition == zc::none) return zc::none;
      append(output, " field="_zc);
      append(output, zc::encodeHex(ZC_ASSERT_NONNULL(fieldDefinition).key().encode().asPtr()));
    }
    if (write.index.isValid()) {
      append(output, " index=h"_zc);
      append(output, zc::str(write.index.ordinal()));
    }
    if (!appendErasure(write.erasure)) return zc::none;
    append(output, "\n"_zc);
  }
  for (const auto& call : calls()) {
    auto callee = impl->identities.definition(call.callee);
    auto calleeType = impl->semanticTypes.get(call.calleeType);
    auto resultType = impl->semanticTypes.get(call.resultType);
    if (callee == zc::none || !calleeType.is<type::SemanticTypeLookup>() ||
        !resultType.is<type::SemanticTypeLookup>()) {
      return zc::none;
    }
    append(output, "call h"_zc);
    append(output, zc::str(call.node.ordinal()));
    append(output, " callee="_zc);
    ZC_IF_SOME(key, callee) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, " callee-type="_zc);
    append(output, zc::encodeHex(calleeType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " nargs="_zc);
    append(output, zc::str(call.arguments.size()));
    // Generic monomorphization evidence is rendered as a presence marker so the
    // dump text stays independent of per-session handle brands and build order.
    ZC_IF_SOME(substitution, call.substitution) {
      (void)substitution;
      append(output, " generic="_zc);
    }
    ZC_IF_SOME(witnesses, call.witnesses) {
      (void)witnesses;
      append(output, " witnessed="_zc);
    }
    for (size_t index = 0; index < call.arguments.size(); ++index) {
      const auto& argument = call.arguments[index];
      auto argumentType = impl->semanticTypes.get(argument.type);
      if (!argumentType.is<type::SemanticTypeLookup>()) return zc::none;
      append(output, " arg"_zc);
      append(output, zc::str(index));
      append(output, "-type="_zc);
      append(output, zc::encodeHex(argumentType.get<type::SemanticTypeLookup>().key().bytes()));
      // An argument is a constant or a parameter reference; encode a discriminating
      // tag so the two shapes never collide in the canonical text.
      ZC_IF_SOME(value, argument.value) {
        append(output, " arg"_zc);
        append(output, zc::str(index));
        append(output, "-const="_zc);
        auto encoded = checker::signature::SignatureFactsCanonicalCodec::
            encodeCanonicalConstValueFromAuthority(value, impl->module, impl->identities,
                                                   impl->semanticTypes);
        if (encoded == zc::none) return zc::none;
        ZC_IF_SOME(bytes, encoded) { append(output, zc::encodeHex(bytes.asPtr())); }
      }
      ZC_IF_SOME(parameter, argument.parameter) {
        append(output, " arg"_zc);
        append(output, zc::str(index));
        append(output, "-param="_zc);
        append(output, zc::encodeHex(parameter.encode().asPtr()));
      }
      ZC_IF_SOME(expression, argument.expression) {
        append(output, zc::str(" arg", index, "-expr=h", expression.ordinal()));
      }
    }
    append(output, "\n"_zc);
  }
  for (const auto& closureAddress : closureAddresses()) {
    auto closure = impl->identities.definition(closureAddress.closure);
    auto functionType = impl->semanticTypes.get(closureAddress.functionType);
    if (closure == zc::none || !functionType.is<type::SemanticTypeLookup>()) { return zc::none; }
    append(output, "closure-addr h"_zc);
    append(output, zc::str(closureAddress.node.ordinal()));
    append(output, " closure="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(closure).key().encode().asPtr()));
    append(output, " fn-type="_zc);
    append(output, zc::encodeHex(functionType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& indirectCall : indirectCalls()) {
    auto callee = impl->identities.definition(indirectCall.callee);
    auto resultType = impl->semanticTypes.get(indirectCall.resultType);
    if (callee == zc::none || !resultType.is<type::SemanticTypeLookup>()) { return zc::none; }
    append(output, "indirect-call h"_zc);
    append(output, zc::str(indirectCall.node.ordinal()));
    append(output, " function=h"_zc);
    append(output, zc::str(indirectCall.function.ordinal()));
    append(output, " callee="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(callee).key().encode().asPtr()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " nargs="_zc);
    append(output, zc::str(indirectCall.arguments.size()));
    for (size_t index = 0; index < indirectCall.arguments.size(); ++index) {
      const auto& argument = indirectCall.arguments[index];
      auto argumentType = impl->semanticTypes.get(argument.type);
      if (!argumentType.is<type::SemanticTypeLookup>()) return zc::none;
      append(output, " arg"_zc);
      append(output, zc::str(index));
      append(output, "-type="_zc);
      append(output, zc::encodeHex(argumentType.get<type::SemanticTypeLookup>().key().bytes()));
      ZC_IF_SOME(value, argument.value) {
        append(output, " arg"_zc);
        append(output, zc::str(index));
        append(output, "-const="_zc);
        auto encoded = checker::signature::SignatureFactsCanonicalCodec::
            encodeCanonicalConstValueFromAuthority(value, impl->module, impl->identities,
                                                   impl->semanticTypes);
        if (encoded == zc::none) return zc::none;
        ZC_IF_SOME(bytes, encoded) { append(output, zc::encodeHex(bytes.asPtr())); }
      }
    }
    append(output, "\n"_zc);
  }
  for (const auto& spawn : taskSpawns()) {
    auto callee = impl->identities.definition(spawn.callee);
    auto entry = impl->identities.definition(spawn.entryCallee);
    auto resultType = impl->semanticTypes.get(spawn.resultType);
    if (callee == zc::none || entry == zc::none || !resultType.is<type::SemanticTypeLookup>()) {
      return zc::none;
    }
    append(output, "task-spawn h"_zc);
    append(output, zc::str(spawn.node.ordinal()));
    append(output, " callee="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(callee).key().encode().asPtr()));
    append(output, " entry="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(entry).key().encode().asPtr()));
    append(output, " arg=h"_zc);
    append(output, zc::str(spawn.argument.ordinal()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& join : taskJoins()) {
    auto callee = impl->identities.definition(join.callee);
    auto resultType = impl->semanticTypes.get(join.resultType);
    if (callee == zc::none || !resultType.is<type::SemanticTypeLookup>()) { return zc::none; }
    append(output, "task-join h"_zc);
    append(output, zc::str(join.node.ordinal()));
    append(output, " callee="_zc);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(callee).key().encode().asPtr()));
    append(output, " handle=h"_zc);
    append(output, zc::str(join.handle.ordinal()));
    append(output, " result="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& unsafeBlock : unsafeBlocks()) {
    auto resultType = impl->semanticTypes.get(unsafeBlock.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "unsafe-block h"_zc);
    append(output, zc::str(unsafeBlock.node.ordinal()));
    append(output, " body=h"_zc);
    append(output, zc::str(unsafeBlock.body.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& upcast : dynUpcasts()) {
    const auto source = impl->semanticTypes.get(upcast.sourceType);
    const auto target = impl->semanticTypes.get(upcast.type);
    if (!source.is<type::SemanticTypeLookup>() || !target.is<type::SemanticTypeLookup>()) {
      return zc::none;
    }
    append(output, zc::str("dyn-upcast h", upcast.node.ordinal(), " operand=h",
                           upcast.operand.ordinal(), " source="));
    append(output, zc::encodeHex(source.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, " target="_zc);
    append(output, zc::encodeHex(target.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& equality : primitiveBinaryOperations()) {
    auto resultType = impl->semanticTypes.get(equality.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "equality h"_zc);
    append(output, zc::str(equality.node.ordinal()));
    append(output, " left=h"_zc);
    append(output, zc::str(equality.left.ordinal()));
    append(output, " right=h"_zc);
    append(output, zc::str(equality.right.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& conditional : conditionals()) {
    auto resultType = impl->semanticTypes.get(conditional.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "conditional h"_zc);
    append(output, zc::str(conditional.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(conditional.condition.ordinal()));
    append(output, " then=h"_zc);
    append(output, zc::str(conditional.thenReturnValue.ordinal()));
    append(output, " else=h"_zc);
    append(output, zc::str(conditional.elseReturnValue.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& loop : loops()) {
    auto resultType = impl->semanticTypes.get(loop.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "loop h"_zc);
    append(output, zc::str(loop.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(loop.condition.ordinal()));
    if (loop.update.isValid()) {
      append(output, " update=h"_zc);
      append(output, zc::str(loop.update.ordinal()));
    }
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& conditionalWrite : conditionalLocalWrites()) {
    auto resultType = impl->semanticTypes.get(conditionalWrite.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "conditional-local-write h"_zc);
    append(output, zc::str(conditionalWrite.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(conditionalWrite.condition.ordinal()));
    append(output, " then=h"_zc);
    append(output, zc::str(conditionalWrite.thenWrite.ordinal()));
    if (conditionalWrite.elseWrite.isValid()) {
      append(output, " else=h"_zc);
      append(output, zc::str(conditionalWrite.elseWrite.ordinal()));
    }
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  return zc::str(output.releaseAsArray());
}

namespace {

zc::Maybe<uint32_t> verifyHirStructure(const auto& candidate, const ast::Tree& tree,
                                       const checker::CheckerIdentityAuthority& identities,
                                       const type::SemanticTypeStore& types) {
  const auto module = candidate.checkedModule.module();
  const auto& table = candidate.nodes.table;
  const auto anchors = candidate.nodes.sourceNodes.asPtr();
  if (anchors.size() != table.size()) return uint32_t{0};
  const auto& sources = candidate.sourceFiles;
  HirStructure structure(types, table, sources, identities);
  auto leaf = [](const auto&) { return true; };

  // Reuse the node's source anchor only for bounds, never for replaying AST
  // lowering. Synthetic nodes need no AST anchor.
  for (size_t index = 0; index < anchors.size(); ++index) {
    const auto anchor = anchors[index];
    if (anchor && !tree.contains(anchor)) return static_cast<uint32_t>(index + 1);
  }

  // A pool visit registers its IDs and direct edges together. The subsequent
  // graph walk resolves forward references and checks their enclosing scope.
  ZC_IF_SOME(invalid, structure.registerRoots(module)) { return invalid; }
  ZC_IF_SOME(invalid, structure.registerPool(table.blocks(), Block, [&](const auto& node) {
               structure.statementEdges(node.statements);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.scopeStatements(), ScopeStatement, [&](const auto& node) {
               structure.statementEdges(node.statements);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.scopeExpressions(), ScopeExpression,
                                             [&](const auto& node) {
                                               structure.statementEdges(node.statements);
                                               structure.edge(node.value);
                                               return true;
                                             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.returns(), Return, [&](const auto& node) {
               return structure.expressionEdge(node.node, node.value, node.resultType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.patterns(), Pattern, [&](const auto& node) {
               return structure.typeExists(node.scrutineeType) &&
                      structure.defines(node.binding, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.expressions(), Literal, leaf)) {
    return invalid;
  }
  const auto closedDyn = [&](identity::SemanticTypeId id) {
    auto type = types.get(id);
    if (!type.is<type::SemanticTypeLookup>()) return false;
    const auto& data = type.get<type::SemanticTypeLookup>().data();
    return data.is<type::semantic::ExistentialTypeData>() &&
           data.get<type::semantic::ExistentialTypeData>().additionalInterfaces.empty() &&
           !type::semantic::containsOpenType(types, id);
  };
  ZC_IF_SOME(invalid, structure.registerPool(table.dynUpcasts(), DynUpcast, [&](const auto& node) {
               structure.edge(node.operand, LocalReference | ParameterReference | Call | DynUpcast,
                              HirEdgeType::Any, node.sourceType);
               return node.operand.ordinal() > node.node.ordinal() && closedDyn(node.sourceType) &&
                      closedDyn(node.type);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.aggregates(), Aggregate, [&](const auto& node) {
               if (!structure.definition(node.definition)) return false;
               for (const auto& element : node.elements) {
                 if (!sources.contains(element.sourceSpan) ||
                     !structure.definition(element.field) || !structure.typeExists(element.type))
                   return false;
                 ZC_IF_SOME(erasure, element.erasure) {
                   if (!structure.erasure(erasure)) return false;
                 }
                 for (const auto& concrete : element.concreteElements) {
                   if (!structure.definition(concrete.field) ||
                       !structure.typeExists(concrete.type))
                     return false;
                 }
               }
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.locals(), Local, [&](const auto& node) {
               ZC_IF_SOME(initializer, node.initializer) {
                 if (!structure.expressionEdge(node.node, initializer, node.type)) return false;
               }
               ZC_IF_SOME(erasure, node.erasure) {
                 if (node.initializer == zc::none || !structure.erasure(erasure)) return false;
               }
               return node.local.isValid();
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.localWrites(), LocalWrite, [&](const auto& node) {
               ZC_IF_SOME(erasure, node.erasure) {
                 if (node.field != zc::none || node.index.isValid() ||
                     node.value.ordinal() <= node.node.ordinal() ||
                     !structure.nativeErasure(erasure, node.type))
                   return false;
                 structure.edge(node.value, kExpression, HirEdgeType::Any, erasure.sourceType);
               } else {
                 structure.edge(node.value);
               }
               ZC_IF_SOME(field, node.field) {
                 if (!structure.definition(field)) return false;
               }
               if (node.index.isValid()) {
                 if (node.field != zc::none || node.kind != HirLocalWriteKind::Overwrite) {
                   return false;
                 }
                 structure.edge(node.index, kExpression, HirEdgeType::IntegerIndex);
               }
               return node.kind == HirLocalWriteKind::Initialize ||
                      node.kind == HirLocalWriteKind::Overwrite;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.localReferences(), LocalReference, leaf)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(
                          table.localIndexProjections(), LocalIndex, [&](const auto& node) {
                            structure.edge(node.index, kExpression, HirEdgeType::IntegerIndex);
                            return true;
                          })) {
    return invalid;
  }
  auto projection = [&](const auto& node) {
    return structure.definition(node.field) && structure.typeExists(node.receiverType);
  };
  ZC_IF_SOME(invalid,
             structure.registerPool(table.localFieldProjections(), LocalField, projection)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.parameterFieldProjections(), ParameterField,
                                             projection)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.parameterFieldWrites(), ParameterWrite,
                                             [&](const auto& node) {
                                               structure.edge(node.value);
                                               return projection(node);
                                             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.rawPointerWrites(), RawPointerWrite,
                                             [&](const auto& node) {
                                               structure.edge(node.value);
                                               return structure.typeExists(node.pointerType);
                                             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.parameterReferences(), ParameterReference, leaf)) {
    return invalid;
  }
  auto borrow = [&](const auto& node) { return structure.typeExists(node.sourceType); };
  ZC_IF_SOME(invalid,
             structure.registerPool(table.parameterReborrows(), ParameterReborrow, borrow)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.localBorrows(), LocalBorrow, borrow)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.calls(), Call, [&](const auto& node) {
               ZC_IF_SOME(substitution, node.substitution) {
                 if (!substitution.belongsTo(types.context())) return false;
               }
               ZC_IF_SOME(witnesses, node.witnesses) {
                 if (!witnesses.belongsTo(types.context())) return false;
               }
               return structure.definition(node.callee) && structure.typeExists(node.calleeType) &&
                      (node.substitution == zc::none) == (node.witnesses == zc::none) &&
                      structure.verifyArgs(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.closureAddresses(), ClosureAddress,
                                             [&](const auto& node) {
                                               return structure.defines(node.closure, module);
                                             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.indirectCalls(), IndirectCall, [&](const auto& node) {
               structure.edge(node.function, LocalReference);
               return structure.defines(node.callee, module) && structure.verifyArgs(node, true);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.receiverCalls(), ReceiverCall, [&](const auto& node) {
               if (node.receiver.isValid() &&
                   !structure.expressionEdge(node.node, node.receiver, node.receiverSourceType)) {
                 return false;
               }
               ZC_IF_SOME(interface, node.interface) {
                 if (!structure.definition(interface)) return false;
               }
               return structure.definition(node.callee) && structure.typeExists(node.calleeType) &&
                      structure.typeExists(node.receiverSourceType) &&
                      structure.typeExists(node.receiverType) && structure.verifyArgs(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.taskSpawns(), TaskSpawn, [&](const auto& node) {
               structure.edge(node.argument, Literal | LocalReference | ParameterReference,
                              HirEdgeType::I64);
               return structure.definition(node.callee) &&
                      structure.defines(node.entryCallee, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.taskJoins(), TaskJoin, [&](const auto& node) {
               structure.edge(node.handle, LocalReference | ParameterReference,
                              HirEdgeType::TaskHandle);
               return structure.definition(node.callee) &&
                      isI64SemanticType(types, node.resultType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.unsafeBlocks(), UnsafeBlock, [&](const auto& node) {
               structure.edge(node.body, kExpression | RawPointerWrite);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.primitiveBinaryOperations(), Binary,
                                             [&](const auto& node) {
                                               structure.edge(node.left);
                                               structure.edge(node.right);
                                               return structure.typeExists(node.operandType);
                                             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             structure.registerPool(table.conditionals(), Conditional, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               structure.edge(node.thenReturnValue);
               structure.edge(node.elseReturnValue);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(table.loops(), Loop, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               structure.statementEdges(node.body);
               if (node.update.isValid()) {
                 for (const auto statement : node.body) {
                   if (statement == node.update) return false;
                 }
                 structure.edge(node.update, LocalWrite);
               }
               if (node.breakCondition.isValid())
                 structure.edge(node.breakCondition, kExpression, HirEdgeType::Bool);
               return (node.breakSpan == zc::none || node.continueSpan == zc::none) &&
                      (!node.breakTargetsEnclosing || node.breakSpan != zc::none) &&
                      (!node.continueTargetsEnclosing || node.continueSpan != zc::none);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, structure.registerPool(
                          table.conditionalLocalWrites(), ConditionalWrite, [&](const auto& node) {
                            structure.edge(node.condition, kExpression, HirEdgeType::Bool);
                            structure.edge(node.thenWrite, LocalWrite);
                            if (node.elseWrite.isValid())
                              structure.edge(node.elseWrite, LocalWrite);
                            return node.thenWrite != node.elseWrite;
                          })) {
    return invalid;
  }

  return structure.verifyGraph();
}

}  // namespace

ir::IrOperationResult<VerifiedHirModule> HirVerifier::verify(HirModuleCandidate&& candidate) {
  const auto module = candidate.impl->checkedModule.module();
  auto retainedBoundModule = candidate.impl->checkedModule.retainAdmittedBoundModule();
  auto retainedIdentities = candidate.impl->checkedModule.retainIdentityAuthority();
  const auto& checked = candidate.impl->checkedModule;
  const auto& parsedSource = retainedBoundModule.parsedModule();
  const auto& checkedRepository = checked.checkedRepository();
  auto borrowEvidenceCapability = checked.borrowEvidenceCapability();
  const auto& semanticTypeStore = checked.semanticTypes();
  if (retainedIdentities.semanticContext() != checked.semanticContext() ||
      retainedIdentities.fingerprint().digest() != checked.contextFingerprint().digest() ||
      retainedBoundModule.module() != module ||
      !candidate.impl->sourceFiles.matches(parsedSource.source(), parsedSource.byteLength()) ||
      checkedRepository.lookup(checked.checkedEvidenceLease()) == zc::none ||
      !borrowEvidenceCapability.lookup(checked.borrowEvidenceLease()).isResolved()) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        retainedIdentities, 0);
  }
  ZC_IF_SOME(invalid, verifyHirStructure(*candidate.impl, retainedBoundModule.tree(),
                                         retainedIdentities, semanticTypeStore)) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InvalidFact, module, retainedIdentities,
                                        invalid);
  }
  auto impl = zc::heap<VerifiedHirModule::Impl>(
      zc::mv(candidate.impl->checkedModule), zc::mv(retainedBoundModule),
      zc::mv(retainedIdentities), checkedRepository, zc::mv(borrowEvidenceCapability),
      semanticTypeStore, zc::mv(candidate.impl->nodes.table), zc::mv(candidate.impl->sourceFiles));
  return ir::IrOperationResult<VerifiedHirModule>::verified(VerifiedHirModule(zc::mv(impl)));
}

}  // namespace zomlang::compiler::hir
