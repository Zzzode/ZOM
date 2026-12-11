// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include <cstdint>

#include "compiler/hir/hir-module.h"
#include "compiler/type/semantic-type-data.h"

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
  RawPointerWrite = poolBit(HirNodeKind::RawPointerWrite),
  ParameterReference = poolBit(HirNodeKind::ParameterReference),
  ParameterReborrow = poolBit(HirNodeKind::ParameterReborrow),
  LocalBorrow = poolBit(HirNodeKind::LocalBorrow),
  Call = poolBit(HirNodeKind::DirectCall),
  ClosureAddress = poolBit(HirNodeKind::ClosureAddress),
  IndirectCall = poolBit(HirNodeKind::IndirectCall),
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
  Dereference = poolBit(HirNodeKind::Dereference),
  DereferenceWrite = poolBit(HirNodeKind::DereferenceWrite),
  FieldProjection = poolBit(HirNodeKind::FieldProjection),
  IndexProjection = poolBit(HirNodeKind::IndexProjection),
  TupleAggregate = poolBit(HirNodeKind::TupleAggregate),
  TupleProjection = poolBit(HirNodeKind::TupleProjection),
  EnumConstruction = poolBit(HirNodeKind::EnumConstruction),
  FunctionAddress = poolBit(HirNodeKind::FunctionAddress),
  FunctionValueCall = poolBit(HirNodeKind::FunctionValueCall),
};

constexpr uint64_t kExpression =
    Literal | Aggregate | LocalReference | LocalField | ParameterField | ParameterReference |
    ParameterReborrow | LocalBorrow | Call | ClosureAddress | IndirectCall | ReceiverCall |
    TaskSpawn | TaskJoin | UnsafeBlock | Binary | Conditional | ScopeExpression | LocalIndex |
    DynUpcast | Borrow | Dereference | FieldProjection | IndexProjection | TupleAggregate |
    TupleProjection | EnumConstruction | FunctionAddress | FunctionValueCall;
constexpr uint64_t kPlace = LocalReference | LocalField | ParameterField | ParameterReference |
                            LocalIndex | Dereference | FieldProjection | IndexProjection;
constexpr uint64_t kStatement =
    Block | Return | Local | LocalWrite | ParameterWrite | RawPointerWrite | Call | IndirectCall |
    ReceiverCall | UnsafeBlock | Loop | ConditionalWrite | ScopeStatement | If | LoopJump |
    UnsafeStatement | DereferenceWrite | EnumConstruction | FunctionValueCall;

enum class HirEdgeType : uint8_t { Any, Bool, I64, IntegerIndex, TaskHandle };

struct HirEdge final {
  HirNodeId target;
  uint64_t pools;
  HirEdgeType type;
  identity::SemanticTypeId exactType{};
  bool entersLoop = false;
};

struct HirNodeStructure final {
  uint64_t pool = 0;
  identity::SemanticTypeId type;
  identity::DefId function;
  identity::SemanticTypeId receiverType;
  size_t edgeBegin = 0;
  size_t edgeEnd = 0;
  HirNodeId owner;
  HirNodeId unboundJump;
  HirNodeId unacknowledgedUnsafe;
  uint32_t jumpDepth = 0;
  bool active = false;
};

bool edgeTypeMatches(HirEdgeType expected, identity::SemanticTypeId actual,
                     const type::SemanticTypeStore& types);

zc::Maybe<uint32_t> verifyHirStructure(const HirNodeBuilder& builder,
                                       const ir::SourceFileTable& sources, const ast::Tree& tree,
                                       identity::ModuleId module,
                                       const checker::CheckerIdentityAuthority& identities,
                                       const type::SemanticTypeStore& types);

zc::Maybe<uint32_t> verifyHirCompositeSignatures(
    const HirNodeTable& table, zc::ArrayPtr<const checker::signature::SemanticSignature> local,
    zc::ArrayPtr<const checker::signature::SemanticSignature> visible,
    const type::SemanticTypeStore& types);

}  // namespace zomlang::compiler::hir::detail
