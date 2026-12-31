// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-module.h"

#include <cstdint>

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-dump.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-structure.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/encoding.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir {
using namespace detail;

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
  return dumpHirNodes(*this, impl->identities, impl->semanticTypes, zc::mv(output));
}

zc::Maybe<uint32_t> detail::verifyHirStructure(
    const HirNodeBuilder& builder, const ir::SourceFileTable& sources, const ast::Tree& tree,
    identity::ModuleId module, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& types,
    const checker::cross_module::ImportedSignatureView* importedSignatures) {
  const auto& table = builder.table;
  const auto anchors = builder.sourceNodes.asPtr();
  if (anchors.size() != table.size()) return uint32_t{0};
  HirStructure structure{
      types, table, zc::heapArray<HirNodeStructure>(table.size() + 1), {}, {}, {}, {}, {}, {}};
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

  zc::HashMap<identity::DefId, size_t> declarationIndex;
  declarationIndex.reserve(table.declarations().size());
  for (size_t index = 0; index < table.declarations().size(); ++index) {
    const auto definition = table.declarations()[index].definition;
    if (declarationIndex.find(definition) == zc::none) {
      declarationIndex.insert(definition, index);
    }
  }
  auto registerPool = [&](const auto& pool, HirPool kind, auto&& verify) {
    return structure.pool(pool, kind, [&](const auto& record) {
      if (!sources.contains(record.sourceSpan)) { return false; }
      if constexpr (requires { record.valueSpan; }) {
        if (!sources.contains(record.valueSpan)) { return false; }
      }
      if constexpr (requires { record.initializerSpan; }) {
        ZC_IF_SOME(span, record.initializerSpan) {
          if (!sources.contains(span)) { return false; }
        }
      }
      if constexpr (requires { record.breakSpan; }) {
        ZC_IF_SOME(span, record.breakSpan) {
          if (!sources.contains(span)) { return false; }
        }
        ZC_IF_SOME(span, record.continueSpan) {
          if (!sources.contains(span)) { return false; }
        }
      }
      return verify(record);
    });
  };
  auto leaf = [](const auto&) { return true; };
  auto verifyArgs = [&](const auto& record) {
    uint32_t previous = record.node.ordinal();
    if constexpr (requires { record.receiver; }) {
      if (record.receiver.isValid()) previous = record.receiver.ordinal();
    }
    for (const auto& argument : record.arguments) {
      if (!sources.contains(argument.sourceSpan) || !structure.argument(argument)) return false;
      ZC_IF_SOME(expression, argument.expression) {
        if (expression.ordinal() <= previous) return false;
        previous = expression.ordinal();
        structure.edge(expression, kExpression, HirEdgeType::Any, argument.type);
      }
    }
    return true;
  };
  auto orderedOperand = [&](HirNodeId value, uint32_t& previous, identity::SemanticTypeId type) {
    if (value.ordinal() <= previous) return false;
    previous = value.ordinal();
    structure.edge(value, kExpression, HirEdgeType::Any, type);
    return true;
  };
  auto verifyStatements = [&](const auto& statements) {
    for (auto statement : statements) structure.edge(statement, kStatement);
  };
  const auto expressionEdge = [&](HirNodeId owner, HirNodeId value, identity::SemanticTypeId type) {
    if (table.dynUpcasts(value) != zc::none) {
      structure.edge(value, DynUpcast, HirEdgeType::Any, type);
      return value.ordinal() > owner.ordinal();
    }
    structure.edge(value);
    return true;
  };

  // Reuse the node's source anchor only for bounds, never for replaying AST
  // lowering. Synthetic nodes need no AST anchor.
  for (size_t index = 0; index < anchors.size(); ++index) {
    const auto anchor = anchors[index];
    if (anchor && !tree.contains(anchor)) return static_cast<uint32_t>(index + 1);
  }

  // A pool visit registers its IDs and direct edges together. The subsequent
  // graph walk resolves forward references and checks their enclosing scope.
  if (auto invalid = registerPool(table.declarations(), Value,
                                  [&](const auto& node) {
                                    structure.edge(node.pattern, Pattern);
                                    structure.edge(node.initializer);
                                    return structure.typeExists(node.declaredType) &&
                                           structure.declaration(node.definition, module,
                                                                 node.visibility);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.functions(), Function,
          [&](const auto& node) {
            auto& entry = structure.nodes[node.node.ordinal()];
            entry.function = node.definition;
            structure.edge(node.body, Block);
            structure.optionalEdge(node.unsafeBlock, UnsafeBlock);
            for (const auto& parameter : node.parameters) {
              // A structural union is never an ordinary parameter type.
              if (isUnionSemanticType(types, parameter.type) ||
                  !sources.contains(parameter.sourceSpan) ||
                  !structure.addParameter(node.node, parameter)) {
                return false;
              }
            }
            ZC_IF_SOME(receiver, node.receiver) {
              if (isUnionSemanticType(types, receiver.type) ||
                  !sources.contains(receiver.sourceSpan) ||
                  !structure.addParameter(node.node, receiver)) {
                return false;
              }
              entry.receiverType = receiver.type;
            }
            // A union result is admitted only as a raising callable's
            // canonical carrier; the success component itself is never a
            // structural union.
            if (isUnionSemanticType(types, node.resultType) && node.successType == zc::none) {
              return false;
            }
            ZC_IF_SOME(erasure, node.returnErasure) {
              if (!structure.nativeErasure(erasure, node.resultType)) return false;
            }
            // A raising callable carries the canonical error union
            // `success | raises`; both components must be present together
            // and the result type must decompose into exactly that shape.
            if ((node.successType != zc::none) != (node.raisesType != zc::none)) return false;
            ZC_IF_SOME(success, node.successType) {
              const auto raises = ZC_ASSERT_NONNULL(node.raisesType);
              if (!structure.typeExists(success) || !structure.typeExists(raises) ||
                  success == raises || isUnionSemanticType(types, success)) {
                return false;
              }
              const auto shape =
                  type::semantic::errorUnionShapeOfType(types, node.resultType, success);
              const auto declared = type::semantic::flattenErrorUnionShape(types, success, raises);
              if (shape == zc::none || declared == zc::none ||
                  !sameErrorUnionResiduals(ZC_ASSERT_NONNULL(shape), ZC_ASSERT_NONNULL(declared))) {
                return false;
              }
            }
            return structure.declaration(node.definition, module, node.visibility);
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.blocks(), Block,
                                  [&](const auto& node) {
                                    verifyStatements(node.statements);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.scopeStatements(), ScopeStatement,
                                  [&](const auto& node) {
                                    verifyStatements(node.statements);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.discards(), Discard,
                                  [&](const auto& node) {
                                    structure.edge(node.value, kExpression);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.unsafeStatements(), UnsafeStatement,
                                  [&](const auto& node) {
                                    verifyStatements(node.statements);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.scopeExpressions(), ScopeExpression,
                                  [&](const auto& node) {
                                    verifyStatements(node.statements);
                                    structure.edge(node.value);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.returns(), Return,
                                  [&](const auto& node) {
                                    return !node.value.isValid() ||
                                           expressionEdge(node.node, node.value, node.resultType);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.errorOperators(), ErrorOperator,
          [&](const auto& node) {
            if (node.kind != checker::checked::ErrorOperatorKind::Propagate &&
                node.kind != checker::checked::ErrorOperatorKind::ForcedUnwrap) {
              return false;
            }
            if (!structure.typeExists(node.operandType) ||
                !structure.typeExists(node.residualType) ||
                !isI32SemanticType(types, node.tagType) ||
                !isBoolSemanticType(types, node.predicateType) ||
                node.operand.ordinal() <= node.node.ordinal()) {
              return false;
            }
            // The operand union must decompose into the produced success
            // type plus the declared residual component.
            const auto shape =
                type::semantic::errorUnionShapeOfType(types, node.operandType, node.type);
            const auto declared =
                type::semantic::flattenErrorUnionShape(types, node.type, node.residualType);
            if (shape == zc::none || declared == zc::none ||
                !sameErrorUnionResiduals(ZC_ASSERT_NONNULL(shape), ZC_ASSERT_NONNULL(declared))) {
              return false;
            }
            structure.edge(node.operand, kExpression, HirEdgeType::Any, node.operandType);
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.errorUnionConstructions(), ErrorUnionConstruction,
          [&](const auto& node) {
            if (!structure.typeExists(node.type) || !structure.typeExists(node.valueType) ||
                !structure.typeExists(node.successType) ||
                !structure.typeExists(node.residualType) ||
                !isI32SemanticType(types, node.tagType) ||
                !isBoolSemanticType(types, node.predicateType) ||
                node.value.ordinal() <= node.node.ordinal()) {
              return false;
            }
            const auto shape =
                type::semantic::errorUnionShapeOfType(types, node.type, node.successType);
            const auto declared =
                type::semantic::flattenErrorUnionShape(types, node.successType, node.residualType);
            if (shape == zc::none || declared == zc::none ||
                !sameErrorUnionResiduals(ZC_ASSERT_NONNULL(shape), ZC_ASSERT_NONNULL(declared))) {
              return false;
            }
            bool acceptable = node.valueType == node.type || node.valueType == node.successType;
            if (!acceptable) {
              acceptable = ZC_ASSERT_NONNULL(shape).tagFor(node.valueType) != zc::none;
            }
            if (!acceptable) {
              const auto lookup = types.get(node.valueType);
              if (!lookup.template is<type::SemanticTypeLookup>()) return false;
              const auto& data = lookup.template get<type::SemanticTypeLookup>().data();
              acceptable =
                  data.template is<type::semantic::UnionTypeData>() &&
                  type::semantic::errorUnionShapeOfType(types, node.valueType, node.successType) !=
                      zc::none &&
                  type::semantic::errorUnionAlternativesContained(types, node.valueType, node.type);
            }
            if (!acceptable) return false;
            structure.edge(node.value, kExpression, HirEdgeType::Any, node.valueType);
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.patterns(), Pattern,
                                  [&](const auto& node) {
                                    return structure.typeExists(node.scrutineeType) &&
                                           structure.defines(node.binding, module);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.expressions(), Literal, leaf); invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  const auto closedDyn = [&](identity::SemanticTypeId id) {
    auto type = types.get(id);
    if (!type.is<type::SemanticTypeLookup>()) return false;
    const auto& data = type.get<type::SemanticTypeLookup>().data();
    return data.is<type::semantic::ExistentialTypeData>() &&
           data.get<type::semantic::ExistentialTypeData>().additionalInterfaces.empty() &&
           !type::semantic::containsOpenType(types, id);
  };
  if (auto invalid = registerPool(
          table.dynUpcasts(), DynUpcast,
          [&](const auto& node) {
            structure.edge(node.operand, LocalReference | ParameterReference | Call | DynUpcast,
                           HirEdgeType::Any, node.sourceType);
            return node.operand.ordinal() > node.node.ordinal() && closedDyn(node.sourceType) &&
                   closedDyn(node.type);
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.aggregates(), Aggregate,
          [&](const auto& node) {
            if (!structure.definition(node.definition) ||
                (!node.elements.empty() && !node.evaluatedElements.empty()))
              return false;
            for (const auto& element : node.elements) {
              if (!sources.contains(element.sourceSpan) || !structure.definition(element.field) ||
                  !structure.typeExists(element.type))
                return false;
              ZC_IF_SOME(erasure, element.erasure) {
                if (!structure.erasure(erasure)) return false;
              }
              for (const auto& concrete : element.concreteElements) {
                if (!structure.definition(concrete.field) || !structure.typeExists(concrete.type))
                  return false;
              }
            }
            zc::HashSet<identity::DefId> fields;
            for (const auto& element : node.evaluatedElements) {
              if (!sources.contains(element.sourceSpan) || !structure.definition(element.field) ||
                  !structure.typeExists(element.type) || fields.contains(element.field))
                return false;
              fields.insert(element.field);
              structure.edge(element.expression, kExpression, HirEdgeType::Any, element.type);
            }
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid =
          registerPool(table.locals(), Local,
                       [&](const auto& node) {
                         ZC_IF_SOME(initializer, node.initializer) {
                           if (!expressionEdge(node.node, initializer, node.type)) return false;
                         }
                         ZC_IF_SOME(erasure, node.erasure) {
                           if (node.initializer == zc::none || !structure.erasure(erasure))
                             return false;
                         }
                         return node.local.isValid();
                       });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.localWrites(), LocalWrite,
          [&](const auto& node) {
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
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.localReferences(), LocalReference, leaf);
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.globalReferences(), GlobalReference,
          [&](const auto& node) {
            if (node.category != HirValueCategory::Place ||
                !structure.definition(node.definition)) {
              return false;
            }
            auto target = declarationIndex.find(node.definition);
            if (target != zc::none) {
              if (!structure.defines(node.definition, module)) return false;
              const auto& declaration = table.declarations()[ZC_ASSERT_NONNULL(target)];
              return declaration.definitionKind == identity::DefinitionKind::Static &&
                     declaration.declaredType == node.type && declaration.inferredType == node.type;
            }
            if (structure.defines(node.definition, module)) return false;
            if (importedSignatures == nullptr) return false;
            auto signature = importedSignatures->lookupDefinition(node.definition);
            if (signature == zc::none) {
              signature = importedSignatures->supportDefinition(node.definition);
            }
            if (signature == zc::none) return false;
            if (ZC_ASSERT_NONNULL(signature).definitionKind != identity::DefinitionKind::Static) {
              return false;
            }
            const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
            if (!payload.template is<checker::signature::ValueSignature>()) return false;
            const auto& value = payload.template get<checker::signature::ValueSignature>();
            return value.mutability == type::semantic::Mutability::Const && value.type == node.type;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.runtimeInitializers(), RuntimeInitializer,
                                  [&](const auto& node) {
                                    return verifyRuntimeInitializerRecord(node, structure, table,
                                                                          declarationIndex, module,
                                                                          identities);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.localIndexProjections(), LocalIndex,
                                  [&](const auto& node) {
                                    structure.edge(node.index, kExpression,
                                                   HirEdgeType::IntegerIndex);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  auto projection = [&](const auto& node) {
    return structure.definition(node.field) && structure.typeExists(node.receiverType);
  };
  if (auto invalid = registerPool(table.localFieldProjections(), LocalField, projection);
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.parameterFieldProjections(), ParameterField, projection);
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.parameterFieldWrites(), ParameterWrite,
                                  [&](const auto& node) {
                                    structure.edge(node.value);
                                    return projection(node);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.parameterReferences(), ParameterReference, leaf);
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid =
          registerPool(table.borrows(), Borrow,
                       [&](const auto& node) {
                         const auto result = hirIndirection(types, node.type);
                         structure.edge(node.place, kPlace, HirEdgeType::Any, node.sourceType);
                         ZC_IF_SOME(reference, result) {
                           return !reference.isRawPointer && reference.pointee == node.sourceType &&
                                  reference.mutability == node.mutability;
                         }
                         return false;
                       });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.pointerCasts(), PointerCast,
          [&](const auto& node) {
            structure.edge(node.operand, kExpression, HirEdgeType::Any, node.sourceType);
            if (node.kind == checker::checked::CastKind::RawPointerReinterpret) {
              structure.nodes[node.node.ordinal()].unacknowledgedUnsafe = node.node;
            }
            return node.sourceType != node.type &&
                   checker::checked::pointerCastKind(types, node.sourceType, node.type) ==
                       node.kind;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.dereferences(), Dereference,
          [&](const auto& node) {
            structure.edge(node.operand, kExpression, HirEdgeType::Any, node.sourceType);
            if (node.isRawPointer) {
              if (structure.isReference(node.type)) return false;
              structure.nodes[node.node.ordinal()].unacknowledgedUnsafe = node.node;
            }
            ZC_IF_SOME(source, hirIndirection(types, node.sourceType)) {
              return source.isRawPointer == node.isRawPointer && source.pointee == node.type;
            }
            return false;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.dereferenceWrites(), DereferenceWrite,
          [&](const auto& node) {
            structure.edge(node.target, kExpression, HirEdgeType::Any, node.targetType);
            structure.edge(node.value, kExpression, HirEdgeType::Any, node.type);
            if (node.isRawPointer) {
              if (!sources.contains(node.targetSpan)) return false;
              if (structure.isReference(node.type)) return false;
              structure.nodes[node.node.ordinal()].unacknowledgedUnsafe = node.node;
            }
            ZC_IF_SOME(target, hirIndirection(types, node.targetType)) {
              if (target.isRawPointer != node.isRawPointer ||
                  target.mutability != type::semantic::Mutability::Mutable)
                return false;
              ZC_IF_SOME(field, node.field) {
                return fieldOf(identities, types, target.pointee, field) &&
                       mutableField(identities, field);
              }
              return target.pointee == node.type;
            }
            return false;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid =
          registerPool(table.fieldProjections(), FieldProjection,
                       [&](const auto& node) {
                         structure.edge(node.object, kPlace, HirEdgeType::Any, node.receiverType);
                         return fieldOf(identities, types, node.receiverType, node.field);
                       });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid =
          registerPool(table.indexProjections(), IndexProjection,
                       [&](const HirIndexProjectionExpression& node) {
                         structure.edge(node.object, kPlace, HirEdgeType::Any, node.arrayType);
                         structure.edge(node.index, kExpression, HirEdgeType::IntegerIndex);
                         const auto array = types.get(node.arrayType);
                         if (!array.is<type::SemanticTypeLookup>()) return false;
                         const auto& data = array.get<type::SemanticTypeLookup>().data();
                         return data.is<type::semantic::FixedArrayTypeData>() &&
                                data.get<type::semantic::FixedArrayTypeData>().element == node.type;
                       });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.calls(), Call,
                                  [&](const auto& node) {
                                    ZC_IF_SOME(substitution, node.substitution) {
                                      if (!substitution.belongsTo(types.context())) return false;
                                    }
                                    ZC_IF_SOME(witnesses, node.witnesses) {
                                      if (!witnesses.belongsTo(types.context())) return false;
                                    }
                                    return structure.definition(node.callee) &&
                                           structure.typeExists(node.calleeType) &&
                                           (node.substitution == zc::none) ==
                                               (node.witnesses == zc::none) &&
                                           verifyArgs(node);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid =
          registerPool(table.tupleAggregates(), TupleAggregate,
                       [&](const auto& node) {
                         const auto type = hirType<type::semantic::TupleTypeData>(types, node.type);
                         if (type == zc::none) return false;
                         const auto& elements = ZC_ASSERT_NONNULL(type).elements;
                         if (elements.size() != node.elements.size()) return false;
                         auto previous = node.node.ordinal();
                         for (size_t index = 0; index < elements.size(); ++index) {
                           if (!orderedOperand(node.elements[index], previous, elements[index]))
                             return false;
                         }
                         return true;
                       });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.arrayAggregates(), ArrayAggregate,
          [&](const auto& node) {
            const auto array = hirType<type::semantic::FixedArrayTypeData>(types, node.type);
            if (array == zc::none || ZC_ASSERT_NONNULL(array).length != node.elements.size()) {
              return false;
            }
            auto previous = node.node.ordinal();
            for (const auto element : node.elements) {
              if (!orderedOperand(element, previous, ZC_ASSERT_NONNULL(array).element)) {
                return false;
              }
            }
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.tupleProjections(), TupleProjection,
          [&](const auto& node) {
            const auto tuple = hirType<type::semantic::TupleTypeData>(types, node.tupleType);
            if (tuple == zc::none) return false;
            const auto& elements = ZC_ASSERT_NONNULL(tuple).elements;
            auto previous = node.node.ordinal();
            return node.index < elements.size() && elements[node.index] == node.type &&
                   orderedOperand(node.object, previous, node.tupleType);
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.enumConstructions(), EnumConstruction,
          [&](const auto& node) {
            const auto nominal = hirType<type::semantic::NominalTypeData>(types, node.type);
            if (nominal == zc::none || ZC_ASSERT_NONNULL(nominal).definition != node.definition ||
                type::semantic::containsOpenType(types, node.type) ||
                !isI32SemanticType(types, node.tagType) || node.tag.integerValue() == zc::none ||
                !structure.definition(node.variant)) {
              return false;
            }
            auto previous = node.node.ordinal();
            for (const auto& element : node.elements) {
              if (!sources.contains(element.sourceSpan) || element.field != node.definition ||
                  !structure.typeExists(element.type) ||
                  !orderedOperand(element.expression, previous, element.type)) {
                return false;
              }
            }
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.functionAddresses(), FunctionAddress,
                                  [&](const auto& node) {
                                    const auto type = hirType<type::semantic::FunctionTypeData>(
                                        types, node.functionType);
                                    return type != zc::none && structure.definition(node.function);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.functionValueCalls(), FunctionValueCall,
          [&](const auto& node) {
            const auto type = hirType<type::semantic::FunctionTypeData>(types, node.functionType);
            if (type == zc::none) return false;
            const auto& callable = ZC_ASSERT_NONNULL(type);
            if (callable.raises == zc::none) {
              if (callable.success != node.resultType) return false;
            } else {
              // The success component itself is never a structural union;
              // only the synthesized carrier may be one.
              if (isUnionSemanticType(types, callable.success)) return false;
              const auto shape =
                  type::semantic::errorUnionShapeOfType(types, node.resultType, callable.success);
              const auto declared = type::semantic::flattenErrorUnionShape(
                  types, callable.success, ZC_ASSERT_NONNULL(callable.raises));
              if (shape == zc::none || declared == zc::none ||
                  !sameErrorUnionResiduals(ZC_ASSERT_NONNULL(shape), ZC_ASSERT_NONNULL(declared))) {
                return false;
              }
            }
            auto previous = node.node.ordinal();
            if (callable.parameters.size() != node.arguments.size() ||
                !supportsFunctionValueResult(types, node.resultType) ||
                !orderedOperand(node.function, previous, node.functionType)) {
              return false;
            }
            for (size_t index = 0; index < node.arguments.size(); ++index) {
              const auto& argument = node.arguments[index];
              if (!sources.contains(argument.sourceSpan) || !structure.argument(argument) ||
                  argument.type != callable.parameters[index] || argument.expression == zc::none ||
                  !orderedOperand(ZC_ASSERT_NONNULL(argument.expression), previous,
                                  argument.type)) {
                return false;
              }
            }
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.closureEnvironments(), ClosureEnvironment,
          [&](const HirClosureEnvironmentExpression& node) {
            if (!structure.defines(node.closure, module) || node.captures.empty()) return false;
            auto previous = node.node.ordinal();
            for (const auto& capture : node.captures) {
              if (capture.place.ordinal() <= previous || !structure.typeExists(capture.fieldType))
                return false;
              previous = capture.place.ordinal();
              structure.edge(capture.place, kPlace, HirEdgeType::Any, capture.type);
            }
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.closureCalls(), ClosureCall,
          [&](const HirClosureCallExpression& node) {
            const auto pointer = hirIndirection(types, node.environmentPointerType);
            if (!structure.defines(node.closure, module) || pointer == zc::none ||
                ZC_ASSERT_NONNULL(pointer).isRawPointer ||
                ZC_ASSERT_NONNULL(pointer).pointee != node.environmentType ||
                ZC_ASSERT_NONNULL(pointer).mutability != type::semantic::Mutability::Mutable ||
                node.environment.ordinal() <= node.node.ordinal()) {
              return false;
            }
            structure.edge(node.environment, ClosureEnvironment | LocalReference, HirEdgeType::Any,
                           node.environmentType);
            auto previous = node.environment.ordinal();
            for (const auto& argument : node.arguments) {
              if (!sources.contains(argument.sourceSpan) || !structure.argument(argument) ||
                  argument.expression == zc::none ||
                  !orderedOperand(ZC_ASSERT_NONNULL(argument.expression), previous,
                                  argument.type)) {
                return false;
              }
            }
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.placeWrites(), PlaceWrite,
                                  [&](const HirPlaceWriteStatement& node) {
                                    structure.edge(node.place, kPlace, HirEdgeType::Any, node.type);
                                    auto previous = node.place.ordinal();
                                    return previous > node.node.ordinal() &&
                                           orderedOperand(node.value, previous, node.type);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.receiverCalls(), ReceiverCall,
          [&](const auto& node) {
            if (node.receiver.isValid() &&
                !expressionEdge(node.node, node.receiver, node.receiverSourceType)) {
              return false;
            }
            ZC_IF_SOME(interface, node.interface) {
              if (!structure.definition(interface)) return false;
            }
            ZC_IF_SOME(substitution, node.substitution) {
              if (!substitution.belongsTo(types.context())) return false;
            }
            ZC_IF_SOME(witnesses, node.witnesses) {
              if (!witnesses.belongsTo(types.context())) return false;
            }
            // Generic evidence is emitted only for static direct/impl
            // calls; a dyn dispatch keeps both handles absent.
            const bool evidencePaired =
                (node.substitution == zc::none) == (node.witnesses == zc::none);
            const bool dynHasNoEvidence =
                node.interface == zc::none || node.substitution == zc::none;
            return evidencePaired && dynHasNoEvidence && structure.definition(node.callee) &&
                   structure.typeExists(node.calleeType) &&
                   structure.typeExists(node.receiverSourceType) &&
                   structure.typeExists(node.receiverType) && verifyArgs(node);
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.taskSpawns(), TaskSpawn,
          [&](const auto& node) {
            structure.edge(node.argument, Literal | LocalReference | ParameterReference,
                           HirEdgeType::I64);
            return structure.definition(node.callee) && structure.defines(node.entryCallee, module);
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.taskJoins(), TaskJoin,
                                  [&](const auto& node) {
                                    structure.edge(node.handle, LocalReference | ParameterReference,
                                                   HirEdgeType::TaskHandle);
                                    return structure.definition(node.callee) &&
                                           isI64SemanticType(types, node.resultType);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.unsafeBlocks(), UnsafeBlock,
          [&](const auto& node) {
            verifyStatements(node.statements);
            if (!node.body.isValid()) {
              return primitiveKindOf(types, node.type) == type::semantic::PrimitiveKind::Unit;
            }
            if (node.statements.empty()) {
              ZC_IF_SOME(parameter, table.parameterReferences(node.body)) {
                ZC_IF_SOME(pointer, hirIndirection(types, parameter.type)) {
                  if (pointer.isRawPointer && pointer.pointee == node.type) {
                    if (structure.isReference(node.type)) return false;
                    structure.edge(node.body, ParameterReference);
                    return true;
                  }
                }
              }
            }
            structure.edge(node.body, kExpression, HirEdgeType::Any, node.type);
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.primitiveBinaryOperations(), Binary,
                                  [&](const auto& node) {
                                    structure.edge(node.left);
                                    structure.edge(node.right);
                                    return structure.typeExists(node.operandType);
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.conditionals(), Conditional,
                                  [&](const auto& node) {
                                    structure.edge(node.condition, kExpression, HirEdgeType::Bool);
                                    structure.edge(node.thenReturnValue);
                                    structure.edge(node.elseReturnValue);
                                    return true;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.loops(), Loop,
          [&](const auto& node) {
            if (node.condition.isValid()) {
              structure.edge(node.condition, kExpression, HirEdgeType::Bool);
            }
            for (auto statement : node.body) {
              structure.edges.add(HirEdge{statement, kStatement, HirEdgeType::Any, {}, true});
            }
            if (node.update.isValid()) {
              for (const auto statement : node.body) {
                if (statement == node.update) return false;
              }
              structure.edge(node.update, LocalWrite | ParameterWrite | ScopeStatement | Call |
                                              ReceiverCall | DereferenceWrite | PlaceWrite |
                                              Discard | FunctionValueCall | ClosureCall |
                                              UnsafeStatement);
            }
            if (node.breakCondition.isValid())
              structure.edge(node.breakCondition, kExpression, HirEdgeType::Bool);
            return (node.breakSpan == zc::none || node.continueSpan == zc::none) &&
                   (!node.breakTargetsEnclosing || node.breakSpan != zc::none) &&
                   (!node.continueTargetsEnclosing || node.continueSpan != zc::none);
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.conditionalLocalWrites(), ConditionalWrite,
                                  [&](const auto& node) {
                                    structure.edge(node.condition, kExpression, HirEdgeType::Bool);
                                    structure.edge(node.thenWrite, LocalWrite);
                                    if (node.elseWrite.isValid())
                                      structure.edge(node.elseWrite, LocalWrite);
                                    return node.thenWrite != node.elseWrite;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.ifStatements(), If,
                                  [&](const auto& node) {
                                    structure.edge(node.condition, kExpression, HirEdgeType::Bool);
                                    structure.edge(node.thenBlock, Block);
                                    if (node.elseBlock.isValid())
                                      structure.edge(node.elseBlock, Block);
                                    return node.thenBlock != node.elseBlock;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  const auto verifyMatch = [&](const auto& node) {
    constexpr bool expression = requires { node.type; };
    uint64_t bodyPool = Block;
    identity::SemanticTypeId resultType;
    if constexpr (expression) {
      bodyPool = kExpression;
      resultType = node.type;
    }
    auto previous = node.node.ordinal();
    if (!orderedOperand(node.scrutinee, previous, node.scrutineeType)) return false;
    structure.edges.back().entersMatch = !expression;
    for (const auto& arm : node.arms) {
      if (!verifyHirPatternShape(arm.pattern, node.scrutineeType, sources, types, false)) {
        return false;
      }
      if (arm.guard.isValid()) {
        if (arm.guard.ordinal() <= previous) return false;
        previous = arm.guard.ordinal();
        structure.edges.add(
            HirEdge{arm.guard, kExpression, HirEdgeType::Bool, {}, false, arm.body, !expression});
      }
      if (arm.body.ordinal() <= previous) return false;
      previous = arm.body.ordinal();
      structure.edges.add(
          HirEdge{arm.body, bodyPool, HirEdgeType::Any, resultType, false, arm.body, !expression});
    }
    if (!node.defaultArm.isValid()) return !node.arms.empty();
    structure.edge(node.defaultArm, bodyPool, HirEdgeType::Any, resultType);
    structure.edges.back().entersMatch = !expression;
    return node.defaultArm.ordinal() > previous;
  };
  if (auto invalid = registerPool(table.matchStatements(), MatchStatement, verifyMatch);
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.matchExpressions(), MatchExpression, verifyMatch);
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(
          table.forInStatements(), ForInStatement,
          [&](const auto& node) {
            const auto array = hirType<type::semantic::FixedArrayTypeData>(types, node.arrayType);
            const auto index = primitiveKindOf(types, node.indexType);
            auto previous = node.node.ordinal();
            if (array == zc::none || index != type::semantic::PrimitiveKind::Usize ||
                !isBoolSemanticType(types, node.boolType) ||
                !orderedOperand(node.collection, previous, node.arrayType) ||
                node.body.ordinal() <= previous ||
                !verifyHirPatternShape(node.pattern, ZC_ASSERT_NONNULL(array).element, sources,
                                       types, true)) {
              return false;
            }
            structure.edges.add(
                HirEdge{node.body, ScopeStatement, HirEdgeType::Any, {}, true, node.body});
            return true;
          });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);
  if (auto invalid = registerPool(table.loopJumps(), LoopJump,
                                  [&](const auto& node) {
                                    auto& entry = structure.nodes[node.node.ordinal()];
                                    const HirPendingJump pending{node.node, node.targetDepth};
                                    switch (node.kind) {
                                      case HirLoopJumpKind::Break:
                                        entry.unboundBreak = pending;
                                        return true;
                                      case HirLoopJumpKind::Continue:
                                        entry.unboundContinue = pending;
                                        return true;
                                    }
                                    return false;
                                  });
      invalid != zc::none)
    return ZC_ASSERT_NONNULL(invalid);

  zc::Vector<HirStructure::Visit> stack;
  for (const auto& declaration : table.declarations()) {
    const auto invalid = structure.visit(declaration.node, stack);
    if (invalid != 0) return invalid;
  }
  for (const auto& function : table.functions()) {
    const auto invalid = structure.visit(function.node, stack);
    if (invalid != 0) return invalid;
  }
  for (size_t id = 1; id < structure.nodes.size(); ++id) {
    const auto& node = structure.nodes[id];
    const auto ordinal = static_cast<uint32_t>(id);
    if (node.pool != 0 && !node.owner.isValid()) return ordinal;
    if (node.pool == 0 && table.entry(hirId(ordinal)) != zc::none) return ordinal;
  }
  for (const auto& scope : table.scopeExpressions()) {
    if (structure.nodes[scope.value.ordinal()].type != scope.type) return scope.node.ordinal();
  }
  for (const auto& returned : table.returns()) {
    const auto owner = table.functions(structure.nodes[returned.node.ordinal()].owner);
    if (owner == zc::none) return returned.node.ordinal();
    if (!returned.value.isValid()) {
      const auto& function = ZC_ASSERT_NONNULL(owner);
      const auto result = types.get(function.resultType);
      if (returned.resultType != function.resultType || function.returnErasure != zc::none ||
          !result.is<type::SemanticTypeLookup>())
        return returned.node.ordinal();
      const auto& data = result.get<type::SemanticTypeLookup>().data();
      if (!data.is<type::semantic::PrimitiveTypeData>() ||
          data.get<type::semantic::PrimitiveTypeData>().kind != type::semantic::PrimitiveKind::Unit)
        return returned.node.ordinal();
      continue;
    }
    ZC_IF_SOME(erasure, ZC_ASSERT_NONNULL(owner).returnErasure) {
      const auto& operand = structure.nodes[returned.value.ordinal()];
      if (returned.resultType != erasure.targetType || operand.type != erasure.sourceType ||
          returned.value.ordinal() <= returned.node.ordinal() ||
          (operand.pool & (LocalReference | ParameterReference | Aggregate | EnumConstruction)) ==
              0) {
        return returned.node.ordinal();
      }
    }
  }

  // A `?!` operator is legal only inside a raising callable whose declared
  // raises effect accepts the operand residual.
  for (const auto& operation : table.errorOperators()) {
    if (operation.kind != checker::checked::ErrorOperatorKind::Propagate) continue;
    const auto owner = table.functions(structure.nodes[operation.node.ordinal()].owner);
    if (owner == zc::none || ZC_ASSERT_NONNULL(owner).raisesType == zc::none) {
      return operation.node.ordinal();
    }
    const auto raises = ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(owner).raisesType);
    if (!type::semantic::residualAcceptedByRaises(types, operation.residualType, raises)) {
      return operation.node.ordinal();
    }
  }

  // A local ordinal and a parameter key identify storage within the enclosing
  // function. Check them after the graph walk establishes each node's owner.
  for (const auto& local : table.locals()) {
    const auto owner = structure.nodes[local.node.ordinal()].owner;
    const auto key = localKey(owner, local.local);
    if (structure.nodes[owner.ordinal()].pool != Function ||
        structure.locals.find(key) != zc::none) {
      return local.node.ordinal();
    }
    structure.locals.insert(
        key, HirStructure::LocalStorage{
                 local.type, local.mutableBinding, {}, local.initializer.orDefault(HirNodeId{})});
  }
  const auto registerArmBindings = [&](const auto& matches) -> zc::Maybe<uint32_t> {
    for (const auto& node : matches) {
      for (const auto& arm : node.arms) {
        if (!structure.addPatternLocals(arm.pattern, structure.nodes[node.node.ordinal()].owner,
                                        arm.body))
          return node.node.ordinal();
      }
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, registerArmBindings(table.matchExpressions())) { return invalid; }
  ZC_IF_SOME(invalid, registerArmBindings(table.matchStatements())) { return invalid; }
  for (const auto& node : table.forInStatements()) {
    if (!structure.addPatternLocals(node.pattern, structure.nodes[node.node.ordinal()].owner,
                                    node.body))
      return node.node.ordinal();
  }
  for (const auto& borrow : table.borrows()) {
    const bool writing = borrow.mutability == type::semantic::Mutability::Mutable;
    if (!structure.borrowablePlace(borrow.place, writing, identities)) return borrow.node.ordinal();
  }
  for (const auto& environment : table.closureEnvironments()) {
    for (const auto& capture : environment.captures) {
      const bool mutating = capture.mode == checker::checked::CaptureMode::MutableReference;
      if (!structure.borrowablePlace(capture.place, mutating, identities))
        return environment.node.ordinal();
    }
  }
  for (const auto& call : table.closureCalls()) {
    auto origin = call.environment;
    ZC_IF_SOME(reference, table.localReferences(call.environment)) {
      const auto local = structure.findLocal(call.environment, reference.local);
      if (local == zc::none || ZC_ASSERT_NONNULL(local).type != reference.type)
        return call.node.ordinal();
      origin = ZC_ASSERT_NONNULL(local).initializer;
    }
    const auto environment = table.closureEnvironments(origin);
    if (environment == zc::none || ZC_ASSERT_NONNULL(environment).closure != call.closure)
      return call.node.ordinal();
  }
  for (const auto& write : table.placeWrites()) {
    if (!structure.borrowablePlace(write.place, true, identities)) return write.node.ordinal();
  }
  ZC_IF_SOME(invalid, structure.verifyClosureEnvironmentUses()) { return invalid; }
  for (const auto& field : table.fieldProjections()) {
    if (structure.isReference(field.type) && structure.crossesRawPointer(field.object))
      return field.node.ordinal();
  }
  for (const auto& index : table.indexProjections()) {
    if (structure.isReference(index.type) && structure.crossesRawPointer(index.object))
      return index.node.ordinal();
  }
  const auto verifyIndex = [&](HirNodeId node, HirLocalId local, identity::SemanticTypeId element,
                               zc::Maybe<identity::SemanticTypeId> expectedArrayType) {
    auto actual = structure.findLocal(node, local);
    if (actual == zc::none ||
        (expectedArrayType != zc::none &&
         ZC_ASSERT_NONNULL(actual).type != ZC_ASSERT_NONNULL(expectedArrayType))) {
      return false;
    }
    auto lookup = types.get(ZC_ASSERT_NONNULL(actual).type);
    if (!lookup.is<type::SemanticTypeLookup>()) return false;
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    return data.is<type::semantic::FixedArrayTypeData>() &&
           data.get<type::semantic::FixedArrayTypeData>().element == element;
  };
  for (const auto& projection : table.localIndexProjections()) {
    if (!verifyIndex(projection.node, projection.local, projection.type, projection.arrayType)) {
      return projection.node.ordinal();
    }
  }
  for (const auto& write : table.localWrites()) {
    if (write.index.isValid() && (!verifyIndex(write.node, write.local, write.type, zc::none) ||
                                  structure.nodes[write.value.ordinal()].type != write.type)) {
      return write.node.ordinal();
    }
    if (write.erasure != zc::none) {
      const auto local = structure.findLocal(write.node, write.local);
      if (local == zc::none || ZC_ASSERT_NONNULL(local).type != write.type) {
        return write.node.ordinal();
      }
    }
  }
  const auto patternLocalUse = [&](HirNodeId node, HirLocalId id, identity::SemanticTypeId expected,
                                   bool requiresMutable) {
    ZC_IF_SOME(local, structure.findLocal(node, id)) {
      return !local.bindingScope.isValid() || ((!requiresMutable || local.mutableBinding) &&
                                               (!expected.isValid() || local.type == expected));
    }
    return false;
  };
  for (const auto& write : table.localWrites()) {
    const auto expected =
        write.index.isValid() || write.field != zc::none ? identity::SemanticTypeId{} : write.type;
    if (!patternLocalUse(write.node, write.local, expected, true)) return write.node.ordinal();
  }
  for (const auto& reference : table.localReferences()) {
    if (!patternLocalUse(reference.node, reference.local, reference.type, false)) {
      return reference.node.ordinal();
    }
  }
  for (const auto& projection : table.localFieldProjections()) {
    if (!patternLocalUse(projection.node, projection.local, projection.receiverType, false)) {
      return projection.node.ordinal();
    }
  }
  auto parameterUse = [&](const auto& records) -> zc::Maybe<uint32_t> {
    for (const auto& record : records) {
      if (!structure.parameterReference(record.node, record.parameter))
        return record.node.ordinal();
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, parameterUse(table.parameterReferences())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterFieldProjections())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterFieldWrites())) { return invalid; }
  for (const auto& call : table.receiverCalls()) {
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
          if (!structure.parameterReference(record.node, parameter)) return record.node.ordinal();
        }
      }
    }
    return zc::none;
  };
  ZC_IF_SOME(invalid, callUses(table.calls())) { return invalid; }
  return callUses(table.receiverCalls());
}

static bool matchesExternalCall(const HirDirectCallExpression& call, ast::NodeId source,
                                const checker::checked::VerifiedCheckedFacts& facts) {
  const auto typed = facts.calls().entryFor(source);
  if (typed == zc::none || call.substitution != zc::none || call.witnesses != zc::none)
    return false;
  const auto& invocation = ZC_ASSERT_NONNULL(typed).value.invocation;
  const auto direct = invocation.selected.variant().tryGet<checker::checked::DirectCallable>();
  if (direct == zc::none || ZC_ASSERT_NONNULL(direct).callee != call.callee ||
      invocation.calleeType != call.calleeType || invocation.resultType != call.resultType ||
      invocation.raises != zc::none || invocation.arguments.size() != call.arguments.size()) {
    return false;
  }
  for (size_t i = 0; i < call.arguments.size(); ++i) {
    if (invocation.arguments[i].parameterType != call.arguments[i].type) return false;
  }
  return true;
}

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
  ZC_IF_SOME(invalid, verifyHirStructure(candidate.impl->nodes, candidate.impl->sourceFiles,
                                         retainedBoundModule.tree(), module, retainedIdentities,
                                         semanticTypeStore, &checked.importedSignatures())) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InvalidFact, module, retainedIdentities,
                                        invalid);
  }
  for (const auto& call : candidate.impl->nodes.table.calls()) {
    const auto source = candidate.impl->nodes.sourceNodes[call.node.ordinal() - 1];
    const auto operation = checked.checkedFacts().unsafeOperations().entryFor(source);
    const bool external = call.linkage == HirLinkage::ExternalCdecl;
    if ((operation != zc::none) != external ||
        (external && (ZC_ASSERT_NONNULL(operation).value.operation !=
                          checker::checked::UnsafeOperation::ExternCall ||
                      !matchesExternalCall(call, source, checked.checkedFacts())))) {
      return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                          ir::IrFailureKind::InvalidFact, module,
                                          retainedIdentities, call.node.ordinal());
    }
  }
  {
    auto invalid = verifyHirValueConstants(candidate.impl->nodes, checked.checkedFacts(),
                                           retainedIdentities, semanticTypeStore, module);
    if (invalid != zc::none) {
      return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                          ir::IrFailureKind::InvalidFact, module,
                                          retainedIdentities, ZC_ASSERT_NONNULL(invalid));
    }
  }
  ZC_IF_SOME(invalid,
             verifyHirCompositeSignatures(
                 candidate.impl->nodes.table, checked.localSignatureFacts().signatures(),
                 checked.ownModuleInterface().signatures().definitions.asPtr(), semanticTypeStore,
                 checked.ownModuleInterface().signatures().supportDefinitions.asPtr())) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InvalidFact, module, retainedIdentities,
                                        invalid);
  }
  ZC_IF_SOME(invalid,
             verifyHirMatchAuthority(candidate.impl->nodes, checked.checkedFacts(),
                                     checked.localSignatureFacts().signatures(),
                                     checked.ownModuleInterface().signatures(), retainedIdentities,
                                     semanticTypeStore, retainedBoundModule.tree())) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InvalidFact, module, retainedIdentities,
                                        invalid);
  }
  ZC_IF_SOME(invalid, verifyHirClosureAuthority(candidate.impl->nodes.table, checked.checkedFacts(),
                                                retainedBoundModule.definitions(),
                                                checked.localSignatureFacts().signatures(),
                                                semanticTypeStore)) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InvalidFact, module, retainedIdentities,
                                        invalid);
  }
  ZC_IF_SOME(invalid, verifyHirMoveCaptureLocals(
                          candidate.impl->nodes, checked.checkedFacts().captures(),
                          retainedBoundModule.definitions(), retainedBoundModule.tree())) {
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
