// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-node-table.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::hir {
namespace {

ZC_TEST("Recursive HIR retains borrows and dereferences as distinct place operations") {
  const mir::MirPipelineFixture fixture(R"zom(
fn update(flag: bool) -> i32 {
  mut value: i32 = 5;
  let reference: &mut i32 = &mut value;
  *reference += 2;
  if (flag) {
    let shared: &i32 = &*reference;
    return *shared;
  }
  return *reference;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.borrows().size() == 2);
  const auto& localBorrow = module.borrows()[0];
  ZC_EXPECT(localBorrow.mutability == type::semantic::Mutability::Mutable);
  ZC_EXPECT(module.localReferences(localBorrow.place) != zc::none);
  const auto& reborrow = module.borrows()[1];
  ZC_EXPECT(reborrow.mutability == type::semantic::Mutability::Const);
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(reborrow.place));
  ZC_EXPECT(!referent.isRawPointer);
  ZC_EXPECT(referent.sourceType == localBorrow.type);
  ZC_EXPECT(referent.type == reborrow.sourceType);

  ZC_REQUIRE(module.dereferenceWrites().size() == 1);
  const auto& write = module.dereferenceWrites()[0];
  const auto& value = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
  const auto& read = ZC_REQUIRE_NONNULL(module.dereferences(value.left));
  ZC_EXPECT(value.isCompoundAssignmentDesugar);
  ZC_EXPECT(read.operand == write.target);
  ZC_EXPECT(write.type == read.type);

  auto first = module.dump();
  auto second = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(first) == ZC_REQUIRE_NONNULL(second));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(first).contains("borrow h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(first).contains("dereference-write h"_zc));
}

ZC_TEST("Recursive HIR records unsafe scope statements and typed expression tails") {
  const mir::MirPipelineFixture fixture(R"zom(
fn read(ptr: *mut i32, enabled: bool) -> i32 {
  unsafe {
    if (enabled) { *ptr = 5; }
    *ptr += 1;
  };
  return unsafe {
    let loaded: i32 = *ptr;
    loaded + 2
  };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.unsafeStatements().size() == 1);
  ZC_EXPECT(module.unsafeStatements()[0].statements.size() == 2);
  ZC_REQUIRE(module.unsafeBlocks().size() == 1);
  const auto& value = module.unsafeBlocks()[0];
  ZC_REQUIRE(value.statements.size() == 1);
  const auto& binding = ZC_REQUIRE_NONNULL(module.locals(value.statements[0]));
  const auto& read =
      ZC_REQUIRE_NONNULL(module.dereferences(ZC_REQUIRE_NONNULL(binding.initializer)));
  ZC_EXPECT(read.isRawPointer);
  ZC_EXPECT(module.primitiveBinaryOperations(value.body) != zc::none);
  ZC_EXPECT(module.dereferenceWrites().size() == 2);
  auto dump = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("unsafe-statement h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("unsafe-block h"_zc));
}

ZC_TEST("HIR preserves statements before raw dereference and literal unsafe tails") {
  const mir::MirPipelineFixture fixture(R"zom(
fn update(target: *mut i32, source: *const i32, take: bool) -> i32 {
  return unsafe {
    let amount: i32 = *source;
    if (take) { *target += amount; }
    *target
  };
}
fn store(target: *mut i32, value: i32) -> i32 {
  return unsafe {
    *target = value;
    42
  };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.unsafeBlocks().size() == 2);
  const auto& update = module.unsafeBlocks()[0];
  ZC_REQUIRE(update.statements.size() == 2);
  ZC_EXPECT(module.locals(update.statements[0]) != zc::none);
  ZC_EXPECT(module.ifStatements(update.statements[1]) != zc::none);
  ZC_EXPECT(module.dereferences(update.body) != zc::none);
  const auto& store = module.unsafeBlocks()[1];
  ZC_REQUIRE(store.statements.size() == 1);
  ZC_EXPECT(module.dereferenceWrites(store.statements[0]) != zc::none);
  ZC_EXPECT(module.expressions(store.body) != zc::none);
  ZC_EXPECT(module.dereferenceWrites().size() == 2);
}

ZC_TEST("Recursive HIR retains borrowed array elements and dereferenced fields") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Counter { mut value: i32; }
fn probe(values: [i32; 2], index: i32, counter: &mut Counter) -> i32 {
  let item: &i32 = &values[index];
  let field: &mut i32 = &mut counter.value;
  *field += *item;
  return *field;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.borrows().size() == 2);
  const auto& element = ZC_REQUIRE_NONNULL(module.indexProjections(module.borrows()[0].place));
  ZC_EXPECT(module.parameterReferences(element.object) != zc::none);
  ZC_EXPECT(module.parameterReferences(element.index) != zc::none);
  const auto& field = ZC_REQUIRE_NONNULL(module.fieldProjections(module.borrows()[1].place));
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(field.object));
  ZC_EXPECT(referent.type == field.receiverType);
  ZC_EXPECT(field.type == module.borrows()[1].sourceType);
  auto dump = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("field-projection h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("index-projection h"_zc));
}

enum class RawMutation {
  None,
  Unscoped,
  SharedAcrossScopes,
  WrongType,
  WrongKind,
  WriteThroughConst,
  BorrowThroughRaw,
};

struct RawCandidate final {
  explicit RawCandidate(const HirFunctionDeclaration& source, RawMutation mutation) {
    const auto span = source.sourceSpan;
    const auto function = nodes.allocateNode({});
    const auto body = nodes.allocateNode({});
    const auto region = nodes.allocateNode({});
    const auto returned = nodes.allocateNode({});
    const auto read = nodes.allocateNode({});
    rejected = read;
    const auto pointer = nodes.allocateNode({});
    const auto& parameter = source.parameters[0];
    zc::Vector<HirParameter> parameters;
    parameters.add(HirParameter{parameter.key.clone(), parameter.type, parameter.sourceSpan});
    nodes.table.add(HirFunctionDeclaration{function, source.definition, source.resultType,
                                           zc::mv(parameters), zc::none, source.visibility.clone(),
                                           source.linkage, span, body, zc::none});

    zc::Vector<HirNodeId> statements;
    if (mutation == RawMutation::Unscoped) {
      statements.add(returned);
    } else {
      statements.add(region);
      zc::Vector<HirNodeId> scoped;
      if (mutation == RawMutation::WriteThroughConst) {
        rejected = nodes.allocateNode({});
        scoped.add(rejected);
        nodes.table.add(HirDereferenceWriteStatement{rejected, pointer, zc::none, parameter.type,
                                                     source.resultType, read, true, span, span});
      }
      if (mutation == RawMutation::BorrowThroughRaw) {
        const auto binding = nodes.allocateNode({});
        rejected = nodes.allocateNode({});
        const auto referenceType = source.parameters[1].type;
        const auto local = ZC_REQUIRE_NONNULL(HirLocalId::fromOrdinal(1));
        scoped.add(binding);
        nodes.table.add(HirLocalBinding{binding, local, referenceType, rejected, span, span});
        nodes.table.add(HirBorrowExpression{rejected, read, source.resultType, referenceType,
                                            type::semantic::Mutability::Const, span});
      }
      scoped.add(returned);
      nodes.table.add(HirUnsafeStatement{region, zc::mv(scoped), span});
    }
    if (mutation == RawMutation::SharedAcrossScopes) {
      const auto otherReturn = nodes.allocateNode({});
      statements.add(otherReturn);
      nodes.table.add(HirReturnStatement{otherReturn, source.resultType, read, span});
    }
    nodes.table.add(HirBlockStatement{body, zc::mv(statements), span});
    nodes.table.add(HirReturnStatement{returned, source.resultType, read, span});
    nodes.table.add(HirDereferenceExpression{
        read, pointer, parameter.type,
        mutation == RawMutation::WrongType ? parameter.type : source.resultType,
        mutation != RawMutation::WrongKind, span});
    nodes.table.add(HirParameterReferenceExpression{pointer, parameter.key.clone(), parameter.type,
                                                    HirValueCategory::Place, span});
  }

  detail::HirNodeBuilder nodes;
  HirNodeId rejected;
};

ZC_TEST("HIR verification requires raw dereferences to be scoped along every parent path") {
  const mir::MirPipelineFixture fixture(
      "fn read(ptr: *const i32, witness: &i32) -> i32 { return unsafe { *ptr }; }"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto verify = [&](const RawCandidate& candidate) {
    return detail::verifyHirStructure(candidate.nodes, module.sourceFiles(), bound.tree(),
                                      module.module(), identities, types);
  };
  const auto& function = module.functions()[0];
  ZC_EXPECT(verify(RawCandidate(function, RawMutation::None)) == zc::none);
  for (const auto mutation :
       {RawMutation::Unscoped, RawMutation::SharedAcrossScopes, RawMutation::WrongType,
        RawMutation::WrongKind, RawMutation::WriteThroughConst, RawMutation::BorrowThroughRaw}) {
    const RawCandidate candidate(function, mutation);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(verify(candidate)) == candidate.rejected.ordinal());
  }
}

}  // namespace
}  // namespace zomlang::compiler::hir
