// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/build/hir-fn-builder.h"
#include "compiler/type/error-union-type.h"

namespace zomlang::compiler::checker::dispatch {
struct DispatchFact;
}

namespace zomlang::compiler::hir::detail {

class HirBuildContext::RecursiveBodyBuilder final {
public:
  RecursiveBodyBuilder(HirBuildContext& context, PendingFunctionDeclaration& function,
                       HirFnCtx& output);
  HirFactCollection build();

private:
  struct Local final {
    HirLocalId id;
    identity::SemanticTypeId type;
    bool mutableBinding;
    ast::NodeId declarator{};
  };

  // The checked projections this HIR can name directly are a field on a local
  // or parameter, and an element of a fixed array local.
  struct Place final {
    zc::Maybe<Local> local;
    zc::Maybe<const HirParameter&> parameter;
    zc::Maybe<identity::DefId> field;
    ast::NodeId index;
    identity::SemanticTypeId type;
    identity::SemanticTypeId baseType;
  };

  struct ModuleBinding final {
    identity::DefId definition;
    identity::SemanticTypeId type;
    identity::DefinitionKind kind;
    type::semantic::Mutability mutability;
    bool local = false;
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
  };

  struct IndirectWriteTarget final {
    ast::NodeId operand;
    zc::Maybe<identity::DefId> field;
    identity::SemanticTypeId pointee;
    bool isRawPointer;
  };

  using StatementList = zc::Vector<HirNodeId>;

  ir::CompactSpan span(ast::NodeId source) const;
  identity::SemanticTypeId nodeType(ast::NodeId source) const;
  bool isDestructorReceiver(ast::NodeId source) const;
  identity::SemanticTypeId primitive(type::semantic::PrimitiveKind kind);
  /// True when `type` is a value type this body can lower. A structural union
  /// is admitted only for the callable's declared carrier (`allowCarrier`, used
  /// for the function result type itself) or when the AST node `source` carries
  /// a verified error-union shape role. Nested components never inherit the
  /// carrier from the type alone.
  bool supportsValueType(identity::SemanticTypeId type, ast::NodeId source = {},
                         bool allowCarrier = false) const;
  bool hasDefinitionKind(identity::DefId definition, identity::DefinitionKind kind) const;
  ast::NodeId child(ast::NodeId source, uint32_t word) const;
  ast::NodeId unwrapStatement(ast::NodeId source) const;
  zc::ArrayPtr<const ast::NodeId> blockItems(ast::NodeId block) const;
  zc::Maybe<const checker::dispatch::DispatchFact&> dispatch(ast::NodeId source) const;

  bool appendStatement(ast::NodeId source, StatementList& statements);
  bool bindings(ast::NodeId source, StatementList& statements);
  bool tupleBindings(ast::NodeId pattern, ast::NodeId initializer, bool mutableBinding,
                     StatementList& statements);
  HirNodeId block(ast::NodeId source, bool allowTailReturn = false);
  HirNodeId scopeStatement(ast::NodeId source, ast::NodeId body);
  HirNodeId ifStatement(ast::NodeId source);
  HirNodeId forIn(ast::NodeId source);
  HirNodeId match(ast::NodeId source, identity::SemanticTypeId resultType = {});
  HirNodeId boolMatchSelect(ast::NodeId source, ast::NodeId scrutinee, ast::NodeList arms,
                            identity::SemanticTypeId resultType);
  zc::Maybe<HirMatchPattern> matchPattern(ast::NodeId source, identity::SemanticTypeId type,
                                          bool mutableBinding);
  zc::Maybe<HirMatchPattern> enumMatchPattern(ast::NodeId source, identity::SemanticTypeId type,
                                              identity::DefId variant, bool mutableBinding);
  identity::DefId unitVariantByTag(ast::NodeId source, identity::SemanticTypeId type,
                                   identity::DefId definition) const;
  bool matchPatternChildren(HirMatchPattern& result, ast::NodeList children,
                            zc::ArrayPtr<const identity::SemanticTypeId> types, bool mutableBinding,
                            bool isEnum);
  HirNodeId loop(ast::NodeId source);
  HirNodeId loopJump(ast::NodeId source);
  HirNodeId returnStatement(ast::NodeId source);
  bool raising() const;
  identity::SemanticTypeId successComponent() const;
  identity::SemanticTypeId raisesComponent() const;
  zc::Maybe<type::semantic::ErrorUnionShape> enclosingShape() const;
  bool acceptableReturnValue(ast::NodeId valueSource, identity::SemanticTypeId valueType) const;
  HirNodeId lowerReturnValue(ast::NodeId anchor, ast::NodeId valueSource);
  HirNodeId tailReturn(ast::NodeId item, ast::NodeId valueSource);
  HirNodeId errorOperator(ast::NodeId source, identity::SemanticTypeId type);
  ast::NodeId tailReturnExpression(ast::NodeId item) const;
  HirNodeId closureExpressionBody(ast::NodeId source);
  HirNodeId effect(ast::NodeId source);
  HirNodeId write(ast::NodeId source);
  HirNodeId updateValue(ast::NodeId source, identity::SemanticTypeId type);
  zc::Maybe<IndirectWriteTarget> indirectWriteTarget(ast::NodeId source) const;

  HirNodeId expression(ast::NodeId source);
  HirNodeId literal(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId staticLength(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId constant(ast::NodeId source, identity::SemanticTypeId type,
                     checker::checked::CanonicalConstValue value, ir::CompactSpan span);
  HirNodeId binary(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId unary(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId borrow(ast::NodeId source, identity::SemanticTypeId type,
                   type::semantic::Mutability mutability);
  HirNodeId dereference(ast::NodeId source, ast::NodeId operand, identity::SemanticTypeId type);
  HirNodeId placeExpression(ast::NodeId source);
  HirNodeId projectedPlace(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId conditional(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId aggregate(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId arrayAggregate(ast::NodeId source,
                           const checker::checked::CheckedAggregateFact& aggregate);
  HirNodeId tupleAggregate(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId tupleProjection(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId enumConstruction(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId enumValue(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId functionAddress(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId closureAddress(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId closureEnvironmentValue(ast::NodeId source, identity::DefId closure,
                                    const ClosureEnvironment& environment);
  HirNodeId closureCall(ast::NodeId source, identity::DefId closure,
                        const checker::checked::CheckedCallEnvelope& invocation,
                        const checker::dispatch::DispatchFact& plan);
  zc::Maybe<bool> appendCapturingBinding(binder::OwnerLocalBindingId binding, ast::NodeId pattern,
                                         ast::NodeId initializer, bool mutableBinding,
                                         StatementList& statements);
  zc::Maybe<const HirParameter&> closureParameter(binder::OwnerLocalBindingId binding) const;
  bool prepareClosure();
  zc::Maybe<size_t> captureSlot(const binder::BindingTarget& target) const;
  zc::Maybe<binder::BindingTarget> closureBindingTarget(ast::NodeId source) const;
  HirNodeId capturePlace(ast::NodeId source, const binder::BindingTarget& target);
  HirNodeId closureBindingPlace(ast::NodeId source, const binder::BindingTarget& target);
  bool mutableCapture(ast::NodeId source) const;
  HirNodeId functionValueCall(ast::NodeId source,
                              const checker::checked::CheckedCallEnvelope& invocation,
                              const checker::dispatch::DispatchFact& plan);
  HirNodeId call(ast::NodeId source, identity::SemanticTypeId type);
  HirNodeId scopeExpression(ast::NodeId source, identity::SemanticTypeId type, bool isUnsafe);
  HirNodeId unsafeStatement(ast::NodeId source);
  zc::Maybe<Local> local(binder::OwnerLocalBindingId binding) const;
  zc::Maybe<const HirParameter&> parameter(identity::CallableParameterId id) const;
  zc::Maybe<Place> place(ast::NodeId source) const;
  zc::Maybe<ModuleBinding> moduleBinding(identity::DefId definition) const;
  zc::Maybe<ModuleBinding> moduleBindingAt(ast::NodeId source) const;
  zc::Maybe<checker::checked::CanonicalConstValue> projectedConstant(
      ast::NodeId source, identity::SemanticTypeId type) const;
  bool placeRootsAtGlobal(HirNodeId node) const;
  HirNodeId readPlace(ast::NodeId source, const Place& place, HirNodeId loweredIndex = {});
  HirNodeId temporaryReference(const Local& temporary, ir::CompactSpan sourceSpan);
  bool appendArguments(const checker::checked::CheckedCallEnvelope& invocation,
                       const checker::dispatch::DispatchFact& plan,
                       zc::Vector<HirDirectCallArgument>& arguments);

  HirBuildContext& context;
  PendingFunctionDeclaration& function;
  HirFnCtx& output;
  const ast::Tree& tree;
  const binder::ImmutableBindingMetadata& bindingsMetadata;
  const checker::checked::VerifiedCheckedFacts& checked;
  zc::HashMap<uint32_t, Local> locals;
  zc::HashSet<uint32_t> writtenLocals;
  zc::HashMap<uint32_t, zc::HashSet<identity::DefId>> writtenFields;
  struct ClosureLocal final {
    identity::DefId closure;
    HirLocalId environment;
  };
  zc::HashMap<uint32_t, ClosureLocal> closureLocals;
  zc::HashMap<uint32_t, size_t> closureParameters;
  zc::Maybe<const ClosureEnvironment&> environment;
  zc::Maybe<identity::DefId> closureDispatchOwner;
  zc::Vector<ast::NodeId> activeControlTargets;
  size_t loopDepth = 0;
  uint32_t nextLocal = 1;
};

}  // namespace zomlang::compiler::hir::detail
