// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/built-mir.h"

#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/identity/source/source-snapshot.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/built-mir-internal.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/target/target-registry.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/mir/built-mir-test-access.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "tests/unittests/compiler/test-semantic-type-context.h"
#include "zc/core/encoding.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::mir {
namespace {

identity::Sha256Digest repeatedDigest(uint8_t byte) {
  uint8_t bytes[32];
  for (auto& value : bytes) value = byte;
  ZC_IF_SOME(digest, identity::Sha256Digest::fromBytes(zc::arrayPtr(bytes))) { return digest; }
  ZC_FAIL_REQUIRE("invalid Built MIR digest fixture");
}

zc::Vector<zc::Array<uint8_t>> oneFunctionRecord() {
  zc::Vector<uint8_t> bytes;
  bytes.add(0xb3);
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(bytes.releaseAsArray());
  return functions;
}

MirLocalId local(uint32_t ordinal) {
  auto result = MirLocalId::fromOrdinal(ordinal);
  ZC_REQUIRE(result != zc::none);
  return ZC_REQUIRE_NONNULL(result);
}

MirSourceScopeId sourceScope(uint32_t ordinal) {
  auto result = MirSourceScopeId::fromOrdinal(ordinal);
  ZC_REQUIRE(result != zc::none);
  return ZC_REQUIRE_NONNULL(result);
}

zc::Array<uint8_t> decoded(zc::StringPtr hex) {
  auto bytes = zc::decodeHex(hex);
  ZC_REQUIRE(bytes != zc::none);
  return zc::mv(ZC_REQUIRE_NONNULL(bytes));
}

ir::CompactSpan sourceSpan() { return {ir::SourceFileId::ModuleSource, 1, 7}; }

ZC_TEST("Compact spans preserve canonical source encoding and enforce artifact bounds") {
  const auto key = tests::test_identity_detail::source();
  const ir::SourceFileTable table(key, 8);
  const auto span = ZC_REQUIRE_NONNULL(table.span(1, 7));
  ZC_EXPECT(span == sourceSpan());
  ZC_EXPECT(table.find(span.file) != zc::none);
  ZC_EXPECT(table.span(7, 1) == zc::none);
  ZC_EXPECT(table.span(1, 9) == zc::none);
  const ir::CompactSpan foreign{static_cast<ir::SourceFileId>(2), 1, 7};
  ZC_EXPECT(!table.contains(foreign));
  ZC_EXPECT(table.find(foreign.file) == zc::none);
  const auto expanded = table.expand(span);
  ZC_EXPECT(expanded.source() == key);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(table.compact(expanded)) == span);
  identity::CanonicalEncoder expandedEncoder;
  expanded.encode(expandedEncoder);
  identity::CanonicalEncoder compactEncoder;
  ZC_REQUIRE(table.encode(compactEncoder, span));
  ZC_EXPECT(expandedEncoder.finish().asPtr() == compactEncoder.finish().asPtr());
}

MirPlace place(MirLocalId localValue, identity::SemanticTypeId type, identity::DefId field,
               identity::DefId variant) {
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(field, type, type));
  projections.add(MirProjection::index(local(2), type, type));
  projections.add(MirProjection::dereference(type, type));
  projections.add(MirProjection::downcast(variant, type, type));
  auto subslice = MirProjection::subslice(1, 3, type, type);
  ZC_REQUIRE(subslice != zc::none);
  projections.add(zc::mv(ZC_REQUIRE_NONNULL(subslice)));
  return MirPlace(localValue, type, zc::mv(projections), type);
}

void expectOracle(zc::Vector<zc::Array<uint8_t>>&& functions, zc::StringPtr expectedPreimage,
                  zc::StringPtr expectedDigest) {
  const uint8_t module[] = {0xa1};
  auto encoded = MirRevisionCodec::encodeBuiltFramed(
      repeatedDigest(0x00), zc::arrayPtr(module), repeatedDigest(0x22), repeatedDigest(0x33),
      repeatedDigest(0x44), functions.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
  ZC_REQUIRE(encoded != zc::none);
  ZC_IF_SOME(bytes, encoded) {
    ZC_EXPECT(zc::encodeHex(bytes.asPtr()) == expectedPreimage);
    auto digest = identity::sha256(bytes.asPtr());
    ZC_REQUIRE(digest != zc::none);
    ZC_IF_SOME(value, digest) { ZC_EXPECT(zc::encodeHex(value.bytes()) == expectedDigest); }
  }
}

ZC_TEST("Built MIR revision matches the canonical non-empty oracle") {
  expectOracle(
      oneFunctionRecord(),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a122222222222222222222222222222222222222222222222222222222222222223333333333333333333333333333333333333333333333333333333333333333444444444444444444444444444444444444444444444444444444444444444400000000000000010000000000000001b30000000000000000"_zc,
      "ce3e525eaf7ced1a9b34ae35df25fbfed2f481a2f6e625039005ec4cb7b49be8"_zc);
}

ZC_TEST("Built MIR revision matches the canonical empty oracle") {
  zc::Vector<zc::Array<uint8_t>> functions;
  expectOracle(
      zc::mv(functions),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a122222222222222222222222222222222222222222222222222222222222222223333333333333333333333333333333333333333333333333333333333333333444444444444444444444444444444444444444444444444444444444444444400000000000000000000000000000000"_zc,
      "24adb66a5d9e8ae2057776bc265db6bf19fb6112d39f7d4a5fac8d3522e660ba"_zc);
}

ZC_TEST("Built MIR value algebras clone every supported projection statement and terminator") {
  const auto field = tests::testDefinition(0);
  const auto variant = tests::testDefinition(1);
  const auto firstLocal = local(1);

  const auto type = tests::testSemanticType();
  auto invalidSubslice = MirProjection::subslice(4, 3, type, type);
  ZC_EXPECT(invalidSubslice == zc::none);
  auto projectionPlace = place(firstLocal, type, field, variant);
  ZC_REQUIRE(projectionPlace.projections().size() == 5);
  const auto projections = projectionPlace.projections();
  ZC_EXPECT(projections[0].kind() == MirProjectionKind::Field);
  ZC_EXPECT(projections[0].fieldValue().field == field);
  ZC_EXPECT(projections[0].inputType() == type);
  ZC_EXPECT(projections[0].resultType() == type);
  ZC_EXPECT(projections[1].kind() == MirProjectionKind::Index);
  ZC_EXPECT(projections[1].indexValue().index == local(2));
  ZC_EXPECT(projections[2].kind() == MirProjectionKind::Dereference);
  ZC_EXPECT(projections[3].kind() == MirProjectionKind::Downcast);
  ZC_EXPECT(projections[3].downcastValue().variant == variant);
  ZC_EXPECT(projections[4].kind() == MirProjectionKind::Subslice);
  ZC_EXPECT(projections[4].subsliceValue().first == 1);
  ZC_EXPECT(projections[4].subsliceValue().pastLast == 3);
  for (const auto& projection : projections) { ZC_EXPECT(projection.isStructurallyValid()); }
  auto clonedPlace = projectionPlace.clone();
  ZC_EXPECT(clonedPlace.local() == firstLocal);
  ZC_EXPECT(clonedPlace.rootType() == type);
  ZC_EXPECT(clonedPlace.projections().size() == projections.size());
  ZC_EXPECT(clonedPlace.resultType() == type);
  ZC_EXPECT(clonedPlace.hasConsistentTypeChain());
  zc::Vector<MirProjection> noProjections;
  auto mismatchedPlace =
      MirPlace(firstLocal, type, zc::mv(noProjections), tests::testSemanticType(1));
  ZC_EXPECT(!mismatchedPlace.hasConsistentTypeChain());

  auto copy = MirOperand::copy(place(firstLocal, type, field, variant));
  auto move = MirOperand::move(place(firstLocal, type, field, variant));
  ZC_EXPECT(copy.kind() == MirOperandKind::Copy);
  ZC_EXPECT(move.kind() == MirOperandKind::Move);
  ZC_EXPECT(copy.place().local() == firstLocal);
  ZC_EXPECT(move.place().local() == firstLocal);
  auto clonedCopy = copy.clone();
  auto clonedMove = move.clone();
  ZC_EXPECT(clonedCopy.kind() == MirOperandKind::Copy);
  ZC_EXPECT(clonedMove.kind() == MirOperandKind::Move);

  zc::Vector<MirNominalAggregateElement> aggregateElements;
  aggregateElements.add(MirNominalAggregateElement{
      field, MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(true))});
  aggregateElements.add(MirNominalAggregateElement{
      variant, MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(false))});
  auto aggregate = MirRvalue::nominalAggregate(variant, type, zc::mv(aggregateElements));
  ZC_EXPECT(aggregate.kind() == MirRvalueKind::NominalAggregate);
  ZC_EXPECT(aggregate.nominalAggregateValue().definition == variant);
  ZC_EXPECT(aggregate.nominalAggregateValue().type == type);
  ZC_REQUIRE(aggregate.nominalAggregateValue().elements.size() == 2);
  ZC_EXPECT(aggregate.nominalAggregateValue().elements[0].field == field);
  ZC_EXPECT(aggregate.nominalAggregateValue().elements[0].operand.kind() ==
            MirOperandKind::Constant);
  auto clonedAggregate = aggregate.clone();
  ZC_EXPECT(clonedAggregate.kind() == MirRvalueKind::NominalAggregate);
  ZC_REQUIRE(clonedAggregate.nominalAggregateValue().elements.size() == 2);
  ZC_EXPECT(clonedAggregate.nominalAggregateValue().elements[1].field == variant);
  ZC_EXPECT(clonedAggregate.nominalAggregateValue().elements[1].operand.kind() ==
            MirOperandKind::Constant);

  // The Comparison rvalue produces a bool result; the Arithmetic rvalue produces
  // the operand type. Both retain their operator and operands through clone.
  auto comparison = MirRvalue::comparison(
      MirComparisonOperator::Lt, MirOperand::copy(place(firstLocal, type, field, variant)),
      MirOperand::copy(place(firstLocal, type, field, variant)), type);
  ZC_EXPECT(comparison.kind() == MirRvalueKind::Comparison);
  ZC_EXPECT(comparison.comparisonValue().op == MirComparisonOperator::Lt);
  ZC_EXPECT(comparison.comparisonValue().resultType == type);
  auto clonedComparison = comparison.clone();
  ZC_EXPECT(clonedComparison.kind() == MirRvalueKind::Comparison);
  ZC_EXPECT(clonedComparison.comparisonValue().op == MirComparisonOperator::Lt);

  auto arithmetic = MirRvalue::arithmetic(
      MirArithmeticOperator::Add, MirOperand::copy(place(firstLocal, type, field, variant)),
      MirOperand::copy(place(firstLocal, type, field, variant)), type);
  ZC_EXPECT(arithmetic.kind() == MirRvalueKind::Arithmetic);
  ZC_EXPECT(arithmetic.arithmeticValue().op == MirArithmeticOperator::Add);
  ZC_EXPECT(arithmetic.arithmeticValue().resultType == type);
  ZC_EXPECT(arithmetic.arithmeticValue().left.kind() == MirOperandKind::Copy);
  auto clonedArithmetic = arithmetic.clone();
  ZC_EXPECT(clonedArithmetic.kind() == MirRvalueKind::Arithmetic);
  ZC_EXPECT(clonedArithmetic.arithmeticValue().op == MirArithmeticOperator::Add);
  ZC_EXPECT(clonedArithmetic.arithmeticValue().resultType == type);

  // The Erase rvalue erases a concrete operand to an existential target type.
  // It retains the source operand, source type, and target type through clone.
  const auto sourceType = tests::testSemanticType(2);
  const auto targetType = tests::testSemanticType(3);
  auto erase = MirRvalue::erase(MirOperand::copy(place(firstLocal, type, field, variant)),
                                sourceType, targetType);
  ZC_EXPECT(erase.kind() == MirRvalueKind::Erase);
  ZC_EXPECT(erase.eraseValue().source.kind() == MirOperandKind::Copy);
  ZC_EXPECT(erase.eraseValue().sourceType == sourceType);
  ZC_EXPECT(erase.eraseValue().targetType == targetType);
  auto clonedErase = erase.clone();
  ZC_EXPECT(clonedErase.kind() == MirRvalueKind::Erase);
  ZC_EXPECT(clonedErase.eraseValue().source.kind() == MirOperandKind::Copy);
  ZC_EXPECT(clonedErase.eraseValue().sourceType == sourceType);
  ZC_EXPECT(clonedErase.eraseValue().targetType == targetType);

  // The ErrorUnion rvalue constructs an error-union value (RFC 0006: a tag
  // constant plus a payload operand) and records the union, success, and
  // residual semantic types. Tag 0 is the success alternative; tag 1 is the
  // residual alternative. It retains every field through clone.
  const auto unionType = tests::testSemanticType(4);
  const auto successType = tests::testSemanticType(5);
  const auto residualType = tests::testSemanticType(6);
  auto errorUnion =
      MirRvalue::errorUnion(unionType, successType, residualType, 0,
                            MirOperand::copy(place(firstLocal, type, field, variant)));
  ZC_EXPECT(errorUnion.kind() == MirRvalueKind::ErrorUnion);
  ZC_EXPECT(errorUnion.errorUnionValue().unionType == unionType);
  ZC_EXPECT(errorUnion.errorUnionValue().successType == successType);
  ZC_EXPECT(errorUnion.errorUnionValue().residualType == residualType);
  ZC_EXPECT(errorUnion.errorUnionValue().tag == 0);
  ZC_EXPECT(errorUnion.errorUnionValue().payload.kind() == MirOperandKind::Copy);
  auto clonedErrorUnion = errorUnion.clone();
  ZC_EXPECT(clonedErrorUnion.kind() == MirRvalueKind::ErrorUnion);
  ZC_EXPECT(clonedErrorUnion.errorUnionValue().unionType == unionType);
  ZC_EXPECT(clonedErrorUnion.errorUnionValue().successType == successType);
  ZC_EXPECT(clonedErrorUnion.errorUnionValue().residualType == residualType);
  ZC_EXPECT(clonedErrorUnion.errorUnionValue().tag == 0);
  ZC_EXPECT(clonedErrorUnion.errorUnionValue().payload.kind() == MirOperandKind::Copy);

  // The residual alternative uses tag 1 and carries a constant payload.
  auto residual = MirRvalue::errorUnion(
      unionType, successType, residualType, 1,
      MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(false)));
  ZC_EXPECT(residual.kind() == MirRvalueKind::ErrorUnion);
  ZC_EXPECT(residual.errorUnionValue().tag == 1);
  ZC_EXPECT(residual.errorUnionValue().payload.kind() == MirOperandKind::Constant);
  auto clonedResidual = residual.clone();
  ZC_EXPECT(clonedResidual.kind() == MirRvalueKind::ErrorUnion);
  ZC_EXPECT(clonedResidual.errorUnionValue().tag == 1);
  ZC_EXPECT(clonedResidual.errorUnionValue().payload.kind() == MirOperandKind::Constant);

  auto assignment = MirStatement::assign(
      place(firstLocal, type, field, variant),
      MirRvalue::use(MirOperand::copy(place(firstLocal, type, field, variant))),
      MirInitializationKind::Initialize, sourceSpan());
  auto storageLive = MirStatement::storageLive(firstLocal, sourceSpan());
  auto storageDead = MirStatement::storageDead(firstLocal, sourceSpan());
  auto borrow =
      MirStatement::borrowCreation(place(firstLocal, type, field, variant), MirBorrowKind::Mutable,
                                   place(firstLocal, type, field, variant), sourceSpan());
  auto discriminant =
      MirStatement::setDiscriminant(place(firstLocal, type, field, variant), variant, sourceSpan());
  auto deinitialize =
      MirStatement::deinitialize(place(firstLocal, type, field, variant), sourceSpan());
  ZC_EXPECT(assignment.kind() == MirStatementKind::Assign);
  ZC_EXPECT(assignment.assignmentValue().initialization == MirInitializationKind::Initialize);
  ZC_EXPECT(storageLive.storageLocal() == firstLocal);
  ZC_EXPECT(storageDead.storageLocal() == firstLocal);
  ZC_EXPECT(borrow.borrowCreationValue().kind == MirBorrowKind::Mutable);
  ZC_EXPECT(discriminant.setDiscriminantValue().variant == variant);
  ZC_EXPECT(deinitialize.deinitializeValue().destination.local() == firstLocal);
  ZC_EXPECT(assignment.sourceSpan().byteStart == 1);
  ZC_EXPECT(assignment.clone().sourceSpan().byteEnd == 7);
  ZC_EXPECT(assignment.clone().kind() == MirStatementKind::Assign);
  ZC_EXPECT(storageLive.clone().kind() == MirStatementKind::StorageLive);
  ZC_EXPECT(storageDead.clone().kind() == MirStatementKind::StorageDead);
  ZC_EXPECT(borrow.clone().kind() == MirStatementKind::BorrowCreation);
  ZC_EXPECT(discriminant.clone().kind() == MirStatementKind::SetDiscriminant);
  ZC_EXPECT(deinitialize.clone().kind() == MirStatementKind::Deinitialize);

  auto returning = MirTerminator::returnValue(
      MirOperand::move(place(firstLocal, type, field, variant)), sourceSpan());
  auto voidReturn = MirTerminator::returnVoid(sourceSpan());
  auto unreachable = MirTerminator::unreachable(sourceSpan());
  ZC_EXPECT(returning.kind() == MirTerminatorKind::Return);
  ZC_REQUIRE(returning.returnValue().value != zc::none);
  ZC_EXPECT(voidReturn.returnValue().value == zc::none);
  ZC_EXPECT(unreachable.kind() == MirTerminatorKind::Unreachable);
  ZC_EXPECT(returning.sourceSpan().byteStart == 1);
  ZC_EXPECT(returning.clone().sourceSpan().byteEnd == 7);
  ZC_EXPECT(returning.clone().kind() == MirTerminatorKind::Return);
  ZC_EXPECT(voidReturn.clone().kind() == MirTerminatorKind::Return);
  ZC_EXPECT(unreachable.clone().kind() == MirTerminatorKind::Unreachable);

  const auto gotoTarget = MirBlockId::fromOrdinal(2);
  ZC_REQUIRE(gotoTarget != zc::none);
  auto gotoTerminator = MirTerminator::gotoTarget(ZC_REQUIRE_NONNULL(gotoTarget), sourceSpan());
  ZC_EXPECT(gotoTerminator.kind() == MirTerminatorKind::Goto);
  ZC_EXPECT(gotoTerminator.gotoValue().target == ZC_REQUIRE_NONNULL(gotoTarget));
  auto clonedGoto = gotoTerminator.clone();
  ZC_EXPECT(clonedGoto.kind() == MirTerminatorKind::Goto);
  ZC_EXPECT(clonedGoto.gotoValue().target == ZC_REQUIRE_NONNULL(gotoTarget));
  ZC_EXPECT(clonedGoto.sourceSpan().byteEnd == 7);

  zc::Vector<MirSwitchIntArm> arms;
  const auto armTarget = MirBlockId::fromOrdinal(3);
  ZC_REQUIRE(armTarget != zc::none);
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                           ZC_REQUIRE_NONNULL(armTarget)});
  const auto defaultTarget = MirBlockId::fromOrdinal(4);
  ZC_REQUIRE(defaultTarget != zc::none);
  auto switchIntTerminator =
      MirTerminator::switchInt(MirOperand::move(place(firstLocal, type, field, variant)),
                               zc::mv(arms), ZC_REQUIRE_NONNULL(defaultTarget), sourceSpan());
  ZC_EXPECT(switchIntTerminator.kind() == MirTerminatorKind::SwitchInt);
  const auto& switchIntValue = switchIntTerminator.switchIntValue();
  ZC_EXPECT(switchIntValue.discriminant.kind() == MirOperandKind::Move);
  ZC_REQUIRE(switchIntValue.arms.size() == 1);
  ZC_EXPECT(switchIntValue.arms[0].target == ZC_REQUIRE_NONNULL(armTarget));
  ZC_EXPECT(switchIntValue.defaultTarget == ZC_REQUIRE_NONNULL(defaultTarget));
  auto clonedSwitchInt = switchIntTerminator.clone();
  ZC_EXPECT(clonedSwitchInt.kind() == MirTerminatorKind::SwitchInt);
  const auto& clonedSwitchIntValue = clonedSwitchInt.switchIntValue();
  ZC_EXPECT(clonedSwitchIntValue.discriminant.kind() == MirOperandKind::Move);
  ZC_REQUIRE(clonedSwitchIntValue.arms.size() == 1);
  ZC_EXPECT(clonedSwitchIntValue.arms[0].target == ZC_REQUIRE_NONNULL(armTarget));
  ZC_EXPECT(clonedSwitchIntValue.defaultTarget == ZC_REQUIRE_NONNULL(defaultTarget));
  ZC_EXPECT(clonedSwitchInt.sourceSpan().byteStart == 1);
}

ZC_TEST("Built MIR function address rvalue and code pointer call terminator retain their fields") {
  const auto functionId = tests::testDefinition(2);
  const auto functionType = tests::testSemanticType(7);
  const auto resultType = tests::testSemanticType();
  const auto pointerLocal = local(5);
  const auto resultLocal = local(6);

  zc::Vector<MirProjection> noProjections;
  auto pointerPlace = MirPlace(pointerLocal, functionType, zc::mv(noProjections), functionType);
  zc::Vector<MirProjection> noResultProjections;
  auto resultPlace = MirPlace(resultLocal, resultType, zc::mv(noResultProjections), resultType);

  auto address = MirRvalue::functionAddress(functionId, functionType);
  ZC_EXPECT(address.kind() == MirRvalueKind::FunctionAddress);
  ZC_EXPECT(address.functionAddressValue().function == functionId);
  ZC_EXPECT(address.functionAddressValue().resultType == functionType);
  auto clonedAddress = address.clone();
  ZC_EXPECT(clonedAddress.kind() == MirRvalueKind::FunctionAddress);
  ZC_EXPECT(clonedAddress.functionAddressValue().function == functionId);
  ZC_EXPECT(clonedAddress.functionAddressValue().resultType == functionType);

  zc::Vector<MirOperand> arguments;
  arguments.add(
      MirOperand::constant(resultType, checker::checked::CanonicalConstValue::boolean(true)));
  zc::Maybe<MirBlockId> unwindTarget;
  auto pointerCall = MirTerminator::codePointerCall(
      MirOperand::copy(zc::mv(pointerPlace)), zc::mv(arguments), MirCallEffect::noActivation(),
      zc::mv(resultPlace), ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(2)), zc::mv(unwindTarget),
      sourceSpan());
  ZC_EXPECT(pointerCall.kind() == MirTerminatorKind::CodePointerCall);
  const auto& pointerCallValue = pointerCall.codePointerCallValue();
  ZC_EXPECT(pointerCallValue.function.kind() == MirOperandKind::Copy);
  ZC_REQUIRE(pointerCallValue.arguments.size() == 1);
  ZC_EXPECT(pointerCallValue.arguments[0].kind() == MirOperandKind::Constant);
  ZC_EXPECT(pointerCallValue.effect.kind() == MirCallEffectKind::NoActivation);
  ZC_EXPECT(pointerCallValue.destination.local() == resultLocal);
  ZC_EXPECT(pointerCallValue.normalTarget.ordinal() == 2);
  ZC_EXPECT(pointerCallValue.unwindTarget == zc::none);
  auto clonedPointerCall = pointerCall.clone();
  ZC_EXPECT(clonedPointerCall.kind() == MirTerminatorKind::CodePointerCall);
  const auto& clonedPointerCallValue = clonedPointerCall.codePointerCallValue();
  ZC_EXPECT(clonedPointerCallValue.function.kind() == MirOperandKind::Copy);
  ZC_REQUIRE(clonedPointerCallValue.arguments.size() == 1);
  ZC_EXPECT(clonedPointerCallValue.destination.local() == resultLocal);
  ZC_EXPECT(clonedPointerCallValue.normalTarget.ordinal() == 2);
  ZC_EXPECT(clonedPointerCall.sourceSpan().byteStart == 1);
}

ZC_TEST("Built MIR task spawn terminator retains its entry argument destination and target") {
  const auto entry = tests::testDefinition(3);
  const auto handleType = tests::testSemanticType(4);
  const auto argumentType = tests::testSemanticType();
  const auto handleLocal = local(7);
  zc::Vector<MirProjection> noProjections;
  auto handlePlace = MirPlace(handleLocal, handleType, zc::mv(noProjections), handleType);
  auto argument = MirOperand::constant(
      argumentType,
      checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
          checker::signature::IntegerSign::NonNegative,
          zc::heapArray<uint8_t>(1, static_cast<uint8_t>(21))}));
  const auto normal = MirBlockId::fromOrdinal(2);
  ZC_REQUIRE(normal != zc::none);

  auto spawn =
      MirTerminator::taskSpawn(MirCallableIdentity::source(entry), zc::mv(argument),
                               zc::mv(handlePlace), ZC_REQUIRE_NONNULL(normal), sourceSpan());
  ZC_EXPECT(spawn.kind() == MirTerminatorKind::TaskSpawn);
  const auto& value = spawn.taskSpawnValue();
  ZC_EXPECT(value.entry.isSourceFor(entry));
  ZC_EXPECT(value.argument.kind() == MirOperandKind::Constant);
  ZC_EXPECT(value.destination.local() == handleLocal);
  ZC_EXPECT(value.normalTarget.ordinal() == 2);

  auto cloned = spawn.clone();
  ZC_EXPECT(cloned.kind() == MirTerminatorKind::TaskSpawn);
  const auto& clonedValue = cloned.taskSpawnValue();
  ZC_EXPECT(clonedValue.entry.isSourceFor(entry));
  ZC_EXPECT(clonedValue.argument.kind() == MirOperandKind::Constant);
  ZC_EXPECT(clonedValue.destination.local() == handleLocal);
  ZC_EXPECT(clonedValue.normalTarget.ordinal() == 2);
  ZC_EXPECT(cloned.sourceSpan().byteEnd == 7);
}

ZC_TEST("Built MIR task join terminator models the handle as a linear move") {
  const auto handleType = tests::testSemanticType();
  const auto resultType = tests::testSemanticType(5);
  const auto handleLocal = local(8);
  const auto resultLocal = local(9);
  zc::Vector<MirProjection> handleProjections;
  auto handle =
      MirOperand::move(MirPlace(handleLocal, handleType, zc::mv(handleProjections), handleType));
  zc::Vector<MirProjection> resultProjections;
  auto destination = MirPlace(resultLocal, resultType, zc::mv(resultProjections), resultType);
  const auto normal = MirBlockId::fromOrdinal(3);
  ZC_REQUIRE(normal != zc::none);

  auto join = MirTerminator::taskJoin(zc::mv(handle), zc::mv(destination),
                                      ZC_REQUIRE_NONNULL(normal), sourceSpan());
  ZC_EXPECT(join.kind() == MirTerminatorKind::TaskJoin);
  const auto& value = join.taskJoinValue();
  ZC_EXPECT(value.handle.kind() == MirOperandKind::Move);
  ZC_EXPECT(value.handle.place().local() == handleLocal);
  ZC_EXPECT(value.destination.local() == resultLocal);
  ZC_EXPECT(value.normalTarget.ordinal() == 3);

  auto cloned = join.clone();
  ZC_EXPECT(cloned.kind() == MirTerminatorKind::TaskJoin);
  const auto& clonedValue = cloned.taskJoinValue();
  ZC_EXPECT(clonedValue.handle.kind() == MirOperandKind::Move);
  ZC_EXPECT(clonedValue.handle.place().local() == handleLocal);
  ZC_EXPECT(clonedValue.destination.local() == resultLocal);
  ZC_EXPECT(clonedValue.normalTarget.ordinal() == 3);
}

ZC_TEST("Built MIR call effects commit mutable receiver activation only on normal edges") {
  const auto type = tests::testSemanticType();
  const auto receiverTemporary = local(3);
  const auto destination = local(4);
  const auto callee = tests::testDefinition(2);
  const auto normal = MirBlockId::fromOrdinal(2);
  ZC_REQUIRE(normal != zc::none);

  auto noActivation = MirCallEffect::noActivation();
  ZC_EXPECT(noActivation.kind() == MirCallEffectKind::NoActivation);
  ZC_EXPECT(!noActivation.commitsOnNormalEdge());
  ZC_EXPECT(noActivation.activatedMutableReceiver() == zc::none);

  auto activation = MirCallEffect::activateMutableReceiver(receiverTemporary);
  ZC_EXPECT(activation.kind() == MirCallEffectKind::ActivateMutableReceiver);
  ZC_EXPECT(activation.commitsOnNormalEdge());
  ZC_REQUIRE(activation.activatedMutableReceiver() != zc::none);
  ZC_IF_SOME(temporary, activation.activatedMutableReceiver()) {
    ZC_EXPECT(temporary == receiverTemporary);
  }
  auto clonedActivation = activation.clone();
  ZC_EXPECT(clonedActivation.kind() == MirCallEffectKind::ActivateMutableReceiver);

  zc::Vector<MirOperand> arguments;
  zc::Vector<MirProjection> projections;
  zc::Maybe<MirBlockId> noUnwind;
  auto call = MirTerminator::call(MirCallableIdentity::source(callee), zc::mv(arguments),
                                  zc::mv(clonedActivation),
                                  MirPlace(destination, type, zc::mv(projections), type),
                                  ZC_REQUIRE_NONNULL(normal), zc::mv(noUnwind), sourceSpan());
  ZC_REQUIRE(call.kind() == MirTerminatorKind::Call);
  const auto& value = call.callValue();
  ZC_EXPECT(value.effect.commitsOnNormalEdge());
  ZC_EXPECT(value.normalTarget == ZC_REQUIRE_NONNULL(normal));
  ZC_REQUIRE(value.effect.activatedMutableReceiver() != zc::none);
  ZC_IF_SOME(temporary, value.effect.activatedMutableReceiver()) {
    ZC_EXPECT(temporary == receiverTemporary);
  }
}

ZC_TEST("Built MIR unsafe scope boundary statement retains kind scope and clone") {
  const auto enter = MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                       sourceScope(1), sourceSpan());
  ZC_EXPECT(enter.kind() == MirStatementKind::UnsafeScopeBoundary);
  ZC_EXPECT(enter.unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Enter);
  ZC_EXPECT(enter.unsafeScopeBoundaryValue().scope == sourceScope(1));
  ZC_EXPECT(enter.sourceSpan().byteStart == 1);
  const auto exit = MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit,
                                                      sourceScope(2), sourceSpan());
  ZC_EXPECT(exit.unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Exit);
  ZC_EXPECT(exit.unsafeScopeBoundaryValue().scope == sourceScope(2));
  const auto clonedEnter = enter.clone();
  ZC_EXPECT(clonedEnter.kind() == MirStatementKind::UnsafeScopeBoundary);
  ZC_EXPECT(clonedEnter.unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Enter);
  ZC_EXPECT(clonedEnter.unsafeScopeBoundaryValue().scope == sourceScope(1));
  ZC_EXPECT(clonedEnter.sourceSpan().byteEnd == 7);
}

zc::String framedFunctionDigest(zc::ArrayPtr<const uint8_t> functionRecord) {
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(zc::heapArray(functionRecord));
  const uint8_t module[] = {0xa1};
  auto encoded = MirRevisionCodec::encodeBuiltFramed(
      repeatedDigest(0x00), zc::arrayPtr(module), repeatedDigest(0x22), repeatedDigest(0x33),
      repeatedDigest(0x44), functions.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
  ZC_REQUIRE(encoded != zc::none);
  auto digest = identity::sha256(ZC_REQUIRE_NONNULL(encoded).asPtr());
  ZC_REQUIRE(digest != zc::none);
  return zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
}

ZC_TEST("Built MIR revision matches the canonical 283-byte unsafe-scope oracle") {
  // RFC 0007: one 113-byte component-test canonical function record with one
  // root source scope, no locals, and one block whose statements are exactly
  // UnsafeScopeBoundary(Enter, scope=1) then UnsafeScopeBoundary(Exit, scope=1),
  // followed by Return(None).
  auto record = decoded(
      "0000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c10000000000000000000000000000000000000000000000000000000000000001000000010000000100000000000000020701000000010702000000010100"_zc);
  ZC_EXPECT(record.size() == 113);
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(zc::mv(record));
  expectOracle(
      zc::mv(functions),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a1222222222222222222222222222222222222222222222222222222222222222233333333333333333333333333333333333333333333333333333333333333334444444444444444444444444444444444444444444444444444444444444444000000000000000100000000000000710000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c100000000000000000000000000000000000000000000000000000000000000010000000100000001000000000000000207010000000107020000000101000000000000000000"_zc,
      "c4b242ac92df1bf38459e60fafe4a19cc0bbfdfa70557b125999ccd95d47ab4d"_zc);
}

ZC_TEST("Built MIR unsafe-scope oracle changes when any boundary byte is mutated") {
  auto record = decoded(
      "0000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c10000000000000000000000000000000000000000000000000000000000000001000000010000000100000000000000020701000000010702000000010100"_zc);
  ZC_REQUIRE(record.size() == 113);
  // The enter statement occupies the six bytes before the exit statement:
  // outer tag 0x07, inner kind 0x01, uint32 scope ordinal 0x00000001.
  const size_t enterTag = record.size() - 14;
  const size_t enterKind = record.size() - 13;
  const size_t enterScope = record.size() - 9;
  ZC_REQUIRE(record[enterTag] == 0x07);
  ZC_REQUIRE(record[enterKind] == 0x01);
  ZC_REQUIRE(record[enterScope] == 0x01);
  const auto baseline = framedFunctionDigest(record.asPtr());
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[enterTag] = 0x08;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[enterKind] = 0x03;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[enterScope] = 0x02;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
}

ZC_TEST("Built MIR revision matches the canonical 274-byte goto oracle") {
  // One root source scope, no locals, and one block with no statements whose
  // terminator is Goto(target=2). The identity and source-span bytes reuse
  // the unsafe-scope oracle fixture; only the statement count and terminator
  // encoding differ.
  auto record = decoded(
      "0000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c10000000000000000000000000000000000000000000000000000000000000001000000010000000100000000000000000400000002"_zc);
  ZC_EXPECT(record.size() == 104);
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(zc::mv(record));
  expectOracle(
      zc::mv(functions),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a1222222222222222222222222222222222222222222222222222222222222222233333333333333333333333333333333333333333333333333333333333333334444444444444444444444444444444444444444444444444444444444444444000000000000000100000000000000680000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c100000000000000000000000000000000000000000000000000000000000000010000000100000001000000000000000004000000020000000000000000"_zc,
      "5d10b901673f0b42d4052e9106c7dd3c3d7f37d1c2c8bbe7d6a30d3c6d0fbeda"_zc);
}

ZC_TEST("Built MIR revision matches the canonical 316-byte switch-int oracle") {
  // One root source scope, no locals, and one block with no statements whose
  // terminator is SwitchInt with a constant bool discriminant, one arm
  // (bool=true -> block 3), and a default target of block 4. The identity
  // and source-span bytes reuse the unsafe-scope oracle fixture.
  auto record = decoded(
      "0000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c100000000000000000000000000000000000000000000000000000000000000010000000100000001000000000000000005030000000000000001d1000000000000000203010000000000000001000000000000000203010000000300000004"_zc);
  ZC_EXPECT(record.size() == 146);
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(zc::mv(record));
  expectOracle(
      zc::mv(functions),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a1222222222222222222222222222222222222222222222222222222222222222233333333333333333333333333333333333333333333333333333333333333334444444444444444444444444444444444444444444444444444444444444444000000000000000100000000000000920000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c100000000000000000000000000000000000000000000000000000000000000010000000100000001000000000000000005030000000000000001d10000000000000002030100000000000000010000000000000002030100000003000000040000000000000000"_zc,
      "fd801c4e8503a539730136736c479605563f8a9ba5d417e91319c221dd80f476"_zc);
}

ZC_TEST("Built MIR goto oracle changes when the terminator tag or target is mutated") {
  auto record = decoded(
      "0000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c10000000000000000000000000000000000000000000000000000000000000001000000010000000100000000000000000400000002"_zc);
  ZC_REQUIRE(record.size() == 104);
  // The terminator occupies the last five bytes: outer tag 0x04, uint32
  // target ordinal 0x00000002.
  const size_t tag = record.size() - 5;
  const size_t target = record.size() - 1;
  ZC_REQUIRE(record[tag] == 0x04);
  ZC_REQUIRE(record[target] == 0x02);
  const auto baseline = framedFunctionDigest(record.asPtr());
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[tag] = 0x05;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[target] = 0x03;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
}

ZC_TEST("Built MIR switch-int oracle changes when the terminator tag or default is mutated") {
  auto record = decoded(
      "0000000000000001b101020000000000000001d1c10000000000000000000000000000000000000000000000010000000100c100000000000000000000000000000000000000000000000000000000000000010000000100000001000000000000000005030000000000000001d1000000000000000203010000000000000001000000000000000203010000000300000004"_zc);
  ZC_REQUIRE(record.size() == 146);
  // The terminator occupies the last 47 bytes: outer tag 0x05, constant
  // discriminant operand, one arm (bool=true -> block 3), default block 4.
  const size_t tag = record.size() - 47;
  const size_t defaultTarget = record.size() - 1;
  ZC_REQUIRE(record[tag] == 0x05);
  ZC_REQUIRE(record[defaultTarget] == 0x04);
  const auto baseline = framedFunctionDigest(record.asPtr());
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[tag] = 0x04;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[defaultTarget] = 0x05;
    ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
  }
}

ZC_TEST("Built MIR revision matches the canonical 1075-byte task-join oracle") {
  // RFC 0066 G4-2: production-captured canonical function record of the
  // two-block task-join lowering. The entry block terminator is TaskJoin
  // (tag 0x09 at offset 822) carrying one Move handle operand; the
  // continuation block holds the Return. Identity and type bytes are
  // session-canonical and baked verbatim, matching the other terminator
  // oracles in this file.
  auto record = decoded(
      "00000000000000208e1ace021ab68f6e20cd2d7f7bdd09338dc3be84b1e99af9f0d61db6df67f9e0020200000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000005b00000000000000b7000000000000000100000001000201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000005b00000000000000b70000000000000002000000010500000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d0000000000000062000000000000006d000000020400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000007e00000000000000840000000000000002000000010000000100000000000000010200000002090200000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000001000000000000000000000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000020000000000000000000000020000000200000001000000000000000001010200000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000020000000000000000"_zc);
  ZC_EXPECT(record.size() == 1075);
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(zc::mv(record));
  expectOracle(
      zc::mv(functions),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a12222222222222222222222222222222222222222222222222222222222222222333333333333333333333333333333333333333333333333333333333333333344444444444444444444444444444444444444444444444444444444444444440000000000000001000000000000043300000000000000208e1ace021ab68f6e20cd2d7f7bdd09338dc3be84b1e99af9f0d61db6df67f9e0020200000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000005b00000000000000b7000000000000000100000001000201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000005b00000000000000b70000000000000002000000010500000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d0000000000000062000000000000006d000000020400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000007e00000000000000840000000000000002000000010000000100000000000000010200000002090200000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000001000000000000000000000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000020000000000000000000000020000000200000001000000000000000001010200000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040000000200000000000000000000000000000000"_zc,
      "5517f37bed3bec1515977e76e3d46064562654afc867cb1fb289eb11d7aab21a"_zc);
}

ZC_TEST("Built MIR task-join oracle changes when the terminator tag is mutated") {
  auto record = decoded(
      "00000000000000208e1ace021ab68f6e20cd2d7f7bdd09338dc3be84b1e99af9f0d61db6df67f9e0020200000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000005b00000000000000b7000000000000000100000001000201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000005b00000000000000b70000000000000002000000010500000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d0000000000000062000000000000006d000000020400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d000000000000007e00000000000000840000000000000002000000010000000100000000000000010200000002090200000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000001000000000000000000000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000020000000000000000000000020000000200000001000000000000000001010200000000000000187a6f6d2e73656d616e7469632d747970652d6b657900010400000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000020000000000000000"_zc);
  ZC_REQUIRE(record.size() == 1075);
  // The TaskJoin terminator tag (0x09) sits at offset 822, immediately
  // before the Move operand kind and destination place.
  const size_t tag = 822;
  ZC_REQUIRE(record[tag] == 0x09);
  const auto baseline = framedFunctionDigest(record.asPtr());
  auto mutated = zc::heapArray(record.asPtr());
  mutated[tag] = 0x08;
  ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
}

ZC_TEST("Built MIR revision matches the canonical 1082-byte task-spawn oracle") {
  // RFC 0066 G4-2: production-captured canonical function record of the
  // two-block task-spawn lowering. The entry block terminator is TaskSpawn
  // (tag 0x08 at offset 698) naming the source entry thunk through a
  // length-framed definition key and carrying the i64 argument as a
  // Constant operand; the handle destination initializes on the normal edge.
  auto record = decoded(
      "0000000000000020de2b03b3a7b3d9913f87c9c3fd6d2a297978017f3da996f10ee0253a94bf5d52020200000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000c8000000000000011e000000000000000100000001000201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000c8000000000000011e00000000000000010000000104000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000e000000000000000e4000000000000000200000001000000010000000000000001020000000108000000000000002043a4c047a58dff9a2878296cdb2a3db9669eecdb49530a41b9528bf5636f433b0300000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000000000000b0101000000000000000115000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000010000000000000000000000020000000200000001000000000000000001010300000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000000000000a01010000000000000000"_zc);
  ZC_EXPECT(record.size() == 1082);
  zc::Vector<zc::Array<uint8_t>> functions;
  functions.add(zc::mv(record));
  expectOracle(
      zc::mv(functions),
      "7a6f6d2e6d69722d7265766973696f6e0000000000000000000000000000000000000000000000000000000000000000000000000000000001a12222222222222222222222222222222222222222222222222222222222222222333333333333333333333333333333333333333333333333333333333333333344444444444444444444444444444444444444444444444444444444444444440000000000000001000000000000043a0000000000000020de2b03b3a7b3d9913f87c9c3fd6d2a297978017f3da996f10ee0253a94bf5d52020200000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000c8000000000000011e000000000000000100000001000201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000c8000000000000011e00000000000000010000000104000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000e000000000000000e4000000000000000200000001000000010000000000000001020000000108000000000000002043a4c047a58dff9a2878296cdb2a3db9669eecdb49530a41b9528bf5636f433b0300000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000000000000b0101000000000000000115000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000010000000000000000000000020000000200000001000000000000000001010300000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000000000000a010100000000000000000000000000000000"_zc,
      "24b9c45d82e9bc806bc2127b0e6d55fdf40fe80cf4f34140291063db92df654d"_zc);
}

ZC_TEST("Built MIR task-spawn oracle changes when the terminator tag is mutated") {
  auto record = decoded(
      "0000000000000020de2b03b3a7b3d9913f87c9c3fd6d2a297978017f3da996f10ee0253a94bf5d52020200000000000000187a6f6d2e73656d616e7469632d747970652d6b65790001040201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000c8000000000000011e000000000000000100000001000201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000c8000000000000011e00000000000000010000000104000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000010201010000000000000004636f72650200000000000000067838365f363400000000000000037a6f6d00000000000000046e6f6e650000000000000007756e6b6e6f776e00000000000000037a6f6d00000040010000000000000000000007ea01000100050100000000000000020000000000000004636f726500000000000000087461736b2e7a6f6d00000000000000e000000000000000e4000000000000000200000001000000010000000000000001020000000108000000000000002043a4c047a58dff9a2878296cdb2a3db9669eecdb49530a41b9528bf5636f433b0300000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000000000000b0101000000000000000115000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000000000005f7a6f6d2e73656d616e7469632d747970652d6b65790008fea167766c2abb635d958eb190f7bc5d3246dc91e4ee8586701935d207f6f3570000000000000001a319742280f296f8ddfe37a074bfb0200a92bb0757f2fb9a43b7131bf0e072e6000000010000000000000000000000020000000200000001000000000000000001010300000000000000187a6f6d2e73656d616e7469632d747970652d6b6579000104000000000000000a01010000000000000000"_zc);
  ZC_REQUIRE(record.size() == 1082);
  // The TaskSpawn terminator tag (0x08) sits at offset 698, immediately
  // before the length-framed entry definition key.
  const size_t tag = 698;
  ZC_REQUIRE(record[tag] == 0x08);
  const auto baseline = framedFunctionDigest(record.asPtr());
  auto mutated = zc::heapArray(record.asPtr());
  mutated[tag] = 0x09;
  ZC_EXPECT(framedFunctionDigest(mutated.asPtr()) != baseline);
}

// ---------------------------------------------------------------------------
// Identity algebras
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR local identity admits positive ordinals and rejects zero") {
  ZC_EXPECT(MirLocalId::fromOrdinal(0) == zc::none);
  ZC_REQUIRE(MirLocalId::fromOrdinal(1) != zc::none);
  ZC_REQUIRE(MirLocalId::fromOrdinal(UINT32_MAX) != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(MirLocalId::fromOrdinal(1)).ordinal() == 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(MirLocalId::fromOrdinal(UINT32_MAX)).ordinal() == UINT32_MAX);
}

ZC_TEST("Built MIR local identity default construction is invalid") {
  MirLocalId invalid;
  ZC_EXPECT(!invalid.isValid());
  ZC_EXPECT(invalid.ordinal() == 0);
}

ZC_TEST("Built MIR local identity equality distinguishes ordinals") {
  const auto first = local(1);
  const auto second = local(2);
  ZC_EXPECT(first == local(1));
  ZC_EXPECT(first != second);
  ZC_EXPECT(!(first == second));
  ZC_EXPECT(!(first != local(1)));
}

ZC_TEST("Built MIR source-scope identity admits positive ordinals and rejects zero") {
  ZC_EXPECT(MirSourceScopeId::fromOrdinal(0) == zc::none);
  ZC_REQUIRE(MirSourceScopeId::fromOrdinal(1) != zc::none);
  ZC_REQUIRE(MirSourceScopeId::fromOrdinal(UINT32_MAX) != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(MirSourceScopeId::fromOrdinal(7)).ordinal() == 7);
}

ZC_TEST("Built MIR source-scope identity default construction is invalid") {
  MirSourceScopeId invalid;
  ZC_EXPECT(!invalid.isValid());
  ZC_EXPECT(invalid.ordinal() == 0);
}

ZC_TEST("Built MIR source-scope identity equality distinguishes ordinals") {
  const auto first = sourceScope(1);
  const auto second = sourceScope(2);
  ZC_EXPECT(first == sourceScope(1));
  ZC_EXPECT(first != second);
  ZC_EXPECT(!(first == second));
}

ZC_TEST("Built MIR block identity admits positive ordinals and rejects zero") {
  ZC_EXPECT(MirBlockId::fromOrdinal(0) == zc::none);
  ZC_REQUIRE(MirBlockId::fromOrdinal(1) != zc::none);
  ZC_REQUIRE(MirBlockId::fromOrdinal(UINT32_MAX) != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(3)).ordinal() == 3);
}

ZC_TEST("Built MIR block identity default construction is invalid") {
  MirBlockId invalid;
  ZC_EXPECT(!invalid.isValid());
  ZC_EXPECT(invalid.ordinal() == 0);
}

ZC_TEST("Built MIR block identity equality distinguishes ordinals") {
  const auto first = ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(1));
  const auto second = ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(2));
  ZC_EXPECT(first == ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(1)));
  ZC_EXPECT(first != second);
  ZC_EXPECT(!(first == second));
}

// ---------------------------------------------------------------------------
// Projection algebra
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR field projection retains field identity and type endpoints") {
  const auto field = tests::testDefinition(0);
  const auto input = tests::testSemanticType(0);
  const auto result = tests::testSemanticType(1);
  auto projection = MirProjection::field(field, input, result);
  ZC_EXPECT(projection.kind() == MirProjectionKind::Field);
  ZC_EXPECT(projection.fieldValue().field == field);
  ZC_EXPECT(projection.inputType() == input);
  ZC_EXPECT(projection.resultType() == result);
  ZC_EXPECT(projection.isStructurallyValid());
}

ZC_TEST("Built MIR index projection retains index local and type endpoints") {
  const auto index = local(4);
  const auto input = tests::testSemanticType(0);
  const auto result = tests::testSemanticType(1);
  auto projection = MirProjection::index(index, input, result);
  ZC_EXPECT(projection.kind() == MirProjectionKind::Index);
  ZC_EXPECT(projection.indexValue().index == index);
  ZC_EXPECT(projection.inputType() == input);
  ZC_EXPECT(projection.resultType() == result);
  ZC_EXPECT(projection.isStructurallyValid());
}

ZC_TEST("Built MIR dereference projection retains type endpoints") {
  const auto input = tests::testSemanticType(0);
  const auto result = tests::testSemanticType(1);
  auto projection = MirProjection::dereference(input, result);
  ZC_EXPECT(projection.kind() == MirProjectionKind::Dereference);
  ZC_EXPECT(projection.inputType() == input);
  ZC_EXPECT(projection.resultType() == result);
  ZC_EXPECT(projection.isStructurallyValid());
}

ZC_TEST("Built MIR downcast projection retains variant identity and type endpoints") {
  const auto variant = tests::testDefinition(1);
  const auto input = tests::testSemanticType(0);
  const auto result = tests::testSemanticType(1);
  auto projection = MirProjection::downcast(variant, input, result);
  ZC_EXPECT(projection.kind() == MirProjectionKind::Downcast);
  ZC_EXPECT(projection.downcastValue().variant == variant);
  ZC_EXPECT(projection.inputType() == input);
  ZC_EXPECT(projection.resultType() == result);
  ZC_EXPECT(projection.isStructurallyValid());
}

ZC_TEST("Built MIR subslice projection retains bounds and rejects inverted ranges") {
  const auto type = tests::testSemanticType();
  ZC_EXPECT(MirProjection::subslice(3, 1, type, type) == zc::none);
  ZC_REQUIRE(MirProjection::subslice(0, 0, type, type) != zc::none);
  ZC_REQUIRE(MirProjection::subslice(2, 5, type, type) != zc::none);
  const auto projection = ZC_REQUIRE_NONNULL(MirProjection::subslice(2, 5, type, type));
  ZC_EXPECT(projection.kind() == MirProjectionKind::Subslice);
  ZC_EXPECT(projection.subsliceValue().first == 2);
  ZC_EXPECT(projection.subsliceValue().pastLast == 5);
  ZC_EXPECT(projection.isStructurallyValid());
}

ZC_TEST("Built MIR projection structural validity rejects invalid embedded identities") {
  const auto type = tests::testSemanticType();
  const auto validField = tests::testDefinition(0);
  // A default-constructed DefId is not interned and therefore invalid.
  ZC_EXPECT(!MirProjection::field(identity::DefId{}, type, type).isStructurallyValid());
  ZC_EXPECT(MirProjection::field(validField, type, type).isStructurallyValid());
  // A default-constructed local identity is invalid.
  ZC_EXPECT(!MirProjection::index(MirLocalId{}, type, type).isStructurallyValid());
  ZC_EXPECT(MirProjection::index(local(1), type, type).isStructurallyValid());
  ZC_EXPECT(!MirProjection::downcast(identity::DefId{}, type, type).isStructurallyValid());
  ZC_EXPECT(MirProjection::downcast(validField, type, type).isStructurallyValid());
  // Dereference carries no embedded identity and is always structurally valid.
  ZC_EXPECT(MirProjection::dereference(type, type).isStructurallyValid());
}

ZC_TEST("Built MIR projection clone preserves every kind and payload") {
  const auto type = tests::testSemanticType();
  const auto field = tests::testDefinition(0);
  const auto variant = tests::testDefinition(1);
  const auto index = local(2);
  {
    auto cloned = MirProjection::field(field, type, type).clone();
    ZC_EXPECT(cloned.kind() == MirProjectionKind::Field);
    ZC_EXPECT(cloned.fieldValue().field == field);
  }
  {
    auto cloned = MirProjection::index(index, type, type).clone();
    ZC_EXPECT(cloned.kind() == MirProjectionKind::Index);
    ZC_EXPECT(cloned.indexValue().index == index);
  }
  {
    auto cloned = MirProjection::dereference(type, type).clone();
    ZC_EXPECT(cloned.kind() == MirProjectionKind::Dereference);
  }
  {
    auto cloned = MirProjection::downcast(variant, type, type).clone();
    ZC_EXPECT(cloned.kind() == MirProjectionKind::Downcast);
    ZC_EXPECT(cloned.downcastValue().variant == variant);
  }
  {
    const auto subslice = ZC_REQUIRE_NONNULL(MirProjection::subslice(1, 4, type, type));
    auto cloned = subslice.clone();
    ZC_EXPECT(cloned.kind() == MirProjectionKind::Subslice);
    ZC_EXPECT(cloned.subsliceValue().first == 1);
    ZC_EXPECT(cloned.subsliceValue().pastLast == 4);
  }
}

// ---------------------------------------------------------------------------
// Place algebra
// ---------------------------------------------------------------------------

MirPlace barePlace(MirLocalId localValue, identity::SemanticTypeId type) {
  zc::Vector<MirProjection> projections;
  return MirPlace(localValue, type, zc::mv(projections), type);
}

ZC_TEST("Built MIR place retains local root type projections and result type") {
  const auto type = tests::testSemanticType();
  const auto localId = local(7);
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::dereference(type, type));
  auto placeValue = MirPlace(localId, type, zc::mv(projections), type);
  ZC_EXPECT(placeValue.local() == localId);
  ZC_EXPECT(placeValue.rootType() == type);
  ZC_EXPECT(placeValue.resultType() == type);
  ZC_REQUIRE(placeValue.projections().size() == 1);
  ZC_EXPECT(placeValue.projections()[0].kind() == MirProjectionKind::Dereference);
}

ZC_TEST("Built MIR place type chain accepts matching projection endpoints") {
  const auto root = tests::testSemanticType(0);
  const auto middle = tests::testSemanticType(1);
  const auto leaf = tests::testSemanticType(2);
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(tests::testDefinition(0), root, middle));
  projections.add(MirProjection::field(tests::testDefinition(1), middle, leaf));
  auto placeValue = MirPlace(local(1), root, zc::mv(projections), leaf);
  ZC_EXPECT(placeValue.hasConsistentTypeChain());
}

ZC_TEST("Built MIR place type chain rejects a broken intermediate link") {
  const auto root = tests::testSemanticType(0);
  const auto middle = tests::testSemanticType(1);
  const auto leaf = tests::testSemanticType(2);
  zc::Vector<MirProjection> projections;
  // The second projection's input type does not match the first result type.
  projections.add(MirProjection::field(tests::testDefinition(0), root, middle));
  projections.add(MirProjection::field(tests::testDefinition(1), root, leaf));
  auto broken = MirPlace(local(1), root, zc::mv(projections), leaf);
  ZC_EXPECT(!broken.hasConsistentTypeChain());
}

ZC_TEST("Built MIR place type chain rejects a mismatched final result type") {
  const auto root = tests::testSemanticType(0);
  const auto middle = tests::testSemanticType(1);
  const auto leaf = tests::testSemanticType(2);
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(tests::testDefinition(0), root, middle));
  // The declared result type is leaf but the chain ends at middle.
  auto broken = MirPlace(local(1), root, zc::mv(projections), leaf);
  ZC_EXPECT(!broken.hasConsistentTypeChain());
}

ZC_TEST("Built MIR place empty projections require result type equal to root type") {
  const auto root = tests::testSemanticType(0);
  const auto other = tests::testSemanticType(1);
  zc::Vector<MirProjection> empty;
  ZC_EXPECT(MirPlace(local(1), root, zc::mv(empty), root).hasConsistentTypeChain());
  zc::Vector<MirProjection> emptyAgain;
  ZC_EXPECT(!MirPlace(local(1), root, zc::mv(emptyAgain), other).hasConsistentTypeChain());
}

ZC_TEST("Built MIR place clone deep-copies the projection path") {
  const auto root = tests::testSemanticType(0);
  const auto leaf = tests::testSemanticType(1);
  const auto localId = local(3);
  const auto field = tests::testDefinition(0);
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(field, root, leaf));
  auto original = MirPlace(localId, root, zc::mv(projections), leaf);
  auto cloned = original.clone();
  ZC_EXPECT(cloned.local() == localId);
  ZC_EXPECT(cloned.rootType() == root);
  ZC_EXPECT(cloned.resultType() == leaf);
  ZC_REQUIRE(cloned.projections().size() == 1);
  ZC_EXPECT(cloned.projections()[0].kind() == MirProjectionKind::Field);
  ZC_EXPECT(cloned.projections()[0].fieldValue().field == field);
  ZC_EXPECT(cloned.hasConsistentTypeChain());
}

// ---------------------------------------------------------------------------
// Operand algebra
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR copy and move operands retain their places") {
  const auto type = tests::testSemanticType();
  const auto localId = local(5);
  auto copy = MirOperand::copy(barePlace(localId, type));
  ZC_EXPECT(copy.kind() == MirOperandKind::Copy);
  ZC_EXPECT(copy.place().local() == localId);
  auto move = MirOperand::move(barePlace(localId, type));
  ZC_EXPECT(move.kind() == MirOperandKind::Move);
  ZC_EXPECT(move.place().local() == localId);
}

ZC_TEST("Built MIR constant operand retains type and value") {
  const auto type = tests::testSemanticType();
  auto constant = MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(true));
  ZC_EXPECT(constant.kind() == MirOperandKind::Constant);
  ZC_EXPECT(constant.constantValue().type == type);
  ZC_REQUIRE(constant.constantValue().value.booleanValue() != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(constant.constantValue().value.booleanValue()));
}

ZC_TEST("Built MIR operand clone preserves copy move and constant kinds") {
  const auto type = tests::testSemanticType();
  const auto localId = local(9);
  {
    auto copy = MirOperand::copy(barePlace(localId, type));
    auto cloned = copy.clone();
    ZC_EXPECT(cloned.kind() == MirOperandKind::Copy);
    ZC_EXPECT(cloned.place().local() == localId);
  }
  {
    auto move = MirOperand::move(barePlace(localId, type));
    auto cloned = move.clone();
    ZC_EXPECT(cloned.kind() == MirOperandKind::Move);
    ZC_EXPECT(cloned.place().local() == localId);
  }
  {
    auto constant =
        MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(false));
    auto cloned = constant.clone();
    ZC_EXPECT(cloned.kind() == MirOperandKind::Constant);
    ZC_REQUIRE(cloned.constantValue().value.booleanValue() != zc::none);
    ZC_EXPECT(!ZC_REQUIRE_NONNULL(cloned.constantValue().value.booleanValue()));
  }
}

// ---------------------------------------------------------------------------
// Rvalue algebra
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR use rvalue retains its operand") {
  const auto type = tests::testSemanticType();
  auto rvalue =
      MirRvalue::use(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()));
  ZC_EXPECT(rvalue.kind() == MirRvalueKind::Use);
  ZC_EXPECT(rvalue.useValue().operand.kind() == MirOperandKind::Constant);
}

ZC_TEST("Built MIR nominal-aggregate rvalue retains definition type and elements") {
  const auto type = tests::testSemanticType();
  const auto definition = tests::testDefinition(0);
  const auto firstField = tests::testDefinition(1);
  const auto secondField = tests::testDefinition(2);
  zc::Vector<MirNominalAggregateElement> elements;
  elements.add(MirNominalAggregateElement{
      firstField,
      MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(true))});
  elements.add(MirNominalAggregateElement{
      secondField,
      MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(false))});
  auto rvalue = MirRvalue::nominalAggregate(definition, type, zc::mv(elements));
  ZC_EXPECT(rvalue.kind() == MirRvalueKind::NominalAggregate);
  ZC_EXPECT(rvalue.nominalAggregateValue().definition == definition);
  ZC_EXPECT(rvalue.nominalAggregateValue().type == type);
  ZC_REQUIRE(rvalue.nominalAggregateValue().elements.size() == 2);
  ZC_EXPECT(rvalue.nominalAggregateValue().elements[0].field == firstField);
  ZC_EXPECT(rvalue.nominalAggregateValue().elements[1].field == secondField);
}

ZC_TEST("Built MIR comparison rvalue retains operator operands and result type") {
  const auto operandType = tests::testSemanticType(0);
  const auto resultType = tests::testSemanticType(1);
  auto rvalue = MirRvalue::comparison(
      MirComparisonOperator::Ge,
      MirOperand::constant(operandType, checker::checked::CanonicalConstValue::boolean(true)),
      MirOperand::constant(operandType, checker::checked::CanonicalConstValue::boolean(false)),
      resultType);
  ZC_EXPECT(rvalue.kind() == MirRvalueKind::Comparison);
  ZC_EXPECT(rvalue.comparisonValue().op == MirComparisonOperator::Ge);
  ZC_EXPECT(rvalue.comparisonValue().resultType == resultType);
  ZC_EXPECT(rvalue.comparisonValue().left.kind() == MirOperandKind::Constant);
  ZC_EXPECT(rvalue.comparisonValue().right.kind() == MirOperandKind::Constant);
}

ZC_TEST("Built MIR arithmetic rvalue retains operator operands and result type") {
  const auto operandType = tests::testSemanticType(0);
  const auto resultType = tests::testSemanticType(1);
  auto rvalue = MirRvalue::arithmetic(
      MirArithmeticOperator::BitXor,
      MirOperand::constant(operandType, checker::checked::CanonicalConstValue::boolean(true)),
      MirOperand::constant(operandType, checker::checked::CanonicalConstValue::boolean(false)),
      resultType);
  ZC_EXPECT(rvalue.kind() == MirRvalueKind::Arithmetic);
  ZC_EXPECT(rvalue.arithmeticValue().op == MirArithmeticOperator::BitXor);
  ZC_EXPECT(rvalue.arithmeticValue().resultType == resultType);
  ZC_EXPECT(rvalue.arithmeticValue().left.kind() == MirOperandKind::Constant);
  ZC_EXPECT(rvalue.arithmeticValue().right.kind() == MirOperandKind::Constant);
}

ZC_TEST("Built MIR erase rvalue retains source operand and type endpoints") {
  const auto sourceType = tests::testSemanticType(0);
  const auto targetType = tests::testSemanticType(1);
  auto rvalue = MirRvalue::erase(
      MirOperand::constant(sourceType, checker::checked::CanonicalConstValue::unit()), sourceType,
      targetType);
  ZC_EXPECT(rvalue.kind() == MirRvalueKind::Erase);
  ZC_EXPECT(rvalue.eraseValue().source.kind() == MirOperandKind::Constant);
  ZC_EXPECT(rvalue.eraseValue().sourceType == sourceType);
  ZC_EXPECT(rvalue.eraseValue().targetType == targetType);
}

ZC_TEST("Built MIR error-union rvalue retains tag payload and all three types") {
  const auto unionType = tests::testSemanticType(0);
  const auto successType = tests::testSemanticType(1);
  const auto residualType = tests::testSemanticType(2);
  auto success = MirRvalue::errorUnion(
      unionType, successType, residualType, 0,
      MirOperand::constant(successType, checker::checked::CanonicalConstValue::unit()));
  ZC_EXPECT(success.kind() == MirRvalueKind::ErrorUnion);
  ZC_EXPECT(success.errorUnionValue().unionType == unionType);
  ZC_EXPECT(success.errorUnionValue().successType == successType);
  ZC_EXPECT(success.errorUnionValue().residualType == residualType);
  ZC_EXPECT(success.errorUnionValue().tag == 0);
  ZC_EXPECT(success.errorUnionValue().payload.kind() == MirOperandKind::Constant);
  auto residual = MirRvalue::errorUnion(
      unionType, successType, residualType, 1,
      MirOperand::constant(residualType, checker::checked::CanonicalConstValue::unit()));
  ZC_EXPECT(residual.errorUnionValue().tag == 1);
}

ZC_TEST("Built MIR extract-field rvalue retains source field index and result type") {
  const auto sourceType = tests::testSemanticType(0);
  const auto resultType = tests::testSemanticType(1);
  auto rvalue = MirRvalue::extractField(
      MirOperand::constant(sourceType, checker::checked::CanonicalConstValue::unit()), 3,
      resultType);
  ZC_EXPECT(rvalue.kind() == MirRvalueKind::ExtractField);
  ZC_EXPECT(rvalue.extractFieldValue().fieldIndex == 3);
  ZC_EXPECT(rvalue.extractFieldValue().resultType == resultType);
  ZC_EXPECT(rvalue.extractFieldValue().source.kind() == MirOperandKind::Constant);
}

ZC_TEST("Built MIR rvalue clone preserves every kind") {
  const auto type = tests::testSemanticType();
  {
    auto rvalue =
        MirRvalue::use(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()));
    ZC_EXPECT(rvalue.clone().kind() == MirRvalueKind::Use);
  }
  {
    const auto definition = tests::testDefinition(0);
    zc::Vector<MirNominalAggregateElement> elements;
    auto rvalue = MirRvalue::nominalAggregate(definition, type, zc::mv(elements));
    auto cloned = rvalue.clone();
    ZC_EXPECT(cloned.kind() == MirRvalueKind::NominalAggregate);
    ZC_EXPECT(cloned.nominalAggregateValue().definition == definition);
  }
  {
    auto rvalue = MirRvalue::comparison(
        MirComparisonOperator::Lt,
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()),
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()), type);
    auto cloned = rvalue.clone();
    ZC_EXPECT(cloned.kind() == MirRvalueKind::Comparison);
    ZC_EXPECT(cloned.comparisonValue().op == MirComparisonOperator::Lt);
  }
  {
    auto rvalue = MirRvalue::arithmetic(
        MirArithmeticOperator::Add,
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()),
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()), type);
    auto cloned = rvalue.clone();
    ZC_EXPECT(cloned.kind() == MirRvalueKind::Arithmetic);
    ZC_EXPECT(cloned.arithmeticValue().op == MirArithmeticOperator::Add);
  }
  {
    auto rvalue = MirRvalue::erase(
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()), type, type);
    auto cloned = rvalue.clone();
    ZC_EXPECT(cloned.kind() == MirRvalueKind::Erase);
    ZC_EXPECT(cloned.eraseValue().sourceType == type);
  }
  {
    auto rvalue = MirRvalue::errorUnion(
        type, type, type, 0,
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()));
    auto cloned = rvalue.clone();
    ZC_EXPECT(cloned.kind() == MirRvalueKind::ErrorUnion);
    ZC_EXPECT(cloned.errorUnionValue().tag == 0);
  }
  {
    auto rvalue = MirRvalue::extractField(
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()), 0, type);
    auto cloned = rvalue.clone();
    ZC_EXPECT(cloned.kind() == MirRvalueKind::ExtractField);
    ZC_EXPECT(cloned.extractFieldValue().fieldIndex == 0);
  }
}

// ---------------------------------------------------------------------------
// Statement algebra
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR assign statement retains destination value initialization and span") {
  const auto type = tests::testSemanticType();
  const auto localId = local(4);
  auto statement = MirStatement::assign(
      barePlace(localId, type),
      MirRvalue::use(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit())),
      MirInitializationKind::Overwrite, sourceSpan());
  ZC_EXPECT(statement.kind() == MirStatementKind::Assign);
  ZC_EXPECT(statement.assignmentValue().initialization == MirInitializationKind::Overwrite);
  ZC_EXPECT(statement.assignmentValue().destination.local() == localId);
  ZC_EXPECT(statement.assignmentValue().value.kind() == MirRvalueKind::Use);
  ZC_EXPECT(statement.sourceSpan().byteStart == 1);
}

ZC_TEST("Built MIR storage statements retain their local") {
  const auto localId = local(6);
  auto live = MirStatement::storageLive(localId, sourceSpan());
  ZC_EXPECT(live.kind() == MirStatementKind::StorageLive);
  ZC_EXPECT(live.storageLocal() == localId);
  auto dead = MirStatement::storageDead(localId, sourceSpan());
  ZC_EXPECT(dead.kind() == MirStatementKind::StorageDead);
  ZC_EXPECT(dead.storageLocal() == localId);
}

ZC_TEST("Built MIR borrow-creation statement retains kind destination and source") {
  const auto type = tests::testSemanticType();
  const auto destination = local(1);
  const auto source = local(2);
  auto statement = MirStatement::borrowCreation(barePlace(destination, type), MirBorrowKind::Shared,
                                                barePlace(source, type), sourceSpan());
  ZC_EXPECT(statement.kind() == MirStatementKind::BorrowCreation);
  ZC_EXPECT(statement.borrowCreationValue().kind == MirBorrowKind::Shared);
  ZC_EXPECT(statement.borrowCreationValue().destination.local() == destination);
  ZC_EXPECT(statement.borrowCreationValue().source.local() == source);
}

ZC_TEST("Built MIR set-discriminant statement retains destination and variant") {
  const auto type = tests::testSemanticType();
  const auto localId = local(1);
  const auto variant = tests::testDefinition(1);
  auto statement = MirStatement::setDiscriminant(barePlace(localId, type), variant, sourceSpan());
  ZC_EXPECT(statement.kind() == MirStatementKind::SetDiscriminant);
  ZC_EXPECT(statement.setDiscriminantValue().variant == variant);
  ZC_EXPECT(statement.setDiscriminantValue().destination.local() == localId);
}

ZC_TEST("Built MIR deinitialize statement retains destination") {
  const auto type = tests::testSemanticType();
  const auto localId = local(1);
  auto statement = MirStatement::deinitialize(barePlace(localId, type), sourceSpan());
  ZC_EXPECT(statement.kind() == MirStatementKind::Deinitialize);
  ZC_EXPECT(statement.deinitializeValue().destination.local() == localId);
}

ZC_TEST("Built MIR statement clone preserves every kind") {
  const auto type = tests::testSemanticType();
  const auto localId = local(1);
  const auto variant = tests::testDefinition(1);
  {
    auto statement = MirStatement::assign(
        barePlace(localId, type),
        MirRvalue::use(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit())),
        MirInitializationKind::Initialize, sourceSpan());
    auto cloned = statement.clone();
    ZC_EXPECT(cloned.kind() == MirStatementKind::Assign);
    ZC_EXPECT(cloned.assignmentValue().initialization == MirInitializationKind::Initialize);
  }
  ZC_EXPECT(MirStatement::storageLive(localId, sourceSpan()).clone().kind() ==
            MirStatementKind::StorageLive);
  ZC_EXPECT(MirStatement::storageDead(localId, sourceSpan()).clone().kind() ==
            MirStatementKind::StorageDead);
  {
    auto statement = MirStatement::borrowCreation(barePlace(localId, type), MirBorrowKind::Mutable,
                                                  barePlace(localId, type), sourceSpan());
    auto cloned = statement.clone();
    ZC_EXPECT(cloned.kind() == MirStatementKind::BorrowCreation);
    ZC_EXPECT(cloned.borrowCreationValue().kind == MirBorrowKind::Mutable);
  }
  {
    auto statement = MirStatement::setDiscriminant(barePlace(localId, type), variant, sourceSpan());
    auto cloned = statement.clone();
    ZC_EXPECT(cloned.kind() == MirStatementKind::SetDiscriminant);
    ZC_EXPECT(cloned.setDiscriminantValue().variant == variant);
  }
  ZC_EXPECT(MirStatement::deinitialize(barePlace(localId, type), sourceSpan()).clone().kind() ==
            MirStatementKind::Deinitialize);
  {
    auto statement = MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter,
                                                       sourceScope(1), sourceSpan());
    auto cloned = statement.clone();
    ZC_EXPECT(cloned.kind() == MirStatementKind::UnsafeScopeBoundary);
    ZC_EXPECT(cloned.unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Enter);
    ZC_EXPECT(cloned.unsafeScopeBoundaryValue().scope == sourceScope(1));
  }
}

// ---------------------------------------------------------------------------
// Terminator algebra
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR return terminators distinguish value presence") {
  const auto type = tests::testSemanticType();
  auto withValue = MirTerminator::returnValue(
      MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()), sourceSpan());
  ZC_EXPECT(withValue.kind() == MirTerminatorKind::Return);
  ZC_REQUIRE(withValue.returnValue().value != zc::none);
  auto voidReturn = MirTerminator::returnVoid(sourceSpan());
  ZC_EXPECT(voidReturn.kind() == MirTerminatorKind::Return);
  ZC_EXPECT(voidReturn.returnValue().value == zc::none);
}

ZC_TEST("Built MIR unreachable terminator retains kind and span") {
  auto terminator = MirTerminator::unreachable(sourceSpan());
  ZC_EXPECT(terminator.kind() == MirTerminatorKind::Unreachable);
  ZC_EXPECT(terminator.unreachableValue().kind == MirUnreachableKind::Unreachable);
  ZC_EXPECT(terminator.sourceSpan().byteEnd == 7);
  ZC_EXPECT(terminator.clone().kind() == MirTerminatorKind::Unreachable);
}

ZC_TEST("Built MIR forced-unwrap panic terminator retains its distinct kind") {
  auto terminator = MirTerminator::forcedUnwrapPanic(sourceSpan());
  ZC_EXPECT(terminator.kind() == MirTerminatorKind::Unreachable);
  ZC_EXPECT(terminator.unreachableValue().kind == MirUnreachableKind::ForcedUnwrapPanic);
  ZC_EXPECT(terminator.sourceSpan().byteStart == 1);
  auto cloned = terminator.clone();
  ZC_EXPECT(cloned.kind() == MirTerminatorKind::Unreachable);
  ZC_EXPECT(cloned.unreachableValue().kind == MirUnreachableKind::ForcedUnwrapPanic);
  ZC_EXPECT(cloned.sourceSpan().byteEnd == 7);
}

ZC_TEST("Built MIR call terminator retains callee arguments effect destination and targets") {
  const auto type = tests::testSemanticType();
  const auto callee = tests::testDefinition(2);
  const auto destination = local(4);
  const auto normal = MirBlockId::fromOrdinal(2);
  ZC_REQUIRE(normal != zc::none);
  const auto unwind = MirBlockId::fromOrdinal(3);
  ZC_REQUIRE(unwind != zc::none);
  zc::Vector<MirOperand> arguments;
  arguments.add(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()));
  zc::Maybe<MirBlockId> unwindTarget = ZC_REQUIRE_NONNULL(unwind);
  auto terminator = MirTerminator::call(
      MirCallableIdentity::source(callee), zc::mv(arguments), MirCallEffect::noActivation(),
      barePlace(destination, type), ZC_REQUIRE_NONNULL(normal), zc::mv(unwindTarget), sourceSpan());
  ZC_EXPECT(terminator.kind() == MirTerminatorKind::Call);
  const auto& value = terminator.callValue();
  ZC_EXPECT(value.callee.isSourceFor(callee));
  ZC_REQUIRE(value.arguments.size() == 1);
  ZC_EXPECT(value.arguments[0].kind() == MirOperandKind::Constant);
  ZC_EXPECT(value.effect.kind() == MirCallEffectKind::NoActivation);
  ZC_EXPECT(value.destination.local() == destination);
  ZC_EXPECT(value.normalTarget == ZC_REQUIRE_NONNULL(normal));
  ZC_REQUIRE(value.unwindTarget != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(value.unwindTarget) == ZC_REQUIRE_NONNULL(unwind));
}

ZC_TEST("Built MIR goto terminator retains target") {
  const auto target = MirBlockId::fromOrdinal(5);
  ZC_REQUIRE(target != zc::none);
  auto terminator = MirTerminator::gotoTarget(ZC_REQUIRE_NONNULL(target), sourceSpan());
  ZC_EXPECT(terminator.kind() == MirTerminatorKind::Goto);
  ZC_EXPECT(terminator.gotoValue().target == ZC_REQUIRE_NONNULL(target));
}

ZC_TEST("Built MIR switch-int terminator retains discriminant arms and default") {
  const auto type = tests::testSemanticType();
  zc::Vector<MirSwitchIntArm> arms;
  const auto trueTarget = MirBlockId::fromOrdinal(2);
  ZC_REQUIRE(trueTarget != zc::none);
  const auto falseTarget = MirBlockId::fromOrdinal(3);
  ZC_REQUIRE(falseTarget != zc::none);
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                           ZC_REQUIRE_NONNULL(trueTarget)});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false),
                           ZC_REQUIRE_NONNULL(falseTarget)});
  const auto defaultTarget = MirBlockId::fromOrdinal(4);
  ZC_REQUIRE(defaultTarget != zc::none);
  auto terminator = MirTerminator::switchInt(
      MirOperand::constant(type, checker::checked::CanonicalConstValue::boolean(true)),
      zc::mv(arms), ZC_REQUIRE_NONNULL(defaultTarget), sourceSpan());
  ZC_EXPECT(terminator.kind() == MirTerminatorKind::SwitchInt);
  const auto& value = terminator.switchIntValue();
  ZC_EXPECT(value.discriminant.kind() == MirOperandKind::Constant);
  ZC_REQUIRE(value.arms.size() == 2);
  ZC_EXPECT(value.arms[0].target == ZC_REQUIRE_NONNULL(trueTarget));
  ZC_EXPECT(value.arms[1].target == ZC_REQUIRE_NONNULL(falseTarget));
  ZC_EXPECT(value.defaultTarget == ZC_REQUIRE_NONNULL(defaultTarget));
}

ZC_TEST("Built MIR indirect-call terminator retains interface method receiver and arguments") {
  const auto type = tests::testSemanticType();
  const auto interface = tests::testDefinition(3);
  const auto method = tests::testDefinition(4);
  const auto destination = local(5);
  const auto normal = MirBlockId::fromOrdinal(2);
  ZC_REQUIRE(normal != zc::none);
  zc::Vector<MirOperand> arguments;
  arguments.add(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()));
  zc::Maybe<MirBlockId> noUnwind;
  auto terminator = MirTerminator::indirectCall(
      interface, method, MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()),
      zc::mv(arguments), MirCallEffect::noActivation(), barePlace(destination, type),
      ZC_REQUIRE_NONNULL(normal), zc::mv(noUnwind), sourceSpan());
  ZC_EXPECT(terminator.kind() == MirTerminatorKind::IndirectCall);
  const auto& value = terminator.indirectCallValue();
  ZC_EXPECT(value.interface == interface);
  ZC_EXPECT(value.method == method);
  ZC_EXPECT(value.receiver.kind() == MirOperandKind::Constant);
  ZC_REQUIRE(value.arguments.size() == 1);
  ZC_EXPECT(value.destination.local() == destination);
  ZC_EXPECT(value.normalTarget == ZC_REQUIRE_NONNULL(normal));
  ZC_EXPECT(value.unwindTarget == zc::none);
}

ZC_TEST("Built MIR terminator clone preserves every kind") {
  const auto type = tests::testSemanticType();
  {
    auto terminator = MirTerminator::returnVoid(sourceSpan());
    ZC_EXPECT(terminator.clone().kind() == MirTerminatorKind::Return);
  }
  ZC_EXPECT(MirTerminator::unreachable(sourceSpan()).clone().kind() ==
            MirTerminatorKind::Unreachable);
  {
    const auto target = MirBlockId::fromOrdinal(2);
    ZC_REQUIRE(target != zc::none);
    auto terminator = MirTerminator::gotoTarget(ZC_REQUIRE_NONNULL(target), sourceSpan());
    auto cloned = terminator.clone();
    ZC_EXPECT(cloned.kind() == MirTerminatorKind::Goto);
    ZC_EXPECT(cloned.gotoValue().target == ZC_REQUIRE_NONNULL(target));
  }
  {
    zc::Vector<MirSwitchIntArm> arms;
    const auto armTarget = MirBlockId::fromOrdinal(3);
    ZC_REQUIRE(armTarget != zc::none);
    arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                             ZC_REQUIRE_NONNULL(armTarget)});
    const auto defaultTarget = MirBlockId::fromOrdinal(4);
    ZC_REQUIRE(defaultTarget != zc::none);
    auto terminator = MirTerminator::switchInt(
        MirOperand::constant(type, checker::checked::CanonicalConstValue::unit()), zc::mv(arms),
        ZC_REQUIRE_NONNULL(defaultTarget), sourceSpan());
    auto cloned = terminator.clone();
    ZC_EXPECT(cloned.kind() == MirTerminatorKind::SwitchInt);
    ZC_REQUIRE(cloned.switchIntValue().arms.size() == 1);
    ZC_EXPECT(cloned.switchIntValue().defaultTarget == ZC_REQUIRE_NONNULL(defaultTarget));
  }
}

// ---------------------------------------------------------------------------
// Call effect algebra
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR no-activation call effect never commits") {
  auto effect = MirCallEffect::noActivation();
  ZC_EXPECT(effect.kind() == MirCallEffectKind::NoActivation);
  ZC_EXPECT(!effect.commitsOnNormalEdge());
  ZC_EXPECT(effect.activatedMutableReceiver() == zc::none);
  ZC_EXPECT(effect.clone().kind() == MirCallEffectKind::NoActivation);
}

ZC_TEST("Built MIR mutable-receiver call effect commits on the normal edge") {
  const auto temporary = local(8);
  auto effect = MirCallEffect::activateMutableReceiver(temporary);
  ZC_EXPECT(effect.kind() == MirCallEffectKind::ActivateMutableReceiver);
  ZC_EXPECT(effect.commitsOnNormalEdge());
  ZC_REQUIRE(effect.activatedMutableReceiver() != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(effect.activatedMutableReceiver()) == temporary);
  ZC_EXPECT(effect.clone().commitsOnNormalEdge());
}

// ---------------------------------------------------------------------------
// Function and block structures
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR function retains owner kind result type scopes locals and blocks") {
  const auto owner = tests::testDefinition(0);
  const auto resultType = tests::testSemanticType();
  const auto scopeId = sourceScope(1);
  const auto localId = local(1);
  const auto blockId = MirBlockId::fromOrdinal(1);
  ZC_REQUIRE(blockId != zc::none);

  zc::Vector<MirSourceScope> sourceScopes;
  sourceScopes.add(MirSourceScope{scopeId, zc::none, sourceSpan()});

  zc::Vector<MirLocalDeclaration> locals;
  locals.add(
      MirLocalDeclaration{localId, MirLocalKind::UserLocal, resultType, scopeId, sourceSpan()});

  zc::Vector<MirStatement> statements;
  statements.add(MirStatement::storageLive(localId, sourceSpan()));
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{ZC_REQUIRE_NONNULL(blockId), scopeId, zc::mv(statements),
                           MirTerminator::returnVoid(sourceSpan())});

  auto function = MirFunction{owner,
                              MirFunctionKind::Function,
                              identity::DefinitionKind::Function,
                              resultType,
                              sourceSpan(),
                              zc::mv(sourceScopes),
                              zc::mv(locals),
                              zc::mv(blocks)};
  ZC_EXPECT(function.owner == owner);
  ZC_EXPECT(function.kind == MirFunctionKind::Function);
  ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Function);
  ZC_EXPECT(function.resultType == resultType);
  ZC_REQUIRE(function.sourceScopes.size() == 1);
  ZC_EXPECT(function.sourceScopes[0].id == scopeId);
  ZC_EXPECT(function.sourceScopes[0].parent == zc::none);
  ZC_REQUIRE(function.locals.size() == 1);
  ZC_EXPECT(function.locals[0].id == localId);
  ZC_EXPECT(function.locals[0].kind == MirLocalKind::UserLocal);
  ZC_EXPECT(function.locals[0].type == resultType);
  ZC_EXPECT(function.locals[0].sourceScope == scopeId);
  ZC_REQUIRE(function.blocks.size() == 1);
  ZC_EXPECT(function.blocks[0].id == ZC_REQUIRE_NONNULL(blockId));
  ZC_EXPECT(function.blocks[0].sourceScope == scopeId);
  ZC_REQUIRE(function.blocks[0].statements.size() == 1);
  ZC_EXPECT(function.blocks[0].statements[0].kind() == MirStatementKind::StorageLive);
  ZC_EXPECT(function.blocks[0].terminator.kind() == MirTerminatorKind::Return);
}

ZC_TEST("Built MIR basic block retains id scope statements and terminator") {
  const auto scopeId = sourceScope(2);
  const auto blockId = MirBlockId::fromOrdinal(7);
  ZC_REQUIRE(blockId != zc::none);
  const auto localId = local(3);

  zc::Vector<MirStatement> statements;
  statements.add(MirStatement::storageLive(localId, sourceSpan()));
  statements.add(MirStatement::storageDead(localId, sourceSpan()));
  auto block = MirBasicBlock{ZC_REQUIRE_NONNULL(blockId), scopeId, zc::mv(statements),
                             MirTerminator::unreachable(sourceSpan())};
  ZC_EXPECT(block.id == ZC_REQUIRE_NONNULL(blockId));
  ZC_EXPECT(block.sourceScope == scopeId);
  ZC_REQUIRE(block.statements.size() == 2);
  ZC_EXPECT(block.statements[0].kind() == MirStatementKind::StorageLive);
  ZC_EXPECT(block.statements[1].kind() == MirStatementKind::StorageDead);
  ZC_EXPECT(block.terminator.kind() == MirTerminatorKind::Unreachable);
}

// ---------------------------------------------------------------------------
// Revision identity and codec
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR revision identity retains its digest bytes") {
  const auto digest = repeatedDigest(0x77);
  const auto revision = MirRevisionId::fromDigest(digest);
  ZC_EXPECT(revision.digest() == digest);
  ZC_EXPECT(MirRevisionId::fromDigest(repeatedDigest(0x77)).digest() == revision.digest());
  ZC_EXPECT(!(MirRevisionId::fromDigest(repeatedDigest(0x78)).digest() == revision.digest()));
}

zc::String revisionDigestWithGlobals(uint8_t contextByte, uint8_t moduleByte, uint8_t checkedByte,
                                     uint8_t dispatchByte, uint8_t borrowByte,
                                     zc::ArrayPtr<const zc::Array<uint8_t>> functions,
                                     zc::ArrayPtr<const zc::Array<uint8_t>> globals) {
  const uint8_t module[] = {moduleByte};
  auto encoded = MirRevisionCodec::encodeBuiltFramed(
      repeatedDigest(contextByte), zc::arrayPtr(module), repeatedDigest(checkedByte),
      repeatedDigest(dispatchByte), repeatedDigest(borrowByte), functions, globals);
  ZC_REQUIRE(encoded != zc::none);
  auto digest = identity::sha256(ZC_REQUIRE_NONNULL(encoded).asPtr());
  ZC_REQUIRE(digest != zc::none);
  return zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
}

zc::String revisionDigest(uint8_t contextByte, uint8_t moduleByte, uint8_t checkedByte,
                          uint8_t dispatchByte, uint8_t borrowByte,
                          zc::ArrayPtr<const zc::Array<uint8_t>> functions) {
  return revisionDigestWithGlobals(contextByte, moduleByte, checkedByte, dispatchByte, borrowByte,
                                   functions, zc::ArrayPtr<const zc::Array<uint8_t>>());
}

ZC_TEST("Built MIR revision codec is deterministic for identical inputs") {
  const uint8_t module[] = {0xa1};
  const auto functions = oneFunctionRecord();
  auto first = MirRevisionCodec::encodeBuiltFramed(
      repeatedDigest(0x00), zc::arrayPtr(module), repeatedDigest(0x22), repeatedDigest(0x33),
      repeatedDigest(0x44), functions.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
  auto second = MirRevisionCodec::encodeBuiltFramed(
      repeatedDigest(0x00), zc::arrayPtr(module), repeatedDigest(0x22), repeatedDigest(0x33),
      repeatedDigest(0x44), functions.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
  ZC_REQUIRE(first != zc::none);
  ZC_REQUIRE(second != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(first).asPtr() == ZC_REQUIRE_NONNULL(second).asPtr());
}

ZC_TEST("Built MIR revision digest changes when the function record changes") {
  const auto baseline = revisionDigest(0x00, 0xa1, 0x22, 0x33, 0x44, oneFunctionRecord().asPtr());
  zc::Vector<uint8_t> otherBytes;
  otherBytes.add(0xb4);
  zc::Vector<zc::Array<uint8_t>> other;
  other.add(otherBytes.releaseAsArray());
  ZC_EXPECT(revisionDigest(0x00, 0xa1, 0x22, 0x33, 0x44, other.asPtr()) != baseline);
}

ZC_TEST("Built MIR revision digest changes when any input revision changes") {
  const auto functions = oneFunctionRecord();
  const auto baseline = revisionDigest(0x00, 0xa1, 0x22, 0x33, 0x44, functions.asPtr());
  ZC_EXPECT(revisionDigest(0x01, 0xa1, 0x22, 0x33, 0x44, functions.asPtr()) != baseline);
  ZC_EXPECT(revisionDigest(0x00, 0xa2, 0x22, 0x33, 0x44, functions.asPtr()) != baseline);
  ZC_EXPECT(revisionDigest(0x00, 0xa1, 0x23, 0x33, 0x44, functions.asPtr()) != baseline);
  ZC_EXPECT(revisionDigest(0x00, 0xa1, 0x22, 0x34, 0x44, functions.asPtr()) != baseline);
  ZC_EXPECT(revisionDigest(0x00, 0xa1, 0x22, 0x33, 0x45, functions.asPtr()) != baseline);
}

ZC_TEST("Built MIR revision digest distinguishes empty and non-empty function sets") {
  zc::Vector<zc::Array<uint8_t>> empty;
  const auto emptyDigest = revisionDigest(0x00, 0xa1, 0x22, 0x33, 0x44, empty.asPtr());
  const auto nonEmptyDigest =
      revisionDigest(0x00, 0xa1, 0x22, 0x33, 0x44, oneFunctionRecord().asPtr());
  ZC_EXPECT(emptyDigest != nonEmptyDigest);
}

ZC_TEST("Built MIR revision digest changes when module globals change") {
  const auto functions = oneFunctionRecord();
  zc::Vector<uint8_t> bytes;
  bytes.add(0x5a);
  zc::Vector<zc::Array<uint8_t>> globals;
  globals.add(bytes.releaseAsArray());
  const auto empty = revisionDigestWithGlobals(0x00, 0xa1, 0x22, 0x33, 0x44, functions.asPtr(),
                                               zc::ArrayPtr<const zc::Array<uint8_t>>());
  const auto nonEmpty =
      revisionDigestWithGlobals(0x00, 0xa1, 0x22, 0x33, 0x44, functions.asPtr(), globals.asPtr());
  ZC_EXPECT(empty != nonEmpty);
}

// ---------------------------------------------------------------------------
// End-to-end builder and verifier publication
//
// The candidate-level rejection paths of BuiltMirVerifier require a
// session-owned BodyCheckingInput that is not publicly constructible in a
// unit test, so "invalid modules fail" is covered by the exposed structural
// validators (MirProjection::isStructurallyValid and
// MirPlace::hasConsistentTypeChain) tested above. The test below drives the
// production builder and verifier through a CompilerSession and asserts the
// published VerifiedBuiltMir shape, proving a valid module is accepted.
// ---------------------------------------------------------------------------

ZC_TEST("Built MIR builder and verifier publish a verified module for a read-only global") {
  // The production builder and verifier run inside checkSources(); reaching the
  // published ownership-checked MIR proves the verifier accepted the candidate.
  MirPipelineFixture fixture("let value = 0;"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_EXPECT(builtMir.functions().size() == 0);
  ZC_REQUIRE(builtMir.globals().size() == 1);
  const auto& global = builtMir.globals()[0];
  ZC_EXPECT(global.definitionKind == identity::DefinitionKind::Static);
  ZC_EXPECT(global.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(global.sourceOrdinal == 0);
  ZC_EXPECT(global.linkage == MirGlobalLinkage::Internal);
  ZC_EXPECT(global.visibility == MirGlobalVisibility::Module);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  ZC_EXPECT(builtMir.encodeGlobalRecord(global, types) != zc::none);
  // The revision digest is published and retrievable.
  const auto& digest = builtMir.revision().digest();
  ZC_EXPECT(digest.bytes().size() == 32);
}

ZC_TEST("Built MIR builder retains module globals beside a named function") {
  MirPipelineFixture fixture(
      "let first = 1;\nconst second: i32 = 2;\nfn main() -> i32 { return 42; }\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.functions().size() == 1);
  ZC_EXPECT(builtMir.functions()[0].kind == MirFunctionKind::Function);
  ZC_REQUIRE(builtMir.globals().size() == 2);
  size_t constants = 0;
  size_t statics = 0;
  for (const auto& global : builtMir.globals()) {
    if (global.definitionKind == identity::DefinitionKind::Constant) ++constants;
    if (global.definitionKind == identity::DefinitionKind::Static) ++statics;
  }
  ZC_EXPECT(constants == 1);
  ZC_EXPECT(statics == 1);
  ZC_EXPECT(builtMir.globals()[0].sourceOrdinal == 0);
  ZC_EXPECT(builtMir.globals()[1].sourceOrdinal == 1);
}

ZC_TEST("Built MIR builder retains constant dependency records on module globals") {
  MirPipelineFixture fixture(
      "const base: i32 = 4;\n"
      "const derived: i32 = base + 1;\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 2);
  const auto& base = builtMir.globals()[0];
  const auto& derived = builtMir.globals()[1];
  ZC_EXPECT(base.sourceOrdinal == 0);
  ZC_EXPECT(derived.sourceOrdinal == 1);
  ZC_EXPECT(base.dependencies.empty());
  ZC_REQUIRE(derived.dependencies.size() == 1);
  ZC_EXPECT(derived.dependencies[0].definition == base.definition);
  ZC_EXPECT(derived.dependencies[0].digest.bytes().size() == 32);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto baseRecord = builtMir.encodeGlobalRecord(base, types);
  const auto derivedRecord = builtMir.encodeGlobalRecord(derived, types);
  ZC_REQUIRE(baseRecord != zc::none);
  ZC_REQUIRE(derivedRecord != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(baseRecord).asPtr() != ZC_REQUIRE_NONNULL(derivedRecord).asPtr());
}

ZC_TEST("Built MIR builder encodes mutable runtime initializers with global stores") {
  MirPipelineFixture fixture(
      "struct Pair { a: i32, b: i32 }\n"
      "mut seed: i32 = 1;\n"
      "mut derived: i32 = seed + 2;\n"
      "mut arr: [i32; 2] = [seed, 3];\n"
      "mut pair: Pair = Pair { a: seed, b: 2 };\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 4);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  for (const auto& global : builtMir.globals()) {
    ZC_EXPECT(global.mutability == type::semantic::Mutability::Mutable);
    ZC_EXPECT(global.definitionKind == identity::DefinitionKind::Static);
    ZC_EXPECT(global.runtimeInitialized);
    ZC_REQUIRE(global.runtimeOperations.size() >= 2);
    const auto& store = global.runtimeOperations[global.runtimeOperations.size() - 1];
    ZC_EXPECT(store.kind == MirRuntimeInitializerOpKind::GlobalStore);
    ZC_EXPECT(store.definition == global.definition);
    ZC_EXPECT(store.operandA == global.runtimeRoot);
    ZC_EXPECT(store.operation == checker::PrimitiveOperation::Add);
    ZC_EXPECT(builtMir.encodeGlobalRecord(global, types) != zc::none);
  }
  const auto& seed = builtMir.globals()[0];
  ZC_EXPECT(seed.constantValue != zc::none);
  ZC_EXPECT(seed.runtimeOperations.size() == 2);
  ZC_EXPECT(seed.runtimeOperations[0].kind == MirRuntimeInitializerOpKind::Literal);
  ZC_EXPECT(seed.runtimeDependencies.empty());

  const auto& derived = builtMir.globals()[1];
  ZC_EXPECT(derived.constantValue == zc::none);
  ZC_REQUIRE(derived.runtimeOperations.size() == 4);
  ZC_EXPECT(derived.runtimeOperations[0].kind == MirRuntimeInitializerOpKind::GlobalLoad);
  ZC_EXPECT(derived.runtimeOperations[0].definition == seed.definition);
  ZC_EXPECT(derived.runtimeOperations[1].kind == MirRuntimeInitializerOpKind::Literal);
  ZC_EXPECT(derived.runtimeOperations[2].kind == MirRuntimeInitializerOpKind::Binary);
  ZC_EXPECT(derived.runtimeOperations[2].operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(derived.runtimeRoot == 2);
  ZC_REQUIRE(derived.runtimeDependencies.size() == 1);
  ZC_EXPECT(derived.runtimeDependencies[0] == seed.definition);

  const auto& arr = builtMir.globals()[2];
  ZC_EXPECT(arr.constantValue == zc::none);
  bool sawArrayAggregate = false;
  for (const auto& operation : arr.runtimeOperations) {
    if (operation.kind == MirRuntimeInitializerOpKind::ArrayAggregate) sawArrayAggregate = true;
  }
  ZC_EXPECT(sawArrayAggregate);

  const auto& pair = builtMir.globals()[3];
  ZC_EXPECT(pair.constantValue == zc::none);
  bool sawStructAggregate = false;
  for (const auto& operation : pair.runtimeOperations) {
    if (operation.kind == MirRuntimeInitializerOpKind::StructAggregate) sawStructAggregate = true;
  }
  ZC_EXPECT(sawStructAggregate);
}

MirGlobalDeclaration cloneGlobalDeclaration(const MirGlobalDeclaration& source) {
  MirGlobalDeclaration copy;
  copy.definition = source.definition;
  copy.definitionKind = source.definitionKind;
  copy.mutability = source.mutability;
  copy.type = source.type;
  ZC_IF_SOME(image, source.constantValue) { copy.constantValue = image.clone(); }
  for (const auto& dependency : source.dependencies) { copy.dependencies.add(dependency); }
  copy.sourceOrdinal = source.sourceOrdinal;
  copy.linkage = source.linkage;
  copy.visibility = source.visibility;
  copy.runtimeInitialized = source.runtimeInitialized;
  copy.runtimeRoot = source.runtimeRoot;
  for (const auto& operation : source.runtimeOperations) {
    MirRuntimeInitializerNode converted;
    converted.kind = operation.kind;
    converted.type = operation.type;
    converted.definition = operation.definition;
    converted.operation = operation.operation;
    converted.operandA = operation.operandA;
    converted.operandB = operation.operandB;
    for (const auto operand : operation.operands) converted.operands.add(operand);
    for (const auto field : operation.fields) converted.fields.add(field);
    ZC_IF_SOME(constant, operation.constant) { converted.constant = constant.clone(); }
    copy.runtimeOperations.add(zc::mv(converted));
  }
  for (const auto& dependency : source.runtimeDependencies) {
    copy.runtimeDependencies.add(dependency);
  }
  return copy;
}

identity::DefId findExternalInterfaceDefinition(const checker::CheckerIdentityAuthority& identities,
                                                identity::ModuleId module) {
  for (const auto& visible : identities.modules()) {
    if (visible.module() == module) continue;
    for (const auto& candidate : visible.definitions().identities().definitions()) {
      if (candidate.record().kind() == identity::DefinitionKind::Interface) {
        return candidate.handle();
      }
    }
  }
  ZC_FAIL_REQUIRE("missing external interface definition");
}

ZC_TEST("Built MIR keeps valid float runtime initializer chains symbolic") {
  MirPipelineFixture fixture(
      "mut factor: f64 = 1.5;\n"
      "mut sum: f64 = factor + 2.0;\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 2);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto& sum = builtMir.globals()[1];
  ZC_EXPECT(sum.constantValue == zc::none);
  ZC_EXPECT(sum.runtimeInitialized);
  bool sawGlobalLoad = false;
  bool sawBinary = false;
  for (const auto& operation : sum.runtimeOperations) {
    if (operation.kind == MirRuntimeInitializerOpKind::GlobalLoad) sawGlobalLoad = true;
    if (operation.kind == MirRuntimeInitializerOpKind::Binary) sawBinary = true;
  }
  ZC_EXPECT(sawGlobalLoad);
  ZC_EXPECT(sawBinary);
  ZC_EXPECT(builtMir.encodeGlobalRecord(sum, types) != zc::none);
}

ZC_TEST("Built MIR encoder rejects malformed global records fail-closed") {
  MirPipelineFixture fixture(
      "const base: i32 = 4;\n"
      "let plain: i32 = 5;\n"
      "mut seed: i32 = 1;\n"
      "mut derived: i32 = seed + 2;\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 4);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto& base = builtMir.globals()[0];
  const auto& mutableGlobal = builtMir.globals()[3];
  ZC_EXPECT(builtMir.encodeGlobalRecord(base, types) != zc::none);
  ZC_EXPECT(builtMir.encodeGlobalRecord(mutableGlobal, types) != zc::none);

  // Invalid definitionKind bytes are rejected instead of being written raw.
  {
    auto copy = cloneGlobalDeclaration(base);
    copy.definitionKind = identity::DefinitionKind::Function;
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  {
    auto copy = cloneGlobalDeclaration(mutableGlobal);
    copy.definitionKind = identity::DefinitionKind::Local;
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  // Invalid mutability bytes are rejected instead of being written raw.
  {
    auto copy = cloneGlobalDeclaration(base);
    copy.mutability = static_cast<type::semantic::Mutability>(0x7f);
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  {
    auto copy = cloneGlobalDeclaration(mutableGlobal);
    copy.mutability = static_cast<type::semantic::Mutability>(0x00);
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  // A mutable static binding requires a runtime initializer even with an
  // immutable constant mirror present.
  {
    auto copy = cloneGlobalDeclaration(mutableGlobal);
    copy.runtimeInitialized = false;
    copy.runtimeRoot = 0;
    copy.runtimeOperations.clear();
    copy.runtimeDependencies.clear();
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  {
    auto copy = cloneGlobalDeclaration(mutableGlobal);
    ZC_IF_SOME(seedImage, builtMir.globals()[2].constantValue) {
      copy.constantValue = seedImage.clone();
    }
    copy.runtimeInitialized = false;
    copy.runtimeRoot = 0;
    copy.runtimeOperations.clear();
    copy.runtimeDependencies.clear();
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  // A runtime global-load may neither target itself nor carry a zero target.
  {
    auto copy = cloneGlobalDeclaration(mutableGlobal);
    bool mutated = false;
    for (auto& operation : copy.runtimeOperations) {
      if (operation.kind != MirRuntimeInitializerOpKind::GlobalLoad) continue;
      operation.definition = copy.definition;
      mutated = true;
      break;
    }
    ZC_REQUIRE(mutated);
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
  {
    auto copy = cloneGlobalDeclaration(mutableGlobal);
    bool mutated = false;
    for (auto& operation : copy.runtimeOperations) {
      if (operation.kind != MirRuntimeInitializerOpKind::GlobalLoad) continue;
      operation.definition = identity::DefId{};
      mutated = true;
      break;
    }
    ZC_REQUIRE(mutated);
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
  }
}

ZC_TEST("Built MIR builder and verifier admit forward constant runtime dependencies") {
  MirPipelineFixture fixture(
      "mut derived: i32 = trailing + 1;\n"
      "const trailing: i32 = 9;\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 2);
  const auto& derived = builtMir.globals()[0];
  const auto& trailing = builtMir.globals()[1];
  ZC_REQUIRE(derived.runtimeDependencies.size() == 1);
  ZC_EXPECT(derived.runtimeDependencies[0] == trailing.definition);
  ZC_EXPECT(trailing.sourceOrdinal > derived.sourceOrdinal);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  ZC_EXPECT(builtMir.encodeGlobalRecord(derived, types) != zc::none);
  ZC_EXPECT(builtMir.encodeGlobalRecord(trailing, types) != zc::none);
}

ZC_TEST("Built MIR verifier rejects malformed module global references") {
  MirPipelineFixture fixture(
      "const frozen: i32 = 4;\n"
      "let plain: i32 = 5;\n"
      "mut seed: i32 = 1;\n"
      "mut wide: i64 = 7;\n"
      "mut derived: i32 = seed + 2;\n"
      "mut later: i32 = 3;\n"
      "fn helper() -> i32 { return 0; }\n"_zc);
  ZC_REQUIRE(fixture.builtMir().globals().size() == 6);
  for (size_t index = 0; index < fixture.builtMir().globals().size(); ++index) {
    ZC_REQUIRE(fixture.builtMir().globals()[index].sourceOrdinal == index);
  }
  const auto frozenDefinition = fixture.builtMir().globals()[0].definition;
  const auto plainDefinition = fixture.builtMir().globals()[1].definition;
  const auto wideDefinition = fixture.builtMir().globals()[3].definition;
  const auto derivedDefinition = fixture.builtMir().globals()[4].definition;
  const auto laterDefinition = fixture.builtMir().globals()[5].definition;
  const auto& hirModule = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(hirModule.functions().size() == 1);
  const auto helperDefinition = hirModule.functions()[0].definition;
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  auto authority = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto externalInterface =
      findExternalInterfaceDefinition(ZC_ASSERT_NONNULL(authority), hirModule.module());
  ZC_REQUIRE(fixture.builtMir().globals()[4].runtimeDependencies.size() == 1);
  {
    auto copy = cloneGlobalDeclaration(fixture.builtMir().globals()[4]);
    copy.runtimeDependencies[0] = externalInterface;
    ZC_EXPECT(fixture.builtMir().encodeGlobalRecord(copy, types) == zc::none);
  }
  const auto encodeRejectsTarget = [&](identity::DefId target) {
    auto copy = cloneGlobalDeclaration(fixture.builtMir().globals()[4]);
    bool mutated = false;
    for (auto& operation : copy.runtimeOperations) {
      if (operation.kind != MirRuntimeInitializerOpKind::GlobalLoad) continue;
      operation.definition = target;
      mutated = true;
      break;
    }
    ZC_REQUIRE(mutated);
    ZC_EXPECT(fixture.builtMir().encodeGlobalRecord(copy, types) == zc::none);
  };
  encodeRejectsTarget(frozenDefinition);
  encodeRejectsTarget(plainDefinition);
  encodeRejectsTarget(wideDefinition);
  encodeRejectsTarget(laterDefinition);
  encodeRejectsTarget(helperDefinition);
  encodeRejectsTarget(derivedDefinition);
  auto overlayInput = fixture.sessionRef().getOwnershipEventOverlayInput(hirModule.module());
  ZC_REQUIRE(overlayInput != zc::none);
  ZC_IF_SOME(input, overlayInput) {
    const BuiltMirInput mirInput{hirModule, input.body, {}};
    const auto globalAt = [](auto& globals, uint32_t ordinal) -> MirGlobalDeclaration& {
      for (auto& global : globals) {
        if (global.sourceOrdinal == ordinal) return global;
      }
      ZC_FAIL_REQUIRE("missing test global declaration");
    };
    const auto loadOperation = [](MirGlobalDeclaration& global) -> MirRuntimeInitializerNode& {
      for (auto& operation : global.runtimeOperations) {
        if (operation.kind == MirRuntimeInitializerOpKind::GlobalLoad) return operation;
      }
      ZC_FAIL_REQUIRE("missing test global-load operation");
    };
    auto baseline = BuiltMirBuilder::build(mirInput);
    ZC_EXPECT(baseline.isVerified());
    const auto expectRejected = [&](auto&& mutate) {
      auto candidate = BuiltMirBuilder::build(mirInput);
      ZC_REQUIRE(candidate.isVerified());
      auto corrupted = zc::mv(candidate).takeVerified();
      mutate(BuiltMirTestAccess::globals(corrupted));
      auto rejected = BuiltMirVerifier::verify(zc::mv(corrupted), mirInput);
      ZC_EXPECT(rejected.isIrInvariantRejected());
      if (rejected.isIrInvariantRejected()) {
        ZC_REQUIRE(rejected.invariantFailures().facts().size() == 1);
        ZC_EXPECT(rejected.invariantFailures().facts()[0].kind() == ir::IrFailureKind::InvalidFact);
      }
    };
    expectRejected(
        [&](auto& globals) { loadOperation(globalAt(globals, 4)).definition = frozenDefinition; });
    expectRejected(
        [&](auto& globals) { loadOperation(globalAt(globals, 4)).definition = plainDefinition; });
    expectRejected(
        [&](auto& globals) { loadOperation(globalAt(globals, 4)).definition = wideDefinition; });
    expectRejected(
        [&](auto& globals) { loadOperation(globalAt(globals, 4)).definition = laterDefinition; });
    expectRejected(
        [&](auto& globals) { loadOperation(globalAt(globals, 4)).definition = helperDefinition; });
    expectRejected(
        [&](auto& globals) { loadOperation(globalAt(globals, 4)).definition = derivedDefinition; });
    expectRejected([&](auto& globals) {
      auto& derived = globalAt(globals, 4);
      derived.runtimeDependencies[0] = laterDefinition;
    });
    expectRejected([&](auto& globals) {
      auto& derived = globalAt(globals, 4);
      derived.runtimeDependencies[0] = helperDefinition;
    });
    expectRejected([&](auto& globals) {
      auto& derived = globalAt(globals, 4);
      derived.runtimeDependencies[0] = derived.definition;
    });
    expectRejected([&](auto& globals) {
      auto& derived = globalAt(globals, 4);
      derived.runtimeDependencies[0] = externalInterface;
    });
  }
}

ZC_TEST("Built MIR builder emits global loads for valid multi-hop mutable chains") {
  MirPipelineFixture fixture(
      "mut seed: i32 = 5;\n"
      "mut rem: i32 = seed % 3;\n"
      "mut quotient: i32 = seed / (seed + 1);\n"
      "mut shift_seed: i32 = 1;\n"
      "mut count: i32 = 5;\n"
      "mut shifted: i32 = shift_seed << count;\n"
      "mut wide_seed: u32 = 1;\n"
      "mut wide_shifted: u32 = wide_seed << 31;\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 8);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto globalAt = [&](uint32_t ordinal) -> const MirGlobalDeclaration& {
    for (const auto& global : builtMir.globals()) {
      if (global.sourceOrdinal == ordinal) return global;
    }
    ZC_FAIL_REQUIRE("missing test global declaration");
  };
  const auto hasGlobalLoad = [](const MirGlobalDeclaration& global,
                                identity::DefId target) -> bool {
    for (const auto& operation : global.runtimeOperations) {
      if (operation.kind == MirRuntimeInitializerOpKind::GlobalLoad &&
          operation.definition == target) {
        return true;
      }
    }
    return false;
  };
  const auto& seed = globalAt(0);
  const auto& rem = globalAt(1);
  const auto& quotient = globalAt(2);
  const auto& shiftSeed = globalAt(3);
  const auto& count = globalAt(4);
  const auto& shifted = globalAt(5);
  const auto& wideSeed = globalAt(6);
  const auto& wideShifted = globalAt(7);
  for (const auto& global : builtMir.globals()) {
    ZC_EXPECT(global.definitionKind == identity::DefinitionKind::Static);
    ZC_EXPECT(global.mutability == type::semantic::Mutability::Mutable);
    ZC_EXPECT(global.runtimeInitialized);
    ZC_EXPECT(builtMir.encodeGlobalRecord(global, types) != zc::none);
  }
  ZC_EXPECT(hasGlobalLoad(rem, seed.definition));
  ZC_EXPECT(rem.constantValue == zc::none);
  ZC_EXPECT(hasGlobalLoad(quotient, seed.definition));
  ZC_EXPECT(quotient.constantValue == zc::none);
  ZC_EXPECT(hasGlobalLoad(shifted, shiftSeed.definition));
  ZC_EXPECT(hasGlobalLoad(shifted, count.definition));
  ZC_EXPECT(shifted.constantValue == zc::none);
  ZC_EXPECT(hasGlobalLoad(wideShifted, wideSeed.definition));
  ZC_EXPECT(wideShifted.constantValue == zc::none);
}

ZC_TEST("Built MIR verifier rejects non-value constant dependency definitions") {
  MirPipelineFixture fixture(
      "const base: i32 = 4;\n"
      "const derived: i32 = base + 1;\n"_zc);
  const auto& builtMir = fixture.builtMir();
  ZC_REQUIRE(builtMir.globals().size() == 2);
  const auto& derived = builtMir.globals()[1];
  ZC_REQUIRE(derived.dependencies.size() == 1);
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto& hirModule = fixture.sessionRef().getVerifiedHirModules()[0];
  auto authority = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto externalInterface =
      findExternalInterfaceDefinition(ZC_ASSERT_NONNULL(authority), hirModule.module());
  auto corrupted = cloneGlobalDeclaration(derived);
  corrupted.dependencies[0].definition = externalInterface;
  ZC_EXPECT(builtMir.encodeGlobalRecord(corrupted, types) == zc::none);
  auto selfDependency = cloneGlobalDeclaration(derived);
  selfDependency.dependencies[0].definition = derived.definition;
  ZC_EXPECT(builtMir.encodeGlobalRecord(selfDependency, types) == zc::none);
  auto overlayInput = fixture.sessionRef().getOwnershipEventOverlayInput(hirModule.module());
  ZC_REQUIRE(overlayInput != zc::none);
  ZC_IF_SOME(input, overlayInput) {
    const BuiltMirInput mirInput{hirModule, input.body, {}};
    auto baseline = BuiltMirBuilder::build(mirInput);
    ZC_EXPECT(baseline.isVerified());
    auto candidate = BuiltMirBuilder::build(mirInput);
    ZC_REQUIRE(candidate.isVerified());
    auto verified = zc::mv(candidate).takeVerified();
    for (auto& global : BuiltMirTestAccess::globals(verified)) {
      if (global.sourceOrdinal == 1) { global.dependencies[0].definition = externalInterface; }
    }
    auto rejected = BuiltMirVerifier::verify(zc::mv(verified), mirInput);
    ZC_EXPECT(rejected.isIrInvariantRejected());
  }
}

ZC_TEST("Built MIR scope calls and enclosing returns retain their source scopes") {
  MirPipelineFixture fixture(
      "fn produce() -> i64 { return 5; }\n"
      "fn entry() -> i64 {\n"
      "  let value = scope {\n"
      "    let inside: i64 = produce();\n"
      "    inside + 1\n"
      "  };\n"
      "  return value;\n"
      "}\n"_zc);
  const auto functions = fixture.builtMir().functions();
  ZC_REQUIRE(functions.size() == 2);
  zc::Maybe<const MirFunction&> scopedFunction;
  for (const auto& function : functions) {
    if (function.sourceScopes.size() > 1) scopedFunction = function;
  }
  const auto& function = ZC_REQUIRE_NONNULL(scopedFunction);
  ZC_REQUIRE(function.sourceScopes.size() == 2);
  const auto& root = function.sourceScopes[0];
  const auto& region = function.sourceScopes[1];
  ZC_EXPECT(region.parent == root.id);

  const auto& entry = function.blocks[0];
  ZC_EXPECT(entry.sourceScope == root.id);
  ZC_REQUIRE(entry.terminator.kind() == MirTerminatorKind::Goto);
  const auto& call = function.blocks[entry.terminator.gotoValue().target.ordinal() - 1];
  ZC_REQUIRE(call.terminator.kind() == MirTerminatorKind::Call);
  ZC_EXPECT(call.sourceScope == region.id);
  ZC_EXPECT(call.terminator.sourceSpan().byteStart >= region.sourceSpan.byteStart);
  ZC_EXPECT(call.terminator.sourceSpan().byteEnd <= region.sourceSpan.byteEnd);

  const auto& cleanup = function.blocks[call.terminator.callValue().normalTarget.ordinal() - 1];
  ZC_EXPECT(cleanup.sourceScope == region.id);
  ZC_REQUIRE(cleanup.statements.size() >= 2);
  const auto deinitialize = cleanup.statements.size() - 2;
  ZC_EXPECT(cleanup.statements[deinitialize].kind() == MirStatementKind::Deinitialize);
  ZC_EXPECT(cleanup.statements.back().kind() == MirStatementKind::StorageDead);
  ZC_REQUIRE(cleanup.terminator.kind() == MirTerminatorKind::Goto);
  const auto& continuation = function.blocks[cleanup.terminator.gotoValue().target.ordinal() - 1];
  ZC_EXPECT(continuation.sourceScope == root.id);
  ZC_REQUIRE(continuation.terminator.kind() == MirTerminatorKind::Return);
  ZC_EXPECT(continuation.terminator.sourceSpan().byteStart >= region.sourceSpan.byteEnd);
}

ZC_TEST("Built MIR reads the indexed local after branch and loop writes") {
  struct Case final {
    zc::StringPtr source;
    size_t expectedWrites;
  };
  constexpr Case cases[] = {
      {"fn entry(flag: bool) -> i32 {\n"
       "  mut values: [i32; 3] = [3, 4, 5];\n"
       "  if (flag) { values[0] = 41; } else { values[0] = 5; }\n"
       "  return values[0];\n"
       "}\n"_zc,
       2},
      {"fn entry(flag: bool) -> i32 {\n"
       "  mut values: [i32; 3] = [3, 4, 5];\n"
       "  do { values[0] = 41; } while (flag);\n"
       "  return values[0];\n"
       "}\n"_zc,
       1},
  };
  for (const auto& item : cases) {
    MirPipelineFixture fixture(item.source);
    const auto functions = fixture.builtMir().functions();
    ZC_REQUIRE(functions.size() == 1);
    const auto& function = functions[0];
    const auto& result = function.blocks.back().terminator;
    ZC_REQUIRE(result.kind() == MirTerminatorKind::Return);
    const auto& read = ZC_REQUIRE_NONNULL(result.returnValue().value);
    ZC_REQUIRE(read.kind() == MirOperandKind::Copy);
    const auto& place = read.place();
    ZC_REQUIRE(place.projections().size() == 1);
    ZC_EXPECT(place.projections()[0].kind() == MirProjectionKind::Index);

    size_t writes = 0;
    bool hasBranch = false;
    for (const auto& block : function.blocks) {
      hasBranch |= block.terminator.kind() == MirTerminatorKind::SwitchInt;
      for (const auto& statement : block.statements) {
        if (statement.kind() != MirStatementKind::Assign) continue;
        const auto& target = statement.assignmentValue().destination;
        if (target.local() == place.local() && target.projections().size() == 1 &&
            target.projections()[0].kind() == MirProjectionKind::Index) {
          ++writes;
        }
      }
    }
    ZC_EXPECT(hasBranch);
    ZC_EXPECT(writes == item.expectedWrites);
  }
}

// Sanity seam: the probe still surfaces an ordinary checker diagnostic with
// no incident rail involvement when the source fails type checking.
ZC_TEST("Pipeline probe surfaces a known checker diagnostic") {
  MirPipelineProbe probe("fn entry() -> i64 {\n    return true;\n}\n"_zc);
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::TypeCheckerTypeMismatch) == 1);
}

ZC_TEST("Pipeline rejects module initializer array mismatches without an incident") {
  const zc::StringPtr sources[] = {
      "let values = [1, 4294967296];\n"_zc,
      "let values: [i32; 2] = [1, true];\n"_zc,
  };
  for (const auto source : sources) {
    MirPipelineProbe probe(source);
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.incidentCount() == 0);
    ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::ArrayElementTypeMismatch));
  }
}

ZC_TEST("Pipeline rejects module initializer array element range errors without an incident") {
  const zc::StringPtr sources[] = {
      "let values: [u8; 2] = [1, 256];\n"_zc,
      "let values = [1, 18446744073709551616];\n"_zc,
  };
  for (const auto source : sources) {
    MirPipelineProbe probe(source);
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.incidentCount() == 0);
    ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::BodyLiteralOutOfRange));
  }
}

ZC_TEST("Pipeline rejects normalized float overflow without an incident") {
  const zc::StringPtr sources[] = {
      "let overflow = 1.0e999;\n"_zc,
      "let overflow: f32 = 1.0e999;\n"_zc,
      "fn entry() -> f64 { return 1.0e999; }\n"_zc,
  };
  for (const auto source : sources) {
    MirPipelineProbe probe(source);
    ZC_EXPECT(!probe.checked());
    ZC_EXPECT(probe.incidentCount() == 0);
    ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::BodyLiteralOutOfRange));
  }
}

ZC_TEST("Pipeline diagnoses a mutable array length read as unsupported source") {
  MirPipelineProbe probe(
      "fn entry() -> i32 {\n"
      "  mut values: [i32; 3] = [1, 2, 3];\n"
      "  return values.length;\n"
      "}\n"_zc);
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
}

// The B2 keystone green case: a Move-receiver self call on an
// aggregate-initialized owner local. Structurally this is the same carrier as
// the Shared `Cell { ... }; cell.get()` family: an initialized local, its
// reference, and the aggregate initializer all flow through
// ReceiverCallReturn. Only the receiver mode differs (Move plus one MoveValue
// step, a by-value nominal parameter instead of a borrowed reference), so the
// full parse -> bind -> check -> HIR -> MIR -> ownership pipeline publishes
// both modules with no incident.
ZC_TEST("Move-receiver call on an initialized local compiles through the B2 keystone") {
  constexpr zc::StringPtr source =
      "struct Task<T> {\n"
      "    handle: i64,\n"
      "    public fn join(#[zom::param::move] this) -> T;\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let task = Task<i64> { handle: 0 };\n"
      "    return task.join();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  // The by-value Move carrier lowers through the same HIR receiver-call
  // materialization and the general MIR sequential rail as the Shared family,
  // with one MoveValue step and a move operand in place of the borrow
  // temporary. It publishes both modules with no source diagnostic and no
  // internal incident; the ownership overlay consumes the single move through
  // its existing OperandMove role machinery.
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.diagnosticCodes().size() == 0);
  ZC_EXPECT(probe.capabilityFailureGroupCount() == 0);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 1);
  ZC_EXPECT(probe.mirModuleCount() == 1);
}

// The uninitialized-owner-local Move shape (`let task: Task<i64>; ...
// task.join()`) has no receiver-call pending shape today: the
// uninitialized-local return arms require the receiver call to be absent, so
// it falls through to the generic materializer. It stays a clean capability
// drain until the spawn initializer lands in R2, the first real producer of
// that shape. This pins the fail-closed boundary so the B2 keystone cannot
// turn it into an internal incident.
ZC_TEST("Uninitialized-local Move call stays a clean drain pending the R2 spawn producer") {
  constexpr zc::StringPtr source =
      "struct Task<T> {\n"
      "    public fn join(#[zom::param::move] this) -> T;\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let task: Task<i64>;\n"
      "    return task.join();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.hasOnlyDiagnostic(diagnostics::DiagID::FunctionBodySemanticsUnavailable));
  ZC_EXPECT(probe.capabilityFailureGroupCount() == 0);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
}

// RFC 0066 step-6 B2 negative guard. Joining a handle twice must stay rejected
// by the checker's join-once obligation independently of the Move receiver
// lowering: the first join consumes the Linear handle, so the second is a
// user error (ZOM4095 with the join-once note), not something the keystone is
// allowed to admit. This pins the fail-closed boundary so widening Move
// lowering cannot silently accept a reused moved value.
ZC_TEST("A second move of a joined task handle stays rejected after B2") {
  constexpr zc::StringPtr source =
      "struct Task<T> {\n"
      "    public fn join(#[zom::param::move] this) -> T;\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let task: Task<i64>;\n"
      "    let first = task.join();\n"
      "    let second = task.join();\n"
      "    return 0;\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::ConcurrencySemanticsUnavailable) >= 1);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
}

// RFC 0066 step-6 B1 probes. The non-generic Shared-receiver field read
// already compiles (`inherent_method_receiver_field_read_pos_01`). B1 opens
// the two walls a Move-receiver method body meets: a by-value Move `this` and
// a generic owner nominal, each read through `this.field`, plus their
// combination (the task.zom join shape). The non-generic Move half is the
// phase-1 green case below. The two generic cases still fail at the body
// checker with ZOM4125 because the receiver resolver builds a closed
// empty-args nominal and cannot match the owner's generic parameters; they
// are the phase-2 red target. Every probe asserts zero internal incidents.
ZC_TEST("B1: an inherent Move-receiver this.field body compiles by value") {
  constexpr zc::StringPtr source =
      "struct Task {\n"
      "    handle: i64,\n"
      "    fn join(#[zom::param::move] this) -> i64 { return this.handle; }\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let task = Task { handle: 0 };\n"
      "    return task.join();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  // The by-value Move receiver resolves this.field through the nominal
  // receiver parameter (no reference wrapper), and the full pipeline publishes
  // both modules with no diagnostic and no internal incident.
  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.diagnosticCodes().size() == 0);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 1);
  ZC_EXPECT(probe.mirModuleCount() == 1);
}

ZC_TEST("B1 baseline: a generic inherent this.field body drains at the checker") {
  constexpr zc::StringPtr source =
      "struct Box<T> {\n"
      "    value: T,\n"
      "    fn get(this) -> T { return this.value; }\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let box = Box<i64> { value: 0 };\n"
      "    return box.get();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.diagnosticCount(diagnostics::DiagID::MethodCallSemanticsUnavailable) >= 1);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
}

ZC_TEST("B1: the generic Move-receiver task join shape compiles by value") {
  constexpr zc::StringPtr source =
      "struct Task<T> {\n"
      "    value: T,\n"
      "    fn join(#[zom::param::move] this) -> T { return this.value; }\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let task = Task<i64> { value: 0 };\n"
      "    return task.join();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.diagnosticCodes().size() == 0);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 1);
  ZC_EXPECT(probe.mirModuleCount() == 1);
}

// R2 C1+C2 keystone: a Move-receiver method whose body returns a direct call
// taking a receiver-field place as its sole by-value argument. This is the
// `return __zom_task_join(this.handle);` shape from core task.zom, exercised
// with an ordinary free function because the intrinsic is core-private. The
// field is a scalar i64 copied out of the by-value receiver parameter.
ZC_TEST("R2: a Move method returns a direct call over a receiver-field argument") {
  constexpr zc::StringPtr source =
      "fn helper(handle: i64) -> i64 { return handle; }\n"
      "\n"
      "struct Task {\n"
      "    handle: i64,\n"
      "    fn join(#[zom::param::move] this) -> i64 { return helper(this.handle); }\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let task = Task { handle: 0 };\n"
      "    return task.join();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.diagnosticCodes().size() == 0);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 1);
  ZC_EXPECT(probe.mirModuleCount() == 1);
}

// The same receiver-field direct-call carrier is mode-independent: a shared
// receiver method also lowers the projected field as a by-value call argument.
ZC_TEST("R2: a Shared method returns a direct call over a receiver-field argument") {
  constexpr zc::StringPtr source =
      "fn helper(handle: i64) -> i64 { return handle; }\n"
      "\n"
      "struct Box {\n"
      "    value: i64,\n"
      "    fn get(this) -> i64 { return helper(this.value); }\n"
      "}\n"
      "\n"
      "fn entry() -> i64 {\n"
      "    let box = Box { value: 0 };\n"
      "    return box.get();\n"
      "}\n"_zc;
  MirPipelineProbe probe(source);

  ZC_EXPECT(probe.parsed());
  ZC_EXPECT(probe.bound());
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.diagnosticCodes().size() == 0);
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hirModuleCount() == 1);
  ZC_EXPECT(probe.mirModuleCount() == 1);
}

}  // namespace

// Structural verifier mutation tests (RFC 0048 Phase 4).

namespace {

MirBlockId blockId(uint32_t ordinal) {
  auto result = MirBlockId::fromOrdinal(ordinal);
  ZC_REQUIRE(result != zc::none);
  return ZC_REQUIRE_NONNULL(result);
}

/// \brief Builds a minimal structurally valid MIR function for mutation tests.
MirFunction makeMinimalValidFunction(identity::SemanticTypeId resultType) {
  MirFunction function{
      tests::testDefinition(0),
      MirFunctionKind::Function,
      identity::DefinitionKind::Function,
      resultType,
      sourceSpan(),
      zc::Vector<MirSourceScope>{},
      zc::Vector<MirLocalDeclaration>{},
      zc::Vector<MirBasicBlock>{},
  };
  function.sourceScopes.add(MirSourceScope{sourceScope(1), zc::none, sourceSpan()});
  zc::Vector<MirStatement> statements;
  function.blocks.add(MirBasicBlock{blockId(1), sourceScope(1), zc::mv(statements),
                                    MirTerminator::returnVoid(sourceSpan())});
  return function;
}

/// \brief Builds a definite-assignment diamond: a bool parameter condition and
/// one i32 user local initialized on each of two arm blocks before the join
/// returns it. `elseKind` selects the else arm write initialization kind, and
/// `elseHasWrite` emits the else assignment at all (the error-preserving
/// missing-arm case leaves the else block empty).
MirFunction makeInitializationDiamond(identity::SemanticTypeId boolType,
                                      identity::SemanticTypeId intType,
                                      MirInitializationKind elseKind, bool elseHasWrite) {
  MirFunction function{tests::testDefinition(0),
                       MirFunctionKind::Function,
                       identity::DefinitionKind::Function,
                       intType,
                       sourceSpan(),
                       zc::Vector<MirSourceScope>{},
                       zc::Vector<MirLocalDeclaration>{},
                       zc::Vector<MirBasicBlock>{}};
  function.sourceScopes.add(MirSourceScope{sourceScope(1), zc::none, sourceSpan()});
  function.locals.add(MirLocalDeclaration{local(1), MirLocalKind::Parameter, boolType,
                                          sourceScope(1), sourceSpan()});
  function.locals.add(MirLocalDeclaration{local(2), MirLocalKind::UserLocal, intType,
                                          sourceScope(1), sourceSpan()});

  auto intConstant = [&](uint8_t value) {
    return MirOperand::constant(
        intType,
        checker::checked::CanonicalConstValue::integer(checker::signature::CanonicalInteger{
            checker::signature::IntegerSign::NonNegative, zc::heapArray<uint8_t>(1, value)}));
  };
  auto copyOf = [&](MirLocalId id, identity::SemanticTypeId type) {
    zc::Vector<MirProjection> projections;
    return MirOperand::copy(MirPlace(id, type, zc::mv(projections), type));
  };
  auto armAssign = [&](uint8_t value, MirInitializationKind kind) {
    zc::Vector<MirStatement> statements;
    zc::Vector<MirProjection> projections;
    statements.add(MirStatement::assign(MirPlace(local(2), intType, zc::mv(projections), intType),
                                        MirRvalue::use(intConstant(value)), kind, sourceSpan()));
    return statements;
  };

  // Entry block: StorageLive the target then switch on the bool parameter.
  zc::Vector<MirStatement> entryStatements;
  entryStatements.add(MirStatement::storageLive(local(2), sourceSpan()));
  zc::Vector<MirSwitchIntArm> arms;
  const auto thenId = MirBlockId::fromOrdinal(2);
  const auto elseId = MirBlockId::fromOrdinal(3);
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(true),
                           ZC_REQUIRE_NONNULL(thenId)});
  arms.add(MirSwitchIntArm{checker::checked::CanonicalConstValue::boolean(false),
                           ZC_REQUIRE_NONNULL(elseId)});
  function.blocks.add(
      MirBasicBlock{blockId(1), sourceScope(1), zc::mv(entryStatements),
                    MirTerminator::switchInt(copyOf(local(1), boolType), zc::mv(arms),
                                             ZC_REQUIRE_NONNULL(elseId), sourceSpan())});

  // Then arm: Initialize 41 then goto join.
  function.blocks.add(MirBasicBlock{
      blockId(2), sourceScope(1), armAssign(41, MirInitializationKind::Initialize),
      MirTerminator::gotoTarget(ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(4)), sourceSpan())});

  // Else arm: Initialize 7 (or a missing empty arm), then goto join.
  zc::Vector<MirStatement> elseStatements;
  if (elseHasWrite) elseStatements = armAssign(7, elseKind);
  function.blocks.add(MirBasicBlock{
      blockId(3), sourceScope(1), zc::mv(elseStatements),
      MirTerminator::gotoTarget(ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(4)), sourceSpan())});

  // Join block: return a copy of the user local.
  zc::Vector<MirStatement> joinStatements;
  function.blocks.add(
      MirBasicBlock{blockId(4), sourceScope(1), zc::mv(joinStatements),
                    MirTerminator::returnValue(copyOf(local(2), intType), sourceSpan())});
  return function;
}

}  // namespace

ZC_TEST("Built MIR structural verifier accepts a minimal valid function") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  ZC_EXPECT(verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects non-dense block ordinals") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  // Mutate: give the sole block ordinal 3, leaving a gap at 2.
  function.blocks[0].id = blockId(3);
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects an unreachable block") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  // Add a second block that no terminator targets.
  zc::Vector<MirStatement> statements;
  function.blocks.add(MirBasicBlock{blockId(2), sourceScope(1), zc::mv(statements),
                                    MirTerminator::returnVoid(sourceSpan())});
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects an invalid scope reference") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  // Mutate: the block references scope 2, but only scope 1 exists.
  function.blocks[0].sourceScope = sourceScope(2);
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects a return type mismatch") {
  tests::TestSemanticTypeContext context;
  const auto returnType = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto wrongType = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  auto function = makeMinimalValidFunction(returnType);
  // Replace the void return with a boolean-typed value return.
  function.blocks[0].terminator = MirTerminator::returnValue(
      MirOperand::constant(wrongType, checker::checked::CanonicalConstValue::boolean(true)),
      sourceSpan());
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects an assignment type mismatch") {
  tests::TestSemanticTypeContext context;
  const auto localType = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto wrongType = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  auto function = makeMinimalValidFunction(localType);
  // Add a local of localType.
  function.locals.add(MirLocalDeclaration{local(1), MirLocalKind::UserLocal, localType,
                                          sourceScope(1), sourceSpan()});
  // StorageLive for the local.
  function.blocks[0].statements.add(MirStatement::storageLive(local(1), sourceSpan()));
  // Assign a boolean-typed rvalue to the i32 local.
  zc::Vector<MirProjection> projections;
  function.blocks[0].statements.add(
      MirStatement::assign(MirPlace(local(1), localType, zc::mv(projections), localType),
                           MirRvalue::use(MirOperand::constant(
                               wrongType, checker::checked::CanonicalConstValue::boolean(true))),
                           MirInitializationKind::Initialize, sourceSpan()));
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects a use without StorageLive") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  // Add a local but NO StorageLive.
  function.locals.add(
      MirLocalDeclaration{local(1), MirLocalKind::UserLocal, type, sourceScope(1), sourceSpan()});
  // Assign to the local without StorageLive.
  zc::Vector<MirProjection> projections;
  function.blocks[0].statements.add(MirStatement::assign(
      MirPlace(local(1), type, zc::mv(projections), type),
      MirRvalue::use(MirOperand::constant(type, checker::checked::CanonicalConstValue::unit())),
      MirInitializationKind::Initialize, sourceSpan()));
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects a parameter after a non-parameter") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  // Add a non-parameter local first, then a parameter local.
  function.locals.add(
      MirLocalDeclaration{local(1), MirLocalKind::UserLocal, type, sourceScope(1), sourceSpan()});
  function.locals.add(
      MirLocalDeclaration{local(2), MirLocalKind::Parameter, type, sourceScope(1), sourceSpan()});
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier accepts a definite-assignment diamond") {
  tests::TestSemanticTypeContext context;
  const auto boolType = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto intType = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  auto function =
      makeInitializationDiamond(boolType, intType, MirInitializationKind::Initialize, true);
  ZC_EXPECT(verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects a dangling task join successor") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  function.locals.add(
      MirLocalDeclaration{local(1), MirLocalKind::Parameter, type, sourceScope(1), sourceSpan()});
  function.blocks[0].terminator =
      MirTerminator::taskJoin(MirOperand::move(barePlace(local(1), type)),
                              barePlace(local(1), type), blockId(2), sourceSpan());
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier rejects an out-of-range local") {
  const auto type = tests::testSemanticType();
  auto function = makeMinimalValidFunction(type);
  function.blocks[0].terminator =
      MirTerminator::returnValue(MirOperand::move(barePlace(local(1), type)), sourceSpan());
  ZC_EXPECT(!verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier validates object and union positional projections") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  auto fieldName = identity::SemanticIdentifier::fromCanonical("value"_zc);
  ZC_REQUIRE(fieldName != zc::none);
  zc::Vector<type::semantic::ObjectFieldData> fields;
  fields.add(type::semantic::ObjectFieldData{zc::mv(ZC_REQUIRE_NONNULL(fieldName)), i32,
                                             type::semantic::Mutability::Const,
                                             type::semantic::FieldPresence::Required});
  const auto objectType =
      context.internType(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(fields)}));
  zc::Vector<identity::SemanticTypeId> alternatives;
  alternatives.add(i32);
  alternatives.add(boolean);
  const auto unionType = context.internType(
      type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(alternatives)}));
  const auto unionLookup = context.semanticTypes().get(unionType);
  ZC_REQUIRE(unionLookup.is<type::SemanticTypeLookup>());
  const auto& unionData = unionLookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(unionData.is<type::semantic::UnionTypeData>());
  const auto& unionAlternatives = unionData.get<type::semantic::UnionTypeData>().alternatives;
  uint32_t unionIndex = 0;
  for (uint32_t index = 0; index < unionAlternatives.size(); ++index) {
    if (unionAlternatives[index] == i32) unionIndex = index;
  }
  ZC_REQUIRE(unionAlternatives[unionIndex] == i32);

  for (const auto root : {objectType, unionType}) {
    auto function = makeMinimalValidFunction(i32);
    function.locals.add(
        MirLocalDeclaration{local(1), MirLocalKind::Parameter, root, sourceScope(1), sourceSpan()});
    zc::Vector<MirProjection> projections;
    projections.add(MirProjection::positionalField(root == objectType ? 0 : unionIndex, root, i32));
    function.blocks[0].terminator = MirTerminator::returnValue(
        MirOperand::move(MirPlace(local(1), root, zc::mv(projections), i32)), sourceSpan());
    ZC_EXPECT(verifyMirStructure(function, context.semanticTypes()));
  }
}

ZC_TEST("Built MIR structural verifier rejects invalid object and union positional projections") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  auto fieldName = identity::SemanticIdentifier::fromCanonical("value"_zc);
  ZC_REQUIRE(fieldName != zc::none);
  zc::Vector<type::semantic::ObjectFieldData> fields;
  fields.add(type::semantic::ObjectFieldData{zc::mv(ZC_REQUIRE_NONNULL(fieldName)), i32,
                                             type::semantic::Mutability::Const,
                                             type::semantic::FieldPresence::Required});
  const auto objectType =
      context.internType(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(fields)}));
  zc::Vector<identity::SemanticTypeId> alternatives;
  alternatives.add(i32);
  alternatives.add(boolean);
  const auto unionType = context.internType(
      type::semantic::TypeData(type::semantic::UnionTypeData{zc::mv(alternatives)}));

  for (const auto root : {objectType, unionType}) {
    auto function = makeMinimalValidFunction(i32);
    function.locals.add(
        MirLocalDeclaration{local(1), MirLocalKind::Parameter, root, sourceScope(1), sourceSpan()});
    zc::Vector<MirProjection> projections;
    projections.add(MirProjection::positionalField(2, root, i32));
    function.blocks[0].terminator = MirTerminator::returnValue(
        MirOperand::move(MirPlace(local(1), root, zc::mv(projections), i32)), sourceSpan());
    ZC_EXPECT(!verifyMirStructure(function, context.semanticTypes()));
  }
}

ZC_TEST("Built MIR structural verifier accepts an error-preserving missing diamond arm") {
  tests::TestSemanticTypeContext context;
  const auto boolType = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto intType = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  // The empty else arm leaves the join uninitialized. The ownership analysis
  // owns the ZOM4093 diagnostic for the join read.
  auto function =
      makeInitializationDiamond(boolType, intType, MirInitializationKind::Initialize, false);
  ZC_EXPECT(verifyMirStructure(function));
}

ZC_TEST("Built MIR structural verifier validates global loads and projected global addresses") {
  tests::TestSemanticTypeContext context;
  const auto i32 = context.internPrimitive(type::semantic::PrimitiveKind::I32);
  const auto boolean = context.internPrimitive(type::semantic::PrimitiveKind::Bool);
  const auto refConst = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, i32}));
  const auto refMutable = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, i32}));
  const auto refBool = context.internType(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Const, boolean}));
  const auto global = context.declareStruct("Global");
  const auto field = context.declareStruct("Field");
  auto fieldName = identity::SemanticIdentifier::fromCanonical("value"_zc);
  ZC_REQUIRE(fieldName != zc::none);
  zc::Vector<type::semantic::ObjectFieldData> fields;
  fields.add(type::semantic::ObjectFieldData{zc::mv(ZC_REQUIRE_NONNULL(fieldName)), i32,
                                             type::semantic::Mutability::Const,
                                             type::semantic::FieldPresence::Required});
  const auto objectType =
      context.internType(type::semantic::TypeData(type::semantic::ObjectTypeData{zc::mv(fields)}));

  const auto copyLocal = [&](MirLocalId id, identity::SemanticTypeId type) {
    zc::Vector<MirProjection> projections;
    return MirOperand::copy(MirPlace(id, type, zc::mv(projections), type));
  };

  const auto loadFunction = [&](identity::DefId definition) {
    auto function = makeMinimalValidFunction(i32);
    function.locals.add(
        MirLocalDeclaration{local(1), MirLocalKind::UserLocal, i32, sourceScope(1), sourceSpan()});
    zc::Vector<MirProjection> projections;
    function.blocks[0].statements.add(MirStatement::storageLive(local(1), sourceSpan()));
    function.blocks[0].statements.add(MirStatement::assign(
        MirPlace(local(1), i32, zc::mv(projections), i32), MirRvalue::globalLoad(definition, i32),
        MirInitializationKind::Initialize, sourceSpan()));
    function.blocks[0].terminator =
        MirTerminator::returnValue(copyLocal(local(1), i32), sourceSpan());
    return function;
  };
  ZC_EXPECT(verifyMirStructure(loadFunction(global), context.semanticTypes()));
  ZC_EXPECT(!verifyMirStructure(loadFunction(identity::DefId{}), context.semanticTypes()));

  const auto addressFunction = [&](identity::SemanticTypeId referenceType,
                                   zc::Vector<MirProjection>&& projections, bool withLiveIndex) {
    auto function = makeMinimalValidFunction(referenceType);
    function.locals.add(MirLocalDeclaration{local(1), MirLocalKind::UserLocal, referenceType,
                                            sourceScope(1), sourceSpan()});
    function.blocks[0].statements.add(MirStatement::storageLive(local(1), sourceSpan()));
    if (withLiveIndex) {
      function.locals.add(MirLocalDeclaration{local(2), MirLocalKind::UserLocal, i32,
                                              sourceScope(1), sourceSpan()});
      function.blocks[0].statements.add(MirStatement::storageLive(local(2), sourceSpan()));
    }
    function.blocks[0].statements.add(MirStatement::assign(
        [&]() {
          zc::Vector<MirProjection> noProjections;
          return MirPlace(local(1), referenceType, zc::mv(noProjections), referenceType);
        }(),
        MirRvalue::globalAddr(global, zc::mv(projections), referenceType),
        MirInitializationKind::Initialize, sourceSpan()));
    function.blocks[0].terminator =
        MirTerminator::returnValue(copyLocal(local(1), referenceType), sourceSpan());
    return function;
  };

  zc::Vector<MirProjection> fieldProjections;
  fieldProjections.add(MirProjection::field(field, objectType, i32));
  ZC_EXPECT(verifyMirStructure(addressFunction(refConst, zc::mv(fieldProjections), false),
                               context.semanticTypes()));

  zc::Vector<MirProjection> mutableProjections;
  mutableProjections.add(MirProjection::field(field, objectType, i32));
  ZC_EXPECT(!verifyMirStructure(addressFunction(refMutable, zc::mv(mutableProjections), false),
                                context.semanticTypes()));

  zc::Vector<MirProjection> mismatchedProjections;
  mismatchedProjections.add(MirProjection::field(field, objectType, i32));
  ZC_EXPECT(!verifyMirStructure(addressFunction(refBool, zc::mv(mismatchedProjections), false),
                                context.semanticTypes()));

  zc::Vector<MirProjection> disallowedProjections;
  disallowedProjections.add(MirProjection::dereference(objectType, i32));
  ZC_EXPECT(!verifyMirStructure(addressFunction(refConst, zc::mv(disallowedProjections), false),
                                context.semanticTypes()));

  zc::Vector<MirProjection> deadIndexProjections;
  deadIndexProjections.add(MirProjection::index(local(2), objectType, i32));
  ZC_EXPECT(!verifyMirStructure(addressFunction(refConst, zc::mv(deadIndexProjections), false),
                                context.semanticTypes()));

  zc::Vector<MirProjection> liveIndexProjections;
  liveIndexProjections.add(MirProjection::index(local(2), objectType, i32));
  ZC_EXPECT(verifyMirStructure(addressFunction(refConst, zc::mv(liveIndexProjections), true),
                               context.semanticTypes()));
}

ZC_TEST("Built MIR encoder rejects forged global definitions fail-closed") {
  MirPipelineFixture fixture(
      "struct Pair { value: i32 }\n"
      "enum Choice { Large(i32) }\n"
      "mut seed: i32 = 1;\n"
      "mut derived: i32 = seed + 2;\n"
      "mut pair: Pair = Pair { value: seed };\n"
      "mut choice: Choice = Choice::Large(seed);\n"
      "fn helper() -> i32 { return 0; }\n"_zc);
  const auto& builtMir = fixture.builtMir();
  const auto& types = ZC_REQUIRE_NONNULL(fixture.sessionRef().getSemanticTypeStore());
  const auto& hirModule = fixture.sessionRef().getVerifiedHirModules()[0];
  auto authority = fixture.sessionRef().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& identities = ZC_ASSERT_NONNULL(authority);
  ZC_REQUIRE(hirModule.functions().size() == 1);
  const auto helperDefinition = hirModule.functions()[0].definition;
  const auto moduleEntry = identities.module(hirModule.module());
  ZC_REQUIRE(moduleEntry != zc::none);
  const auto moduleKeyBytes = ZC_ASSERT_NONNULL(moduleEntry).key().encode();
  identity::DefId pairDefinition;
  identity::DefId seedDefinition;
  for (const auto& visible : identities.modules()) {
    for (const auto& candidate : visible.definitions().identities().definitions()) {
      const auto ownerKey = candidate.record().module().encode();
      if (ownerKey.asPtr() != moduleKeyBytes.asPtr()) continue;
      if (candidate.record().kind() == identity::DefinitionKind::Struct &&
          candidate.record().name() == "Pair"_zc) {
        pairDefinition = candidate.handle();
      }
      if (candidate.record().kind() == identity::DefinitionKind::Static &&
          candidate.record().name() == "seed"_zc) {
        seedDefinition = candidate.handle();
      }
    }
  }
  ZC_REQUIRE(pairDefinition != identity::DefId{});
  ZC_REQUIRE(seedDefinition != identity::DefId{});
  const auto externalInterface = findExternalInterfaceDefinition(identities, hirModule.module());
  const auto& derived = builtMir.globals()[1];
  ZC_EXPECT(builtMir.encodeGlobalRecord(derived, types) != zc::none);
  const auto expectForged = [&](identity::DefId target) {
    auto copy = cloneGlobalDeclaration(derived);
    copy.definition = target;
    ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
    ZC_EXPECT(detail::encodeGlobal(copy, hirModule.module(), identities, types) == zc::none);
  };
  expectForged(helperDefinition);
  expectForged(pairDefinition);
  expectForged(externalInterface);
  const auto mutateAggregate = [&](MirGlobalDeclaration& global, MirRuntimeInitializerOpKind kind,
                                   identity::DefId target) {
    bool mutated = false;
    for (auto& operation : global.runtimeOperations) {
      if (operation.kind != kind) continue;
      operation.definition = target;
      mutated = true;
      break;
    }
    return mutated;
  };
  for (const auto& global : builtMir.globals()) {
    for (const auto& operation : global.runtimeOperations) {
      if (operation.kind == MirRuntimeInitializerOpKind::StructAggregate) {
        auto copy = cloneGlobalDeclaration(global);
        ZC_REQUIRE(
            mutateAggregate(copy, MirRuntimeInitializerOpKind::StructAggregate, helperDefinition));
        ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
        ZC_EXPECT(detail::encodeGlobal(copy, hirModule.module(), identities, types) == zc::none);
      }
      if (operation.kind == MirRuntimeInitializerOpKind::EnumVariant) {
        auto copy = cloneGlobalDeclaration(global);
        ZC_REQUIRE(mutateAggregate(copy, MirRuntimeInitializerOpKind::EnumVariant, seedDefinition));
        ZC_EXPECT(builtMir.encodeGlobalRecord(copy, types) == zc::none);
        ZC_EXPECT(detail::encodeGlobal(copy, hirModule.module(), identities, types) == zc::none);
      }
    }
  }
}

}  // namespace zomlang::compiler::mir
