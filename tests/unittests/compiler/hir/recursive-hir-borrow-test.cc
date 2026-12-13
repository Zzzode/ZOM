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

ZC_TEST("HIR borrows preserve local and parameter projection carriers") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Counter {
  mut value: i32;
  mutating fn borrow_value(this) -> i32 {
    let slot: &mut i32 = &mut this.value;
    *slot += 1;
    return *slot;
  }
}
fn peek(counter: Counter) -> i32 {
  let slot: &i32 = &counter.value;
  return *slot;
}
fn update(seed: i32) -> i32 {
  mut counter = Counter { value: seed };
  mut values: [i32; 2] = [1, 3];
  let field: &mut i32 = &mut counter.value;
  let item: &mut i32 = &mut values[1];
  *field += *item;
  return *field;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.borrows().size() == 4);
  const auto& receiver = ZC_REQUIRE_NONNULL(module.functions()[0].receiver);
  const auto& receiverBorrow = module.borrows()[0];
  const auto& receiverField =
      ZC_REQUIRE_NONNULL(module.parameterFieldProjections(receiverBorrow.place));
  ZC_EXPECT(receiverField.parameter == receiver.key);
  ZC_EXPECT(receiverBorrow.mutability == type::semantic::Mutability::Mutable);
  const auto& parameterBorrow = module.borrows()[1];
  const auto& parameterField =
      ZC_REQUIRE_NONNULL(module.parameterFieldProjections(parameterBorrow.place));
  ZC_EXPECT(parameterField.parameter == module.functions()[1].parameters[0].key);
  ZC_EXPECT(parameterBorrow.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(module.localFieldProjections(module.borrows()[2].place) != zc::none);
  ZC_EXPECT(module.localIndexProjections(module.borrows()[3].place) != zc::none);
}

ZC_TEST("Pointer conversions preserve the checked operation and normalize identities") {
  using checker::checked::CastKind;
  using checker::checked::UnsafeOperation;
  using checker::checked::UnsafeRequirement;
  const mir::MirPipelineFixture fixture(R"zom(
fn convert(first: &i32, second: &mut i32, third: &mut i32) -> *const i32 {
  let fromShared = first as *const i32;
  let readOnly = second as *const i32;
  let writable = third as *mut i32;
  let frozen = writable as *const i32;
  let same = frozen as *const i32;
  let writableAlias = writable as *mut i32;
  let view = unsafe { same as *const u32 };
  let converted = unsafe { writableAlias as *mut u32 };
  return unsafe { converted as *const i32 };
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  const auto& repository = ZC_REQUIRE_NONNULL(session.getCheckedFactsRepository());
  const auto& checked = ZC_REQUIRE_NONNULL(repository.lookup(module.checkedEvidenceLease()));
  ZC_REQUIRE(checked.casts().size() == 9);
  ZC_REQUIRE(checked.unsafeOperations().size() == 3);
  size_t identities = 0;
  size_t intermediates = 0;
  for (const auto& entry : checked.casts().entries()) {
    const auto& fact = entry.value;
    ZC_EXPECT(fact.mode == checker::checked::CastMode::Guaranteed);
    ZC_EXPECT(fact.target == fact.result);
    const auto operation = checked.unsafeOperations().entryFor(entry.key);
    if (fact.kind == CastKind::RawPointerReinterpret) {
      ZC_EXPECT(fact.unsafeRequirement == UnsafeRequirement::RawPointerBoundary);
      const auto& boundary = ZC_REQUIRE_NONNULL(operation).value;
      ZC_EXPECT(boundary.operation == UnsafeOperation::RawCast);
      ZC_EXPECT(boundary.acknowledged);
      ZC_EXPECT(boundary.enclosingUnsafeNode != zc::none);
    } else {
      ZC_EXPECT(fact.unsafeRequirement == UnsafeRequirement::None);
      ZC_EXPECT(operation == zc::none);
    }
    if (fact.kind == CastKind::PointerIdentity) {
      ZC_EXPECT(fact.source == fact.target);
      ++identities;
    }
    if (fact.mutableRawIntermediate != zc::none) ++intermediates;
  }
  ZC_EXPECT(identities == 2);
  ZC_EXPECT(intermediates == 1);

  const auto casts = module.pointerCasts();
  ZC_REQUIRE(casts.size() == 8);
  ZC_EXPECT(casts[0].kind == CastKind::ReferenceToRawConst);
  ZC_EXPECT(casts[1].kind == CastKind::ReferenceToRawMutable);
  ZC_EXPECT(casts[2].kind == CastKind::RawMutToConst);
  ZC_EXPECT(casts[2].operand == casts[1].node);
  ZC_EXPECT(casts[2].sourceType == casts[1].type);
  ZC_EXPECT(casts[3].kind == CastKind::ReferenceToRawMutable);
  ZC_EXPECT(casts[4].kind == CastKind::RawMutToConst);
  size_t index = 0;
  for (const auto& block : fixture.builtMir().functions()[0].blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != mir::MirRvalueKind::PointerCast) continue;
      const auto copy = assignment.value.clone();
      const auto& cast = copy.pointerCastValue();
      ZC_REQUIRE(index < casts.size());
      ZC_EXPECT(cast.kind == casts[index].kind);
      ZC_EXPECT(cast.sourceType == casts[index].sourceType);
      ZC_EXPECT(cast.targetType == casts[index].type);
      ZC_EXPECT(cast.targetType == assignment.destination.resultType());
      ZC_EXPECT(statement.sourceSpan() == casts[index].sourceSpan);
      ++index;
    }
  }
  ZC_EXPECT(index == casts.size());
}

ZC_TEST("An invalid pointer cast reports only the cast error even without acknowledgement") {
  for (const auto source : {
           "fn f(p: *const i32) { let q = p as *mut i32; }"_zc,
           "fn f(p: *const i32) { let q = p as *mut u32; }"_zc,
           "fn f(p: *const i32) { let q = p as &i32; }"_zc,
           "fn f(p: *const i32) { let q = p as &mut u32; }"_zc,
           "fn f(p: *mut i32) { let q = p as &u32; }"_zc,
           "fn f(p: *mut i32) { let q = p as &mut i32; }"_zc,
           "fn f(p: &i32) { let q = p as *mut i32; }"_zc,
           "fn f(p: &mut i32) { let q = p as *const u32; }"_zc,
           "fn f(p: *mut i32) { let q = p as? *const u32; }"_zc,
           "fn f(p: *const i32) { let q = p as! *const u32; }"_zc,
           "fn f(p: *const i32) { let q = p as? *const i32; }"_zc,
           "fn f(p: *mut i32) { let q = p as! *mut i32; }"_zc,
       }) {
    mir::MirPipelineProbe probe(source);
    ZC_REQUIRE(probe.bound());
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::CheckerInvalidCast));
    ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::CheckerInvalidCast) == 1);
    ZC_EXPECT(probe.incidentCount() == 0);
  }
}

ZC_TEST("Each unacknowledged raw reinterpretation has exactly one unsafe diagnostic") {
  for (const auto source : {
           "fn f(p: *const i32) { let q = p as *const u32; }"_zc,
           "fn f(p: *mut i32) { let q = p as *mut u32; }"_zc,
           "fn f(p: *mut i32) { let q = p as *const u32; }"_zc,
       }) {
    mir::MirPipelineProbe probe(source);
    ZC_REQUIRE(probe.bound());
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::RawPointerBoundaryRequiresUnsafe));
    ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::RawPointerBoundaryRequiresUnsafe) == 1);
    ZC_EXPECT(probe.incidentCount() == 0);
  }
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

enum class RawReferenceAccess { Read, UnsafeTail, Write, Field, Index };

struct RawReferenceCandidate final {
  explicit RawReferenceCandidate(const HirFunctionDeclaration& source, RawReferenceAccess access,
                                 const type::SemanticTypeStore& types, identity::DefId field) {
    const auto span = source.sourceSpan;
    const auto function = nodes.allocateNode({});
    const auto body = nodes.allocateNode({});
    const auto region = nodes.allocateNode({});
    const auto returned = nodes.allocateNode({});
    zc::Vector<HirParameter> parameters;
    for (const auto& parameter : source.parameters) {
      parameters.add(HirParameter{parameter.key.clone(), parameter.type, parameter.sourceSpan});
    }
    nodes.table.add(HirFunctionDeclaration{function, source.definition, source.resultType,
                                           zc::mv(parameters), zc::none, source.visibility.clone(),
                                           source.linkage, span, body, zc::none});
    const auto useParameter = [&](size_t index) {
      const auto node = nodes.allocateNode({});
      const auto& parameter = source.parameters[index];
      nodes.table.add(HirParameterReferenceExpression{node, parameter.key.clone(), parameter.type,
                                                      HirValueCategory::Place, span});
      return node;
    };

    const auto parameterIndex = access == RawReferenceAccess::Index   ? 1u
                                : access == RawReferenceAccess::Field ? 2u
                                                                      : 0u;
    const auto pointer = useParameter(parameterIndex);
    const auto pointerType = source.parameters[parameterIndex].type;
    const auto reference = source.parameters[3].type;
    const auto pointee = ZC_REQUIRE_NONNULL(detail::hirIndirection(types, pointerType)).pointee;
    const auto index = useParameter(4);
    zc::Vector<HirNodeId> scoped;
    if (access == RawReferenceAccess::Write) {
      rejected = nodes.allocateNode({});
      const auto input = useParameter(3);
      nodes.table.add(HirDereferenceWriteStatement{rejected, pointer, zc::none, pointerType,
                                                   reference, input, true, span, span});
      scoped.add(rejected);
    } else {
      if (access == RawReferenceAccess::UnsafeTail) {
        rejected = nodes.allocateNode({});
        nodes.table.add(HirUnsafeBlockExpression{rejected, pointer, reference, span});
      } else {
        const auto dereference = nodes.allocateNode({});
        nodes.table.add(
            HirDereferenceExpression{dereference, pointer, pointerType, pointee, true, span});
        rejected = dereference;
        if (access == RawReferenceAccess::Field) {
          rejected = nodes.allocateNode({});
          nodes.table.add(
              HirFieldProjectionExpression{rejected, dereference, field, pointee, reference, span});
        } else if (access == RawReferenceAccess::Index) {
          rejected = nodes.allocateNode({});
          nodes.table.add(
              HirIndexProjectionExpression{rejected, dereference, index, pointee, reference, span});
        }
      }
      const auto binding = nodes.allocateNode({});
      const auto local = ZC_REQUIRE_NONNULL(HirLocalId::fromOrdinal(1));
      nodes.table.add(HirLocalBinding{binding, local, reference, rejected, span, span});
      scoped.add(binding);
    }
    scoped.add(returned);
    nodes.table.add(HirReturnStatement{returned, source.resultType, index, span});
    nodes.table.add(HirUnsafeStatement{region, zc::mv(scoped), span});
    zc::Vector<HirNodeId> statements;
    statements.add(region);
    nodes.table.add(HirBlockStatement{body, zc::mv(statements), span});
  }

  detail::HirNodeBuilder nodes;
  HirNodeId rejected;
};

ZC_TEST("HIR rejects safe reference payloads read or written through raw storage") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Witness { reference: &i32; }
fn types(direct: *mut &i32, indexed: *const [&i32; 2], record: *const Witness,
         witness: &i32, index: i32) -> i32 { return index; }
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  identity::DefId field;
  for (const auto& definition : bound.definitions().identities().definitions()) {
    if (definition.record().kind() == identity::DefinitionKind::Field) field = definition.handle();
  }
  ZC_REQUIRE(field.isValid());
  const auto& function = module.functions()[0];
  for (const auto access :
       {RawReferenceAccess::Read, RawReferenceAccess::UnsafeTail, RawReferenceAccess::Write,
        RawReferenceAccess::Field, RawReferenceAccess::Index}) {
    const RawReferenceCandidate candidate(function, access, types, field);
    const auto result = detail::verifyHirStructure(
        candidate.nodes, module.sourceFiles(), bound.tree(), module.module(), identities, types);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == candidate.rejected.ordinal());
  }
}

}  // namespace
}  // namespace zomlang::compiler::hir
