// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Phase F4: real reference and raw-pointer lowering. Source tests lower real
// ZOM through the verified MIR pipeline and assert the LIR attribute and
// operation contract. Hand-built MIR tests cover the pointer constants and
// comparisons the current frontend does not yet admit as source (null into a
// raw pointer, ordering compares on pointers), exercising the production
// lowerer directly.

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

using checker::signature::CanonicalConstValue;
using ownership::DropDischargeKind;

Module lowerSource(zc::StringPtr source) {
  const mir::MirPipelineFixture fixture(source);
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  const auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(types != zc::none);
  auto result = MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, {},
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result.get<Module>());
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

// Extracts the native drop actions from the ownership-overlay MIR, matching the
// production LIR metadata contract, so overwrite sites through dereferences
// are validated exactly as the compiler driver supplies them.
zc::Vector<NativeDropAction> nativeDropActions(const driver::CompilerSession& session) {
  using ownership::LogicalDropBuiltinAction;
  using ownership::LogicalDropDeclaredAction;
  using ownership::MirPointKind;
  zc::Vector<NativeDropAction> actions;
  for (const auto& module : session.getVerifiedExecutableMirModules()) {
    for (const auto& drop : module.discharges()) {
      if (!drop.nativeDrop) continue;
      const bool overwrite = drop.kind == DropDischargeKind::OverwriteDrop;
      const auto kind = overwrite ? NativeDropKind::Overwrite : NativeDropKind::Logical;
      const auto& point = drop.event.location.point;
      const bool statement = point.kind() == MirPointKind::BeforeStatement;
      const auto block =
          statement ? point.beforeStatementValue().block
                    : (overwrite ? point.beforeTerminatorValue().block : point.exitValue().block);
      zc::Maybe<uint32_t> beforeStatement;
      if (statement) beforeStatement = point.beforeStatementValue().ordinal;
      for (const auto& component : drop.components) {
        ZC_IF_SOME(action, component.action) {
          NativeDropTarget target;
          if (action.is<LogicalDropDeclaredAction>()) {
            target = NativeDeclaredDrop{action.get<LogicalDropDeclaredAction>().deinitializer};
          } else {
            ZC_REQUIRE(action.is<LogicalDropBuiltinAction>());
            target = NativeBuiltinDrop{action.get<LogicalDropBuiltinAction>().ownerType};
          }
          actions.add(NativeDropAction{kind, drop.event.location.owner, block, beforeStatement,
                                       component.place.place, zc::mv(target),
                                       drop.mode == ownership::facts::DropPlanMode::Open});
        }
      }
    }
  }
  return actions;
}

Module lowerSourceWithDrops(zc::StringPtr source) {
  const mir::MirPipelineFixture fixture(source);
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  const auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(types != zc::none);
  auto drops = nativeDropActions(session);
  auto result = MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, {},
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews(),
                       drops.asPtr()});
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result.get<Module>());
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

bool hasComparison(const Function& function, ComparisonOp op) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::Compare && statement.comparisonOp() == op) {
        return true;
      }
    }
  }
  return false;
}

bool hasLoadOrStore(const Function& function) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::LoadField ||
          statement.kind() == StatementKind::StoreField) {
        return true;
      }
    }
  }
  return false;
}

mir::MirLocalId mirLocal(uint32_t ordinal) {
  auto id = mir::MirLocalId::fromOrdinal(ordinal);
  ZC_REQUIRE(id != zc::none);
  return ZC_REQUIRE_NONNULL(id);
}

mir::MirBlockId mirBlock(uint32_t ordinal) {
  auto id = mir::MirBlockId::fromOrdinal(ordinal);
  ZC_REQUIRE(id != zc::none);
  return ZC_REQUIRE_NONNULL(id);
}

LirBlockId lirBlock(uint32_t ordinal) {
  auto id = LirBlockId::fromOrdinal(ordinal);
  ZC_REQUIRE(id != zc::none);
  return ZC_REQUIRE_NONNULL(id);
}

mir::MirSourceScopeId mirScope(uint32_t ordinal) {
  auto id = mir::MirSourceScopeId::fromOrdinal(ordinal);
  ZC_REQUIRE(id != zc::none);
  return ZC_REQUIRE_NONNULL(id);
}

ir::CompactSpan testSpan() { return {ir::SourceFileId::ModuleSource, 1, 7}; }

mir::MirPlace resultPlace(mir::MirLocalId local, identity::SemanticTypeId type) {
  return mir::MirPlace(local, type, zc::Vector<mir::MirProjection>(), type);
}

/// \brief Lowers one hand-built MIR function through the production lowerer.
Module lowerMirFunction(const type::SemanticTypeStore& types, mir::MirFunction function) {
  zc::Vector<mir::MirFunction> functions;
  functions.add(zc::mv(function));
  auto result = MirToLirLowering::lowerModule(functions.asPtr(), types, zc::none);
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr());
  auto module = zc::mv(result.get<Module>());
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

ZC_TEST("Safe reference parameters carry non-null alignment and dereferenceable attributes") {
  const auto module = lowerSource(R"zom(
struct Pair { a: i32, b: i32 }
fn read_i32(r: &i32) -> i32 { return *r; }
fn read_i64(r: &i64) -> i64 { return *r; }
fn read_pair(r: &Pair) -> i32 { return r.a; }
)zom"_zc);
  bool foundI32 = false;
  bool foundI64 = false;
  bool foundPair = false;
  for (const auto& function : module.functions()) {
    for (const auto& parameter : function.parameters()) {
      const auto& attributes = parameter.pointerAttributes();
      if (!attributes.nonNull) continue;
      ZC_EXPECT(attributes.alignBytes != 0);
      if (attributes.dereferenceableBytes == 4 && attributes.alignBytes == 4) foundI32 = true;
      if (attributes.dereferenceableBytes == 8 && attributes.alignBytes == 8) foundI64 = true;
      if (attributes.dereferenceableBytes == 8 && attributes.alignBytes == 4) foundPair = true;
    }
  }
  ZC_EXPECT(foundI32);
  ZC_EXPECT(foundI64);
  ZC_EXPECT(foundPair);
}

ZC_TEST("Raw pointer parameters keep empty pointer attributes") {
  const auto module = lowerSource(R"zom(
fn read_raw(p: *const i32) -> i32 { return unsafe { *p }; }
fn write_raw(p: *mut i32, value: i32) { unsafe { *p = value; }; }
)zom"_zc);
  for (const auto& function : module.functions()) {
    for (const auto& parameter : function.parameters()) {
      if (parameter.carrier() == ValueType::pointer(0)) {
        ZC_EXPECT(parameter.pointerAttributes().empty());
      }
    }
    ZC_EXPECT(function.returnPointerAttributes().empty());
  }
}

ZC_TEST("Safe reference return values carry pointer attributes") {
  const auto module = lowerSource(R"zom(
fn identity(r: &i32) -> &i32 { return r; }
)zom"_zc);
  const Function* target = nullptr;
  for (const auto& function : module.functions()) {
    if (function.parameters().size() == 1 && function.returnCarrier() == ValueType::pointer(0)) {
      target = &function;
    }
  }
  ZC_REQUIRE(target != nullptr);
  ZC_EXPECT(target->returnPointerAttributes().nonNull);
  ZC_EXPECT(target->returnPointerAttributes().alignBytes == 4);
  ZC_EXPECT(target->returnPointerAttributes().dereferenceableBytes == 4);
}

ZC_TEST("Zero-sized reference keeps align one and no dereferenceable bytes") {
  const auto module = lowerSource(R"zom(
struct Empty {}
fn ref_empty(r: &Empty) -> &Empty { return r; }
)zom"_zc);
  bool foundZstRef = false;
  for (const auto& function : module.functions()) {
    for (const auto& parameter : function.parameters()) {
      const auto& attributes = parameter.pointerAttributes();
      if (attributes.nonNull) {
        ZC_EXPECT(attributes.alignBytes == 1);
        ZC_EXPECT(attributes.dereferenceableBytes == 0);
        foundZstRef = true;
      }
    }
  }
  ZC_EXPECT(foundZstRef);
}

ZC_TEST("Zero-sized raw pointers keep empty attributes and still lower") {
  const auto module = lowerSource(R"zom(
struct Empty {}
fn raw_empty(p: *const Empty) -> *const Empty { return p; }
fn mut_empty(p: *mut Empty) { unsafe { *p = Empty {}; }; }
)zom"_zc);
  bool sawPointerParameter = false;
  for (const auto& function : module.functions()) {
    for (const auto& parameter : function.parameters()) {
      if (parameter.carrier() == ValueType::pointer(0)) {
        ZC_EXPECT(parameter.pointerAttributes().empty());
        sawPointerParameter = true;
      }
    }
  }
  ZC_EXPECT(sawPointerParameter);
}

ZC_TEST("Multi-level parenthesized reference and raw-pointer dereference lower") {
  const auto module = lowerSource(R"zom(
struct Node { value: i32, next: *mut Node }
fn read_double_ref(rr: &(&i32)) -> i32 { return *(*rr); }
fn write_double_raw(pp: *mut *mut i32, value: i32) { unsafe { *(*pp) = value; }; }
fn chain_field(r: &Node) -> i32 { return (*r).value; }
)zom"_zc);
  ZC_EXPECT(module.functions().size() >= 3);
  size_t derefFunctions = 0;
  for (const auto& function : module.functions()) {
    if (hasLoadOrStore(function)) ++derefFunctions;
  }
  ZC_EXPECT(derefFunctions >= 2);
}

ZC_TEST("Alias-safe self-reference rebuild and struct pointer access lower") {
  const auto module = lowerSource(R"zom(
struct Pair { x: i32, y: i32 }
fn swap_pair(r: &mut Pair) {
  *r = Pair { x: r.y, y: r.x };
}
fn copy_through(src: *const Pair, dst: *mut Pair) {
  unsafe { *dst = *src; };
}
)zom"_zc);
  ZC_EXPECT(module.functions().size() == 2);
  for (const auto& function : module.functions()) { ZC_EXPECT(hasLoadOrStore(function)); }
}

ZC_TEST("Null raw-pointer return materializes instead of hitting the integer constant accessor") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto rawPtr = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, i32}));
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::none, testSpan()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::FunctionResult, rawPtr,
                                      mirScope(1), testSpan()});
  auto terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::constant(rawPtr, CanonicalConstValue::null()), testSpan());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>(),
                                zc::mv(terminator)});
  mir::MirFunction function{tests::testDefinition(0),
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            rawPtr,
                            testSpan(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};
  auto module = lowerMirFunction(context.semanticTypes(), zc::mv(function));
  bool sawNullConstant = false;
  bool sawReturnLocal = false;
  for (const auto& body : module.functions()) {
    for (const auto& block : body.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::Assign &&
            statement.value().isNullPointerConstant()) {
          sawNullConstant = true;
        }
      }
      if (block.terminator().kind() == TerminatorKind::ReturnLocal) sawReturnLocal = true;
    }
  }
  ZC_EXPECT(sawNullConstant);
  ZC_EXPECT(sawReturnLocal);
}

ZC_TEST("Pointer ordering MIR comparisons select unsigned LIR predicates") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto rawPtr = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, i32}));
  const auto boolean = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  struct Case {
    mir::MirComparisonOperator mirOp;
    ComparisonOp lirOp;
  };
  const Case cases[] = {
      {mir::MirComparisonOperator::Lt, ComparisonOp::ULt},
      {mir::MirComparisonOperator::Le, ComparisonOp::ULe},
      {mir::MirComparisonOperator::Gt, ComparisonOp::UGt},
      {mir::MirComparisonOperator::Ge, ComparisonOp::UGe},
      {mir::MirComparisonOperator::Eq, ComparisonOp::Eq},
      {mir::MirComparisonOperator::Ne, ComparisonOp::Ne},
  };
  for (const auto& testCase : cases) {
    zc::Vector<mir::MirSourceScope> scopes;
    scopes.add(mir::MirSourceScope{mirScope(1), zc::none, testSpan()});
    zc::Vector<mir::MirLocalDeclaration> locals;
    locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::FunctionResult, boolean,
                                        mirScope(1), testSpan()});
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::assign(
        resultPlace(mirLocal(1), boolean),
        mir::MirRvalue::comparison(
            testCase.mirOp, mir::MirOperand::constant(rawPtr, CanonicalConstValue::null()),
            mir::MirOperand::constant(rawPtr, CanonicalConstValue::null()), boolean),
        mir::MirInitializationKind::Initialize, testSpan()));
    auto terminator = mir::MirTerminator::returnValue(
        mir::MirOperand::move(resultPlace(mirLocal(1), boolean)), testSpan());
    zc::Vector<mir::MirBasicBlock> blocks;
    blocks.add(
        mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
    mir::MirFunction function{tests::testDefinition(0),
                              mir::MirFunctionKind::Function,
                              identity::DefinitionKind::Function,
                              boolean,
                              testSpan(),
                              zc::mv(scopes),
                              zc::mv(locals),
                              zc::mv(blocks)};
    auto module = lowerMirFunction(context.semanticTypes(), zc::mv(function));
    const Function& body = module.functions()[0];
    ZC_EXPECT(hasComparison(body, testCase.lirOp));
    // Signed ordering predicates must never appear for pointer operands.
    ZC_EXPECT(!hasComparison(body, ComparisonOp::Lt));
    ZC_EXPECT(!hasComparison(body, ComparisonOp::Le));
    ZC_EXPECT(!hasComparison(body, ComparisonOp::Gt));
    ZC_EXPECT(!hasComparison(body, ComparisonOp::Ge));
  }
}

ZC_TEST("Overwrite through a mutable reference matches the dereference drop site") {
  // Before the dereference-prefix matcher, validDropSite rejected the
  // `*r = ...` overwrite and resolveDrops failed the whole module.
  const auto module = lowerSourceWithDrops(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() {} }
impl !Copy for Parcel;
fn overwrite(r: &mut Parcel, v: i32) {
  *r = Parcel { value: v };
}
fn entry() {
  mut p = Parcel { value: 1 };
  overwrite(&mut p, 2);
}
)zom"_zc);
  size_t destructorCalls = 0;
  bool hasDerefWrite = false;
  for (const auto& function : module.functions()) {
    for (const auto& block : function.blocks()) {
      if (block.terminator().kind() == TerminatorKind::Call &&
          block.terminator().calleeIndex() < module.functions().size()) {
        const auto& callee = module.functions()[block.terminator().calleeIndex()];
        if (callee.blocks().size() > 0) {
          // The synthesized deinitializer is a unit function; count unit calls
          // in the overwrite path as destructor invocations.
          if (callee.returnCarrier().kind() == ValueTypeKind::Unit) ++destructorCalls;
        }
      }
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::StoreField) hasDerefWrite = true;
      }
    }
  }
  ZC_EXPECT(destructorCalls >= 1);
  ZC_EXPECT(hasDerefWrite);
}

ZC_TEST("Overwrite a field through a mutable reference chain matches the drop prefix") {
  const auto module = lowerSourceWithDrops(R"zom(
import core::marker::{Copy};
struct Boxed { mut inner: Parcel, deinit() {} }
struct Parcel { mut value: i32, deinit() {} }
impl !Copy for Parcel;
impl !Copy for Boxed;
fn overwrite_field(r: &mut Boxed, v: i32) {
  (*r).inner = Parcel { value: v };
}
)zom"_zc);
  bool sawStore = false;
  for (const auto& function : module.functions()) {
    for (const auto& block : function.blocks()) {
      for (const auto& statement : block.statements()) {
        if (statement.kind() == StatementKind::StoreField) sawStore = true;
      }
    }
  }
  ZC_EXPECT(sawStore);
}

ZC_TEST("Pointer attribute and FFI reference-containment helpers classify pointer families") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto refI32 = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, i32}));
  const auto mutRefI32 = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, i32}));
  const auto rawI32 = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, i32}));
  const auto rawRawI32 = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, rawI32}));
  const auto rawToRef = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, refI32}));

  detail::ModuleLowerer lowerer(context.semanticTypes(), LoweringMetadata{}, 8);

  ZC_EXPECT(lowerer.containsReferenceType(refI32));
  ZC_EXPECT(lowerer.containsReferenceType(mutRefI32));
  ZC_EXPECT(!lowerer.containsReferenceType(rawI32));
  ZC_EXPECT(!lowerer.containsReferenceType(rawRawI32));
  // A reference hidden behind one raw pointer is still a reference boundary.
  ZC_EXPECT(lowerer.containsReferenceType(rawToRef));

  const auto refAttributes = lowerer.referenceAttributes(refI32);
  ZC_EXPECT(refAttributes.nonNull);
  ZC_EXPECT(refAttributes.alignBytes == 4);
  ZC_EXPECT(refAttributes.dereferenceableBytes == 4);
  ZC_EXPECT(lowerer.referenceAttributes(rawI32).empty());
  ZC_EXPECT(lowerer.referenceAttributes(i32).empty());

  // Compound type families are walked recursively; only an actual Reference
  // node makes the signature FFI-incompatible.
  zc::Vector<identity::SemanticTypeId> tupleWithRefElements;
  tupleWithRefElements.add(refI32);
  const auto tupleWithRef = context.internType(
      type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(tupleWithRefElements)}));
  const auto arrayWithRef =
      context.internType(type::semantic::TypeData(type::semantic::FixedArrayTypeData{refI32, 2}));
  const auto sliceWithRef =
      context.internType(type::semantic::TypeData(type::semantic::SliceTypeData{refI32}));
  zc::Vector<identity::SemanticTypeId> tuplePlainElements;
  tuplePlainElements.add(i32);
  const auto tuplePlain = context.internType(
      type::semantic::TypeData(type::semantic::TupleTypeData{zc::mv(tuplePlainElements)}));
  ZC_EXPECT(lowerer.containsReferenceType(tupleWithRef));
  ZC_EXPECT(lowerer.containsReferenceType(arrayWithRef));
  ZC_EXPECT(lowerer.containsReferenceType(sliceWithRef));
  ZC_EXPECT(!lowerer.containsReferenceType(tuplePlain));

  // A structural object field carrying a reference is rejected.
  zc::Vector<type::semantic::ObjectFieldData> objectFields;
  auto fieldName = identity::SemanticIdentifier::fromCanonical("field"_zc);
  ZC_REQUIRE(fieldName != zc::none);
  objectFields.add(type::semantic::ObjectFieldData{zc::mv(ZC_REQUIRE_NONNULL(fieldName)), refI32,
                                                   type::semantic::Mutability::Const,
                                                   type::semantic::FieldPresence::Required});
  const auto objectWithRef = context.internType(
      type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(objectFields)}));
  ZC_EXPECT(lowerer.containsReferenceType(objectWithRef));

  // Dynamic arrays recurse into their element.
  const auto dynArrayWithRef =
      context.internType(type::semantic::TypeData(type::semantic::DynamicArrayTypeData{refI32}));
  const auto dynArrayPlain =
      context.internType(type::semantic::TypeData(type::semantic::DynamicArrayTypeData{i32}));
  ZC_EXPECT(lowerer.containsReferenceType(dynArrayWithRef));
  ZC_EXPECT(!lowerer.containsReferenceType(dynArrayPlain));

  // Function pointers are C carriers, but their signatures are walked so a
  // fn(&T) cannot bypass the FFI reference boundary.
  zc::Vector<identity::SemanticTypeId> fnParams;
  fnParams.add(refI32);
  const auto fnWithRefParam = context.internType(
      type::semantic::TypeData(type::semantic::FunctionTypeData{zc::mv(fnParams), i32, zc::none}));
  ZC_EXPECT(lowerer.containsReferenceType(fnWithRefParam));

  const auto fnWithRefReturn = context.internType(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::Vector<identity::SemanticTypeId>(), refI32, zc::none}));
  ZC_EXPECT(lowerer.containsReferenceType(fnWithRefReturn));

  const auto fnWithRefRaises = context.internType(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::Vector<identity::SemanticTypeId>(), i32, refI32}));
  ZC_EXPECT(lowerer.containsReferenceType(fnWithRefRaises));

  zc::Vector<identity::SemanticTypeId> plainFnParams;
  plainFnParams.add(i32);
  const auto plainFn = context.internType(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::mv(plainFnParams), i32, zc::none}));
  ZC_EXPECT(!lowerer.containsReferenceType(plainFn));
}

ZC_TEST("ModuleLowerer::constant rejects null for reference and function carriers") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto nullPrimitive = context.internPrimitive(type::semantic::PrimitiveKind::Null);
  const auto refI32 = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, i32}));
  const auto mutRefI32 = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, i32}));
  const auto rawI32 = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, i32}));
  const auto fnI32 = context.internType(type::semantic::TypeData(
      type::semantic::FunctionTypeData{zc::Vector<identity::SemanticTypeId>(), i32, zc::none}));

  detail::ModuleLowerer lowerer(context.semanticTypes(), LoweringMetadata{}, 8);
  const auto nullValue = CanonicalConstValue::null();
  // References and function pointers are non-null carriers: fail closed.
  ZC_EXPECT(lowerer.constant(nullValue, refI32) == zc::none);
  ZC_EXPECT(lowerer.constant(nullValue, mutRefI32) == zc::none);
  ZC_EXPECT(lowerer.constant(nullValue, fnI32) == zc::none);
  // Raw pointers and the null primitive admit a null pointer constant.
  ZC_EXPECT(lowerer.constant(nullValue, rawI32) != zc::none);
  ZC_EXPECT(lowerer.constant(nullValue, nullPrimitive) != zc::none);
}

ZC_TEST("Function and linkage builders preserve return pointer attributes") {
  const auto attributes = PointerAttributes{true, 8, 16};
  zc::Vector<BasicBlock> blocks;
  blocks.add(BasicBlock(lirBlock(1), zc::Vector<Statement>(), Terminator::returnVoid()));
  Function function(tests::testDefinition(0), zc::str("zom_f4_attr_preserve"), ValueType::unit(),
                    zc::Vector<Local>(), zc::Vector<Local>(), zc::mv(blocks), attributes);
  const auto linked = zc::mv(function).withLinkage(FunctionLinkage::Internal);
  ZC_EXPECT(linked.returnPointerAttributes() == attributes);

  // withInstance needs a valid instance identity; verify the move-preservation
  // path via withLinkage on an instance-bearing function as well.
  zc::Vector<BasicBlock> blocks2;
  blocks2.add(BasicBlock(lirBlock(1), zc::Vector<Statement>(), Terminator::returnVoid()));
  Function function2(tests::testDefinition(1), zc::str("zom_f4_attr_instance"), ValueType::unit(),
                     zc::Vector<Local>(), zc::Vector<Local>(), zc::mv(blocks2), attributes);
  auto withInstance = zc::mv(function2).withInstance(ir::InstanceId{}, zc::heapArray<uint8_t>(0));
  ZC_EXPECT(withInstance.returnPointerAttributes() == attributes);
  const auto linked2 = zc::mv(withInstance).withLinkage(FunctionLinkage::Internal);
  ZC_EXPECT(linked2.returnPointerAttributes() == attributes);
}

ZC_TEST("Lowering rejects a Dereference projection whose endpoint type mismatches") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto i64 = context.internPrimitive(type::semantic::PrimitiveKind::I64);
  const auto rawI32 = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, i32}));

  // The projection claims the pointee is i64 while the pointer pointee is i32.
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::dereference(rawI32, i64));
  auto derefPlace = mir::MirPlace(mirLocal(1), rawI32, zc::mv(projections), i64);

  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::none, testSpan()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, rawI32,
                                      mirScope(1), testSpan()});
  auto terminator =
      mir::MirTerminator::returnValue(mir::MirOperand::move(zc::mv(derefPlace)), testSpan());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::Vector<mir::MirStatement>(),
                                zc::mv(terminator)});
  mir::MirFunction function{tests::testDefinition(0),
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            i64,
                            testSpan(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  zc::Vector<mir::MirFunction> functions;
  functions.add(zc::mv(function));
  auto result = MirToLirLowering::lowerModule(functions.asPtr(), context.semanticTypes(), zc::none);
  ZC_EXPECT(result.is<UnsupportedFeature>() || result.is<InvalidMir>());
}

ZC_TEST("Lowering rejects a PointerCast whose recorded kind disagrees with the matrix") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto refI32 = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, i32}));
  const auto rawConstI32 = context.internType(type::semantic::TypeData(
      type::semantic::RawPointerTypeData{type::semantic::Mutability::Const, i32}));

  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{mirScope(1), zc::none, testSpan()});
  zc::Vector<mir::MirLocalDeclaration> locals;
  locals.add(mir::MirLocalDeclaration{mirLocal(1), mir::MirLocalKind::Parameter, refI32,
                                      mirScope(1), testSpan()});
  locals.add(mir::MirLocalDeclaration{mirLocal(2), mir::MirLocalKind::FunctionResult, rawConstI32,
                                      mirScope(1), testSpan()});

  zc::Vector<mir::MirProjection> noProjections;
  auto sourcePlace = mir::MirPlace(mirLocal(1), refI32, zc::mv(noProjections), refI32);
  zc::Vector<mir::MirStatement> statements;
  // The verified matrix classifies &i32 -> *const i32 as ReferenceToRawConst;
  // recording RawMutToConst must fail the strict cast validation.
  statements.add(mir::MirStatement::assign(
      resultPlace(mirLocal(2), rawConstI32),
      mir::MirRvalue::pointerCast(mir::MirOperand::move(zc::mv(sourcePlace)), refI32, rawConstI32,
                                  checker::checked::CastKind::RawMutToConst),
      mir::MirInitializationKind::Initialize, testSpan()));
  auto terminator = mir::MirTerminator::returnValue(
      mir::MirOperand::move(resultPlace(mirLocal(2), rawConstI32)), testSpan());
  zc::Vector<mir::MirBasicBlock> blocks;
  blocks.add(mir::MirBasicBlock{mirBlock(1), mirScope(1), zc::mv(statements), zc::mv(terminator)});
  mir::MirFunction function{tests::testDefinition(0),
                            mir::MirFunctionKind::Function,
                            identity::DefinitionKind::Function,
                            rawConstI32,
                            testSpan(),
                            zc::mv(scopes),
                            zc::mv(locals),
                            zc::mv(blocks)};

  zc::Vector<mir::MirFunction> functions;
  functions.add(zc::mv(function));
  auto result = MirToLirLowering::lowerModule(functions.asPtr(), context.semanticTypes(), zc::none);
  ZC_EXPECT(result.is<UnsupportedFeature>() || result.is<InvalidMir>());
}

ZC_TEST("Reference-chain unwrap handles nested dyn references") {
  tests::TestSemanticTypeContext context;
  const auto interfaceDef = context.declareType("Drawable"_zc, identity::DefinitionKind::Interface);
  const auto existential =
      context.internType(type::semantic::TypeData(type::semantic::ExistentialTypeData{
          type::semantic::ExistentialInterfaceData{interfaceDef, {}}, {}, {}, {}}));
  const auto refDyn = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, existential}));
  const auto refRefDyn = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, refDyn}));
  const auto refRefMutDyn = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, refRefDyn}));
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);

  detail::ModuleLowerer lowerer(context.semanticTypes(), LoweringMetadata{}, 8);
  // One, two, and three reference layers all terminate at the existential.
  ZC_EXPECT(lowerer.unwrapReferenceChain(refDyn) == existential);
  ZC_EXPECT(lowerer.unwrapReferenceChain(refRefDyn) == existential);
  ZC_EXPECT(lowerer.unwrapReferenceChain(refRefMutDyn) == existential);
  // A non-reference type is its own terminal.
  ZC_EXPECT(lowerer.unwrapReferenceChain(i32) == i32);
  ZC_EXPECT(lowerer.unwrapReferenceChain(existential) == existential);
}

}  // namespace
}  // namespace zomlang::compiler::lir
