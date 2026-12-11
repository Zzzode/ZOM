// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-node-table.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::hir {
namespace {

ZC_TEST("Recursive HIR keeps structural tuple construction and projection") {
  const mir::MirPipelineFixture fixture(R"zom(
fn make(value: i32, flag: bool) -> (i32, (bool, i32)) {
  return (value, (flag, value + 1));
}
fn use(pair: (i32, (bool, i32))) -> i32 {
  return pair.0 + pair.1.1;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.tupleAggregates().size() == 2);
  const auto& inner = module.tupleAggregates()[0];
  const auto& outer = module.tupleAggregates()[1];
  ZC_REQUIRE(inner.elements.size() == 2);
  ZC_REQUIRE(outer.elements.size() == 2);
  ZC_EXPECT(module.parameterReferences(outer.elements[0]) != zc::none);
  ZC_EXPECT(outer.elements[1] == inner.node);
  ZC_EXPECT(module.parameterReferences(inner.elements[0]) != zc::none);
  ZC_EXPECT(module.primitiveBinaryOperations(inner.elements[1]) != zc::none);
  ZC_REQUIRE(module.tupleProjections().size() == 3);
  const auto& selected = module.tupleProjections()[2];
  const auto& receiver = ZC_REQUIRE_NONNULL(module.tupleProjections(selected.object));
  ZC_EXPECT(receiver.index == 1);
  ZC_EXPECT(selected.index == 1);
  ZC_EXPECT(receiver.type == selected.tupleType);
  auto dump = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("tuple-aggregate h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("tuple-projection h"_zc));
}

ZC_TEST("HIR verification enforces the tuple index and its exact element type") {
  const mir::MirPipelineFixture fixture("fn first(pair: (i32, bool)) -> i32 { return pair.0; }"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  const auto& source = module.functions()[0];
  const auto& parameter = source.parameters[0];
  const auto span = source.sourceSpan;
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());

  for (uint32_t index = 0; index < 3; ++index) {
    detail::HirNodeBuilder candidate;
    const auto function = candidate.allocateNode({});
    const auto body = candidate.allocateNode({});
    const auto returned = candidate.allocateNode({});
    const auto projection = candidate.allocateNode({});
    const auto base = candidate.allocateNode({});
    zc::Vector<HirParameter> parameters;
    parameters.add(HirParameter{parameter.key.clone(), parameter.type, parameter.sourceSpan});
    candidate.table.add(HirFunctionDeclaration{
        function, source.definition, source.resultType, zc::mv(parameters), zc::none,
        source.visibility.clone(), source.linkage, span, body, zc::none});
    zc::Vector<HirNodeId> statements;
    statements.add(returned);
    candidate.table.add(HirBlockStatement{body, zc::mv(statements), span});
    candidate.table.add(HirReturnStatement{returned, source.resultType, projection, span});
    candidate.table.add(HirTupleProjectionExpression{projection, base, index, parameter.type,
                                                     source.resultType, span});
    candidate.table.add(HirParameterReferenceExpression{base, parameter.key.clone(), parameter.type,
                                                        HirValueCategory::Place, span});
    const auto result = detail::verifyHirStructure(candidate, module.sourceFiles(), bound.tree(),
                                                   module.module(), identities, types);
    if (index == 0) {
      ZC_EXPECT(result == zc::none);
    } else {
      ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == projection.ordinal());
    }
  }
}

ZC_TEST("Recursive HIR keeps each runtime enum payload in source order") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Packet { Empty, Pair(i32, i32) }
fn empty() -> Packet { return Packet::Empty; }
fn next(value: i32) -> i32 { return value + 1; }
fn make(value: i32) -> Packet {
  if (value < 0) { return Packet::Empty; }
  return Packet::Pair(next(value), value);
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(module.enumConstructions().size() == 3);
  const auto& empty = module.enumConstructions()[0];
  const auto& pair = module.enumConstructions()[2];
  ZC_EXPECT(empty.elements.empty());
  ZC_EXPECT(module.enumConstructions()[1].variant == empty.variant);
  ZC_EXPECT(empty.definition == pair.definition);
  ZC_EXPECT(empty.variant != pair.variant);
  ZC_REQUIRE(pair.elements.size() == 2);
  ZC_EXPECT(pair.elements[0].expression.ordinal() < pair.elements[1].expression.ordinal());
  ZC_EXPECT(module.calls(pair.elements[0].expression) != zc::none);
  ZC_EXPECT(module.parameterReferences(pair.elements[1].expression) != zc::none);
  auto first = module.dump();
  auto second = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(first) == ZC_REQUIRE_NONNULL(second));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(first).contains("enum-construction h"_zc));

  detail::HirNodeTable candidate;
  const auto rejected = candidate.allocateNode();
  candidate.add(HirEnumConstructionExpression{rejected,
                                              pair.definition,
                                              empty.variant,
                                              pair.type,
                                              {},
                                              pair.tagType,
                                              pair.tag.clone(),
                                              pair.sourceSpan});
  const auto signatures = session.getVerifiedSignatureFacts()[0].signatures();
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto result = detail::verifyHirCompositeSignatures(candidate, signatures, {}, types);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == rejected.ordinal());
}

ZC_TEST("Recursive HIR evaluates the structural callable before arguments") {
  const mir::MirPipelineFixture fixture(R"zom(
fn inc(value: i32) -> i32 { return value + 1; }
fn select() -> fn(i32) -> i32 { return inc; }
fn use(value: i32) -> i32 { return (select())(value); }
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functionAddresses().size() == 1);
  ZC_REQUIRE(module.functionValueCalls().size() == 1);
  const auto& address = module.functionAddresses()[0];
  const auto& call = module.functionValueCalls()[0];
  ZC_EXPECT(address.function == module.functions()[0].definition);
  ZC_EXPECT(address.functionType == call.functionType);
  const auto& selected = ZC_REQUIRE_NONNULL(module.calls(call.function));
  ZC_EXPECT(selected.resultType == call.functionType);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto argument = ZC_REQUIRE_NONNULL(call.arguments[0].expression);
  ZC_EXPECT(call.function.ordinal() < argument.ordinal());
  ZC_EXPECT(module.parameterReferences(argument) != zc::none);
  auto dump = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("function-address h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("function-value-call h"_zc));

  detail::HirNodeTable candidate;
  const auto rejected = candidate.allocateNode();
  candidate.add(HirFunctionAddressExpression{rejected, selected.callee, call.functionType,
                                             address.sourceSpan});
  const auto signatures = session.getVerifiedSignatureFacts()[0].signatures();
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto result = detail::verifyHirCompositeSignatures(candidate, signatures, {}, types);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == rejected.ordinal());
}

ZC_TEST("HIR rejects malformed composite records before resolving graph edges") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Signal { Measured(i32) }
fn use(operation: fn(i32) -> i32, value: i32) -> (Signal, i32) {
  return (Signal::Measured(value), operation(value));
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  const auto& tuple = module.tupleAggregates()[0];
  const auto& variant = module.enumConstructions()[0];
  const auto& call = module.functionValueCalls()[0];
  const auto span = tuple.sourceSpan;
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  using checker::checked::CanonicalConstValue;

  const auto reject = [&](auto&& create) {
    detail::HirNodeBuilder candidate;
    // This unowned literal would fail the graph walk if the malformed pool
    // record passed local validation.
    const auto orphan = candidate.allocateNode({});
    candidate.table.add(HirScalarLiteralExpression{orphan, variant.tagType, variant.tag.clone(),
                                                   HirValueCategory::Value, span});
    const auto rejected = candidate.allocateNode({});
    const auto left = candidate.allocateNode({});
    const auto right = candidate.allocateNode({});
    candidate.table.add(create(rejected, left, right));
    const auto result = detail::verifyHirStructure(candidate, module.sourceFiles(), bound.tree(),
                                                   module.module(), identities, types);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == rejected.ordinal());
  };

  reject([&](HirNodeId node, HirNodeId, HirNodeId) {
    return HirTupleAggregateExpression{node, variant.tagType, {}, span};
  });
  reject([&](HirNodeId node, HirNodeId, HirNodeId) {
    return HirTupleAggregateExpression{node, tuple.type, {}, span};
  });
  reject([&](HirNodeId node, HirNodeId left, HirNodeId right) {
    zc::Vector<HirNodeId> elements;
    elements.add(right);
    elements.add(left);
    return HirTupleAggregateExpression{node, tuple.type, zc::mv(elements), span};
  });
  reject([&](HirNodeId node, HirNodeId left, HirNodeId) {
    return HirTupleProjectionExpression{node, left, 0, variant.tagType, variant.tagType, span};
  });
  reject([&](HirNodeId node, HirNodeId, HirNodeId) {
    return HirEnumConstructionExpression{node,
                                         variant.definition,
                                         variant.variant,
                                         variant.type,
                                         {},
                                         variant.tagType,
                                         CanonicalConstValue::boolean(false),
                                         span};
  });
  reject([&](HirNodeId node, HirNodeId left, HirNodeId) {
    zc::Vector<HirEvaluatedAggregateElement> elements;
    elements.add(
        HirEvaluatedAggregateElement{variant.variant, variant.elements[0].type, left, span});
    return HirEnumConstructionExpression{node,
                                         variant.definition,
                                         variant.variant,
                                         variant.type,
                                         zc::mv(elements),
                                         variant.tagType,
                                         variant.tag.clone(),
                                         span};
  });
  reject([&](HirNodeId node, HirNodeId, HirNodeId) {
    return HirFunctionAddressExpression{node, module.functions()[0].definition, variant.tagType,
                                        span};
  });
  reject([&](HirNodeId node, HirNodeId left, HirNodeId) {
    return HirFunctionValueCallExpression{node, left, variant.tagType, call.resultType, {}, span};
  });
  reject([&](HirNodeId node, HirNodeId left, HirNodeId) {
    return HirFunctionValueCallExpression{node, left, call.functionType, call.resultType, {}, span};
  });
  reject([&](HirNodeId node, HirNodeId left, HirNodeId right) {
    zc::Vector<HirDirectCallArgument> arguments;
    arguments.add(HirDirectCallArgument{
        call.arguments[0].type, zc::none, zc::none, zc::none, zc::none, zc::none, span, {}, left});
    return HirFunctionValueCallExpression{
        node, right, call.functionType, call.resultType, zc::mv(arguments), span};
  });
}

ZC_TEST("A complete boolean match can supply a return value directly") {
  const mir::MirPipelineFixture fixture(R"zom(
fn score(ready: bool) -> i32 {
  return match (ready) { when true => 42; when false => 7; };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto result = module.returns()[0].value;
  const auto& conditional = ZC_REQUIRE_NONNULL(module.conditionals(result));
  ZC_EXPECT(module.parameterReferences(conditional.condition) != zc::none);
  ZC_EXPECT(module.expressions(conditional.thenReturnValue) != zc::none);
  ZC_EXPECT(module.expressions(conditional.elseReturnValue) != zc::none);
}

ZC_TEST("HIR rejects a non-boolean guard, wrong tuple field, and escaped pattern local") {
  const mir::MirPipelineFixture fixture(
      "fn first(pair: (i32, bool), allow: bool) -> i32 { return pair.0; }"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  const auto& source = module.functions()[0];
  const auto& pair = source.parameters[0];
  const auto& allow = source.parameters[1];
  const auto span = source.sourceSpan;
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());

  enum class Mutation { None, GuardType, FieldIndex, EscapedBinding };
  const auto verify = [&](Mutation mutation) {
    detail::HirNodeBuilder candidate;
    const auto function = candidate.allocateNode({});
    const auto block = candidate.allocateNode({});
    const auto returned = candidate.allocateNode({});
    const auto match = candidate.allocateNode({});
    const auto scrutinee = candidate.allocateNode({});
    const auto guard = candidate.allocateNode({});
    const auto arm = candidate.allocateNode({});
    const auto otherwise = candidate.allocateNode({});
    const auto binding = ZC_REQUIRE_NONNULL(HirLocalId::fromOrdinal(1));

    zc::Vector<HirParameter> parameters;
    parameters.add(HirParameter{pair.key.clone(), pair.type, pair.sourceSpan});
    parameters.add(HirParameter{allow.key.clone(), allow.type, allow.sourceSpan});
    candidate.table.add(HirFunctionDeclaration{
        function, source.definition, source.resultType, zc::mv(parameters), zc::none,
        source.visibility.clone(), source.linkage, span, block, zc::none});
    zc::Vector<HirNodeId> statements;
    statements.add(returned);
    candidate.table.add(HirBlockStatement{block, zc::mv(statements), span});
    candidate.table.add(HirReturnStatement{returned, source.resultType, match, span});
    candidate.table.add(HirParameterReferenceExpression{scrutinee, pair.key.clone(), pair.type,
                                                        HirValueCategory::Place, span});
    const bool invalidGuard = mutation == Mutation::GuardType;
    candidate.table.add(HirParameterReferenceExpression{
        guard, invalidGuard ? pair.key.clone() : allow.key.clone(),
        invalidGuard ? pair.type : allow.type, HirValueCategory::Place, span});
    candidate.table.add(HirLocalReferenceExpression{arm, binding, source.resultType,
                                                    HirValueCategory::Place, span});
    if (mutation == Mutation::EscapedBinding) {
      candidate.table.add(HirLocalReferenceExpression{otherwise, binding, source.resultType,
                                                      HirValueCategory::Place, span});
    } else {
      auto zero = checker::signature::CanonicalInteger::fromScalar(
          checker::signature::IntegerSign::NonNegative, 0);
      candidate.table.add(
          HirScalarLiteralExpression{otherwise, source.resultType,
                                     checker::checked::CanonicalConstValue::integer(zc::mv(zero)),
                                     HirValueCategory::Value, span});
    }
    HirMatchPattern pattern{
        .kind = HirMatchPatternKind::Tuple, .type = pair.type, .sourceSpan = span};
    pattern.children.add(HirMatchPattern{.kind = HirMatchPatternKind::Binding,
                                         .type = source.resultType,
                                         .local = binding,
                                         .index = mutation == Mutation::FieldIndex ? 1u : 0u,
                                         .sourceSpan = span});
    pattern.children.add(HirMatchPattern{
        .kind = HirMatchPatternKind::Wildcard, .type = allow.type, .index = 1, .sourceSpan = span});
    zc::Vector<HirMatchArm> arms;
    arms.add(HirMatchArm{zc::mv(pattern), guard, arm});
    candidate.table.add(HirMatchExpression{match, scrutinee, pair.type, zc::mv(arms), otherwise,
                                           source.resultType, span});

    const auto result = detail::verifyHirStructure(candidate, module.sourceFiles(), bound.tree(),
                                                   module.module(), identities, types);
    switch (mutation) {
      case Mutation::None:
        ZC_EXPECT(result == zc::none);
        break;
      case Mutation::GuardType:
      case Mutation::FieldIndex:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == match.ordinal());
        break;
      case Mutation::EscapedBinding:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == otherwise.ordinal());
        break;
    }
  };
  verify(Mutation::None);
  verify(Mutation::GuardType);
  verify(Mutation::FieldIndex);
  verify(Mutation::EscapedBinding);
}

ZC_TEST("HIR verifies fixed-array evaluation order and the for-in header contract") {
  const mir::MirPipelineFixture fixture(R"zom(
fn sum(seed: i32) -> i32 {
  let input = [seed, seed + 1];
  mut result: i32 = 0;
  for (let value in input) {
    result += value;
  }
  return result;
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  const auto& source = module.functions()[0];
  ZC_REQUIRE(module.forInStatements().size() == 1);
  const auto& sourceLoop = module.forInStatements()[0];
  const auto arrayType = sourceLoop.arrayType;
  const auto indexType = sourceLoop.indexType;
  const auto boolType = sourceLoop.boolType;
  const auto elementType = source.resultType;
  const auto span = source.sourceSpan;
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());

  enum class Mutation { None, Length, Order, ElementType, IndexType, ConditionType, PatternType };
  const auto verify = [&](Mutation mutation) {
    detail::HirNodeBuilder candidate;
    const auto function = candidate.allocateNode({});
    const auto block = candidate.allocateNode({});
    const auto loop = candidate.allocateNode({});
    const auto array = candidate.allocateNode({});
    const auto first = candidate.allocateNode({});
    const auto second = candidate.allocateNode({});
    const auto loopBody = candidate.allocateNode({});
    const auto leaveLoop = candidate.allocateNode({});
    const auto returned = candidate.allocateNode({});
    const auto resultValue = candidate.allocateNode({});

    candidate.table.add(HirFunctionDeclaration{function,
                                               source.definition,
                                               source.resultType,
                                               {},
                                               zc::none,
                                               source.visibility.clone(),
                                               source.linkage,
                                               span,
                                               block,
                                               zc::none});
    zc::Vector<HirNodeId> statements;
    statements.add(loop);
    statements.add(returned);
    candidate.table.add(HirBlockStatement{block, zc::mv(statements), span});
    zc::Vector<HirNodeId> loopStatements;
    loopStatements.add(leaveLoop);
    candidate.table.add(HirScopeStatement{loopBody, zc::mv(loopStatements), span});
    candidate.table.add(HirLoopJumpStatement{leaveLoop, HirLoopJumpKind::Break, 0, span});
    candidate.table.add(HirReturnStatement{returned, elementType, resultValue, span});

    zc::Vector<HirNodeId> elements;
    elements.add(mutation == Mutation::Order ? second : first);
    if (mutation != Mutation::Length) elements.add(mutation == Mutation::Order ? first : second);
    candidate.table.add(HirArrayAggregateExpression{array, arrayType, zc::mv(elements), span});
    const auto addInteger = [&](HirNodeId node, uint64_t value) {
      auto integer = checker::signature::CanonicalInteger::fromScalar(
          checker::signature::IntegerSign::NonNegative, value);
      candidate.table.add(HirScalarLiteralExpression{
          node, elementType, checker::checked::CanonicalConstValue::integer(zc::mv(integer)),
          HirValueCategory::Value, span});
    };
    addInteger(first, 4);
    if (mutation == Mutation::ElementType) {
      candidate.table.add(HirScalarLiteralExpression{
          second, boolType, checker::checked::CanonicalConstValue::boolean(false),
          HirValueCategory::Value, span});
    } else {
      addInteger(second, 5);
    }
    addInteger(resultValue, 0);
    HirMatchPattern pattern{.kind = HirMatchPatternKind::Wildcard,
                            .type = mutation == Mutation::PatternType ? boolType : elementType,
                            .sourceSpan = span};
    candidate.table.add(HirForInStatement{
        loop, array, arrayType, mutation == Mutation::IndexType ? elementType : indexType,
        mutation == Mutation::ConditionType ? elementType : boolType, zc::mv(pattern), loopBody,
        span});

    const auto result = detail::verifyHirStructure(candidate, module.sourceFiles(), bound.tree(),
                                                   module.module(), identities, types);
    switch (mutation) {
      case Mutation::None:
        ZC_EXPECT(result == zc::none);
        break;
      case Mutation::Length:
      case Mutation::Order:
      case Mutation::ElementType:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == array.ordinal());
        break;
      case Mutation::IndexType:
      case Mutation::ConditionType:
      case Mutation::PatternType:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == loop.ordinal());
        break;
    }
  };
  verify(Mutation::None);
  verify(Mutation::Length);
  verify(Mutation::Order);
  verify(Mutation::ElementType);
  verify(Mutation::IndexType);
  verify(Mutation::ConditionType);
  verify(Mutation::PatternType);
}

}  // namespace
}  // namespace zomlang::compiler::hir
