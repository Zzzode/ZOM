// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-module.h"

#include <cstdint>

#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/ownership/admission/surface-admission.h"
#include "zc/core/encoding.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir {
using namespace detail;
namespace {

void append(zc::Vector<char>& output, zc::StringPtr text) { output.addAll(text); }

void appendDigest(zc::Vector<char>& output, const identity::Sha256Digest& digest) {
  append(output, zc::encodeHex(digest.bytes()));
}

void appendInterfaceRevision(zc::Vector<char>& output,
                             const module_interface::ImportedInterfaceRevision& revision) {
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
       driver::borrow_evidence::BorrowEvidenceRepositoryCapability&& borrowEvidenceCapability,
       const type::SemanticTypeStore& semanticTypes, zc::Vector<HirValueDeclaration>&& declarations,
       zc::Vector<HirFunctionDeclaration>&& functions, zc::Vector<HirBlockStatement>&& blocks,
       zc::Vector<HirReturnStatement>&& returns, zc::Vector<HirBindingPattern>&& patterns,
       zc::Vector<HirScalarLiteralExpression>&& expressions,
       zc::Vector<HirNominalAggregateExpression>&& aggregates,
       zc::Vector<HirErrorUnionExpression>&& errorUnions, zc::Vector<HirLocalBinding>&& locals,
       zc::Vector<HirLocalWriteStatement>&& localWrites,
       zc::Vector<HirLocalReferenceExpression>&& localReferences,
       zc::Vector<HirLocalFieldProjectionExpression>&& localFieldProjections,
       zc::Vector<HirParameterFieldProjectionExpression>&& parameterFieldProjections,
       zc::Vector<HirParameterFieldWriteStatement>&& parameterFieldWrites,
       zc::Vector<HirRawPointerWriteStatement>&& rawPointerWrites,
       zc::Vector<HirParameterReferenceExpression>&& parameterReferences,
       zc::Vector<HirParameterReborrowExpression>&& parameterReborrows,
       zc::Vector<HirLocalBorrowExpression>&& localBorrows,
       zc::Vector<HirDirectCallExpression>&& calls,
       zc::Vector<HirClosureAddressExpression>&& closureAddresses,
       zc::Vector<HirIndirectCallExpression>&& indirectCalls,
       zc::Vector<HirReceiverCallExpression>&& receiverCalls,
       zc::Vector<HirTaskSpawnExpression>&& taskSpawns,
       zc::Vector<HirTaskJoinExpression>&& taskJoins,
       zc::Vector<HirUnsafeBlockExpression>&& unsafeBlocks,
       zc::Vector<HirPrimitiveBinaryExpression>&& primitiveBinaryOperations,
       zc::Vector<HirConditionalExpression>&& conditionals, zc::Vector<HirLoopStatement>&& loops,
       zc::Vector<HirConditionalLocalWriteStatement>&& conditionalLocalWrites) noexcept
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
        declarations(zc::mv(declarations)),
        functions(zc::mv(functions)),
        blocks(zc::mv(blocks)),
        returns(zc::mv(returns)),
        patterns(zc::mv(patterns)),
        expressions(zc::mv(expressions)),
        aggregates(zc::mv(aggregates)),
        errorUnions(zc::mv(errorUnions)),
        locals(zc::mv(locals)),
        localWrites(zc::mv(localWrites)),
        localReferences(zc::mv(localReferences)),
        localFieldProjections(zc::mv(localFieldProjections)),
        parameterFieldProjections(zc::mv(parameterFieldProjections)),
        parameterFieldWrites(zc::mv(parameterFieldWrites)),
        rawPointerWrites(zc::mv(rawPointerWrites)),
        parameterReferences(zc::mv(parameterReferences)),
        parameterReborrows(zc::mv(parameterReborrows)),
        localBorrows(zc::mv(localBorrows)),
        calls(zc::mv(calls)),
        closureAddresses(zc::mv(closureAddresses)),
        indirectCalls(zc::mv(indirectCalls)),
        receiverCalls(zc::mv(receiverCalls)),
        taskSpawns(zc::mv(taskSpawns)),
        taskJoins(zc::mv(taskJoins)),
        unsafeBlocks(zc::mv(unsafeBlocks)),
        primitiveBinaryOperations(zc::mv(primitiveBinaryOperations)),
        conditionals(zc::mv(conditionals)),
        loops(zc::mv(loops)),
        conditionalLocalWrites(zc::mv(conditionalLocalWrites)) {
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
  driver::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  ModuleInterfaceLineage ownInterface;
  zc::Vector<ModuleInterfaceLineage> visibleImportedInterfaces;
  const checker::checked::CheckedFactsRepository& checkedRepository;
  driver::borrow_evidence::BorrowEvidenceRepositoryCapability borrowEvidenceCapability;
  const type::SemanticTypeStore& semanticTypes;
  zc::Vector<HirValueDeclaration> declarations;
  zc::Vector<HirFunctionDeclaration> functions;
  zc::Vector<HirBlockStatement> blocks;
  zc::Vector<HirReturnStatement> returns;
  zc::Vector<HirBindingPattern> patterns;
  zc::Vector<HirScalarLiteralExpression> expressions;
  zc::Vector<HirNominalAggregateExpression> aggregates;
  zc::Vector<HirErrorUnionExpression> errorUnions;
  zc::Vector<HirLocalBinding> locals;
  zc::Vector<HirLocalWriteStatement> localWrites;
  zc::Vector<HirLocalReferenceExpression> localReferences;
  zc::Vector<HirLocalFieldProjectionExpression> localFieldProjections;
  zc::Vector<HirParameterFieldProjectionExpression> parameterFieldProjections;
  zc::Vector<HirParameterFieldWriteStatement> parameterFieldWrites;
  zc::Vector<HirRawPointerWriteStatement> rawPointerWrites;
  zc::Vector<HirParameterReferenceExpression> parameterReferences;
  zc::Vector<HirParameterReborrowExpression> parameterReborrows;
  zc::Vector<HirLocalBorrowExpression> localBorrows;
  zc::Vector<HirDirectCallExpression> calls;
  zc::Vector<HirClosureAddressExpression> closureAddresses;
  zc::Vector<HirIndirectCallExpression> indirectCalls;
  zc::Vector<HirReceiverCallExpression> receiverCalls;
  zc::Vector<HirTaskSpawnExpression> taskSpawns;
  zc::Vector<HirTaskJoinExpression> taskJoins;
  zc::Vector<HirUnsafeBlockExpression> unsafeBlocks;
  zc::Vector<HirPrimitiveBinaryExpression> primitiveBinaryOperations;
  zc::Vector<HirConditionalExpression> conditionals;
  zc::Vector<HirLoopStatement> loops;
  zc::Vector<HirConditionalLocalWriteStatement> conditionalLocalWrites;
};

VerifiedHirModule::VerifiedHirModule(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedHirModule::~VerifiedHirModule() noexcept(false) = default;
VerifiedHirModule::VerifiedHirModule(VerifiedHirModule&&) noexcept = default;
VerifiedHirModule& VerifiedHirModule::operator=(VerifiedHirModule&&) noexcept = default;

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

const driver::borrow_evidence::BorrowEvidenceRevision& VerifiedHirModule::borrowEvidenceRevision()
    const noexcept {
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

const driver::borrow_evidence::VerifiedBorrowEvidenceLease& VerifiedHirModule::borrowEvidenceLease()
    const noexcept {
  return impl->admittedCheckedModule.borrowEvidenceLease();
}

const VerifiedCheckedModule& VerifiedHirModule::admittedCheckedModule() const noexcept {
  return impl->admittedCheckedModule;
}

driver::borrow_evidence::BorrowEvidenceRepositoryCapability
VerifiedHirModule::borrowEvidenceCapability() const noexcept {
  return impl->borrowEvidenceCapability.clone();
}

const type::SemanticTypeStore& VerifiedHirModule::semanticTypes() const noexcept {
  return impl->semanticTypes;
}

zc::ArrayPtr<const HirValueDeclaration> VerifiedHirModule::declarations() const noexcept {
  return impl->declarations.asPtr();
}

zc::ArrayPtr<const HirFunctionDeclaration> VerifiedHirModule::functions() const noexcept {
  return impl->functions.asPtr();
}

zc::ArrayPtr<const HirBlockStatement> VerifiedHirModule::blocks() const noexcept {
  return impl->blocks.asPtr();
}

zc::ArrayPtr<const HirReturnStatement> VerifiedHirModule::returns() const noexcept {
  return impl->returns.asPtr();
}

zc::ArrayPtr<const HirBindingPattern> VerifiedHirModule::patterns() const noexcept {
  return impl->patterns.asPtr();
}

zc::ArrayPtr<const HirScalarLiteralExpression> VerifiedHirModule::expressions() const noexcept {
  return impl->expressions.asPtr();
}

zc::ArrayPtr<const HirNominalAggregateExpression> VerifiedHirModule::aggregates() const noexcept {
  return impl->aggregates.asPtr();
}
zc::ArrayPtr<const HirErrorUnionExpression> VerifiedHirModule::errorUnions() const noexcept {
  return impl->errorUnions.asPtr();
}

zc::ArrayPtr<const HirLocalBinding> VerifiedHirModule::locals() const noexcept {
  return impl->locals.asPtr();
}

zc::ArrayPtr<const HirLocalWriteStatement> VerifiedHirModule::localWrites() const noexcept {
  return impl->localWrites.asPtr();
}

zc::ArrayPtr<const HirLocalReferenceExpression> VerifiedHirModule::localReferences()
    const noexcept {
  return impl->localReferences.asPtr();
}

zc::ArrayPtr<const HirLocalFieldProjectionExpression> VerifiedHirModule::localFieldProjections()
    const noexcept {
  return impl->localFieldProjections.asPtr();
}

zc::ArrayPtr<const HirParameterFieldProjectionExpression>
VerifiedHirModule::parameterFieldProjections() const noexcept {
  return impl->parameterFieldProjections.asPtr();
}

zc::ArrayPtr<const HirParameterFieldWriteStatement> VerifiedHirModule::parameterFieldWrites()
    const noexcept {
  return impl->parameterFieldWrites.asPtr();
}

zc::ArrayPtr<const HirRawPointerWriteStatement> VerifiedHirModule::rawPointerWrites()
    const noexcept {
  return impl->rawPointerWrites.asPtr();
}

zc::ArrayPtr<const HirParameterReferenceExpression> VerifiedHirModule::parameterReferences()
    const noexcept {
  return impl->parameterReferences.asPtr();
}

zc::ArrayPtr<const HirParameterReborrowExpression> VerifiedHirModule::parameterReborrows()
    const noexcept {
  return impl->parameterReborrows.asPtr();
}

zc::ArrayPtr<const HirLocalBorrowExpression> VerifiedHirModule::localBorrows() const noexcept {
  return impl->localBorrows.asPtr();
}

zc::ArrayPtr<const HirDirectCallExpression> VerifiedHirModule::calls() const noexcept {
  return impl->calls.asPtr();
}

zc::ArrayPtr<const HirClosureAddressExpression> VerifiedHirModule::closureAddresses()
    const noexcept {
  return impl->closureAddresses.asPtr();
}

zc::ArrayPtr<const HirIndirectCallExpression> VerifiedHirModule::indirectCalls() const noexcept {
  return impl->indirectCalls.asPtr();
}

zc::ArrayPtr<const HirReceiverCallExpression> VerifiedHirModule::receiverCalls() const noexcept {
  return impl->receiverCalls.asPtr();
}

zc::ArrayPtr<const HirTaskSpawnExpression> VerifiedHirModule::taskSpawns() const noexcept {
  return impl->taskSpawns.asPtr();
}

zc::ArrayPtr<const HirTaskJoinExpression> VerifiedHirModule::taskJoins() const noexcept {
  return impl->taskJoins.asPtr();
}

zc::ArrayPtr<const HirUnsafeBlockExpression> VerifiedHirModule::unsafeBlocks() const noexcept {
  return impl->unsafeBlocks.asPtr();
}

zc::ArrayPtr<const HirConditionalExpression> VerifiedHirModule::conditionals() const noexcept {
  return impl->conditionals.asPtr();
}

zc::ArrayPtr<const HirPrimitiveBinaryExpression> VerifiedHirModule::primitiveBinaryOperations()
    const noexcept {
  return impl->primitiveBinaryOperations.asPtr();
}

zc::ArrayPtr<const HirLoopStatement> VerifiedHirModule::loops() const noexcept {
  return impl->loops.asPtr();
}

zc::ArrayPtr<const HirConditionalLocalWriteStatement> VerifiedHirModule::conditionalLocalWrites()
    const noexcept {
  return impl->conditionalLocalWrites.asPtr();
}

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

  for (const auto& declaration : impl->declarations) {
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
  for (const auto& pattern : impl->patterns) {
    append(output, "pattern h"_zc);
    append(output, zc::str(pattern.node.ordinal()));
    append(output, " binding="_zc);
    auto definition = impl->identities.definition(pattern.binding);
    if (definition == zc::none) return zc::none;
    ZC_IF_SOME(key, definition) { append(output, zc::encodeHex(key.key().encode().asPtr())); }
    append(output, "\n"_zc);
  }
  for (const auto& function : impl->functions) {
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
    append(output, "\n"_zc);
  }
  for (const auto& block : impl->blocks) {
    append(output, "block h"_zc);
    append(output, zc::str(block.node.ordinal()));
    for (const auto statement : block.statements) {
      append(output, " statement=h"_zc);
      append(output, zc::str(statement.ordinal()));
    }
    append(output, "\n"_zc);
  }
  for (const auto& statement : impl->returns) {
    append(output, "return h"_zc);
    append(output, zc::str(statement.node.ordinal()));
    append(output, " value=h"_zc);
    append(output, zc::str(statement.value.ordinal()));
    append(output, "\n"_zc);
  }
  for (const auto& expression : impl->expressions) {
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
  for (const auto& local : impl->locals) {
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
  for (const auto& reference : impl->localReferences) {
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
  for (const auto& write : impl->localWrites) {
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
    append(output, "\n"_zc);
  }
  for (const auto& call : impl->calls) {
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
    }
    append(output, "\n"_zc);
  }
  for (const auto& closureAddress : impl->closureAddresses) {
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
  for (const auto& indirectCall : impl->indirectCalls) {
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
  for (const auto& spawn : impl->taskSpawns) {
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
  for (const auto& join : impl->taskJoins) {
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
  for (const auto& unsafeBlock : impl->unsafeBlocks) {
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
  for (const auto& equality : impl->primitiveBinaryOperations) {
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
  for (const auto& conditional : impl->conditionals) {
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
  for (const auto& loop : impl->loops) {
    auto resultType = impl->semanticTypes.get(loop.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "loop h"_zc);
    append(output, zc::str(loop.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(loop.condition.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  for (const auto& conditionalWrite : impl->conditionalLocalWrites) {
    auto resultType = impl->semanticTypes.get(conditionalWrite.type);
    if (!resultType.is<type::SemanticTypeLookup>()) return zc::none;
    append(output, "conditional-local-write h"_zc);
    append(output, zc::str(conditionalWrite.node.ordinal()));
    append(output, " condition=h"_zc);
    append(output, zc::str(conditionalWrite.condition.ordinal()));
    append(output, " then=h"_zc);
    append(output, zc::str(conditionalWrite.thenWrite.ordinal()));
    append(output, " else=h"_zc);
    append(output, zc::str(conditionalWrite.elseWrite.ordinal()));
    append(output, " type="_zc);
    append(output, zc::encodeHex(resultType.get<type::SemanticTypeLookup>().key().bytes()));
    append(output, "\n"_zc);
  }
  return zc::str(output.releaseAsArray());
}

namespace {

constexpr uint32_t poolBit(uint32_t index) { return uint32_t{1} << index; }

enum HirPool : uint32_t {
  Value = poolBit(0),
  Function = poolBit(1),
  Block = poolBit(2),
  Return = poolBit(3),
  Pattern = poolBit(4),
  Literal = poolBit(5),
  Aggregate = poolBit(6),
  ErrorUnion = poolBit(7),
  Local = poolBit(8),
  LocalWrite = poolBit(9),
  LocalReference = poolBit(10),
  LocalField = poolBit(11),
  ParameterField = poolBit(12),
  ParameterWrite = poolBit(13),
  RawPointerWrite = poolBit(14),
  ParameterReference = poolBit(15),
  ParameterReborrow = poolBit(16),
  LocalBorrow = poolBit(17),
  Call = poolBit(18),
  ClosureAddress = poolBit(19),
  IndirectCall = poolBit(20),
  ReceiverCall = poolBit(21),
  TaskSpawn = poolBit(22),
  TaskJoin = poolBit(23),
  UnsafeBlock = poolBit(24),
  Binary = poolBit(25),
  Conditional = poolBit(26),
  Loop = poolBit(27),
  ConditionalWrite = poolBit(28),
};

constexpr uint32_t kExpression = Literal | Aggregate | ErrorUnion | LocalReference | LocalField |
                                 ParameterField | ParameterReference | ParameterReborrow |
                                 LocalBorrow | Call | ClosureAddress | IndirectCall | ReceiverCall |
                                 TaskSpawn | TaskJoin | UnsafeBlock | Binary | Conditional;
constexpr uint32_t kStatement = Block | Return | Local | LocalWrite | ParameterWrite |
                                RawPointerWrite | Call | IndirectCall | ReceiverCall | UnsafeBlock |
                                Loop | ConditionalWrite;

enum class HirEdgeType : uint8_t { Any, Bool, I64, TaskHandle };

struct HirEdge final {
  HirNodeId target;
  uint32_t pools;
  HirEdgeType type;
};

struct HirNodeStructure final {
  uint32_t pool = 0;
  identity::SemanticTypeId type;
  identity::DefId function;
  identity::SemanticTypeId receiverType;
  size_t edgeBegin = 0;
  size_t edgeEnd = 0;
  HirNodeId owner;
  bool active = false;
};

uint64_t localKey(HirNodeId owner, HirLocalId local) {
  return (uint64_t{owner.ordinal()} << 32) | local.ordinal();
}

/// A temporary index over the existing pools. The edge table is visited once
/// from declaration roots, independently of pool positions and node order.
struct HirStructure final {
  const type::SemanticTypeStore& types;
  zc::Array<HirNodeStructure> nodes;
  zc::Vector<HirEdge> edges;

  zc::HashMap<identity::DefId, identity::ModuleId> definitions;
  zc::HashSet<identity::ImplId> implementations;
  zc::HashSet<identity::DefId> declarations;
  zc::HashMap<zc::ArrayPtr<const uint8_t>, HirNodeId> parameters;
  zc::HashSet<uint64_t> locals;

  template <typename Record, typename Verify>
  zc::Maybe<uint32_t> pool(const zc::Vector<Record>& records, HirPool kind, Verify&& verify) {
    for (const auto& record : records) {
      const auto id = record.node.ordinal();
      if (id == 0 || id >= nodes.size() || nodes[id].pool != 0) return id;
      auto& node = nodes[id];
      node.pool = kind;
      if constexpr (requires { record.type; }) {
        node.type = record.type;
      } else if constexpr (requires { record.resultType; }) {
        node.type = record.resultType;
      } else if constexpr (requires { record.functionType; }) {
        node.type = record.functionType;
      } else if constexpr (requires { record.inferredType; }) {
        node.type = record.inferredType;
      }
      if constexpr (
          requires { record.type; } || requires { record.resultType; } ||
          requires { record.functionType; } || requires { record.inferredType; }) {
        if (!typeExists(node.type)) return id;
      }
      if constexpr (requires { record.category; }) {
        if (record.category != HirValueCategory::Value &&
            record.category != HirValueCategory::Place) {
          return id;
        }
      }
      node.edgeBegin = edges.size();
      if (!verify(record)) return id;
      node.edgeEnd = edges.size();
    }
    return zc::none;
  }

  bool typeExists(identity::SemanticTypeId type) const { return detail::typeExists(type, types); }

  bool definition(identity::DefId def) const { return definitions.find(def) != zc::none; }

  bool defines(identity::DefId def, identity::ModuleId module) const {
    ZC_IF_SOME(owner, definitions.find(def)) { return owner == module; }
    return false;
  }

  bool declaration(identity::DefId def, identity::ModuleId module,
                   const HirVisibility& visibility) {
    if (visibility.kind() == HirVisibilityKind::Module && visibility.visibleModule() != module) {
      return false;
    }
    if (!defines(def, module) || declarations.contains(def)) return false;
    declarations.insert(def);
    return true;
  }

  bool erasure(const HirErasureRecord& erasure) const {
    return typeExists(erasure.sourceType) && typeExists(erasure.targetType) &&
           implementations.contains(erasure.impl) && definition(erasure.interface) &&
           (!erasure.concreteDefinition.isValid() || definition(erasure.concreteDefinition));
  }

  bool addParameter(HirNodeId owner, const HirParameter& parameter) {
    if (!typeExists(parameter.type) || parameters.find(parameter.key.bytes()) != zc::none) {
      return false;
    }
    parameters.insert(parameter.key.bytes(), owner);
    return true;
  }

  void edge(HirNodeId target, uint32_t pools = kExpression, HirEdgeType type = HirEdgeType::Any) {
    edges.add(HirEdge{target, pools, type});
  }

  void optionalEdge(const zc::Maybe<HirNodeId>& target, uint32_t pools = kExpression) {
    ZC_IF_SOME(id, target) { edge(id, pools); }
  }

  bool argument(const HirDirectCallArgument& argument, bool indirect) const {
    if (!typeExists(argument.type)) return false;
    ZC_IF_SOME(field, argument.field) {
      if (!definition(field)) return false;
    }
    if (argument.comparisonOperation != zc::none) {
      return argument.local != zc::none && argument.field != zc::none &&
             argument.value != zc::none && argument.parameter == zc::none;
    }
    if (indirect && argument.value != zc::none && argument.parameter != zc::none) {
      return argument.local == zc::none && argument.field == zc::none;
    }
    const unsigned carriers = unsigned(argument.local != zc::none) +
                              unsigned(argument.parameter != zc::none) +
                              unsigned(argument.value != zc::none);
    return carriers == 1 && (argument.field == zc::none || argument.value == zc::none);
  }

  struct Visit final {
    HirNodeId node;
    size_t nextEdge;
  };

  bool edgeTypeMatches(HirEdgeType expected, identity::SemanticTypeId actual) const {
    switch (expected) {
      case HirEdgeType::Any:
        return true;
      case HirEdgeType::Bool:
        return isBoolSemanticType(types, actual);
      case HirEdgeType::I64:
        return isI64SemanticType(types, actual);
      case HirEdgeType::TaskHandle: {
        // The core intrinsic also admits a raw ABI handle.
        auto type = types.get(actual);
        return type.is<type::SemanticTypeLookup>() &&
               (type.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>() ||
                isI64SemanticType(types, actual));
      }
    }
    ZC_UNREACHABLE
  }

  uint32_t visit(HirNodeId root, zc::Vector<Visit>& stack) {
    auto& start = nodes[root.ordinal()];
    start.owner = root;
    start.active = true;
    stack.add(Visit{root, start.edgeBegin});
    while (!stack.empty()) {
      auto& frame = stack.back();
      auto& current = nodes[frame.node.ordinal()];
      if (frame.nextEdge == current.edgeEnd) {
        current.active = false;
        stack.removeLast();
        continue;
      }
      const auto& edge = edges[frame.nextEdge++];
      const auto target = edge.target.ordinal();
      if (target == 0 || target >= nodes.size()) return frame.node.ordinal();
      auto& child = nodes[target];
      if ((child.pool & edge.pools) == 0 || child.active ||
          (child.owner.isValid() && child.owner != root) ||
          !edgeTypeMatches(edge.type, child.type)) {
        return frame.node.ordinal();
      }
      if (child.owner.isValid()) continue;
      child.owner = root;
      child.active = true;
      stack.add(Visit{edge.target, child.edgeBegin});
    }
    return 0;
  }

  bool localReference(HirNodeId node, HirLocalId local) const {
    const auto owner = nodes[node.ordinal()].owner;
    return nodes[owner.ordinal()].pool == Function && locals.contains(localKey(owner, local));
  }

  bool parameterReference(HirNodeId node, const identity::CallableParameterKey& parameter) const {
    ZC_IF_SOME(owner, parameters.find(parameter.bytes())) {
      return owner == nodes[node.ordinal()].owner;
    }
    return false;
  }
};

zc::Maybe<uint32_t> verifyHirStructure(const auto& candidate, const ast::Tree& tree,
                                       const checker::CheckerIdentityAuthority& identities,
                                       const type::SemanticTypeStore& types) {
  const auto module = candidate.checkedModule.module();
  HirStructure structure{
      types, zc::heapArray<HirNodeStructure>(candidate.sourceNodes.size()), {}, {}, {}, {}, {}, {}};
  for (const auto& visible : identities.modules()) {
    const auto& inventory = visible.definitions();
    for (const auto& def : inventory.identities().definitions()) {
      structure.definitions.upsert(def.handle(), visible.module());
    }
    for (const auto& def : inventory.closureDefinitions()) {
      structure.definitions.upsert(def.definition, visible.module());
    }
    for (const auto& impl : inventory.implAuthorities()) {
      structure.implementations.findOrCreate(impl.implementation,
                                             [&] { return impl.implementation; });
    }
  }

  auto registerPool = [&](const auto& pool, HirPool kind, auto&& verify) {
    return structure.pool(pool, kind, zc::fwd<decltype(verify)>(verify));
  };
  auto leaf = [](const auto&) { return true; };
  auto verifyArgs = [&](const auto& record, bool indirect = false) {
    for (const auto& argument : record.arguments) {
      if (!structure.argument(argument, indirect)) return false;
    }
    return true;
  };
  auto verifyStatements = [&](const auto& statements) {
    for (auto statement : statements) structure.edge(statement, kStatement);
  };

  // Reuse the node's source anchor only for bounds, never for replaying AST
  // lowering. Synthetic nodes need no AST anchor.
  for (size_t id = 1; id < candidate.sourceNodes.size(); ++id) {
    const auto anchor = candidate.sourceNodes[id];
    if (anchor && !tree.contains(anchor)) return static_cast<uint32_t>(id);
  }

  // A pool visit registers its IDs and direct edges together. The subsequent
  // graph walk resolves forward references and checks their enclosing scope.
  ZC_IF_SOME(invalid, registerPool(candidate.declarations, Value, [&](const auto& node) {
               structure.edge(node.pattern, Pattern);
               structure.edge(node.initializer);
               return structure.typeExists(node.declaredType) &&
                      structure.declaration(node.definition, module, node.visibility);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.functions, Function, [&](const auto& node) {
               auto& entry = structure.nodes[node.node.ordinal()];
               entry.function = node.definition;
               structure.edge(node.body, Block);
               structure.optionalEdge(node.unsafeBlock, UnsafeBlock);
               structure.optionalEdge(node.writeUnsafeBlock, UnsafeBlock);
               for (const auto& parameter : node.parameters) {
                 if (!structure.addParameter(node.node, parameter)) return false;
               }
               ZC_IF_SOME(receiver, node.receiver) {
                 if (!structure.addParameter(node.node, receiver)) return false;
                 entry.receiverType = receiver.type;
               }
               ZC_IF_SOME(erasure, node.returnErasure) {
                 if (!structure.erasure(erasure)) return false;
               }
               ZC_IF_SOME(tag, node.errorUnwrapTagType) {
                 if (!isI32SemanticType(types, tag)) return false;
               }
               ZC_IF_SOME(boolean, node.errorUnwrapBoolType) {
                 if (!isBoolSemanticType(types, boolean)) return false;
               }
               return node.returnsErrorUnwrapCall == (node.errorUnwrapTagType != zc::none) &&
                      node.returnsErrorUnwrapCall == (node.errorUnwrapBoolType != zc::none) &&
                      structure.declaration(node.definition, module, node.visibility);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.blocks, Block, [&](const auto& node) {
               verifyStatements(node.statements);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.returns, Return, [&](const auto& node) {
               structure.edge(node.value);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.patterns, Pattern, [&](const auto& node) {
               return structure.typeExists(node.scrutineeType) &&
                      structure.defines(node.binding, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.expressions, Literal, leaf)) { return invalid; }
  ZC_IF_SOME(invalid, registerPool(candidate.aggregates, Aggregate, [&](const auto& node) {
               if (!structure.definition(node.definition)) return false;
               for (const auto& element : node.elements) {
                 if (!structure.definition(element.field) || !structure.typeExists(element.type))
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
  ZC_IF_SOME(invalid, registerPool(candidate.errorUnions, ErrorUnion, [&](const auto& node) {
               structure.edge(node.payload);
               return node.tag < 2 && structure.typeExists(node.successType) &&
                      structure.typeExists(node.residualType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.locals, Local, [&](const auto& node) {
               structure.optionalEdge(node.initializer);
               ZC_IF_SOME(erasure, node.erasure) {
                 if (node.initializer == zc::none || !structure.erasure(erasure)) return false;
               }
               return node.local.isValid();
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.localWrites, LocalWrite, [&](const auto& node) {
               structure.edge(node.value);
               ZC_IF_SOME(field, node.field) {
                 if (!structure.definition(field)) return false;
               }
               return node.kind == HirLocalWriteKind::Initialize ||
                      node.kind == HirLocalWriteKind::Overwrite;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.localReferences, LocalReference, leaf)) {
    return invalid;
  }
  auto projection = [&](const auto& node) {
    return structure.definition(node.field) && structure.typeExists(node.receiverType);
  };
  ZC_IF_SOME(invalid, registerPool(candidate.localFieldProjections, LocalField, projection)) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(candidate.parameterFieldProjections, ParameterField, projection)) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(candidate.parameterFieldWrites, ParameterWrite, [&](const auto& node) {
               structure.edge(node.value);
               return projection(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(candidate.rawPointerWrites, RawPointerWrite, [&](const auto& node) {
               structure.edge(node.value);
               return structure.typeExists(node.pointerType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.parameterReferences, ParameterReference, leaf)) {
    return invalid;
  }
  auto borrow = [&](const auto& node) { return structure.typeExists(node.sourceType); };
  ZC_IF_SOME(invalid, registerPool(candidate.parameterReborrows, ParameterReborrow, borrow)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.localBorrows, LocalBorrow, borrow)) { return invalid; }
  ZC_IF_SOME(invalid, registerPool(candidate.calls, Call, [&](const auto& node) {
               ZC_IF_SOME(substitution, node.substitution) {
                 if (!substitution.belongsTo(types.context())) return false;
               }
               ZC_IF_SOME(witnesses, node.witnesses) {
                 if (!witnesses.belongsTo(types.context())) return false;
               }
               return structure.definition(node.callee) && structure.typeExists(node.calleeType) &&
                      (node.substitution == zc::none) == (node.witnesses == zc::none) &&
                      verifyArgs(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(candidate.closureAddresses, ClosureAddress, [&](const auto& node) {
               return structure.defines(node.closure, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.indirectCalls, IndirectCall, [&](const auto& node) {
               structure.edge(node.function, LocalReference);
               return structure.defines(node.callee, module) && verifyArgs(node, true);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.receiverCalls, ReceiverCall, [&](const auto& node) {
               if (node.receiver.isValid()) structure.edge(node.receiver);
               ZC_IF_SOME(interface, node.interface) {
                 if (!structure.definition(interface)) return false;
               }
               return structure.definition(node.callee) && structure.typeExists(node.calleeType) &&
                      structure.typeExists(node.receiverSourceType) &&
                      structure.typeExists(node.receiverType) && verifyArgs(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.taskSpawns, TaskSpawn, [&](const auto& node) {
               structure.edge(node.argument, Literal | LocalReference | ParameterReference,
                              HirEdgeType::I64);
               return structure.definition(node.callee) &&
                      structure.defines(node.entryCallee, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.taskJoins, TaskJoin, [&](const auto& node) {
               structure.edge(node.handle, LocalReference | ParameterReference,
                              HirEdgeType::TaskHandle);
               return structure.definition(node.callee) &&
                      isI64SemanticType(types, node.resultType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.unsafeBlocks, UnsafeBlock, [&](const auto& node) {
               structure.edge(node.body, kExpression | RawPointerWrite);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(candidate.primitiveBinaryOperations, Binary, [&](const auto& node) {
               structure.edge(node.left);
               structure.edge(node.right);
               return structure.typeExists(node.operandType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.conditionals, Conditional, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               structure.edge(node.thenReturnValue);
               structure.edge(node.elseReturnValue);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.loops, Loop, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               verifyStatements(node.body);
               if (node.breakCondition.isValid())
                 structure.edge(node.breakCondition, kExpression, HirEdgeType::Bool);
               return (node.breakSpan == zc::none || node.continueSpan == zc::none) &&
                      (!node.breakTargetsEnclosing || node.breakSpan != zc::none) &&
                      (!node.continueTargetsEnclosing || node.continueSpan != zc::none);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(candidate.conditionalLocalWrites, ConditionalWrite,
                                   [&](const auto& node) {
                                     structure.edge(node.condition, kExpression, HirEdgeType::Bool);
                                     structure.edge(node.thenWrite, LocalWrite);
                                     structure.edge(node.elseWrite, LocalWrite);
                                     return node.thenWrite != node.elseWrite;
                                   })) {
    return invalid;
  }

  zc::Vector<HirStructure::Visit> stack;
  for (const auto& declaration : candidate.declarations) {
    const auto invalid = structure.visit(declaration.node, stack);
    if (invalid != 0) return invalid;
  }
  for (const auto& function : candidate.functions) {
    const auto invalid = structure.visit(function.node, stack);
    if (invalid != 0) return invalid;
  }
  for (size_t id = 1; id < structure.nodes.size(); ++id) {
    const auto& node = structure.nodes[id];
    if (node.pool != 0 && !node.owner.isValid()) return static_cast<uint32_t>(id);
  }

  // A local ordinal and a parameter key identify storage within the enclosing
  // function. Check them after the graph walk establishes each node's owner.
  for (const auto& local : candidate.locals) {
    const auto owner = structure.nodes[local.node.ordinal()].owner;
    const auto key = localKey(owner, local.local);
    if (structure.nodes[owner.ordinal()].pool != Function || structure.locals.contains(key)) {
      return local.node.ordinal();
    }
    structure.locals.insert(key);
  }
  auto localUse = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      if (!structure.localReference(record.node, record.local)) return record.node.ordinal();
    }
    return zc::none;
  };
  auto parameterUse = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      if (!structure.parameterReference(record.node, record.parameter))
        return record.node.ordinal();
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, localUse(candidate.localWrites)) { return invalid; }
  ZC_IF_SOME(invalid, localUse(candidate.localReferences)) { return invalid; }
  ZC_IF_SOME(invalid, localUse(candidate.localFieldProjections)) { return invalid; }
  ZC_IF_SOME(invalid, localUse(candidate.localBorrows)) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(candidate.parameterReferences)) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(candidate.parameterFieldProjections)) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(candidate.parameterFieldWrites)) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(candidate.rawPointerWrites)) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(candidate.parameterReborrows)) { return invalid; }
  for (const auto& record : candidate.parameterReborrows) {
    ZC_IF_SOME(alias, record.sourceAlias) {
      if (!structure.localReference(record.node, alias)) return record.node.ordinal();
    }
  }
  for (const auto& call : candidate.receiverCalls) {
    if (call.receiver.isValid()) continue;
    // A shared self-call forwards the enclosing function's receiver parameter.
    const auto owner = structure.nodes[call.node.ordinal()].owner;
    const auto receiverType = structure.nodes[owner.ordinal()].receiverType;
    if (receiverType != call.receiverSourceType || receiverType != call.receiverType ||
        call.receiverMode != checker::checked::ReceiverMode::Shared ||
        call.receiverAdjustments.size() != 1 ||
        call.receiverAdjustments[0] != checker::checked::ReceiverAdjustmentStep::ReborrowShared ||
        !call.arguments.empty() || call.interface != zc::none) {
      return call.node.ordinal();
    }
  }
  auto callUses = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      for (const auto& argument : record.arguments) {
        ZC_IF_SOME(local, argument.local) {
          if (!structure.localReference(record.node, local)) return record.node.ordinal();
        }
        ZC_IF_SOME(parameter, argument.parameter) {
          if (argument.value == zc::none) {
            if (!structure.parameterReference(record.node, parameter)) return record.node.ordinal();
            continue;
          }
          // An indirect-call literal can name its callee's declared parameter.
          const auto owner = structure.parameters.find(parameter.bytes());
          if (owner == zc::none ||
              structure.nodes[ZC_ASSERT_NONNULL(owner).ordinal()].function != record.callee) {
            return record.node.ordinal();
          }
        }
      }
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, callUses(candidate.calls)) { return invalid; }
  ZC_IF_SOME(invalid, callUses(candidate.indirectCalls)) { return invalid; }
  return callUses(candidate.receiverCalls);
}

}  // namespace

ir::IrOperationResult<VerifiedHirModule> HirVerifier::verify(HirModuleCandidate&& candidate) {
  const auto module = candidate.impl->checkedModule.module();
  auto retainedBoundModule = candidate.impl->checkedModule.retainAdmittedBoundModule();
  auto retainedIdentities = candidate.impl->checkedModule.retainIdentityAuthority();
  const auto& checked = candidate.impl->checkedModule;
  const auto& checkedRepository = checked.checkedRepository();
  auto borrowEvidenceCapability = checked.borrowEvidenceCapability();
  const auto& semanticTypeStore = checked.semanticTypes();
  if (retainedIdentities.semanticContext() != checked.semanticContext() ||
      retainedIdentities.fingerprint().digest() != checked.contextFingerprint().digest() ||
      retainedBoundModule.module() != module ||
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
      semanticTypeStore, zc::mv(candidate.impl->declarations), zc::mv(candidate.impl->functions),
      zc::mv(candidate.impl->blocks), zc::mv(candidate.impl->returns),
      zc::mv(candidate.impl->patterns), zc::mv(candidate.impl->expressions),
      zc::mv(candidate.impl->aggregates), zc::mv(candidate.impl->errorUnions),
      zc::mv(candidate.impl->locals), zc::mv(candidate.impl->localWrites),
      zc::mv(candidate.impl->localReferences), zc::mv(candidate.impl->localFieldProjections),
      zc::mv(candidate.impl->parameterFieldProjections),
      zc::mv(candidate.impl->parameterFieldWrites), zc::mv(candidate.impl->rawPointerWrites),
      zc::mv(candidate.impl->parameterReferences), zc::mv(candidate.impl->parameterReborrows),
      zc::mv(candidate.impl->localBorrows), zc::mv(candidate.impl->calls),
      zc::mv(candidate.impl->closureAddresses), zc::mv(candidate.impl->indirectCalls),
      zc::mv(candidate.impl->receiverCalls), zc::mv(candidate.impl->taskSpawns),
      zc::mv(candidate.impl->taskJoins), zc::mv(candidate.impl->unsafeBlocks),
      zc::mv(candidate.impl->primitiveBinaryOperations), zc::mv(candidate.impl->conditionals),
      zc::mv(candidate.impl->loops), zc::mv(candidate.impl->conditionalLocalWrites));
  return ir::IrOperationResult<VerifiedHirModule>::verified(VerifiedHirModule(zc::mv(impl)));
}

}  // namespace zomlang::compiler::hir
