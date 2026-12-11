// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-module.h"

#include <cstdint>

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/hir/hir-candidate-impl.h"
#include "compiler/hir/hir-dump.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-internal.h"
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

namespace {

uint64_t localKey(HirNodeId owner, HirLocalId local) {
  return (uint64_t{owner.ordinal()} << 32) | local.ordinal();
}

bool fieldOf(const checker::CheckerIdentityAuthority& identities,
             const type::SemanticTypeStore& types, identity::SemanticTypeId receiver,
             identity::DefId field) {
  auto record = types.get(receiver);
  if (!record.is<type::SemanticTypeLookup>()) return false;
  const auto& data = record.get<type::SemanticTypeLookup>().data();
  if (!data.is<type::semantic::NominalTypeData>()) return false;
  auto nominal = identities.definition(data.get<type::semantic::NominalTypeData>().definition);
  auto member = identities.definition(field);
  if (nominal == zc::none || member == zc::none) return false;
  const auto& definition = ZC_ASSERT_NONNULL(member).record();
  const auto owners = definition.owners();
  if (definition.kind() != identity::DefinitionKind::Field || owners.size() == 0) return false;
  ZC_IF_SOME(owner, owners.back().definitionKey()) {
    return owner == ZC_ASSERT_NONNULL(nominal).key();
  }
  return false;
}

bool mutableField(const checker::CheckerIdentityAuthority& identities, identity::DefId field) {
  ZC_IF_SOME(declaration, identities.definitionDeclaration(field)) {
    ZC_IF_SOME(module, identities.module(declaration.record.module())) {
      ZC_IF_SOME(bound, identities.boundModule(module.handle())) {
        if (!bound.tree().contains(declaration.node)) return false;
        const auto& syntax = bound.tree().node(declaration.node);
        return syntax.kind == ast::SyntaxKind::FieldDecl &&
               syntax.payload.words[ast::kFieldDeclIsMutWord] != 0;
      }
    }
  }
  return false;
}

/// A temporary edge table over the indexed HIR. The verifier visits it once
/// from declaration roots, independently of payload positions and node order.
struct HirStructure final {
  const type::SemanticTypeStore& types;
  const HirNodeTable& table;
  zc::Array<HirNodeStructure> nodes;
  zc::Vector<HirEdge> edges;

  zc::HashMap<identity::DefId, identity::ModuleId> definitions;
  zc::HashSet<identity::ImplId> implementations;
  zc::HashSet<identity::DefId> declarations;
  zc::HashMap<zc::ArrayPtr<const uint8_t>, HirNodeId> parameters;
  zc::HashMap<uint64_t, const HirLocalBinding&> locals;

  template <typename Record, typename Verify>
  zc::Maybe<uint32_t> pool(zc::ArrayPtr<const Record> records, HirPool kind, Verify&& verify) {
    for (size_t payloadIndex = 0; payloadIndex < records.size(); ++payloadIndex) {
      const auto& record = records[payloadIndex];
      const auto id = record.node.ordinal();
      const auto slot = table.entry(record.node);
      if (slot == zc::none || poolBit(ZC_ASSERT_NONNULL(slot).kind) != kind ||
          ZC_ASSERT_NONNULL(slot).payloadIndex != payloadIndex || nodes[id].pool != 0) {
        return id;
      }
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

  bool isReference(identity::SemanticTypeId type) const {
    ZC_IF_SOME(indirection, hirIndirection(types, type)) { return !indirection.isRawPointer; }
    return false;
  }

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

  bool nativeErasure(const HirErasureRecord& value, identity::SemanticTypeId destination) const {
    if (value.targetType != destination || !erasure(value) ||
        type::semantic::containsOpenType(types, value.sourceType) ||
        type::semantic::containsOpenType(types, destination)) {
      return false;
    }
    const auto source = types.get(value.sourceType);
    const auto target = types.get(destination);
    const auto& data = target.get<type::SemanticTypeLookup>().data();
    return source.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>() &&
           data.is<type::semantic::ExistentialTypeData>() &&
           data.get<type::semantic::ExistentialTypeData>().additionalInterfaces.empty() &&
           data.get<type::semantic::ExistentialTypeData>().principal.definition == value.interface;
  }

  bool addParameter(HirNodeId owner, const HirParameter& parameter) {
    if (!typeExists(parameter.type) || parameters.find(parameter.key.bytes()) != zc::none) {
      return false;
    }
    parameters.insert(parameter.key.bytes(), owner);
    return true;
  }

  void edge(HirNodeId target, uint64_t pools = kExpression, HirEdgeType type = HirEdgeType::Any,
            identity::SemanticTypeId exactType = {}) {
    edges.add(HirEdge{target, pools, type, exactType});
  }

  void optionalEdge(const zc::Maybe<HirNodeId>& target, uint64_t pools = kExpression) {
    ZC_IF_SOME(id, target) { edge(id, pools); }
  }

  bool argument(const HirDirectCallArgument& argument, bool indirect) const {
    if (!typeExists(argument.type)) return false;
    if (argument.expression != zc::none) {
      return !indirect && argument.field == zc::none && argument.local == zc::none &&
             argument.parameter == zc::none && argument.value == zc::none &&
             argument.comparisonOperation == zc::none && !argument.comparisonOperandType.isValid();
    }
    ZC_IF_SOME(field, argument.field) {
      if (!definition(field)) return false;
    }
    ZC_IF_SOME(operation, argument.comparisonOperation) {
      return argument.local != zc::none && argument.field != zc::none &&
             argument.value != zc::none && argument.parameter == zc::none &&
             isScalarComparisonOperation(operation) && isBoolSemanticType(types, argument.type) &&
             typeExists(argument.comparisonOperandType);
    }
    if (argument.comparisonOperandType.isValid()) return false;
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

  static void propagateLoopJump(HirNodeStructure& parent, const HirNodeStructure& child,
                                bool entersLoop) {
    if (!child.unboundJump.isValid() || (entersLoop && child.jumpDepth == 0)) return;
    const auto depth = child.jumpDepth - unsigned(entersLoop);
    if (!parent.unboundJump.isValid() || parent.jumpDepth < depth) {
      parent.unboundJump = child.unboundJump;
      parent.jumpDepth = depth;
    }
  }

  static void propagateUnsafe(HirNodeStructure& parent, const HirNodeStructure& child) {
    if ((parent.pool & (UnsafeBlock | UnsafeStatement)) == 0 &&
        !parent.unacknowledgedUnsafe.isValid()) {
      parent.unacknowledgedUnsafe = child.unacknowledgedUnsafe;
    }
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
      const auto& edge = edges[frame.nextEdge];
      const auto target = edge.target.ordinal();
      if (target == 0 || target >= nodes.size()) return frame.node.ordinal();
      auto& child = nodes[target];
      if ((child.pool & edge.pools) == 0 || child.active ||
          (child.owner.isValid() && child.owner != root) ||
          (edge.exactType.isValid() && edge.exactType != child.type) ||
          !edgeTypeMatches(edge.type, child.type, types)) {
        return frame.node.ordinal();
      }
      if (child.owner.isValid()) {
        // The child has already been verified. Its deepest unresolved jump
        // must be valid along this path as well, even if the child is shared.
        propagateLoopJump(current, child, edge.entersLoop);
        propagateUnsafe(current, child);
        ++frame.nextEdge;
        continue;
      }
      child.owner = root;
      child.active = true;
      stack.add(Visit{edge.target, child.edgeBegin});
    }
    return start.unboundJump.isValid() ? start.unboundJump.ordinal()
                                       : start.unacknowledgedUnsafe.ordinal();
  }

  bool localReference(HirNodeId node, HirLocalId local) const {
    const auto owner = nodes[node.ordinal()].owner;
    return nodes[owner.ordinal()].pool == Function &&
           locals.find(localKey(owner, local)) != zc::none;
  }

  bool parameterReference(HirNodeId node, const identity::CallableParameterKey& parameter) const {
    ZC_IF_SOME(owner, parameters.find(parameter.bytes())) {
      return owner == nodes[node.ordinal()].owner;
    }
    return false;
  }

  identity::SemanticTypeId parameterType(HirNodeId node,
                                         const identity::CallableParameterKey& parameter) const {
    if (!parameterReference(node, parameter)) return {};
    const auto& function = ZC_ASSERT_NONNULL(table.functions(nodes[node.ordinal()].owner));
    ZC_IF_SOME(receiver, function.receiver) {
      if (receiver.key == parameter) return receiver.type;
    }
    for (const auto& value : function.parameters) {
      if (value.key == parameter) return value.type;
    }
    return {};
  }

  bool crossesRawPointer(HirNodeId place) const {
    while (true) {
      ZC_IF_SOME(deref, table.dereferences(place)) {
        if (deref.isRawPointer) return true;
        place = deref.operand;
        continue;
      }
      ZC_IF_SOME(field, table.fieldProjections(place)) {
        place = field.object;
        continue;
      }
      ZC_IF_SOME(index, table.indexProjections(place)) {
        place = index.object;
        continue;
      }
      return false;
    }
  }

  bool borrowablePlace(HirNodeId place, bool writing,
                       const checker::CheckerIdentityAuthority& identities) const {
    const auto hasLocal = [&](HirLocalId id, identity::SemanticTypeId type) {
      const auto owner = nodes[place.ordinal()].owner;
      ZC_IF_SOME(local, locals.find(localKey(owner, id))) {
        return local.type == type && (!writing || local.mutableBinding);
      }
      return false;
    };
    while (true) {
      ZC_IF_SOME(local, table.localReferences(place)) {
        return local.category == HirValueCategory::Place && hasLocal(local.local, local.type);
      }
      ZC_IF_SOME(parameter, table.parameterReferences(place)) {
        return !writing && parameter.category == HirValueCategory::Place &&
               parameterType(place, parameter.parameter) == parameter.type;
      }
      ZC_IF_SOME(deref, table.dereferences(place)) {
        return !crossesRawPointer(place) &&
               (!writing || ZC_ASSERT_NONNULL(hirIndirection(types, deref.sourceType)).mutability ==
                                type::semantic::Mutability::Mutable);
      }
      ZC_IF_SOME(field, table.localFieldProjections(place)) {
        return field.category == HirValueCategory::Place &&
               hasLocal(field.local, field.receiverType) &&
               fieldOf(identities, types, field.receiverType, field.field) &&
               (!writing || mutableField(identities, field.field));
      }
      ZC_IF_SOME(field, table.parameterFieldProjections(place)) {
        if (field.category != HirValueCategory::Place || field.fieldIndex != 0 ||
            !fieldOf(identities, types, field.receiverType, field.field))
          return false;
        const auto source = parameterType(place, field.parameter);
        if (source == field.receiverType) return !writing;
        ZC_IF_SOME(reference, hirIndirection(types, source)) {
          return !reference.isRawPointer && reference.pointee == field.receiverType &&
                 (!writing || (reference.mutability == type::semantic::Mutability::Mutable &&
                               mutableField(identities, field.field)));
        }
        return false;
      }
      ZC_IF_SOME(index, table.localIndexProjections(place)) {
        return hasLocal(index.local, index.arrayType);
      }
      ZC_IF_SOME(field, table.fieldProjections(place)) {
        if (writing && !mutableField(identities, field.field)) return false;
        place = field.object;
        continue;
      }
      ZC_IF_SOME(index, table.indexProjections(place)) {
        place = index.object;
        continue;
      }
      return false;
    }
  }
};

}  // namespace

zc::Maybe<uint32_t> detail::verifyHirStructure(const HirNodeBuilder& builder,
                                               const ir::SourceFileTable& sources,
                                               const ast::Tree& tree, identity::ModuleId module,
                                               const checker::CheckerIdentityAuthority& identities,
                                               const type::SemanticTypeStore& types) {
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
  auto verifyArgs = [&](const auto& record, bool indirect = false) {
    uint32_t previous = record.node.ordinal();
    if constexpr (requires { record.receiver; }) {
      if (record.receiver.isValid()) previous = record.receiver.ordinal();
    }
    for (const auto& argument : record.arguments) {
      if (!sources.contains(argument.sourceSpan) || !structure.argument(argument, indirect))
        return false;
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
  ZC_IF_SOME(invalid, registerPool(table.declarations(), Value, [&](const auto& node) {
               structure.edge(node.pattern, Pattern);
               structure.edge(node.initializer);
               return structure.typeExists(node.declaredType) &&
                      structure.declaration(node.definition, module, node.visibility);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.functions(), Function, [&](const auto& node) {
               auto& entry = structure.nodes[node.node.ordinal()];
               entry.function = node.definition;
               structure.edge(node.body, Block);
               structure.optionalEdge(node.unsafeBlock, UnsafeBlock);
               structure.optionalEdge(node.writeUnsafeBlock, UnsafeBlock);
               for (const auto& parameter : node.parameters) {
                 if (!sources.contains(parameter.sourceSpan) ||
                     !structure.addParameter(node.node, parameter))
                   return false;
               }
               ZC_IF_SOME(receiver, node.receiver) {
                 if (!sources.contains(receiver.sourceSpan) ||
                     !structure.addParameter(node.node, receiver))
                   return false;
                 entry.receiverType = receiver.type;
               }
               ZC_IF_SOME(erasure, node.returnErasure) {
                 if (!structure.nativeErasure(erasure, node.resultType)) return false;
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
  ZC_IF_SOME(invalid, registerPool(table.blocks(), Block, [&](const auto& node) {
               verifyStatements(node.statements);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.scopeStatements(), ScopeStatement, [&](const auto& node) {
               verifyStatements(node.statements);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.unsafeStatements(), UnsafeStatement, [&](const auto& node) {
               verifyStatements(node.statements);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.scopeExpressions(), ScopeExpression, [&](const auto& node) {
               verifyStatements(node.statements);
               structure.edge(node.value);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.returns(), Return, [&](const auto& node) {
               return !node.value.isValid() ||
                      expressionEdge(node.node, node.value, node.resultType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.patterns(), Pattern, [&](const auto& node) {
               return structure.typeExists(node.scrutineeType) &&
                      structure.defines(node.binding, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.expressions(), Literal, leaf)) { return invalid; }
  const auto closedDyn = [&](identity::SemanticTypeId id) {
    auto type = types.get(id);
    if (!type.is<type::SemanticTypeLookup>()) return false;
    const auto& data = type.get<type::SemanticTypeLookup>().data();
    return data.is<type::semantic::ExistentialTypeData>() &&
           data.get<type::semantic::ExistentialTypeData>().additionalInterfaces.empty() &&
           !type::semantic::containsOpenType(types, id);
  };
  ZC_IF_SOME(invalid, registerPool(table.dynUpcasts(), DynUpcast, [&](const auto& node) {
               structure.edge(node.operand, LocalReference | ParameterReference | Call | DynUpcast,
                              HirEdgeType::Any, node.sourceType);
               return node.operand.ordinal() > node.node.ordinal() && closedDyn(node.sourceType) &&
                      closedDyn(node.type);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.aggregates(), Aggregate, [&](const auto& node) {
               if (!structure.definition(node.definition) ||
                   (!node.elements.empty() && !node.evaluatedElements.empty()))
                 return false;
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
               zc::HashSet<identity::DefId> fields;
               for (const auto& element : node.evaluatedElements) {
                 if (!sources.contains(element.sourceSpan) ||
                     !structure.definition(element.field) || !structure.typeExists(element.type) ||
                     fields.contains(element.field))
                   return false;
                 fields.insert(element.field);
                 structure.edge(element.expression, kExpression, HirEdgeType::Any, element.type);
               }
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.locals(), Local, [&](const auto& node) {
               ZC_IF_SOME(initializer, node.initializer) {
                 if (!expressionEdge(node.node, initializer, node.type)) return false;
               }
               ZC_IF_SOME(erasure, node.erasure) {
                 if (node.initializer == zc::none || !structure.erasure(erasure)) return false;
               }
               return node.local.isValid();
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.localWrites(), LocalWrite, [&](const auto& node) {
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
  ZC_IF_SOME(invalid, registerPool(table.localReferences(), LocalReference, leaf)) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.localIndexProjections(), LocalIndex, [&](const auto& node) {
               structure.edge(node.index, kExpression, HirEdgeType::IntegerIndex);
               return true;
             })) {
    return invalid;
  }
  auto projection = [&](const auto& node) {
    return structure.definition(node.field) && structure.typeExists(node.receiverType);
  };
  ZC_IF_SOME(invalid, registerPool(table.localFieldProjections(), LocalField, projection)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.parameterFieldProjections(), ParameterField, projection)) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.parameterFieldWrites(), ParameterWrite, [&](const auto& node) {
               structure.edge(node.value);
               return projection(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.rawPointerWrites(), RawPointerWrite, [&](const auto& node) {
               structure.edge(node.value);
               return structure.typeExists(node.pointerType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.parameterReferences(), ParameterReference, leaf)) {
    return invalid;
  }
  auto borrow = [&](const auto& node) { return structure.typeExists(node.sourceType); };
  ZC_IF_SOME(invalid, registerPool(table.parameterReborrows(), ParameterReborrow, borrow)) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.localBorrows(), LocalBorrow, borrow)) { return invalid; }
  ZC_IF_SOME(invalid, registerPool(table.borrows(), Borrow, [&](const auto& node) {
               const auto result = hirIndirection(types, node.type);
               structure.edge(node.place, kPlace, HirEdgeType::Any, node.sourceType);
               ZC_IF_SOME(reference, result) {
                 return !reference.isRawPointer && reference.pointee == node.sourceType &&
                        reference.mutability == node.mutability;
               }
               return false;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.dereferences(), Dereference, [&](const auto& node) {
               structure.edge(node.operand, kExpression, HirEdgeType::Any, node.sourceType);
               if (node.isRawPointer) {
                 if (structure.isReference(node.type)) return false;
                 structure.nodes[node.node.ordinal()].unacknowledgedUnsafe = node.node;
               }
               ZC_IF_SOME(source, hirIndirection(types, node.sourceType)) {
                 return source.isRawPointer == node.isRawPointer && source.pointee == node.type;
               }
               return false;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.dereferenceWrites(), DereferenceWrite, [&](const auto& node) {
               structure.edge(node.target, kExpression, HirEdgeType::Any, node.targetType);
               structure.edge(node.value, kExpression, HirEdgeType::Any, node.type);
               if (node.isRawPointer) {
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
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.fieldProjections(), FieldProjection, [&](const auto& node) {
               structure.edge(node.object, kPlace, HirEdgeType::Any, node.receiverType);
               return fieldOf(identities, types, node.receiverType, node.field);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.indexProjections(), IndexProjection,
                          [&](const HirIndexProjectionExpression& node) {
                            structure.edge(node.object, kPlace, HirEdgeType::Any, node.arrayType);
                            structure.edge(node.index, kExpression, HirEdgeType::IntegerIndex);
                            const auto array = types.get(node.arrayType);
                            if (!array.is<type::SemanticTypeLookup>()) return false;
                            const auto& data = array.get<type::SemanticTypeLookup>().data();
                            return data.is<type::semantic::FixedArrayTypeData>() &&
                                   data.get<type::semantic::FixedArrayTypeData>().element ==
                                       node.type;
                          })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.calls(), Call, [&](const auto& node) {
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
  ZC_IF_SOME(invalid, registerPool(table.tupleAggregates(), TupleAggregate, [&](const auto& node) {
               const auto type = hirType<type::semantic::TupleTypeData>(types, node.type);
               if (type == zc::none) return false;
               const auto& elements = ZC_ASSERT_NONNULL(type).elements;
               if (elements.size() != node.elements.size()) return false;
               auto previous = node.node.ordinal();
               for (size_t index = 0; index < elements.size(); ++index) {
                 if (!orderedOperand(node.elements[index], previous, elements[index])) return false;
               }
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.tupleProjections(), TupleProjection, [&](const auto& node) {
               const auto tuple = hirType<type::semantic::TupleTypeData>(types, node.tupleType);
               if (tuple == zc::none) return false;
               const auto& elements = ZC_ASSERT_NONNULL(tuple).elements;
               auto previous = node.node.ordinal();
               return node.index < elements.size() && elements[node.index] == node.type &&
                      orderedOperand(node.object, previous, node.tupleType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.enumConstructions(), EnumConstruction, [&](const auto& node) {
               const auto nominal = hirType<type::semantic::NominalTypeData>(types, node.type);
               if (nominal == zc::none ||
                   ZC_ASSERT_NONNULL(nominal).definition != node.definition ||
                   !ZC_ASSERT_NONNULL(nominal).arguments.empty() ||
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
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.functionAddresses(), FunctionAddress, [&](const auto& node) {
               const auto type =
                   hirType<type::semantic::FunctionTypeData>(types, node.functionType);
               return type != zc::none && ZC_ASSERT_NONNULL(type).raises == zc::none &&
                      structure.definition(node.function);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.functionValueCalls(), FunctionValueCall, [&](const auto& node) {
               const auto type =
                   hirType<type::semantic::FunctionTypeData>(types, node.functionType);
               if (type == zc::none) return false;
               const auto& callable = ZC_ASSERT_NONNULL(type);
               auto previous = node.node.ordinal();
               if (callable.raises != zc::none || callable.success != node.resultType ||
                   callable.parameters.size() != node.arguments.size() ||
                   !supportsFunctionValueResult(types, node.resultType) ||
                   !orderedOperand(node.function, previous, node.functionType)) {
                 return false;
               }
               for (size_t index = 0; index < node.arguments.size(); ++index) {
                 const auto& argument = node.arguments[index];
                 if (!sources.contains(argument.sourceSpan) ||
                     !structure.argument(argument, false) ||
                     argument.type != callable.parameters[index] ||
                     argument.expression == zc::none ||
                     !orderedOperand(ZC_ASSERT_NONNULL(argument.expression), previous,
                                     argument.type)) {
                   return false;
                 }
               }
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.closureAddresses(), ClosureAddress, [&](const auto& node) {
               return structure.defines(node.closure, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.indirectCalls(), IndirectCall, [&](const auto& node) {
               structure.edge(node.function, LocalReference);
               return structure.defines(node.callee, module) && verifyArgs(node, true);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.receiverCalls(), ReceiverCall, [&](const auto& node) {
               if (node.receiver.isValid() &&
                   !expressionEdge(node.node, node.receiver, node.receiverSourceType)) {
                 return false;
               }
               ZC_IF_SOME(interface, node.interface) {
                 if (!structure.definition(interface)) return false;
               }
               return structure.definition(node.callee) && structure.typeExists(node.calleeType) &&
                      structure.typeExists(node.receiverSourceType) &&
                      structure.typeExists(node.receiverType) && verifyArgs(node);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.taskSpawns(), TaskSpawn, [&](const auto& node) {
               structure.edge(node.argument, Literal | LocalReference | ParameterReference,
                              HirEdgeType::I64);
               return structure.definition(node.callee) &&
                      structure.defines(node.entryCallee, module);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.taskJoins(), TaskJoin, [&](const auto& node) {
               structure.edge(node.handle, LocalReference | ParameterReference,
                              HirEdgeType::TaskHandle);
               return structure.definition(node.callee) &&
                      isI64SemanticType(types, node.resultType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.unsafeBlocks(), UnsafeBlock, [&](const auto& node) {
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
               const auto tailKinds =
                   kExpression | (node.statements.empty() ? uint64_t{RawPointerWrite} : 0);
               structure.edge(node.body, tailKinds, HirEdgeType::Any, node.type);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.primitiveBinaryOperations(), Binary, [&](const auto& node) {
               structure.edge(node.left);
               structure.edge(node.right);
               return structure.typeExists(node.operandType);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.conditionals(), Conditional, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               structure.edge(node.thenReturnValue);
               structure.edge(node.elseReturnValue);
               return true;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.loops(), Loop, [&](const auto& node) {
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
                                                 ReceiverCall | DereferenceWrite);
               }
               if (node.breakCondition.isValid())
                 structure.edge(node.breakCondition, kExpression, HirEdgeType::Bool);
               return (node.breakSpan == zc::none || node.continueSpan == zc::none) &&
                      (!node.breakTargetsEnclosing || node.breakSpan != zc::none) &&
                      (!node.continueTargetsEnclosing || node.continueSpan != zc::none);
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid,
             registerPool(table.conditionalLocalWrites(), ConditionalWrite, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               structure.edge(node.thenWrite, LocalWrite);
               if (node.elseWrite.isValid()) structure.edge(node.elseWrite, LocalWrite);
               return node.thenWrite != node.elseWrite;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.ifStatements(), If, [&](const auto& node) {
               structure.edge(node.condition, kExpression, HirEdgeType::Bool);
               structure.edge(node.thenBlock, Block);
               if (node.elseBlock.isValid()) structure.edge(node.elseBlock, Block);
               return node.thenBlock != node.elseBlock;
             })) {
    return invalid;
  }
  ZC_IF_SOME(invalid, registerPool(table.loopJumps(), LoopJump, [&](const auto& node) {
               auto& entry = structure.nodes[node.node.ordinal()];
               entry.unboundJump = node.node;
               entry.jumpDepth = node.targetDepth;
               return node.kind == HirLoopJumpKind::Break || node.kind == HirLoopJumpKind::Continue;
             })) {
    return invalid;
  }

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
          (operand.pool & (LocalReference | ParameterReference | Aggregate)) == 0) {
        return returned.node.ordinal();
      }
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
    structure.locals.insert(key, local);
  }
  for (const auto& borrow : table.borrows()) {
    const bool writing = borrow.mutability == type::semantic::Mutability::Mutable;
    if (!structure.borrowablePlace(borrow.place, writing, identities)) return borrow.node.ordinal();
  }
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
    const auto owner = structure.nodes[node.ordinal()].owner;
    auto actual = structure.locals.find(localKey(owner, local));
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
      const auto owner = structure.nodes[write.node.ordinal()].owner;
      const auto local = structure.locals.find(localKey(owner, write.local));
      if (local == zc::none || ZC_ASSERT_NONNULL(local).type != write.type) {
        return write.node.ordinal();
      }
    }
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
  ZC_IF_SOME(invalid, localUse(table.localWrites())) { return invalid; }
  ZC_IF_SOME(invalid, localUse(table.localReferences())) { return invalid; }
  ZC_IF_SOME(invalid, localUse(table.localFieldProjections())) { return invalid; }
  ZC_IF_SOME(invalid, localUse(table.localBorrows())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterReferences())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterFieldProjections())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterFieldWrites())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.rawPointerWrites())) { return invalid; }
  ZC_IF_SOME(invalid, parameterUse(table.parameterReborrows())) { return invalid; }
  for (const auto& record : table.parameterReborrows()) {
    ZC_IF_SOME(alias, record.sourceAlias) {
      if (!structure.localReference(record.node, alias)) return record.node.ordinal();
    }
  }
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
  ZC_IF_SOME(invalid, callUses(table.calls())) { return invalid; }
  ZC_IF_SOME(invalid, callUses(table.indirectCalls())) { return invalid; }
  return callUses(table.receiverCalls());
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
                                         semanticTypeStore)) {
    return rejectHir<VerifiedHirModule>(ir::IrFailurePhase::HirVerification,
                                        ir::IrFailureKind::InvalidFact, module, retainedIdentities,
                                        invalid);
  }
  ZC_IF_SOME(invalid, verifyHirCompositeSignatures(
                          candidate.impl->nodes.table, checked.localSignatureFacts().signatures(),
                          checked.ownModuleInterface().signatures().definitions.asPtr(),
                          semanticTypeStore)) {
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
