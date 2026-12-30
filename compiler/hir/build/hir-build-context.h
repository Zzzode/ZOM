// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/admission/surface-admission.h"
#include "compiler/hir/build/hir-pending.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

class HirFnCtx;

struct DispatchNodeKey final {
  uint32_t kind;
  uint32_t preorder;
  ir::CompactSpan span;

  bool operator==(const DispatchNodeKey&) const noexcept = default;
  auto hashCode() const noexcept {
    return zc::hashCode(kind, preorder, span.file, span.byteStart, span.byteEnd);
  }
};

struct DefinitionPosition final {
  size_t first;
  bool unique = true;
};

using HirBuildResult = ir::IrOperationResult<HirModuleCandidate>;

struct CollectedHirFacts {};
struct InapplicableHirShape {};

using HirFactCollection = zc::OneOf<CollectedHirFacts, HirBuildResult>;
using SpecializedHirFactCollection =
    zc::OneOf<CollectedHirFacts, InapplicableHirShape, HirBuildResult>;

struct CallableSite final {
  const binder::MaterializedDefinitionInventoryEntry& definition;
  ast::NodeId body;
  zc::Maybe<const checker::signature::SemanticSignature&> signature;
  uint32_t ordinal;
  size_t rootSlot;
  bool isMethod;
};

struct PrimitiveUnaryDesugar final {
  checker::PrimitiveOperation binaryOperation;
  bool syntheticOnLeft;
  checker::checked::CanonicalConstValue syntheticValue;
};

zc::Maybe<PrimitiveUnaryDesugar> desugarPrimitiveUnary(checker::PrimitiveOperation unaryOperation,
                                                       type::semantic::PrimitiveKind kind);
zc::Maybe<identity::SemanticTypeId> parametricSelfType(
    identity::DefId owner, type::SemanticTypeStore& semanticTypes,
    zc::ArrayPtr<const checker::signature::SemanticSignature> signatures);
zc::Maybe<HirParameter> buildMethodReceiverParameter(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    identity::SemanticTypeId selfType, const checker::signature::ReceiverSignature& receiver,
    const ownership::AdmittedBoundModule& bound, const ir::SourceFileTable& sources,
    const checker::CheckerIdentityAuthority& identities, type::SemanticTypeStore& semanticTypes);

class HirBuildContext final {
public:
  HirBuildContext(const ownership::AdmittedBoundModule& bound,
                  const checker::CheckerIdentityAuthority& registries,
                  const checker::checked::VerifiedCheckedFacts& facts,
                  const checker::module_interface::AuthorizedSignatureBundle& signatures,
                  const checker::signature::VerifiedSignatureFacts& signatureFacts,
                  const checker::cross_module::ImportedSignatureView& importedSignatures,
                  zc::ArrayPtr<const checker::dispatch::VerifiedDispatchFact> dispatchRows,
                  const type::SemanticTypeStore& checkedTypes,
                  type::SemanticTypeStore& semanticTypes, ir::SourceFileTable& sourceFiles,
                  identity::ModuleId module,
                  const checker::signature::IntrinsicRoleRegistry* intrinsicRoleRegistry);

  HirFactCollection collect();
  HirFactCollection collectClosureBodies();
  HirFactCollection materialize(HirNodeBuilder& nodes);

private:
  zc::Maybe<ir::CompactSpan> compactRange(source::SourceRange range) const;
  ir::CompactSpan compactSpan(const identity::SourceSpan& span) const;
  bool spanMatches(const identity::SourceSpan& full, ir::CompactSpan compact) const;
  zc::Maybe<DispatchNodeKey> compactNode(const checker::checked::CheckedNodeKey& key) const;
  zc::Maybe<DispatchNodeKey> checkedNodeKey(const ast::Tree& tree, ast::NodeId id) const;
  bool sameNodeKey(const checker::checked::CheckedNodeKey& full,
                   const DispatchNodeKey& compact) const;
  zc::Maybe<size_t> findDispatchFact(const DispatchNodeKey& key) const;
  zc::Maybe<const checker::signature::SemanticSignature&> lookupSignature(
      identity::DefId def) const;
  zc::Maybe<checker::checked::CanonicalConstValue> lowerStaticLength(
      ast::NodeId member, ast::NodeId pattern, ast::NodeId initializer,
      identity::SemanticTypeId resultType) const;
  zc::Maybe<checker::checked::CanonicalConstValue> lowerLiteralConcatenation(
      ast::NodeId expression, identity::SemanticTypeId resultType) const;
  zc::Maybe<checker::checked::CanonicalConstValue> lowerLiteralFloatCast(
      ast::NodeId expression, identity::SemanticTypeId resultType) const;
  zc::Maybe<const checker::signature::InterfaceSignature&> localInterface(
      identity::DefId definition) const;
  bool supportsNativeDynDispatch(const checker::checked::CheckedCallEnvelope& invocation,
                                 const checker::checked::DynMethodCallable& method) const;
  bool supportsNativeDynErase(const checker::checked::CoercionAdjustment& adjustment) const;
  bool supportsNativeDynType(identity::SemanticTypeId type) const;
  bool supportsNativeDynUpcast(const checker::checked::CheckedCastFact& cast) const;
  bool isExtendedDynType(identity::SemanticTypeId type) const;

  HirFactCollection collectRecursiveClosure(
      const binder::MaterializedClosureDefinitionEntry& closure);
  struct ClosureCaptureSlot final {
    const checker::checked::CheckedCaptureFact& fact;
    identity::SemanticTypeId fieldType;
  };
  struct ClosureEnvironment final {
    identity::SemanticTypeId type;
    identity::SemanticTypeId pointerType;
    bool consumes;
    zc::Vector<ClosureCaptureSlot> captures;
  };
  zc::Maybe<const ClosureEnvironment&> closureEnvironment(identity::DefId closure);
  zc::HashMap<identity::DefId, ClosureEnvironment> closureEnvironments;
  using ScopedDropTypes = zc::HashMap<identity::DefId, identity::SemanticTypeId>;
  ScopedDropTypes scopedDropTypes() const;
  zc::Maybe<identity::SemanticTypeId> scopedDropSelf(
      const binder::MaterializedDefinitionInventoryEntry& definition, ast::NodeId body,
      const ScopedDropTypes& types) const;
  zc::Maybe<HirParameter> scopedDestructorReceiver(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      identity::SemanticTypeId selfType);
  HirFactCollection collectRecursiveBody(const CallableSite& site);
  HirFactCollection lowerRecursiveBody(PendingFunctionDeclaration& function, HirFnCtx& ctx);
  class RecursiveBodyBuilder;
  struct RecursiveBodyIndex final {
    zc::HashMap<uint32_t, identity::SemanticTypeId> localTypes;
    zc::HashMap<uint32_t, size_t> controlTransfers;
    zc::HashSet<uint32_t> moveCapturedBindings;
  };
  struct DynBodyCollector;
  HirFactCollection collectDynCarrierBody(const CallableSite& site);
  ast::NodeId dynCarrierReturnValue(ast::NodeId body) const;
  zc::OneOf<PendingFunctionDeclaration, HirBuildResult> collectCallableHeader(
      const CallableSite& site);
  bool hasReceiverlessTaskBody(
      const binder::MaterializedDefinitionInventoryEntry& definition) const;
  SpecializedHirFactCollection collectTaskBody(
      const binder::MaterializedDefinitionInventoryEntry& definition,
      zc::Maybe<const checker::signature::SemanticSignature&> signature, uint32_t ordinal,
      size_t rootSlot);
  const ownership::AdmittedBoundModule& bound;
  const checker::CheckerIdentityAuthority& registries;
  const checker::checked::VerifiedCheckedFacts& facts;
  const checker::module_interface::AuthorizedSignatureBundle& signatures;
  const checker::signature::VerifiedSignatureFacts& signatureFacts;
  const checker::cross_module::ImportedSignatureView& importedSignatures;
  zc::ArrayPtr<const checker::signature::SemanticSignature> localSignatures;
  zc::ArrayPtr<const checker::dispatch::VerifiedDispatchFact> dispatchRows;
  const type::SemanticTypeStore& checkedTypes;
  type::SemanticTypeStore& semanticTypes;
  ir::SourceFileTable& sourceFiles;
  identity::ModuleId module;
  const checker::signature::IntrinsicRoleRegistry* intrinsicRoleRegistry;

  zc::HashMap<DispatchNodeKey, size_t> dispatchPositions;
  zc::HashMap<identity::DefId, DefinitionPosition> interfaceSignatures;
  zc::HashMap<identity::DefId, DefinitionPosition> interfaceSupportSignatures;
  zc::HashMap<identity::DefId, DefinitionPosition> localSignaturePositions;
  zc::HashMap<identity::DefId, DefinitionPosition> signatureRoots;
  zc::Vector<ast::NodeId> deadEraseInitializers;
  zc::Vector<ast::NodeId> devirtualizedEraseInitializers;
  zc::Vector<ast::NodeId> materializedEraseInitializers;
  zc::Vector<ast::NodeId> loweredTaskCalls;
  zc::Vector<PendingValueDeclaration> pending;
  zc::Vector<PendingFunctionDeclaration> pendingFunctions;
  zc::Maybe<RecursiveBodyIndex> recursiveBodyIndex;
};

}  // namespace zomlang::compiler::hir::detail
