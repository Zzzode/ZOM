// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Phase F3 aggregate and fat-pointer lowering: slice carriers and checked
// indexing, subslice projection, zero-sized and aggregate existential erasure,
// alias-safe aggregate construction, and multi-variant enum constants.

#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/mir-to-lir-internal.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-set.h"
#include "compiler/ownership/overlay/drop-elaborated-mir.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::lir {
namespace {

namespace semantic = type::semantic;
using checker::signature::CanonicalConstValue;
using identity::SemanticTypeId;

constexpr ir::CompactSpan kSpan{ir::SourceFileId::ModuleSource, 1, 7};

mir::MirLocalId mirLocal(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(ordinal));
}

mir::MirBlockId mirBlock(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(mir::MirBlockId::fromOrdinal(ordinal));
}

mir::MirSourceScopeId mirScope() {
  return ZC_REQUIRE_NONNULL(mir::MirSourceScopeId::fromOrdinal(1));
}

mir::MirPlace place(uint32_t ordinal, SemanticTypeId type) {
  return mir::MirPlace(mirLocal(ordinal), type, {}, type);
}

mir::MirPlace projectedPlace(uint32_t ordinal, SemanticTypeId rootType,
                             zc::Vector<mir::MirProjection>&& projections,
                             SemanticTypeId resultType) {
  return mir::MirPlace(mirLocal(ordinal), rootType, zc::mv(projections), resultType);
}

CanonicalConstValue canonicalInteger(uint64_t value) {
  uint8_t bytes[8];
  size_t count = 0;
  do {
    bytes[7 - count] = static_cast<uint8_t>(value & 0xffU);
    value >>= 8;
    ++count;
  } while (value != 0);
  auto magnitude = zc::heapArray<uint8_t>(count);
  for (size_t index = 0; index < count; ++index) { magnitude[index] = bytes[8 - count + index]; }
  return CanonicalConstValue::integer(
      {checker::signature::IntegerSign::NonNegative, zc::mv(magnitude)});
}

mir::MirOperand integerUse(SemanticTypeId type, uint64_t magnitude) {
  return mir::MirOperand::constant(type, canonicalInteger(magnitude));
}

mir::MirFunction mirFunction(uint32_t owner, SemanticTypeId result,
                             mir::MirFunctionKind kind = mir::MirFunctionKind::Function) {
  zc::Vector<mir::MirSourceScope> scopes;
  scopes.add(mir::MirSourceScope{mirScope(), zc::none, kSpan});
  return {tests::testDefinition(owner),
          kind,
          identity::DefinitionKind::Function,
          result,
          kSpan,
          zc::mv(scopes),
          {},
          {}};
}

void declareLocal(mir::MirFunction& function, SemanticTypeId type,
                  mir::MirLocalKind kind = mir::MirLocalKind::Temporary) {
  function.locals.add(mir::MirLocalDeclaration{
      mirLocal(static_cast<uint32_t>(function.locals.size() + 1)), kind, type, mirScope(), kSpan});
}

void appendBlock(mir::MirFunction& function, mir::MirTerminator&& terminator,
                 zc::Vector<mir::MirStatement>&& statements = {}) {
  function.blocks.add(
      mir::MirBasicBlock{mirBlock(static_cast<uint32_t>(function.blocks.size() + 1)), mirScope(),
                         zc::mv(statements), zc::mv(terminator)});
}

mir::MirStatement initialize(uint32_t local, SemanticTypeId type, mir::MirRvalue&& value) {
  return mir::MirStatement::assign(place(local, type), zc::mv(value),
                                   mir::MirInitializationKind::Initialize, kSpan);
}

mir::MirStatement initializePlace(mir::MirPlace destination, mir::MirRvalue&& value) {
  return mir::MirStatement::assign(zc::mv(destination), zc::mv(value),
                                   mir::MirInitializationKind::Initialize, kSpan);
}

LoweringResult lowerBodies(const tests::TestSemanticTypeContext& context,
                           zc::ArrayPtr<const mir::MirFunction> bodies) {
  return MirToLirLowering::lowerModule(bodies, context.semanticTypes(), zc::none);
}

Module lowerVerified(const tests::TestSemanticTypeContext& context,
                     zc::ArrayPtr<const mir::MirFunction> bodies) {
  auto result = lowerBodies(context, bodies);
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

Module lowerSource(const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  zc::Vector<InstanceBody> instances;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      instances.add(InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  auto result = MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, instances.asPtr(),
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

mir::MirFunction copyMirFunction(const mir::MirFunction& body) {
  zc::Vector<mir::MirSourceScope> scopes;
  for (const auto& scope : body.sourceScopes) { scopes.add(scope); }
  zc::Vector<mir::MirLocalDeclaration> locals;
  for (const auto& local : body.locals) { locals.add(local); }
  zc::Vector<mir::MirBasicBlock> blocks;
  for (const auto& block : body.blocks) {
    zc::Vector<mir::MirStatement> statements;
    for (const auto& item : block.statements) { statements.add(item.clone()); }
    blocks.add(mir::MirBasicBlock{block.id, block.sourceScope, zc::mv(statements),
                                  block.terminator.clone()});
  }
  return {body.owner,      body.kind,       body.sourceDefinitionKind,
          body.resultType, body.sourceSpan, zc::mv(scopes),
          zc::mv(locals),  zc::mv(blocks)};
}

const mir::MirFunction& sourceMirFunction(const mir::MirPipelineFixture& fixture,
                                          zc::StringPtr name) {
  const auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  for (const auto& body : fixture.builtMir().functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(body.owner)) {
      if (definition.record().name() == name) { return body; }
    }
  }
  ZC_FAIL_REQUIRE("missing MIR function", name);
}

Module lowerSourceBodies(const mir::MirPipelineFixture& fixture,
                         zc::ArrayPtr<const mir::MirFunction> bodies) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  zc::Vector<InstanceBody> instances;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      instances.add(InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  auto result = MirToLirLowering::lowerModule(
      bodies, ZC_REQUIRE_NONNULL(types), zc::none, instances.asPtr(),
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

const Function& sourceFunction(const mir::MirPipelineFixture& fixture, const Module& module,
                               zc::StringPtr name) {
  const auto identities = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  for (const auto& function : module.functions()) {
    ZC_IF_SOME(definition, ZC_REQUIRE_NONNULL(identities).definition(function.owner())) {
      if (definition.record().name() == name) { return function; }
    }
  }
  ZC_FAIL_REQUIRE("missing lowered function", name);
}

const Statement* findStatement(const Function& function, StatementKind kind) {
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == kind) { return &statement; }
    }
  }
  return nullptr;
}

size_t countStatements(const Function& function, StatementKind kind) {
  size_t count = 0;
  for (const auto& block : function.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == kind) { ++count; }
    }
  }
  return count;
}

size_t countTerminators(const Function& function, TerminatorKind kind) {
  size_t count = 0;
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == kind) { ++count; }
  }
  return count;
}

const Terminator& findTerminator(const Function& function, TerminatorKind kind) {
  for (const auto& block : function.blocks()) {
    if (block.terminator().kind() == kind) { return block.terminator(); }
  }
  ZC_FAIL_REQUIRE("missing lowered terminator", function.symbolName());
}

mir::MirFunction buildSliceRead(tests::TestSemanticTypeContext& context, bool unitElement) {
  const auto element = unitElement ? context.internPrimitive(semantic::PrimitiveKind::Unit)
                                   : context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto indexType = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto sliceType = context.internType(semantic::TypeData(semantic::SliceTypeData{element}));
  const auto resultType = unitElement ? element : indexType;
  auto function = mirFunction(0, resultType);
  declareLocal(function, sliceType, mir::MirLocalKind::Parameter);
  declareLocal(function, indexType, mir::MirLocalKind::Parameter);
  declareLocal(function, resultType, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::index(mirLocal(2), sliceType, resultType));
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(3), kSpan));
  statements.add(initializePlace(
      place(3, resultType), mir::MirRvalue::use(mir::MirOperand::copy(
                                projectedPlace(1, sliceType, zc::mv(projections), resultType)))));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, resultType)), kSpan),
              zc::mv(statements));
  return function;
}

mir::MirFunction buildFixedArraySubsliceRead(tests::TestSemanticTypeContext& context,
                                             SemanticTypeId element, SemanticTypeId arrayType,
                                             SemanticTypeId sliceType, uint32_t first,
                                             uint32_t pastLast, bool readElement) {
  const auto indexType = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto resultType = readElement ? element : indexType;
  auto function = mirFunction(0, resultType);
  declareLocal(function, indexType, mir::MirLocalKind::Parameter);
  declareLocal(function, arrayType);
  declareLocal(function, sliceType);
  declareLocal(function, resultType, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(2), kSpan));
  statements.add(mir::MirStatement::storageLive(mirLocal(3), kSpan));
  statements.add(mir::MirStatement::storageLive(mirLocal(4), kSpan));
  zc::Vector<mir::MirOperand> values;
  values.add(integerUse(indexType, 10));
  values.add(integerUse(indexType, 20));
  values.add(integerUse(indexType, 30));
  values.add(integerUse(indexType, 40));
  statements.add(
      initialize(2, arrayType, mir::MirRvalue::arrayAggregate(arrayType, zc::mv(values))));
  zc::Vector<mir::MirProjection> subslicePath;
  subslicePath.add(
      ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(first, pastLast, arrayType, sliceType)));
  statements.add(initialize(3, sliceType,
                            mir::MirRvalue::use(mir::MirOperand::copy(
                                projectedPlace(2, arrayType, zc::mv(subslicePath), sliceType)))));
  if (readElement) {
    zc::Vector<mir::MirProjection> indexPath;
    indexPath.add(mir::MirProjection::index(mirLocal(1), sliceType, element));
    statements.add(initialize(4, resultType,
                              mir::MirRvalue::use(mir::MirOperand::copy(
                                  projectedPlace(3, sliceType, zc::mv(indexPath), element)))));
  } else {
    statements.add(initialize(4, resultType, mir::MirRvalue::use(integerUse(resultType, 0))));
  }
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(4, resultType)), kSpan),
              zc::mv(statements));
  return function;
}

// --- Slice carriers and checked indexing ----------------------------------

ZC_TEST("Slice carriers intern two-word fat pointers and preserve zero-sized slices") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto unit = context.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto slice = context.internType(semantic::TypeData(semantic::SliceTypeData{i32}));
  const auto unitSlice = context.internType(semantic::TypeData(semantic::SliceTypeData{unit}));
  ZC_EXPECT(unitSlice != slice);
  zc::Vector<mir::MirFunction> bodies;
  bodies.add(buildSliceRead(context, false));
  bodies.add(buildSliceRead(context, true));
  auto module = lowerVerified(context, bodies.asPtr());
  ZC_REQUIRE(module.functions().size() == 2);
  for (const auto& lowered : module.functions()) {
    ZC_REQUIRE(lowered.parameters().size() == 2);
    const auto carrier = lowered.parameters()[0].carrier();
    ZC_EXPECT(carrier.kind() == ValueTypeKind::Aggregate);
    const auto fields = module.aggregateTypes().fields(carrier);
    ZC_REQUIRE(fields.size() == 2);
    ZC_EXPECT(fields[0].name == "data"_zc);
    ZC_EXPECT(fields[0].type == ValueType::pointer(0));
    ZC_EXPECT(fields[1].name == "length"_zc);
    ZC_EXPECT(fields[1].type == ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64)));
  }
}

ZC_TEST("Slice indexing emits a dynamic unsigned bounds check and checked element load") {
  tests::TestSemanticTypeContext context;
  const auto read = buildSliceRead(context, false);
  const auto module = lowerVerified(context, zc::arrayPtr(&read, 1));
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& lowered = module.functions()[0];
  const auto bounds = findStatement(lowered, StatementKind::BoundsCheck);
  ZC_REQUIRE(bounds != nullptr);
  ZC_EXPECT(bounds->comparisonOp() == ComparisonOp::ULt);
  ZC_EXPECT(bounds->destinationOrdinal() == 0);
  ZC_REQUIRE(!bounds->left().isConstant());
  ZC_REQUIRE(!bounds->right().isConstant());
  ZC_EXPECT(bounds->left().localOrdinal() == lowered.parameters()[1].ordinal());
  const auto offset = findStatement(lowered, StatementKind::OffsetAddress);
  ZC_REQUIRE(offset != nullptr);
  ZC_EXPECT(offset->fieldOffsetBytes() == 4);
  ZC_EXPECT(offset->addressIndexUpperBound() == 0);
  ZC_EXPECT(countStatements(lowered, StatementKind::LoadField) >= 3);
}

ZC_TEST("Slice of a nested aggregate loads the field through the indexed address") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto indexType = context.internPrimitive(PrimitiveKind::I32);
  zc::Vector<SemanticTypeId> elements;
  elements.add(i32);
  elements.add(i32);
  const auto tuple = context.internType(TypeData(TupleTypeData{zc::mv(elements)}));
  const auto slice = context.internType(TypeData(SliceTypeData{tuple}));
  auto function = mirFunction(0, i32);
  declareLocal(function, slice, mir::MirLocalKind::Parameter);
  declareLocal(function, indexType, mir::MirLocalKind::Parameter);
  declareLocal(function, i32, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::index(mirLocal(2), slice, tuple));
  projections.add(mir::MirProjection::positionalField(1, tuple, i32));
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(3), kSpan));
  statements.add(
      initializePlace(place(3, i32), mir::MirRvalue::use(mir::MirOperand::copy(
                                         projectedPlace(1, slice, zc::mv(projections), i32)))));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, zc::arrayPtr(&function, 1));
  const auto& lowered = module.functions()[0];
  const auto offset = findStatement(lowered, StatementKind::OffsetAddress);
  ZC_REQUIRE(offset != nullptr);
  ZC_EXPECT(offset->fieldOffsetBytes() == 8);
  const Statement* fieldLoad = nullptr;
  for (const auto& block : lowered.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::LoadField && statement.fieldOffsetBytes() == 4) {
        fieldLoad = &statement;
        break;
      }
    }
    if (fieldLoad != nullptr) break;
  }
  ZC_REQUIRE(fieldLoad != nullptr);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("Zero-sized slice indexing performs the dynamic bound check before returning unit") {
  tests::TestSemanticTypeContext context;
  const auto read = buildSliceRead(context, true);
  const auto module = lowerVerified(context, zc::arrayPtr(&read, 1));
  const auto& lowered = module.functions()[0];
  ZC_REQUIRE(countStatements(lowered, StatementKind::BoundsCheck) == 1);
  ZC_EXPECT(countStatements(lowered, StatementKind::OffsetAddress) == 0);
  const auto bounds = findStatement(lowered, StatementKind::BoundsCheck);
  ZC_REQUIRE(bounds != nullptr);
  ZC_EXPECT(bounds->comparisonOp() == ComparisonOp::ULt);
}

// --- Subslice lowering -----------------------------------------------------

ZC_TEST("Fixed-array subslice validates constant bounds and builds a two-word slice value") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto array = context.internType(semantic::TypeData(semantic::FixedArrayTypeData{i32, 4}));
  const auto slice = context.internType(semantic::TypeData(semantic::SliceTypeData{i32}));
  const auto function = buildFixedArraySubsliceRead(context, i32, array, slice, 1, 3, true);
  const auto module = lowerVerified(context, zc::arrayPtr(&function, 1));
  const auto& lowered = module.functions()[0];
  // The fixed-array subslice bound is proven at lowering time; only the
  // dynamic element index emits a BoundsCheck.
  ZC_EXPECT(countStatements(lowered, StatementKind::BoundsCheck) == 1);
  const auto bounds = findStatement(lowered, StatementKind::BoundsCheck);
  ZC_REQUIRE(bounds != nullptr);
  ZC_EXPECT(bounds->comparisonOp() == ComparisonOp::ULt);
  const auto& result = findTerminator(lowered, TerminatorKind::ReturnLocal);
  ZC_EXPECT(result.returnLocalOrdinal() != 0);
  size_t insertedLengths = 0;
  for (const auto& block : lowered.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() != StatementKind::InsertField || statement.fieldIndex() != 1) {
        continue;
      }
      if (!statement.storedValue().isConstant() ||
          statement.storedValue().constantValue().bits() != 2) {
        continue;
      }
      ++insertedLengths;
    }
  }
  ZC_EXPECT(insertedLengths == 1);
}

ZC_TEST("Subslice of a slice emits an inclusive bound check and preserves an empty range") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto slice = context.internType(semantic::TypeData(semantic::SliceTypeData{i32}));
  const auto build = [&](uint32_t owner, uint32_t first, uint32_t pastLast) {
    auto function = mirFunction(owner, i32);
    declareLocal(function, slice, mir::MirLocalKind::Parameter);
    declareLocal(function, i32, mir::MirLocalKind::Parameter);
    declareLocal(function, i32, mir::MirLocalKind::FunctionResult);
    zc::Vector<mir::MirProjection> projections;
    projections.add(
        ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(first, pastLast, slice, slice)));
    projections.add(mir::MirProjection::index(mirLocal(2), slice, i32));
    zc::Vector<mir::MirStatement> statements;
    statements.add(mir::MirStatement::storageLive(mirLocal(3), kSpan));
    statements.add(
        initializePlace(place(3, i32), mir::MirRvalue::use(mir::MirOperand::copy(
                                           projectedPlace(1, slice, zc::mv(projections), i32)))));
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kSpan),
                zc::mv(statements));
    return function;
  };
  auto first = build(0, 1, 3);
  const auto module = lowerVerified(context, zc::arrayPtr(&first, 1));
  const auto& lowered = module.functions()[0];
  ZC_EXPECT(countStatements(lowered, StatementKind::BoundsCheck) == 2);
  size_t inclusive = 0;
  for (const auto& block : lowered.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::BoundsCheck &&
          statement.comparisonOp() == ComparisonOp::ULe) {
        ++inclusive;
      }
    }
  }
  ZC_EXPECT(inclusive == 1);

  // Two functions assembled in one module so the empty-range length remains
  // visible alongside a non-empty subslice.
  tests::TestSemanticTypeContext combined;
  const auto combinedI32 = combined.internPrimitive(semantic::PrimitiveKind::I32);
  const auto combinedSlice =
      combined.internType(semantic::TypeData(semantic::SliceTypeData{combinedI32}));
  auto empty = mirFunction(2, combinedI32);
  declareLocal(empty, combinedSlice, mir::MirLocalKind::Parameter);
  declareLocal(empty, combinedI32, mir::MirLocalKind::Parameter);
  declareLocal(empty, combinedI32, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirProjection> emptyPath;
  emptyPath.add(
      ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(2, 2, combinedSlice, combinedSlice)));
  emptyPath.add(mir::MirProjection::index(mirLocal(2), combinedSlice, combinedI32));
  zc::Vector<mir::MirStatement> emptyStatements;
  emptyStatements.add(initializePlace(place(3, combinedI32),
                                      mir::MirRvalue::use(mir::MirOperand::copy(projectedPlace(
                                          1, combinedSlice, zc::mv(emptyPath), combinedI32)))));
  appendBlock(empty,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, combinedI32)), kSpan),
              zc::mv(emptyStatements));
  const auto emptyModule = lowerVerified(combined, zc::arrayPtr(&empty, 1));
  bool foundZeroLength = false;
  for (const auto& block : emptyModule.functions()[0].blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::InsertField && statement.fieldIndex() == 1 &&
          statement.storedValue().isConstant() &&
          statement.storedValue().constantValue().bits() == 0) {
        foundZeroLength = true;
      }
    }
  }
  ZC_EXPECT(foundZeroLength);
}

ZC_TEST("Chained subslices and zero-sized fixed-array slices lower without extra stores") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto slice = context.internType(semantic::TypeData(semantic::SliceTypeData{i32}));
  auto chained = mirFunction(0, i32);
  declareLocal(chained, slice, mir::MirLocalKind::Parameter);
  declareLocal(chained, i32, mir::MirLocalKind::Parameter);
  declareLocal(chained, i32, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirProjection> path;
  path.add(ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(1, 4, slice, slice)));
  path.add(ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(0, 2, slice, slice)));
  path.add(mir::MirProjection::index(mirLocal(2), slice, i32));
  zc::Vector<mir::MirStatement> statements;
  statements.add(initializePlace(place(3, i32), mir::MirRvalue::use(mir::MirOperand::copy(
                                                    projectedPlace(1, slice, zc::mv(path), i32)))));
  appendBlock(chained, mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kSpan),
              zc::mv(statements));
  const auto chainedModule = lowerVerified(context, zc::arrayPtr(&chained, 1));
  ZC_EXPECT(countStatements(chainedModule.functions()[0], StatementKind::BoundsCheck) == 3);

  tests::TestSemanticTypeContext zstContext;
  const auto zstUnit = zstContext.internPrimitive(semantic::PrimitiveKind::Unit);
  const auto arrayType =
      zstContext.internType(semantic::TypeData(semantic::FixedArrayTypeData{zstUnit, 3}));
  const auto unitSlice =
      zstContext.internType(semantic::TypeData(semantic::SliceTypeData{zstUnit}));
  auto zst = mirFunction(1, unitSlice);
  declareLocal(zst, arrayType);
  declareLocal(zst, unitSlice, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirStatement> zstStatements;
  zc::Vector<mir::MirOperand> elements;
  elements.add(mir::MirOperand::constant(zstUnit, CanonicalConstValue::unit()));
  elements.add(mir::MirOperand::constant(zstUnit, CanonicalConstValue::unit()));
  elements.add(mir::MirOperand::constant(zstUnit, CanonicalConstValue::unit()));
  zstStatements.add(
      initialize(1, arrayType, mir::MirRvalue::arrayAggregate(arrayType, zc::mv(elements))));
  zc::Vector<mir::MirProjection> zstPath;
  zstPath.add(ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(1, 2, arrayType, unitSlice)));
  zstStatements.add(initialize(2, unitSlice,
                               mir::MirRvalue::use(mir::MirOperand::copy(
                                   projectedPlace(1, arrayType, zc::mv(zstPath), unitSlice)))));
  appendBlock(zst,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, unitSlice)), kSpan),
              zc::mv(zstStatements));
  const auto zstModule = lowerVerified(zstContext, zc::arrayPtr(&zst, 1));
  bool foundSliceLength = false;
  for (const auto& block : zstModule.functions()[0].blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::InsertField && statement.fieldIndex() == 1 &&
          statement.storedValue().isConstant() &&
          statement.storedValue().constantValue().bits() == 1) {
        foundSliceLength = true;
      }
    }
  }
  ZC_EXPECT(foundSliceLength);
}

ZC_TEST("Invalid subslice bounds, unsupported projections, and slice lvalues fail closed") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(semantic::PrimitiveKind::I32);
  const auto array = context.internType(semantic::TypeData(semantic::FixedArrayTypeData{i32, 3}));
  const auto slice = context.internType(semantic::TypeData(semantic::SliceTypeData{i32}));
  {
    auto function = buildFixedArraySubsliceRead(context, i32, array, slice, 0, 4, false);
    const auto result = lowerBodies(context, zc::arrayPtr(&function, 1));
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    auto function = mirFunction(1, i32);
    declareLocal(function, i32, mir::MirLocalKind::Parameter);
    declareLocal(function, i32, mir::MirLocalKind::FunctionResult);
    zc::Vector<mir::MirStatement> statements;
    statements.add(initializePlace(
        place(2, i32), mir::MirRvalue::use(mir::MirOperand::constant(i32, canonicalInteger(0)))));
    appendBlock(function,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(2, i32)), kSpan),
                zc::mv(statements));
    ZC_EXPECT(lowerBodies(context, zc::arrayPtr(&function, 1)).is<Module>());
    auto writeFunction = mirFunction(2, i32);
    declareLocal(writeFunction, i32, mir::MirLocalKind::Parameter);
    declareLocal(writeFunction, array);
    declareLocal(writeFunction, slice);
    declareLocal(writeFunction, i32, mir::MirLocalKind::FunctionResult);
    zc::Vector<mir::MirStatement> writeStatements;
    zc::Vector<mir::MirProjection> writePath;
    writePath.add(ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(0, 1, array, slice)));
    writeStatements.add(
        initializePlace(projectedPlace(2, array, zc::mv(writePath), slice),
                        mir::MirRvalue::use(mir::MirOperand::copy(place(3, slice)))));
    appendBlock(writeFunction,
                mir::MirTerminator::returnValue(mir::MirOperand::move(place(4, i32)), kSpan),
                zc::mv(writeStatements));
    const auto result = lowerBodies(context, zc::arrayPtr(&writeFunction, 1));
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
  {
    const auto dynamicArray =
        context.internType(semantic::TypeData(semantic::DynamicArrayTypeData{i32}));
    auto function = mirFunction(3, i32);
    declareLocal(function, dynamicArray, mir::MirLocalKind::Parameter);
    appendBlock(function, mir::MirTerminator::returnValue(
                              mir::MirOperand::constant(i32, canonicalInteger(0)), kSpan));
    const auto result = lowerBodies(context, zc::arrayPtr(&function, 1));
    ZC_EXPECT(result.is<UnsupportedFeature>());
  }
}

// --- BoundsCheck and null pointer LIR algebra ------------------------------

ZC_TEST("LIR BoundsCheck verifies integer operands and rejects malformed checks") {
  const auto i64 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64));
  const auto pointer = ValueType::pointer(0);
  auto valid = [&]() {
    zc::Vector<Local> parameters;
    parameters.add(Local(1, i64));
    parameters.add(Local(2, i64));
    zc::Vector<Statement> statements;
    statements.add(Statement::boundsCheck(Operand::localUse(1), Operand::localUse(2), false));
    statements.add(Statement::boundsCheck(Operand::localUse(1), Operand::localUse(2), true));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(1)), zc::mv(statements),
                          Terminator::returnLocal(1)));
    zc::Vector<Function> functions;
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.bounds"), i64,
                           zc::mv(parameters), {}, zc::mv(blocks)));
    return Module(zc::mv(functions));
  };
  auto module = valid();
  const auto& checks = module.functions()[0].blocks()[0].statements();
  ZC_REQUIRE(checks.size() == 2);
  ZC_EXPECT(checks[0].kind() == StatementKind::BoundsCheck);
  ZC_EXPECT(checks[0].destinationOrdinal() == 0);
  ZC_EXPECT(checks[0].comparisonOp() == ComparisonOp::ULt);
  ZC_EXPECT(checks[1].comparisonOp() == ComparisonOp::ULe);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);

  const auto expectFault = [&](Statement&& check, ValueType parameterType) {
    zc::Vector<Local> parameters;
    parameters.add(Local(1, parameterType));
    zc::Vector<Local> locals;
    locals.add(Local(2, i64));
    zc::Vector<Statement> statements;
    statements.add(zc::mv(check));
    zc::Vector<BasicBlock> blocks;
    blocks.add(BasicBlock(ZC_REQUIRE_NONNULL(LirBlockId::fromOrdinal(1)), zc::mv(statements),
                          Terminator::returnLocal(2)));
    zc::Vector<Function> functions;
    functions.add(Function(tests::testDefinition(0), zc::heapString("zom.bad_bounds"), i64,
                           zc::mv(parameters), zc::mv(locals), zc::mv(blocks)));
    const auto finding = LirStructuralVerifier::verify(Module(zc::mv(functions)));
    ZC_REQUIRE(finding != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(finding).fault == LirVerificationFaultKind::CarrierMismatch);
  };
  expectFault(Statement::boundsCheck(Operand::localUse(1), Operand::localUse(2)),
              ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64)));
  expectFault(Statement::boundsCheck(Operand::localUse(1), Operand::localUse(2)),
              ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit1)));
  expectFault(Statement::boundsCheck(Operand::localUse(1), Operand::localUse(1)), pointer);
  auto nullPointer = NullPointerConstant::from(pointer);
  ZC_REQUIRE(nullPointer != zc::none);
  expectFault(
      Statement::boundsCheck(Operand::constant(ZC_REQUIRE_NONNULL(nullPointer)),
                             Operand::constant(ZC_REQUIRE_NONNULL(IntegerConstant::from(i64, 1)))),
      i64);
}

ZC_TEST("Null pointer constants round-trip through operands and aggregate constants") {
  const auto pointer = ValueType::pointer(0);
  auto nullPointer = NullPointerConstant::from(pointer);
  ZC_REQUIRE(nullPointer != zc::none);
  const auto otherSpace = NullPointerConstant::from(ValueType::pointer(1));
  ZC_EXPECT(otherSpace == zc::none);
  const auto notPointer =
      NullPointerConstant::from(ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64)));
  ZC_EXPECT(notPointer == zc::none);

  auto operand = Operand::constant(ZC_REQUIRE_NONNULL(nullPointer));
  ZC_EXPECT(operand.isConstant());
  ZC_EXPECT(operand.isNullPointerConstant());
  ZC_EXPECT(operand.constantCarrier() == pointer);
  auto cloned = operand.clone();
  ZC_EXPECT(cloned.isNullPointerConstant());

  AggregateTypeTable types;
  const auto i32 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32));
  zc::Vector<AggregateField> layout;
  layout.add(AggregateField(zc::heapString("value"), i32));
  layout.add(AggregateField(zc::heapString("pointer"), pointer));
  auto aggregate = types.intern(zc::mv(layout));
  ZC_REQUIRE(aggregate != zc::none);
  zc::Vector<Operand> fields;
  fields.add(Operand::constant(ZC_REQUIRE_NONNULL(IntegerConstant::from(i32, 7))));
  fields.add(zc::mv(operand));
  auto constant = AggregateConstant::from(types, ZC_REQUIRE_NONNULL(aggregate), zc::mv(fields));
  ZC_REQUIRE(constant != zc::none);
  ZC_REQUIRE(ZC_ASSERT_NONNULL(constant).fields().size() == 2);
  ZC_EXPECT(ZC_ASSERT_NONNULL(constant).fields()[1].isNullPointerConstant());
  ZC_EXPECT(AggregateConstant::from(types, ZC_REQUIRE_NONNULL(aggregate), {}) == zc::none);
}

// --- Source-level aggregate and existential flows --------------------------

ZC_TEST("Struct and enum values flow by value with alias-safe construction") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Point { x: i32, y: i32 }
struct Inner { value: i32, flag: bool }
struct Outer { inner: Inner, point: Point }
enum Mixed { Number(i32), Fraction(f64), Pair(str, i16), Nothing }
fn swap_rebuild(p: Point) -> Point {
  mut s: Point = p;
  s = Point { x: s.y, y: s.x };
  return s;
}
fn make_outer() -> Outer {
  let p = Point { x: 3, y: 4 };
  let i = Inner { value: 7, flag: true };
  return Outer { inner: i, point: p };
}
fn pass_outer(value: Outer) -> Outer { return value; }
fn classify(value: Mixed) -> i32 {
  return match (value) {
    when Mixed::Number(number) => number;
    when Mixed::Fraction(_) => 2;
    when Mixed::Pair(_, _) => 3;
    when Mixed::Nothing => 4;
  };
}
fn choose(flag: bool) -> Outer {
  let a = Outer { inner: Inner { value: 1, flag: true }, point: Point { x: 1, y: 2 } };
  let b = Outer { inner: Inner { value: 2, flag: false }, point: Point { x: 3, y: 4 } };
  if (flag) { return a; } else { return b; }
}
fn loop_sum(count: i32) -> i32 {
  mut total: i32 = 0;
  mut index: i32 = 0;
  while (index < count) {
    let point = Point { x: index, y: 1 };
    total = total + point.x;
    index = index + 1;
  }
  return total;
}
fn entry() -> i32 {
  let swapped = swap_rebuild(Point { x: 5, y: 9 });
  let outer = pass_outer(make_outer());
  let inner = outer.inner;
  let kind = classify(Mixed::Pair("hi", 3));
  let chosen = choose(true);
  let chosen_point = chosen.point;
  let looped = loop_sum(3);
  return swapped.x + inner.value + kind + chosen_point.x + looped;
}
)zom"_zc);
  const auto module = lowerSource(fixture);
  const auto& rebuild = sourceFunction(fixture, module, "swap_rebuild"_zc);
  const auto* zero = findStatement(rebuild, StatementKind::ZeroInitialize);
  ZC_REQUIRE(zero != nullptr);
  ZC_EXPECT(zero->destinationOrdinal() != rebuild.parameters()[0].ordinal());
  const auto* assign = static_cast<const Statement*>(nullptr);
  for (const auto& block : rebuild.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::Assign && !statement.value().isConstant() &&
          statement.value().localOrdinal() == zero->destinationOrdinal() &&
          statement.destinationOrdinal() != zero->destinationOrdinal()) {
        assign = &statement;
      }
    }
  }
  ZC_REQUIRE(assign != nullptr);
  ZC_EXPECT(assign->value().localOrdinal() != assign->destinationOrdinal());
  ZC_EXPECT(assign->value().localOrdinal() == zero->destinationOrdinal());
  const auto& makeOuter = sourceFunction(fixture, module, "make_outer"_zc);
  ZC_EXPECT(countStatements(makeOuter, StatementKind::InsertField) != 0);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

ZC_TEST("Zero-sized, nested, enum, and implicit-dyn arguments lower concrete erasure") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
interface Sink<T> { fn accept(this, value: dyn Drawable) -> i32; }
interface Transformer<T> { fn transform(this, p: Point) -> Outer; }
struct Point { x: i32, y: i32 }
struct Empty {}
struct Inner { value: i32 }
struct Outer { inner: Inner, marker: () }
enum Mixed { Number(i32), Fraction(f64), Pair(str, i16), Nothing }
impl Drawable for Empty { fn draw(this) -> i32 { return 1; } }
impl Drawable for Inner { fn draw(this) -> i32 { return this.value; } }
impl Drawable for Outer { fn draw(this) -> i32 { let inner = this.inner; return inner.value; } }
impl Drawable for Mixed { fn draw(this) -> i32 { return 5; } }
impl Sink<i32> for Outer { fn accept(this, value: dyn Drawable) -> i32 { return value.draw(); } }
impl Transformer<i32> for Outer {
  fn transform(this, p: Point) -> Outer {
    return Outer { inner: Inner { value: p.x + p.y }, marker: () };
  }
}
fn make_empty() -> dyn Drawable { return Empty {}; }
fn make_outer() -> dyn Drawable { return Outer { inner: Inner { value: 6 }, marker: () }; }
fn make_mixed() -> dyn Drawable { return Mixed::Number(7); }
fn make_paired() -> dyn Drawable { return Mixed::Pair("hi", 4); }
fn make_fraction() -> dyn Drawable { return Mixed::Fraction(1.5); }
fn make_nothing() -> dyn Drawable { return Mixed::Nothing; }
fn local_empty() -> i32 { let value: dyn Drawable = Empty {}; return value.draw(); }
fn local_outer() -> i32 { let value: dyn Drawable = Outer { inner: Inner { value: 7 }, marker: () }; return value.draw(); }
fn local_mixed() -> i32 {
  let concrete = Mixed::Fraction(1.5);
  let value: dyn Drawable = concrete;
  return value.draw();
}
fn sink_dyn() -> i32 {
  let concrete = Outer { inner: Inner { value: 3 }, marker: () };
  let sink: dyn Sink<i32> = concrete;
  let value: dyn Drawable = Empty {};
  return sink.accept(value);
}
fn transform_dyn() -> Outer {
  let concrete = Outer { inner: Inner { value: 2 }, marker: () };
  let transformer: dyn Transformer<i32> = concrete;
  return transformer.transform(Point { x: 5, y: 6 });
}
fn entry() -> i32 {
  let empty_erased = make_empty();
  let a = empty_erased.draw();
  let outer_erased = make_outer();
  let b = outer_erased.draw();
  let mixed_erased = make_mixed();
  let c = mixed_erased.draw();
  let paired_erased = make_paired();
  let paired_value = paired_erased.draw();
  let d = local_empty();
  let e = local_outer();
  let f = local_mixed();
  let g = sink_dyn();
  let transformed = transform_dyn();
  let inner = transformed.inner;
  return a + b + c + paired_value + d + e + f + g + inner.value;
}
)zom"_zc);
  const auto module = lowerSource(fixture);
  ZC_REQUIRE(module.vtables().size() >= 2);
  ZC_REQUIRE(module.globals().size() >= 3);
  bool sawNullPointer = false;
  bool sawFloatZero = false;
  bool sawByteGlobal = false;
  for (const auto& global : module.globals()) {
    if (!global.value().isAggregateConstant()) continue;
    const auto& aggregate = global.value().aggregateConstantValue();
    const auto fields = module.aggregateTypes().fields(aggregate.carrier());
    if (fields.size() == 1 &&
        fields[0].type == ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit8))) {
      sawByteGlobal = true;
    }
    for (const auto& field : aggregate.fields()) {
      if (field.isNullPointerConstant()) { sawNullPointer = true; }
      if (field.isFloatConstant() && field.floatConstantValue().bits() == 0) {
        sawFloatZero = true;
      }
    }
  }
  ZC_EXPECT(sawByteGlobal);
  ZC_EXPECT(sawNullPointer);
  ZC_EXPECT(sawFloatZero);
  const auto& sinkCall = sourceFunction(fixture, module, "sink_dyn"_zc);
  ZC_EXPECT(countTerminators(sinkCall, TerminatorKind::IndirectCall) == 1);
  ZC_EXPECT(countStatements(sinkCall, StatementKind::VtableAddr) >= 1);
  const auto& transformCall = sourceFunction(fixture, module, "transform_dyn"_zc);
  ZC_EXPECT(countTerminators(transformCall, TerminatorKind::IndirectCall) == 1);
  ZC_EXPECT(LirStructuralVerifier::verify(module) == zc::none);
}

// --- Fat pointers as aggregate fields and direct helper coverage ----------

ZC_TEST("Slice fields inside aggregates lower checked indexing through the carrier") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto slice = context.internType(TypeData(SliceTypeData{i32}));
  zc::Vector<SemanticTypeId> tupleElements;
  tupleElements.add(slice);
  tupleElements.add(i32);
  const auto tuple = context.internType(TypeData(TupleTypeData{zc::mv(tupleElements)}));
  auto function = mirFunction(0, i32);
  declareLocal(function, tuple, mir::MirLocalKind::Parameter);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, i32, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirProjection> projections;
  projections.add(mir::MirProjection::positionalField(0, tuple, slice));
  projections.add(mir::MirProjection::index(mirLocal(2), slice, i32));
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(3), kSpan));
  statements.add(
      initializePlace(place(3, i32), mir::MirRvalue::use(mir::MirOperand::copy(
                                         projectedPlace(1, tuple, zc::mv(projections), i32)))));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, zc::arrayPtr(&function, 1));
  const auto& lowered = module.functions()[0];
  ZC_REQUIRE(lowered.parameters().size() == 2);
  ZC_EXPECT(lowered.parameters()[0].carrier().kind() == ValueTypeKind::Aggregate);
  const auto fields = module.aggregateTypes().fields(lowered.parameters()[0].carrier());
  ZC_REQUIRE(fields.size() == 2);
  ZC_EXPECT(fields[0].type.kind() == ValueTypeKind::Aggregate);
  ZC_REQUIRE(countStatements(lowered, StatementKind::BoundsCheck) == 1);
  ZC_REQUIRE(countStatements(lowered, StatementKind::OffsetAddress) == 1);
  const auto offset = findStatement(lowered, StatementKind::OffsetAddress);
  ZC_REQUIRE(offset != nullptr);
  ZC_EXPECT(offset->fieldOffsetBytes() == 4);
}

ZC_TEST("Subslice of a slice of aggregates reads a nested field with two bound checks") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  zc::Vector<SemanticTypeId> tupleElements;
  tupleElements.add(i32);
  tupleElements.add(i32);
  const auto tuple = context.internType(TypeData(TupleTypeData{zc::mv(tupleElements)}));
  const auto slice = context.internType(TypeData(SliceTypeData{tuple}));
  auto function = mirFunction(0, i32);
  declareLocal(function, slice, mir::MirLocalKind::Parameter);
  declareLocal(function, i32, mir::MirLocalKind::Parameter);
  declareLocal(function, i32, mir::MirLocalKind::FunctionResult);
  zc::Vector<mir::MirProjection> path;
  path.add(ZC_REQUIRE_NONNULL(mir::MirProjection::subslice(1, 3, slice, slice)));
  path.add(mir::MirProjection::index(mirLocal(2), slice, tuple));
  path.add(mir::MirProjection::positionalField(1, tuple, i32));
  zc::Vector<mir::MirStatement> statements;
  statements.add(mir::MirStatement::storageLive(mirLocal(3), kSpan));
  statements.add(initializePlace(place(3, i32), mir::MirRvalue::use(mir::MirOperand::copy(
                                                    projectedPlace(1, slice, zc::mv(path), i32)))));
  appendBlock(function,
              mir::MirTerminator::returnValue(mir::MirOperand::move(place(3, i32)), kSpan),
              zc::mv(statements));
  const auto module = lowerVerified(context, zc::arrayPtr(&function, 1));
  const auto& lowered = module.functions()[0];
  ZC_REQUIRE(countStatements(lowered, StatementKind::BoundsCheck) == 2);
  size_t inclusive = 0;
  for (const auto& block : lowered.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::BoundsCheck &&
          statement.comparisonOp() == ComparisonOp::ULe) {
        ++inclusive;
      }
    }
  }
  ZC_EXPECT(inclusive == 1);
  bool sawFieldOffset = false;
  for (const auto& block : lowered.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::LoadField && statement.fieldOffsetBytes() == 4) {
        sawFieldOffset = true;
      }
    }
  }
  ZC_EXPECT(sawFieldOffset);
}

ZC_TEST(
    "Zero constants, fat-pointer traversal, and slice existential returns fail closed correctly") {
  using namespace type::semantic;
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(PrimitiveKind::I32);
  const auto unit = context.internPrimitive(PrimitiveKind::Unit);
  const auto pointer = ValueType::pointer(0);
  const auto otherSpacePointer = ValueType::pointer(1);
  const auto i64 = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit64));
  const auto f64 = ZC_REQUIRE_NONNULL(ValueType::floating(FloatFormat::Binary64));
  const auto byte = ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit8));
  detail::ModuleLowerer lowerer(context.semanticTypes(), LoweringMetadata{}, 8);

  const auto intZero = lowerer.zeroConstant(i64);
  ZC_REQUIRE(intZero != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(intZero).constantValue().bits() == 0);
  const auto floatZero = lowerer.zeroConstant(f64);
  ZC_REQUIRE(floatZero != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(floatZero).isFloatConstant());
  ZC_EXPECT(ZC_ASSERT_NONNULL(floatZero).floatConstantValue().bits() == 0);
  const auto pointerZero = lowerer.zeroConstant(pointer);
  ZC_REQUIRE(pointerZero != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(pointerZero).isNullPointerConstant());
  const auto unitZero = lowerer.zeroConstant(ValueType::unit());
  ZC_REQUIRE(unitZero != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(unitZero).constantValue().bits() == 0);
  ZC_EXPECT(lowerer.zeroConstant(otherSpacePointer) == zc::none);

  zc::Vector<lir::AggregateField> fields;
  fields.add(lir::AggregateField(zc::str("byte"), byte));
  fields.add(lir::AggregateField(zc::str("pointer"), pointer));
  const auto aggregate = ZC_REQUIRE_NONNULL(lowerer.layouts.intern(zc::mv(fields)));
  const auto aggregateZero = lowerer.zeroConstant(aggregate);
  ZC_REQUIRE(aggregateZero != zc::none);
  ZC_REQUIRE(ZC_ASSERT_NONNULL(aggregateZero).isAggregateConstant());
  ZC_EXPECT(ZC_ASSERT_NONNULL(aggregateZero)
                .aggregateConstantValue()
                .fields()[1]
                .isNullPointerConstant());

  const auto firstByte = lowerer.zeroSizedDataGlobal();
  const auto secondByte = lowerer.zeroSizedDataGlobal();
  ZC_REQUIRE(firstByte != zc::none);
  ZC_EXPECT(firstByte == secondByte);

  const auto interface = context.declareType("Drawable"_zc, identity::DefinitionKind::Interface);
  zc::Vector<ExistentialInterfaceData> additional;
  const auto existential = context.internType(TypeData(
      ExistentialTypeData{ExistentialInterfaceData{interface, {}}, zc::mv(additional), {}, {}}));
  const auto existentialSlice = context.internType(TypeData(SliceTypeData{existential}));
  const auto intSlice = context.internType(TypeData(SliceTypeData{i32}));
  ZC_EXPECT(lowerer.returnsExistential(existentialSlice));
  ZC_EXPECT(!lowerer.returnsExistential(intSlice));
  ZC_EXPECT(!lowerer.returnsExistential(i32));
  ZC_EXPECT(lowerer.containsFatPointer(existential));
  ZC_EXPECT(lowerer.containsFatPointer(intSlice));
  ZC_EXPECT(!lowerer.containsFatPointer(i32));
  const auto dynamicArray = context.internType(TypeData(DynamicArrayTypeData{i32}));
  ZC_EXPECT(lowerer.containsFatPointer(dynamicArray));
  zc::Vector<SemanticTypeId> tupleElements;
  tupleElements.add(i32);
  tupleElements.add(intSlice);
  const auto tuple = context.internType(TypeData(TupleTypeData{zc::mv(tupleElements)}));
  ZC_EXPECT(lowerer.containsFatPointer(tuple));
  const auto fixedArray = context.internType(TypeData(FixedArrayTypeData{existential, 2}));
  ZC_EXPECT(lowerer.containsFatPointer(fixedArray));
  const auto pointerToSlice =
      context.internType(TypeData(RawPointerTypeData{type::semantic::Mutability::Const, intSlice}));
  ZC_EXPECT(lowerer.containsFatPointer(pointerToSlice));
  (void)unit;
}

ZC_TEST("Dyn fat pointers travel through struct, enum, tuple, and array fields by value") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct Empty {}
struct Inner { value: i32 }
enum Maybe { Some(dyn Drawable), Nothing }
struct Holder { item: dyn Drawable, tag: i32 }
impl Drawable for Empty { fn draw(this) -> i32 { return 1; } }
impl Drawable for Inner { fn draw(this) -> i32 { return this.value; } }
fn make_holder() -> Holder { let value: dyn Drawable = Inner { value: 9 }; let h = Holder { item: value, tag: 2 }; return h; }
fn draw_dyn(value: dyn Drawable) -> i32 { return value.draw(); }
fn local_computed(seed: i32) -> i32 {
  let source = Inner { value: seed + 1 };
  let value: dyn Drawable = source;
  return draw_dyn(value);
}
fn make_inline_holder() -> Holder { return Holder { item: Inner { value: 11 }, tag: 4 }; }
fn make_inline_empty_holder() -> Holder { return Holder { item: Empty {}, tag: 5 }; }
fn use_holder(h: Holder) -> i32 { let item = h.item; return item.draw(); }
fn make_maybe() -> Maybe { let value: dyn Drawable = Inner { value: 5 }; let m = Maybe::Some(value); return m; }
fn pass_maybe(m: Maybe) -> Maybe { return m; }
fn make_nothing() -> Maybe { return Maybe::Nothing; }
fn make_tuple() -> (dyn Drawable, i32) { let value: dyn Drawable = Inner { value: 5 }; let t = (value, 3); return t; }
fn use_tuple(t: (dyn Drawable, i32)) -> i32 { let item = t.0; return item.draw(); }
fn make_array() -> [dyn Drawable; 2] { let first: dyn Drawable = Inner { value: 5 }; let second: dyn Drawable = Inner { value: 6 }; let a = [first, second]; return a; }
fn use_array(a: [dyn Drawable; 2]) -> i32 { let item = a[0]; return item.draw(); }
)zom"_zc);
  const auto module = lowerSource(fixture);
  ZC_REQUIRE(module.vtables().size() >= 1);
  const auto pointer = ValueType::pointer(0);
  const auto expectExistential = [&](ValueType carrier) {
    ZC_REQUIRE(carrier.kind() == ValueTypeKind::Aggregate);
    const auto fields = module.aggregateTypes().fields(carrier);
    ZC_REQUIRE(fields.size() == 2);
    ZC_EXPECT(fields[0].type == pointer);
    ZC_EXPECT(fields[1].type == pointer);
  };
  const auto& holder = sourceFunction(fixture, module, "make_holder"_zc);
  const auto holderFields = module.aggregateTypes().fields(holder.returnCarrier());
  ZC_REQUIRE(holderFields.size() == 2);
  expectExistential(holderFields[0].type);
  ZC_EXPECT(holderFields[1].type == ZC_REQUIRE_NONNULL(ValueType::integer(IntegerBitWidth::Bit32)));
  const auto& maybe = sourceFunction(fixture, module, "make_maybe"_zc);
  const auto maybeFields = module.aggregateTypes().fields(maybe.returnCarrier());
  ZC_REQUIRE(maybeFields.size() >= 2);
  expectExistential(maybeFields[1].type);
  const auto& tuple = sourceFunction(fixture, module, "make_tuple"_zc);
  const auto tupleFields = module.aggregateTypes().fields(tuple.returnCarrier());
  ZC_REQUIRE(tupleFields.size() == 2);
  expectExistential(tupleFields[0].type);
  const auto& array = sourceFunction(fixture, module, "make_array"_zc);
  const auto arrayFields = module.aggregateTypes().fields(array.returnCarrier());
  ZC_REQUIRE(arrayFields.size() == 2);
  expectExistential(arrayFields[0].type);
  expectExistential(arrayFields[1].type);
  for (const auto name : {"use_holder"_zc, "use_tuple"_zc, "use_array"_zc}) {
    const auto& dispatch = sourceFunction(fixture, module, name);
    ZC_EXPECT(countTerminators(dispatch, TerminatorKind::IndirectCall) == 1);
  }
  for (const auto name : {"make_holder"_zc, "make_inline_holder"_zc, "make_inline_empty_holder"_zc,
                          "make_tuple"_zc, "make_array"_zc, "local_computed"_zc}) {
    const auto& carrier = sourceFunction(fixture, module, name);
    ZC_EXPECT(countStatements(carrier, StatementKind::VtableAddr) >= 1);
  }
  const auto& pass = sourceFunction(fixture, module, "pass_maybe"_zc);
  ZC_REQUIRE(pass.parameters().size() == 1);
  ZC_EXPECT(pass.parameters()[0].carrier() == pass.returnCarrier());
}

ZC_TEST("Indirect dynamic dispatch erases implicit concrete arguments") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
interface Sink<T> { fn accept(this, value: dyn Drawable) -> i32; }
struct Empty {}
struct Inner { value: i32 }
struct Outer { inner: Inner }
impl Drawable for Empty { fn draw(this) -> i32 { return 1; } }
impl Drawable for Outer { fn draw(this) -> i32 { let inner = this.inner; return inner.value; } }
impl Sink<i32> for Outer { fn accept(this, value: dyn Drawable) -> i32 { return value.draw(); } }
fn accept_empty(value: Empty) -> i32 { return 0; }
fn accept_outer(value: Outer) -> i32 { return 0; }
fn sink_dyn() -> i32 {
  let concrete = Outer { inner: Inner { value: 3 } };
  let sink: dyn Sink<i32> = concrete;
  let value: dyn Drawable = Empty {};
  return sink.accept(value);
}
)zom"_zc);
  const auto emptyType = sourceMirFunction(fixture, "accept_empty"_zc).locals[0].type;
  const auto outerType = sourceMirFunction(fixture, "accept_outer"_zc).locals[0].type;
  const auto& sinkBody = sourceMirFunction(fixture, "sink_dyn"_zc);
  for (const auto concreteType : {emptyType, outerType}) {
    zc::Vector<mir::MirFunction> bodies;
    for (const auto& source : fixture.builtMir().functions()) {
      if (source.owner == sinkBody.owner) {
        bodies.add(copyMirFunction(source));
      } else {
        bodies.add(copyMirFunction(source));
      }
    }
    auto* mutated = static_cast<mir::MirFunction*>(nullptr);
    for (auto& body : bodies) {
      if (body.owner == sinkBody.owner) { mutated = &body; }
    }
    ZC_REQUIRE(mutated != nullptr);
    const auto scope = mutated->sourceScopes[0].id;
    const auto localOrdinal = static_cast<uint32_t>(mutated->locals.size() + 1);
    const auto concreteLocal = ZC_REQUIRE_NONNULL(mir::MirLocalId::fromOrdinal(localOrdinal));
    mutated->locals.add(mir::MirLocalDeclaration{concreteLocal, mir::MirLocalKind::Temporary,
                                                 concreteType, scope, kSpan});
    bool replaced = false;
    for (auto& block : mutated->blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::IndirectCall) continue;
      const auto& call = block.terminator.indirectCallValue();
      ZC_REQUIRE(call.arguments.size() == 1);
      zc::Vector<mir::MirOperand> arguments;
      arguments.add(
          mir::MirOperand::copy(mir::MirPlace(concreteLocal, concreteType, {}, concreteType)));
      zc::Maybe<mir::MirBlockId> unwind = zc::none;
      ZC_IF_SOME(target, call.unwindTarget) { unwind = target; }
      auto replacement = mir::MirTerminator::indirectCall(
          call.interface, call.method, call.receiver.clone(), zc::mv(arguments),
          call.effect.clone(), call.destination.clone(), call.normalTarget, zc::mv(unwind),
          block.terminator.sourceSpan());
      block.terminator = zc::mv(replacement);
      replaced = true;
    }
    ZC_REQUIRE(replaced);
    const auto module = lowerSourceBodies(fixture, bodies.asPtr());
    const auto& sink = sourceFunction(fixture, module, "sink_dyn"_zc);
    ZC_EXPECT(countTerminators(sink, TerminatorKind::IndirectCall) == 1);
    ZC_EXPECT(countStatements(sink, StatementKind::VtableAddr) >= 2);
  }
}

ZC_TEST("Code-pointer calls and enum rebuilds carry aggregates by value") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Point { x: i32, y: i32 }
enum Choice { First(i32), Second(i32) }
enum Wrapped { Point(Point), Missing }
fn rebuild_choice(value: Choice) -> Choice {
  mut result: Choice = value;
  result = match (result) {
    when Choice::First(n) => Choice::Second(n + 1);
    when Choice::Second(n) => Choice::First(n + 1);
  };
  return result;
}
fn wrap_point(p: Point) -> Wrapped { return Wrapped::Point(p); }
fn unwrap_point(w: Wrapped) -> Point {
  return match (w) {
    when Wrapped::Point(p) => p;
    when Wrapped::Missing => Point { x: 0, y: 0 };
  };
}
fn identity_point(p: Point) -> Point { return p; }
fn apply(f: fn(Point) -> Point, p: Point) -> Point { return f(p); }
fn entry() -> i32 {
  let p = apply(identity_point, Point { x: 3, y: 4 });
  let w = wrap_point(p);
  let q = unwrap_point(w);
  let c = rebuild_choice(Choice::First(2));
  let inner = choose_choice(c);
  return q.x + q.y + inner;
}
fn choose_choice(value: Choice) -> i32 {
  return match (value) {
    when Choice::First(n) => n;
    when Choice::Second(n) => n + 10;
  };
}
)zom"_zc);
  const auto module = lowerSource(fixture);
  const auto& apply = sourceFunction(fixture, module, "apply"_zc);
  ZC_EXPECT(countTerminators(apply, TerminatorKind::IndirectCall) == 1);
  const auto& call = findTerminator(apply, TerminatorKind::IndirectCall);
  ZC_EXPECT(call.indirectReturnCarrier().kind() == ValueTypeKind::Aggregate);
  ZC_REQUIRE(call.indirectParameterCarriers().size() == 1);
  ZC_EXPECT(call.indirectParameterCarriers()[0].kind() == ValueTypeKind::Aggregate);
  const auto& rebuild = sourceFunction(fixture, module, "rebuild_choice"_zc);
  ZC_EXPECT(rebuild.returnCarrier().kind() == ValueTypeKind::Aggregate);
  ZC_EXPECT(countStatements(rebuild, StatementKind::InsertField) != 0);
  const auto& wrapped = sourceFunction(fixture, module, "unwrap_point"_zc);
  ZC_EXPECT(wrapped.returnCarrier().kind() == ValueTypeKind::Aggregate);
}

zc::Vector<NativeDropAction> nativeDropActions(const driver::CompilerSession& session) {
  using ownership::DropDischargeKind;
  using ownership::LogicalDropBuiltinAction;
  using ownership::LogicalDropDeclaredAction;
  using ownership::LogicalDropDynamicAction;
  using ownership::MirPointKind;
  zc::Vector<NativeDropAction> actions;
  for (const auto& module : session.getVerifiedExecutableMirModules()) {
    for (const auto& drop : module.discharges()) {
      if (!drop.nativeDrop) continue;
      const bool overwrite = drop.kind == DropDischargeKind::OverwriteDrop;
      ZC_REQUIRE(overwrite || drop.kind == DropDischargeKind::LogicalDrop);
      const auto kind = overwrite ? NativeDropKind::Overwrite : NativeDropKind::Logical;
      const auto& point = drop.event.location.point;
      const bool statement = point.kind() == MirPointKind::BeforeStatement;
      ZC_REQUIRE(statement ||
                 point.kind() == (overwrite ? MirPointKind::BeforeTerminator : MirPointKind::Exit));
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
          } else if (action.is<LogicalDropBuiltinAction>()) {
            target = NativeBuiltinDrop{action.get<LogicalDropBuiltinAction>().ownerType};
          } else {
            ZC_REQUIRE(action.is<LogicalDropDynamicAction>());
            target = NativeDynamicDrop{action.get<LogicalDropDynamicAction>().existentialType};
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

Module lowerSourceWithDrops(const mir::MirPipelineFixture& fixture) {
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(types != zc::none);
  ZC_REQUIRE(identities != zc::none);
  auto drops = nativeDropActions(session);
  zc::Vector<InstanceBody> instances;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      instances.add(InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  auto result = MirToLirLowering::lowerModule(
      fixture.builtMir().functions(), ZC_REQUIRE_NONNULL(types), zc::none, instances.asPtr(),
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews(),
                       drops.asPtr()});
  if (result.is<UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE(result.get<UnsupportedFeature>().reason.cStr());
  }
  if (result.is<InvalidMir>()) { ZC_FAIL_REQUIRE(result.get<InvalidMir>().reason.cStr()); }
  auto module = zc::mv(result).get<Module>();
  ZC_REQUIRE(LirStructuralVerifier::verify(module) == zc::none);
  return module;
}

ZC_TEST("Nested aggregate overwrite preserves drop guards and destructor calls") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
struct Holder { mut item: Parcel, mut tag: i32, deinit() { this.tag = 0; } }
fn rebuild(input: Parcel) -> Holder {
  mut holder: Holder = Holder { item: input, tag: 1 };
  holder = Holder { item: Parcel { value: 5 }, tag: 2 };
  return holder;
}
fn entry() -> i32 {
  let parcel = Parcel { value: 3 };
  let holder = rebuild(parcel);
  return holder.tag;
}
)zom"_zc);
  const auto module = lowerSourceWithDrops(fixture);
  const auto& rebuild = sourceFunction(fixture, module, "rebuild"_zc);
  ZC_EXPECT(rebuild.returnCarrier().kind() == ValueTypeKind::Aggregate);
  const auto actions = nativeDropActions(fixture.sessionRef());
  size_t overwrites = 0;
  for (const auto& action : actions) {
    if (action.owner != rebuild.owner()) continue;
    if (action.kind == NativeDropKind::Overwrite) ++overwrites;
  }
  ZC_EXPECT(overwrites >= 1);
  size_t destructorCalls = 0;
  const auto destructor = [&]() -> zc::Maybe<identity::DefId> {
    for (const auto& definition : fixture.builtMir().functions()) {
      if (definition.sourceDefinitionKind == identity::DefinitionKind::Destructor) {
        return definition.owner;
      }
    }
    return zc::none;
  }();
  ZC_REQUIRE(destructor != zc::none);
  for (const auto& block : rebuild.blocks()) {
    const auto& terminator = block.terminator();
    if (terminator.kind() != TerminatorKind::Call) continue;
    if (terminator.calleeIndex() < module.functions().size() &&
        module.functions()[terminator.calleeIndex()].owner() == destructor) {
      ++destructorCalls;
    }
  }
  ZC_EXPECT(destructorCalls >= 1);
}

ZC_TEST("Nominal struct and enum constants fold named, positional, and inactive slots") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Marker { marker: () }
struct PairConst { x: i32, marker: () }
enum ConstEnum { Empty, Number(i32), Fraction(f64), Pair(i16, bool), Zst(()), Pointer(*const i32), Nested(PairConst), Nothing }
fn take_marker(value: Marker) -> i32 { return 0; }
fn take_pair(value: PairConst) -> i32 { return 0; }
fn take_enum(value: ConstEnum) -> i32 { return 0; }
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  const auto& typeStore = ZC_REQUIRE_NONNULL(types);
  const auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  detail::ModuleLowerer lowerer(
      typeStore,
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()},
      8);
  const auto markerType = sourceMirFunction(fixture, "take_marker"_zc).locals[0].type;
  const auto pairType = sourceMirFunction(fixture, "take_pair"_zc).locals[0].type;
  const auto enumType = sourceMirFunction(fixture, "take_enum"_zc).locals[0].type;
  const auto nominalDefinition = [&](SemanticTypeId type) {
    const auto lookup = typeStore.get(type);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(data.is<semantic::NominalTypeData>());
    return data.get<semantic::NominalTypeData>().definition;
  };
  const auto enumDefinition = nominalDefinition(enumType);
  const auto pairDefinition = nominalDefinition(pairType);
  const auto identifier = [](zc::StringPtr text) {
    auto result = identity::SemanticIdentifier::fromCanonical(text);
    ZC_REQUIRE(result != zc::none);
    return zc::mv(ZC_ASSERT_NONNULL(result));
  };
  const auto markerConstant = lowerer.constant(CanonicalConstValue::unit(), markerType);
  ZC_REQUIRE(markerConstant != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(markerConstant).constantValue().bits() == 0);

  zc::Vector<checker::signature::ConstObjectField> pairObject;
  pairObject.add(checker::signature::ConstObjectField{identifier("x"_zc), canonicalInteger(7)});
  zc::Vector<checker::signature::ConstObjectField> fullObject;
  fullObject.add(checker::signature::ConstObjectField{identifier("x"_zc), canonicalInteger(8)});
  fullObject.add(
      checker::signature::ConstObjectField{identifier("marker"_zc), CanonicalConstValue::unit()});
  const auto expectPair = [&](zc::Vector<checker::signature::ConstObjectField>&& fields) {
    const auto constant = lowerer.constant(CanonicalConstValue::object(zc::mv(fields)), pairType);
    ZC_REQUIRE(constant != zc::none);
    ZC_REQUIRE(ZC_ASSERT_NONNULL(constant).isAggregateConstant());
    const auto& aggregate = ZC_ASSERT_NONNULL(constant).aggregateConstantValue();
    ZC_REQUIRE(aggregate.fields().size() == 1);
    ZC_EXPECT(aggregate.fields()[0].constantValue().bits() == 7 ||
              aggregate.fields()[0].constantValue().bits() == 8);
  };
  expectPair(zc::mv(pairObject));
  expectPair(zc::mv(fullObject));
  zc::Vector<CanonicalConstValue> tuplePair;
  tuplePair.add(canonicalInteger(9));
  tuplePair.add(CanonicalConstValue::unit());
  const auto tupleConstant =
      lowerer.constant(CanonicalConstValue::tuple(zc::mv(tuplePair)), pairType);
  ZC_REQUIRE(tupleConstant != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(tupleConstant).isAggregateConstant());
  zc::Vector<CanonicalConstValue> shortTuple;
  shortTuple.add(canonicalInteger(9));
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::tuple(zc::mv(shortTuple)), pairType) == zc::none);
  zc::Vector<checker::signature::ConstObjectField> extraObject;
  extraObject.add(checker::signature::ConstObjectField{identifier("x"_zc), canonicalInteger(7)});
  extraObject.add(
      checker::signature::ConstObjectField{identifier("extra"_zc), canonicalInteger(1)});
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::object(zc::mv(extraObject)), pairType) ==
            zc::none);
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::object({}), pairType) == zc::none);
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::unit(), pairType) == zc::none);

  const auto enumSignature = lowerer.signature(enumDefinition);
  ZC_REQUIRE(enumSignature != zc::none);
  const auto& enumPayload = ZC_ASSERT_NONNULL(enumSignature).payload.variant();
  ZC_REQUIRE(enumPayload.is<checker::signature::NominalSignature>());
  const auto& nominalEnum = enumPayload.get<checker::signature::NominalSignature>();
  const auto variantNamed = [&](zc::StringPtr name) {
    for (const auto variant : nominalEnum.variants) {
      ZC_IF_SOME(authority, lowerer.metadata.identities) {
        ZC_IF_SOME(definition, authority.definition(variant)) {
          if (definition.record().name() == name) { return variant; }
        }
      }
    }
    ZC_FAIL_REQUIRE("missing enum variant", name);
  };
  const auto numberVariant = variantNamed("Number"_zc);
  const auto fractionVariant = variantNamed("Fraction"_zc);
  const auto pairVariant = variantNamed("Pair"_zc);
  const auto zstVariant = variantNamed("Zst"_zc);
  const auto nestedVariant = variantNamed("Nested"_zc);
  const auto nothingVariant = variantNamed("Nothing"_zc);
  const auto expectTagged = [&](identity::DefId variant,
                                zc::Vector<CanonicalConstValue>&& payload) {
    const auto constant =
        lowerer.constant(CanonicalConstValue::enumeration(variant, zc::mv(payload)), enumType);
    ZC_REQUIRE(constant != zc::none);
    ZC_REQUIRE(ZC_ASSERT_NONNULL(constant).isAggregateConstant());
    const auto& aggregate = ZC_ASSERT_NONNULL(constant).aggregateConstantValue();
    ZC_REQUIRE(aggregate.fields().size() >= 2);
    ZC_REQUIRE(aggregate.fields()[0].isConstant());
    ZC_EXPECT(aggregate.fields()[0].constantValue().bits() != 0 ||
              variant == variantNamed("Empty"_zc));
  };
  {
    zc::Vector<CanonicalConstValue> payload;
    payload.add(canonicalInteger(5));
    const auto constant = lowerer.constant(
        CanonicalConstValue::enumeration(numberVariant, zc::mv(payload)), enumType);
    ZC_REQUIRE(constant != zc::none);
    ZC_REQUIRE(ZC_ASSERT_NONNULL(constant).isAggregateConstant());
    const auto& aggregate = ZC_ASSERT_NONNULL(constant).aggregateConstantValue();
    ZC_REQUIRE(aggregate.fields().size() >= 2);
    bool sawNull = false;
    bool sawFloatZero = false;
    for (const auto& field : aggregate.fields()) {
      if (field.isNullPointerConstant()) { sawNull = true; }
      if (field.isFloatConstant() && field.floatConstantValue().bits() == 0) {
        sawFloatZero = true;
      }
    }
    ZC_EXPECT(sawNull);
    ZC_EXPECT(sawFloatZero);
  }
  {
    zc::Vector<CanonicalConstValue> payload;
    payload.add(CanonicalConstValue::float64(0x3ff0000000000000ULL));
    expectTagged(fractionVariant, zc::mv(payload));
  }
  {
    zc::Vector<CanonicalConstValue> payload;
    payload.add(canonicalInteger(3));
    payload.add(CanonicalConstValue::boolean(true));
    expectTagged(pairVariant, zc::mv(payload));
  }
  {
    zc::Vector<CanonicalConstValue> payload;
    payload.add(CanonicalConstValue::unit());
    expectTagged(zstVariant, zc::mv(payload));
  }
  {
    zc::Vector<checker::signature::ConstObjectField> nestedFields;
    nestedFields.add(checker::signature::ConstObjectField{identifier("x"_zc), canonicalInteger(9)});
    zc::Vector<CanonicalConstValue> payload;
    payload.add(CanonicalConstValue::object(zc::mv(nestedFields)));
    expectTagged(nestedVariant, zc::mv(payload));
  }
  expectTagged(variantNamed("Empty"_zc), {});
  expectTagged(nothingVariant, {});
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::enumeration(numberVariant, {}), enumType) ==
            zc::none);
  {
    zc::Vector<CanonicalConstValue> payload;
    payload.add(canonicalInteger(1));
    payload.add(canonicalInteger(2));
    ZC_EXPECT(lowerer.constant(CanonicalConstValue::enumeration(numberVariant, zc::mv(payload)),
                               enumType) == zc::none);
  }
  {
    zc::Vector<CanonicalConstValue> payload;
    payload.add(canonicalInteger(1));
    ZC_EXPECT(lowerer.constant(CanonicalConstValue::enumeration(nothingVariant, zc::mv(payload)),
                               enumType) == zc::none);
  }
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::enumeration(pairDefinition, {}), enumType) ==
            zc::none);
  ZC_EXPECT(lowerer.constant(CanonicalConstValue::unit(), enumType) == zc::none);
}

mir::MirFunction mutateErasureSite(const mir::MirFunction& source,
                                   checker::checked::CoercionSite site, bool& changed) {
  auto copy = copyMirFunction(source);
  for (auto& block : copy.blocks) {
    zc::Vector<mir::MirStatement> statements;
    for (const auto& statement : block.statements) {
      if (statement.kind() == mir::MirStatementKind::Assign &&
          statement.assignmentValue().value.kind() == mir::MirRvalueKind::Erase) {
        const auto& assignment = statement.assignmentValue();
        const auto& erasure = assignment.value.eraseValue();
        statements.add(mir::MirStatement::assign(
            assignment.destination.clone(),
            mir::MirRvalue::erase(erasure.source.clone(), erasure.sourceType, erasure.targetType,
                                  site),
            assignment.initialization, statement.sourceSpan()));
        changed = true;
      } else {
        statements.add(statement.clone());
      }
    }
    block.statements = zc::mv(statements);
  }
  return copy;
}

LoweringResult lowerMutatedErasureSite(const mir::MirPipelineFixture& fixture, zc::StringPtr name,
                                       checker::checked::CoercionSite site, bool& changed) {
  const auto& target = sourceMirFunction(fixture, name);
  zc::Vector<mir::MirFunction> bodies;
  for (const auto& source : fixture.builtMir().functions()) {
    if (source.owner == target.owner) {
      bodies.add(mutateErasureSite(source, site, changed));
    } else {
      bodies.add(copyMirFunction(source));
    }
  }
  const auto& session = fixture.sessionRef();
  const auto types = session.getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  auto identities = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(identities != zc::none);
  zc::Vector<InstanceBody> instances;
  for (const auto& set : session.getVerifiedMonoInstanceSets()) {
    for (const auto& instance : set.instances()) {
      instances.add(InstanceBody{instance.identity, instance.body, instance.identityFrame.asPtr()});
    }
  }
  return MirToLirLowering::lowerModule(
      bodies.asPtr(), ZC_REQUIRE_NONNULL(types), zc::none, instances.asPtr(),
      LoweringMetadata{session.getVerifiedSignatureFacts(), ZC_REQUIRE_NONNULL(identities),
                       session.getFrozenCoherenceView(), session.getImportedSignatureViews()});
}

ZC_TEST("Owned dyn erasure enforces the five CoercionSite storage rules") {
  using checker::checked::CoercionSite;
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct Plain { tag: i32 }
struct Owner { mut tag: i32, deinit() { this.tag = 0; } }
impl Drawable for Plain { fn draw(this) -> i32 { return 1; } }
impl Drawable for Owner { fn draw(this) -> i32 { return 2; } }
fn consume(value: dyn Drawable) -> i32 { return value.draw(); }
fn plain() -> i32 { let value: dyn Drawable = Plain { tag: 1 }; return consume(value); }
fn owner() -> i32 { let value: dyn Drawable = Owner { tag: 2 }; return consume(value); }
)zom"_zc);
  const auto check = [&](zc::StringPtr function, CoercionSite site, bool expectLowered) {
    bool changed = false;
    auto result = lowerMutatedErasureSite(fixture, function, site, changed);
    ZC_REQUIRE(changed);
    if (expectLowered) {
      ZC_REQUIRE(result.is<Module>());
      ZC_EXPECT(LirStructuralVerifier::verify(result.get<Module>()) == zc::none);
    } else {
      ZC_REQUIRE(result.is<UnsupportedFeature>());
    }
  };
  // Non-trivial concrete values may only use a local temporary slot at
  // non-escaping initializer and assignment sites.
  check("owner"_zc, CoercionSite::AnnotatedInitializer, true);
  check("owner"_zc, CoercionSite::AssignmentRhs, true);
  check("owner"_zc, CoercionSite::Return, false);
  check("owner"_zc, CoercionSite::Argument, false);
  check("owner"_zc, CoercionSite::AggregateField, false);
  check("owner"_zc, CoercionSite::ConditionalThen, false);
  check("owner"_zc, CoercionSite::ConditionalElse, false);
  check("owner"_zc, CoercionSite::ExplicitDynAnnotation, false);
  // Drop-trivial concrete literals remain admissible at the five sites.
  for (const auto site :
       {CoercionSite::AnnotatedInitializer, CoercionSite::AssignmentRhs, CoercionSite::Return,
        CoercionSite::Argument, CoercionSite::AggregateField}) {
    check("plain"_zc, site, true);
  }
  for (const auto site : {CoercionSite::ConditionalThen, CoercionSite::ConditionalElse,
                          CoercionSite::ExplicitDynAnnotation}) {
    check("plain"_zc, site, false);
  }
}

ZC_TEST("Concrete drop thunks are internal, shared across interface tables, and sentinel-backed") {
  const mir::MirPipelineFixture fixture(R"zom(
interface A { fn a(this) -> i32; }
interface B { fn b(this) -> i32; }
struct Marker { tag: () }
struct Empty { marker: Marker, deinit() { let m = this.marker; } }
impl A for Empty { fn a(this) -> i32 { return 1; } }
impl B for Empty { fn b(this) -> i32 { return 2; } }
fn useA(value: dyn A) -> i32 { return value.a(); }
fn useB(value: dyn B) -> i32 { return value.b(); }
fn entry() -> i32 {
  let x: dyn A = Empty { marker: Marker { tag: () } };
  let y: dyn B = Empty { marker: Marker { tag: () } };
  return useA(x) + useB(y);
}
fn zero() -> i32 {
  let e = Empty { marker: Marker { tag: () } };
  return 0;
}
)zom"_zc);
  const auto module = lowerSource(fixture);
  ZC_REQUIRE(module.vtables().size() >= 2);
  const auto firstThunk = module.vtables()[0].dropThunkFunction();
  ZC_REQUIRE(firstThunk < module.functions().size());
  const auto& thunk = module.functions()[firstThunk];
  ZC_EXPECT(thunk.linkage() == FunctionLinkage::Internal);
  ZC_EXPECT(thunk.returnCarrier() == ValueType::unit());
  ZC_REQUIRE(thunk.parameters().size() == 1);
  ZC_EXPECT(thunk.parameters()[0].carrier() == ValueType::pointer(0));
  for (const auto& table : module.vtables()) { ZC_EXPECT(table.dropThunkFunction() == firstThunk); }
  const auto& entry = sourceFunction(fixture, module, "entry"_zc);
  ZC_EXPECT(countStatements(entry, StatementKind::FrameSentinelAddr) >= 1);
  ZC_EXPECT(countStatements(entry, StatementKind::VtableAddr) >= 2);
  ZC_EXPECT(countStatements(sourceFunction(fixture, module, "useA"_zc),
                            StatementKind::VtableSlotLoad) == 1);
  ZC_EXPECT(countStatements(sourceFunction(fixture, module, "useB"_zc),
                            StatementKind::VtableSlotLoad) == 1);
  ZC_EXPECT(countStatements(thunk, StatementKind::FrameSentinelAddr) >= 1);
  ZC_REQUIRE(thunk.frameSentinels().size() >= 1);
  ZC_EXPECT(thunk.frameSentinels()[0].sizeBytes >= 1);
  ZC_EXPECT(thunk.frameSentinels()[0].sourceType.isValid());
  for (const auto& table : module.vtables()) {
    bool foundLayout = false;
    for (const auto& layout : module.interfaceVtableLayouts()) {
      if (layout.interfaceId == table.interfaceInstance()) {
        foundLayout = true;
        ZC_EXPECT(layout.totalSlotCount == table.methodSlotCount() + table.ancestorSlotCount() + 1);
      }
    }
    ZC_EXPECT(foundLayout);
  }
}

ZC_TEST("Owned dyn drop lowering calls the final Drop slot through a callable no-op thunk") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Drawable { fn draw(this) -> i32; }
struct Plain { tag: i32 }
impl Drawable for Plain { fn draw(this) -> i32 { return 7; } }
fn consume(value: dyn Drawable) -> i32 { return 5; }
fn entry() -> i32 {
  let value: dyn Drawable = Plain { tag: 1 };
  return consume(value);
}
)zom"_zc);
  const auto module = lowerSourceWithDrops(fixture);
  ZC_REQUIRE(module.vtables().size() == 1);
  const auto& table = module.vtables()[0];
  const auto thunkIndex = table.dropThunkFunction();
  ZC_REQUIRE(thunkIndex < module.functions().size());
  const auto& thunk = module.functions()[thunkIndex];
  ZC_EXPECT(thunk.linkage() == FunctionLinkage::Internal);
  ZC_EXPECT(thunk.returnCarrier() == ValueType::unit());
  ZC_REQUIRE(thunk.parameters().size() == 1);
  ZC_EXPECT(thunk.parameters()[0].carrier() == ValueType::pointer(0));
  ZC_REQUIRE(module.interfaceVtableLayouts().size() == 1);
  const auto& layout = module.interfaceVtableLayouts()[0];
  ZC_EXPECT(layout.interfaceId == table.interfaceInstance());
  const auto& consume = sourceFunction(fixture, module, "consume"_zc);
  const Statement* dropLoad = nullptr;
  for (const auto& block : consume.blocks()) {
    for (const auto& statement : block.statements()) {
      if (statement.kind() == StatementKind::VtableSlotLoad &&
          statement.vtableSlotRole() == VtableSlotRole::Drop) {
        dropLoad = &statement;
      }
    }
  }
  ZC_REQUIRE(dropLoad != nullptr);
  ZC_EXPECT(dropLoad->vtableInterfaceId() == layout.interfaceId);
  ZC_EXPECT(dropLoad->vtableSlotIndex() == layout.totalSlotCount - 1);
  bool foundDropCall = false;
  for (const auto& block : consume.blocks()) {
    const auto& terminator = block.terminator();
    if (terminator.kind() != TerminatorKind::IndirectCall) continue;
    ZC_EXPECT(terminator.indirectReturnCarrier() == ValueType::unit());
    ZC_REQUIRE(terminator.indirectParameterCarriers().size() == 1);
    ZC_EXPECT(terminator.indirectParameterCarriers()[0] == ValueType::pointer(0));
    ZC_EXPECT(terminator.indirectCallPointerOrdinal() == dropLoad->destinationOrdinal());
    foundDropCall = true;
  }
  ZC_EXPECT(foundDropCall);
}

ZC_TEST("Drop thunks and structural plans cover aggregates, tuples, arrays, and enums") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
interface Traceable { fn trace(this) -> i32; }
struct Nested { pair: (i32, i64), row: [i32; 2] }
impl Traceable for Nested { fn trace(this) -> i32 { return 1; } }
struct Leaf { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Leaf;
impl Traceable for Leaf { fn trace(this) -> i32 { return 2; } }
struct Holder { leaf: Leaf, marker: () }
impl Traceable for Holder { fn trace(this) -> i32 { return 3; } }
struct Composite { first: Leaf, tuple: (Leaf, i32), row: [Leaf; 2], marker: () }
impl Traceable for Composite { fn trace(this) -> i32 { return 4; } }
enum Choice { Empty, One(Leaf), Pair(Leaf, Leaf) }
struct ChoiceHolder { choice: Choice, marker: () }
impl Traceable for ChoiceHolder { fn trace(this) -> i32 { return 5; } }
fn consume(value: dyn Traceable) -> i32 { return value.trace(); }
fn entry() -> i32 {
  let a: dyn Traceable = Nested { pair: (1, 2), row: [3, 4] };
  let b: dyn Traceable = Leaf { value: 5 };
  let c: dyn Traceable = Holder { leaf: Leaf { value: 6 }, marker: () };
  let d: dyn Traceable = Composite {
    first: Leaf { value: 7 },
    tuple: (Leaf { value: 8 }, 9),
    row: [Leaf { value: 10 }, Leaf { value: 11 }],
    marker: (),
  };
  let e: dyn Traceable = ChoiceHolder { choice: Choice::One(Leaf { value: 12 }), marker: () };
  return consume(a) + consume(b) + consume(c) + consume(d) + consume(e);
}
)zom"_zc);
  const auto module = lowerSource(fixture);
  ZC_REQUIRE(module.vtables().size() >= 5);
  ZC_REQUIRE(module.dropRecipeBindings().size() == module.vtables().size());
  for (const auto& binding : module.dropRecipeBindings()) {
    ZC_EXPECT(binding.structuralComponentPlan.size() >= 1 ||
              binding.declaredDeinitTarget != zc::none);
  }
  for (const auto& table : module.vtables()) {
    ZC_REQUIRE(table.dropThunkFunction() < module.functions().size());
    ZC_EXPECT(module.functions()[table.dropThunkFunction()].linkage() == FunctionLinkage::Internal);
  }
}

ZC_TEST("Trivial concrete erasure accepts sentinel method slots in opaque tables") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Animal { fn speak(this) -> i32; }
struct Dog { tag: i32 }
impl Animal for Dog {}
fn makeAnimal() -> dyn Animal { return Dog { tag: 0 }; }
)zom"_zc);
  const auto module = lowerSource(fixture);
  ZC_REQUIRE(module.vtables().size() == 1);
  ZC_REQUIRE(module.vtables()[0].functionIndices().size() == 1);
  ZC_EXPECT(module.vtables()[0].functionIndices()[0] == kNullVtableFunctionIndex);
  ZC_EXPECT(module.globals().size() >= 1);
}
}  // namespace
}  // namespace zomlang::compiler::lir
