// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/hir/hir-module.h"
#include "compiler/type/error-union-type.h"
#include "compiler/type/semantic-type-data.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::cross_module {
class ImportedSignatureView;
}

namespace zomlang::compiler::hir::detail {

struct HirNodeBuilder;
class HirNodeTable;

template <typename Data>
zc::Maybe<const Data&> hirType(const type::SemanticTypeStore& types,
                               identity::SemanticTypeId type) {
  const auto lookup = types.get(type);
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  if (!data.template is<Data>()) return zc::none;
  return data.template get<Data>();
}

bool functionValueMatches(const type::semantic::FunctionTypeData& type,
                          const checker::signature::CallableSignature& signature);

/// \brief True when two canonical shapes assign identical residual tags.
bool sameErrorUnionResiduals(const type::semantic::ErrorUnionShape& left,
                             const type::semantic::ErrorUnionShape& right);

bool supportsFunctionValueResult(const type::SemanticTypeStore& types,
                                 identity::SemanticTypeId type);

struct HirIndirection final {
  identity::SemanticTypeId pointee;
  type::semantic::Mutability mutability;
  bool isRawPointer;
};

zc::Maybe<HirIndirection> hirIndirection(const type::SemanticTypeStore& types,
                                         identity::SemanticTypeId type);

inline constexpr uint64_t poolBit(HirNodeKind kind) {
  return uint64_t{1} << static_cast<uint8_t>(kind);
}

enum HirPool : uint64_t {
  Value = poolBit(HirNodeKind::ValueDeclaration),
  Function = poolBit(HirNodeKind::Function),
  Block = poolBit(HirNodeKind::Block),
  Return = poolBit(HirNodeKind::Return),
  Pattern = poolBit(HirNodeKind::BindingPattern),
  Literal = poolBit(HirNodeKind::ScalarLiteral),
  Aggregate = poolBit(HirNodeKind::Aggregate),
  Local = poolBit(HirNodeKind::LocalBinding),
  LocalWrite = poolBit(HirNodeKind::LocalWrite),
  LocalReference = poolBit(HirNodeKind::LocalReference),
  LocalField = poolBit(HirNodeKind::LocalFieldProjection),
  ParameterField = poolBit(HirNodeKind::ParameterFieldProjection),
  ParameterWrite = poolBit(HirNodeKind::ParameterFieldWrite),
  ParameterReference = poolBit(HirNodeKind::ParameterReference),
  Call = poolBit(HirNodeKind::DirectCall),
  ReceiverCall = poolBit(HirNodeKind::ReceiverCall),
  TaskSpawn = poolBit(HirNodeKind::TaskSpawn),
  TaskJoin = poolBit(HirNodeKind::TaskJoin),
  UnsafeBlock = poolBit(HirNodeKind::UnsafeBlock),
  Binary = poolBit(HirNodeKind::PrimitiveBinary),
  Conditional = poolBit(HirNodeKind::Conditional),
  Loop = poolBit(HirNodeKind::Loop),
  ConditionalWrite = poolBit(HirNodeKind::ConditionalLocalWrite),
  ScopeExpression = poolBit(HirNodeKind::ScopeExpression),
  ScopeStatement = poolBit(HirNodeKind::ScopeStatement),
  LocalIndex = poolBit(HirNodeKind::LocalIndexProjection),
  DynUpcast = poolBit(HirNodeKind::DynUpcastExpression),
  If = poolBit(HirNodeKind::IfStatement),
  LoopJump = poolBit(HirNodeKind::LoopJumpStatement),
  UnsafeStatement = poolBit(HirNodeKind::UnsafeStatement),
  Borrow = poolBit(HirNodeKind::Borrow),
  PointerCast = poolBit(HirNodeKind::PointerCast),
  Dereference = poolBit(HirNodeKind::Dereference),
  DereferenceWrite = poolBit(HirNodeKind::DereferenceWrite),
  FieldProjection = poolBit(HirNodeKind::FieldProjection),
  IndexProjection = poolBit(HirNodeKind::IndexProjection),
  TupleAggregate = poolBit(HirNodeKind::TupleAggregate),
  TupleProjection = poolBit(HirNodeKind::TupleProjection),
  EnumConstruction = poolBit(HirNodeKind::EnumConstruction),
  FunctionAddress = poolBit(HirNodeKind::FunctionAddress),
  FunctionValueCall = poolBit(HirNodeKind::FunctionValueCall),
  ArrayAggregate = poolBit(HirNodeKind::ArrayAggregate),
  MatchStatement = poolBit(HirNodeKind::MatchStatement),
  MatchExpression = poolBit(HirNodeKind::MatchExpression),
  ForInStatement = poolBit(HirNodeKind::ForInStatement),
  ClosureEnvironment = poolBit(HirNodeKind::ClosureEnvironment),
  ClosureCall = poolBit(HirNodeKind::ClosureCall),
  PlaceWrite = poolBit(HirNodeKind::PlaceWrite),
  Discard = poolBit(HirNodeKind::DiscardStatement),
  ErrorOperator = poolBit(HirNodeKind::ErrorOperator),
  ErrorUnionConstruction = poolBit(HirNodeKind::ErrorUnionConstruction),
  GlobalReference = poolBit(HirNodeKind::GlobalReference),
  RuntimeInitializer = poolBit(HirNodeKind::RuntimeInitializer),
};

constexpr uint64_t kExpression =
    Literal | Aggregate | LocalReference | LocalField | ParameterField | ParameterReference | Call |
    ReceiverCall | TaskSpawn | TaskJoin | UnsafeBlock | Binary | Conditional | ScopeExpression |
    LocalIndex | DynUpcast | Borrow | PointerCast | Dereference | FieldProjection |
    IndexProjection | TupleAggregate | TupleProjection | EnumConstruction | FunctionAddress |
    FunctionValueCall | ArrayAggregate | MatchExpression | ClosureEnvironment | ClosureCall |
    ErrorOperator | ErrorUnionConstruction | GlobalReference | RuntimeInitializer;
constexpr uint64_t kPlace = LocalReference | LocalField | ParameterField | ParameterReference |
                            LocalIndex | Dereference | FieldProjection | IndexProjection |
                            TupleProjection | GlobalReference;
constexpr uint64_t kStatement =
    Block | Return | Local | LocalWrite | ParameterWrite | Call | ReceiverCall | UnsafeBlock |
    Loop | ConditionalWrite | ScopeStatement | If | LoopJump | UnsafeStatement | DereferenceWrite |
    EnumConstruction | FunctionValueCall | MatchStatement | ForInStatement | ClosureCall |
    PlaceWrite | Discard;

enum class HirEdgeType : uint8_t { Any, Bool, I64, IntegerIndex, TaskHandle };

struct HirEdge final {
  HirNodeId target;
  uint64_t pools;
  HirEdgeType type;
  identity::SemanticTypeId exactType{};
  bool entersLoop = false;
  HirNodeId bindingScope{};
  bool entersMatch = false;
};

struct HirPendingJump final {
  HirNodeId node;
  uint32_t depth = 0;
};

struct HirNodeStructure final {
  uint64_t pool = 0;
  identity::SemanticTypeId type;
  identity::DefId function;
  identity::SemanticTypeId receiverType;
  size_t edgeBegin = 0;
  size_t edgeEnd = 0;
  HirNodeId owner;
  HirPendingJump unboundBreak;
  HirPendingJump unboundContinue;
  HirNodeId unacknowledgedUnsafe;
  bool active = false;
  HirNodeId bindingScope{};
  zc::Maybe<HirNodeId> outerBindingScope{};
};

bool edgeTypeMatches(HirEdgeType expected, identity::SemanticTypeId actual,
                     const type::SemanticTypeStore& types);

zc::Maybe<uint32_t> verifyHirStructure(
    const HirNodeBuilder& builder, const ir::SourceFileTable& sources, const ast::Tree& tree,
    identity::ModuleId module, const checker::CheckerIdentityAuthority& identities,
    const type::SemanticTypeStore& types,
    const checker::cross_module::ImportedSignatureView* importedSignatures = nullptr);

zc::Maybe<uint32_t> verifyHirCompositeSignatures(
    const HirNodeTable& table, zc::ArrayPtr<const checker::signature::SemanticSignature> local,
    zc::ArrayPtr<const checker::signature::SemanticSignature> visible,
    const type::SemanticTypeStore& types,
    zc::ArrayPtr<const checker::signature::SemanticSignature> support = {});

bool verifyHirPatternShape(const HirMatchPattern& pattern, identity::SemanticTypeId expected,
                           const ir::SourceFileTable& sources, const type::SemanticTypeStore& types,
                           bool irrefutable);

zc::Maybe<uint32_t> verifyHirMatchAuthority(
    const HirNodeBuilder& builder, const checker::checked::VerifiedCheckedFacts& checked,
    zc::ArrayPtr<const checker::signature::SemanticSignature> local,
    const checker::module_interface::AuthorizedSignatureBundle& visible,
    const checker::CheckerIdentityAuthority& identities, const type::SemanticTypeStore& types,
    const ast::Tree& tree);

zc::Maybe<zc::Vector<size_t>> closureCaptureOrder(
    const checker::checked::CaptureFactMap& captures,
    const binder::ImmutableDefinitionInventory& inventory,
    const binder::AnonymousOwnerLocalKey& closure);

zc::HashSet<uint32_t> moveCaptureBindingSlots(const checker::checked::CaptureFactMap& captures,
                                              identity::ModuleId module);

zc::Maybe<uint32_t> verifyHirMoveCaptureLocals(
    const HirNodeBuilder& builder, const checker::checked::CaptureFactMap& captures,
    const binder::ImmutableDefinitionInventory& inventory, const ast::Tree& tree);

zc::Maybe<uint32_t> verifyHirClosureAuthority(
    const HirNodeTable& table, const checker::checked::VerifiedCheckedFacts& checked,
    const binder::ImmutableDefinitionInventory& inventory,
    zc::ArrayPtr<const checker::signature::SemanticSignature> signatures,
    const type::SemanticTypeStore& types);

}  // namespace zomlang::compiler::hir::detail
