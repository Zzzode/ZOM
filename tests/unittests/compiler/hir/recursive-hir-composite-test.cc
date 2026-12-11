// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::hir {
namespace {

ZC_TEST("Recursive HIR preserves open template values and a closed call instance") {
  const mir::MirPipelineFixture fixture(R"zom(
fn choose<T>(flag: bool, left: T, right: T) -> T {
  if (flag) { return left; } else { return right; }
}
fn identity<T>(value: T) -> T {
  let local = value;
  return local;
}
fn run() -> i32 {
  let value = identity(42);
  return value;
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 3);
  const auto& generic = module.functions()[0];
  const auto& typeStore = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  ZC_EXPECT(detail::hirType<type::semantic::TypeParameterTypeData>(typeStore, generic.resultType) !=
            zc::none);
  const auto& root = ZC_REQUIRE_NONNULL(module.blocks(generic.body));
  ZC_REQUIRE(root.statements.size() == 1);
  const auto& branch = ZC_REQUIRE_NONNULL(module.ifStatements(root.statements[0]));
  size_t index = 1;
  for (auto arm : {branch.thenBlock, branch.elseBlock}) {
    const auto& block = ZC_REQUIRE_NONNULL(module.blocks(arm));
    ZC_REQUIRE(block.statements.size() == 1);
    const auto& returned = ZC_REQUIRE_NONNULL(module.returns(block.statements[0]));
    const auto& parameter = ZC_REQUIRE_NONNULL(module.parameterReferences(returned.value));
    ZC_EXPECT(parameter.parameter == generic.parameters[index].key);
    ZC_EXPECT(parameter.type == generic.resultType);
    ++index;
  }
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == module.functions()[1].definition);
  ZC_EXPECT(call.substitution != zc::none);
  ZC_EXPECT(call.witnesses != zc::none);
  ZC_REQUIRE(call.arguments.size() == 1);
  ZC_EXPECT(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[0].expression)) != zc::none);
  const auto instances = session.getVerifiedMonoInstanceSets();
  ZC_REQUIRE(instances.size() == 1);
  ZC_REQUIRE(instances[0].instances().size() == 1);
  ZC_EXPECT(instances[0].instances()[0].body.resultType == call.resultType);
}

ZC_TEST("Recursive HIR preserves an open Move receiver and its concrete call") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Cell<T> {
  value: T,
  fn take(#[zom::param::move] this) -> T { return this.value; }
}
fn run() -> i64 {
  let cell = Cell<i64> { value: 42 };
  return cell.take();
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  const auto& method = module.functions()[0];
  const auto& receiver = ZC_REQUIRE_NONNULL(method.receiver);
  ZC_REQUIRE(module.parameterFieldProjections().size() == 1);
  const auto& field = module.parameterFieldProjections()[0];
  ZC_EXPECT(field.parameter == receiver.key);
  ZC_EXPECT(field.receiverType == receiver.type);
  ZC_EXPECT(field.type == method.resultType);
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(call.callee == method.definition);
  ZC_EXPECT(call.receiverMode == checker::checked::ReceiverMode::Move);
  ZC_REQUIRE(call.receiverAdjustments.size() == 1);
  ZC_EXPECT(call.receiverAdjustments[0] == checker::checked::ReceiverAdjustmentStep::MoveValue);
  ZC_EXPECT(call.resultType == module.functions()[1].resultType);
}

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

ZC_TEST("Recursive HIR resolves each binding of a tuple destructure") {
  const mir::MirPipelineFixture fixture(
      "fn select() -> i32 { let (left, right) = (41, 1); return left + right; }"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.locals().size() == 2);
  const auto& left = module.locals()[0];
  const auto& right = module.locals()[1];
  const auto& result =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(module.returns()[0].value));
  ZC_EXPECT(result.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(result.left)).local == left.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(result.right)).local == right.local);
  const auto& leftValue =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(left.initializer)));
  const auto& rightValue =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(right.initializer)));
  const auto& leftInteger = ZC_REQUIRE_NONNULL(leftValue.value.integerValue());
  const auto& rightInteger = ZC_REQUIRE_NONNULL(rightValue.value.integerValue());
  ZC_REQUIRE(leftInteger.magnitude.size() == 1);
  ZC_REQUIRE(rightInteger.magnitude.size() == 1);
  ZC_EXPECT(leftInteger.magnitude[0] == 41);
  ZC_EXPECT(rightInteger.magnitude[0] == 1);
}

ZC_TEST("HIR preserves a qualified unit enum initializer for a devirtualized call") {
  const mir::MirPipelineFixture fixture(R"zom(
interface RedCheck { fn isRed(this) -> i32; }
enum Color { Red, Green, Blue }
impl RedCheck for Color { fn isRed(this) -> i32 { return 41; } }
fn entry() -> i32 {
  let color: dyn RedCheck = Color::Red;
  return color.isRed();
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& local = module.locals()[0];
  const auto& call = module.receiverCalls()[0];
  const auto& literal =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(local.initializer)));
  const auto& tag = ZC_REQUIRE_NONNULL(literal.value.integerValue());
  const auto& receiver = ZC_REQUIRE_NONNULL(module.localReferences(call.receiver));
  ZC_EXPECT(tag.magnitude.size() == 0);
  ZC_EXPECT(local.erasure == zc::none);
  ZC_EXPECT(literal.type == local.type);
  ZC_EXPECT(receiver.local == local.local);
  ZC_EXPECT(call.receiverSourceType == local.type);
  ZC_EXPECT(call.callee == module.functions()[0].definition);
  ZC_EXPECT(call.interface == zc::none);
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
  return match (ready) { when true => 42; when false => 7; default => 99; };
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto result = module.returns()[0].value;
  const auto& conditional = ZC_REQUIRE_NONNULL(module.conditionals(result));
  ZC_EXPECT(module.parameterReferences(conditional.condition) != zc::none);
  ZC_EXPECT(module.expressions(conditional.thenReturnValue) != zc::none);
  ZC_EXPECT(module.expressions(conditional.elseReturnValue) != zc::none);
  ZC_EXPECT(module.expressions().size() == 2);
}

ZC_TEST("Recursive HIR resolves labeled jumps after empty match arms inside nested loops") {
  const mir::MirPipelineFixture fixture(R"zom(
fn count(flag: bool) -> i32 {
  mut total = 0;
  outer: for (let i = 0; i < 3; i = i + 1) {
    for (let j = 0; j < 3; j = j + 1) {
      match (flag) {
        when true => {}
        when false => {}
      }
      total += 1;
      break outer;
    }
  }
  return total;
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.loops().size() == 2);
  ZC_EXPECT(module.loops()[0].update.isValid());
  ZC_EXPECT(module.loops()[1].update.isValid());
  ZC_REQUIRE(module.matchStatements().size() == 1);
  ZC_REQUIRE(module.matchStatements()[0].arms.size() == 2);
  for (const auto& arm : module.matchStatements()[0].arms) {
    ZC_EXPECT(ZC_REQUIRE_NONNULL(module.blocks(arm.body)).statements.empty());
  }
  ZC_REQUIRE(module.loopJumps().size() == 1);
  ZC_EXPECT(module.loopJumps()[0].kind == HirLoopJumpKind::Break);
  ZC_EXPECT(module.loopJumps()[0].targetDepth == 1);
}

ZC_TEST("Recursive HIR recovers checked tags for compact unit-variant match facts") {
  const mir::MirPipelineFixture fixture(R"zom(
enum Tone { Quiet = 17, Clear = 9, Loud = 42 }
fn score(tone: Tone, seed: i32) -> i32 {
  let runtime = [seed, seed + 1];
  if (runtime[0] < 0) { return 0; }
  match (tone) {
    when Tone::Quiet => return 1;
    when Tone::Clear => return 2;
    when Tone::Loud => return 3;
  }
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.arrayAggregates().size() == 1);
  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& statement = module.matchStatements()[0];
  ZC_REQUIRE(statement.arms.size() == 3);
  constexpr uint8_t expected[] = {17, 9, 42};
  for (size_t index = 0; index < statement.arms.size(); ++index) {
    const auto& pattern = statement.arms[index].pattern;
    ZC_EXPECT(pattern.kind == HirMatchPatternKind::Enum);
    ZC_EXPECT(pattern.children.empty());
    const auto& value = ZC_REQUIRE_NONNULL(pattern.value);
    const auto& tag = ZC_REQUIRE_NONNULL(value.integerValue());
    ZC_EXPECT(tag.sign == checker::signature::IntegerSign::NonNegative);
    ZC_REQUIRE(tag.magnitude.size() == 1);
    ZC_EXPECT(tag.magnitude[0] == expected[index]);
  }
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

ZC_TEST("HIR match authority verifies checked arm provenance and nominal field identity") {
  const mir::MirPipelineFixture fixture(R"zom(
struct Meter { value: i32 }
enum Reading { Missing, Measurement(Meter) }
fn measure(reading: Reading, allow: bool) -> i32 {
  match (reading) {
    when Reading::Measurement(Meter { value }) if allow => return value;
    when _ => return 0;
  }
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  const auto& repository = ZC_REQUIRE_NONNULL(session.getCheckedFactsRepository());
  const auto& checked = ZC_REQUIRE_NONNULL(repository.lookup(module.checkedEvidenceLease()));
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto signatures = session.getVerifiedSignatureFacts()[0].signatures();
  const auto& visible = session.getVerifiedModuleInterfaces()[0].signatures();
  ZC_REQUIRE(checked.exhaustiveness().size() == 1);
  const auto matchSource = checked.exhaustiveness().entries()[0].key;
  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& match = module.matchStatements()[0];
  ZC_REQUIRE(match.arms.size() == 2);
  const auto& enumeration = match.arms[0].pattern;
  const auto& wildcard = match.arms[1].pattern;
  ZC_REQUIRE(enumeration.children.size() == 1);
  const auto& structure = enumeration.children[0];
  ZC_REQUIRE(structure.children.size() == 1);
  const auto& member = structure.children[0];
  const auto boolType = module.functions()[0].parameters[1].type;

  enum class Mutation {
    None,
    MissingAnchor,
    MissingArm,
    FakeDefault,
    WrongDiscriminant,
    WrongPayloadSlot,
    WrongFieldSlot,
    WrongFieldType
  };
  const auto verify = [&](Mutation mutation) {
    detail::HirNodeBuilder candidate;
    const auto node =
        candidate.allocateNode(mutation == Mutation::MissingAnchor ? ast::NodeId{} : matchSource);
    HirMatchPattern enumerationPattern{.kind = enumeration.kind,
                                       .type = enumeration.type,
                                       .value = ZC_REQUIRE_NONNULL(enumeration.value).clone(),
                                       .tagType = enumeration.tagType,
                                       .definition = enumeration.definition,
                                       .variant = enumeration.variant,
                                       .sourceSpan = enumeration.sourceSpan};
    if (mutation == Mutation::WrongDiscriminant) {
      enumerationPattern.value = checker::checked::CanonicalConstValue::integer(
          checker::signature::CanonicalInteger::fromScalar(
              checker::signature::IntegerSign::NonNegative, 99));
    }
    HirMatchPattern structurePattern{
        .kind = structure.kind,
        .type = structure.type,
        .definition = structure.definition,
        .index = mutation == Mutation::WrongPayloadSlot ? 0 : structure.index,
        .field = structure.field,
        .sourceSpan = structure.sourceSpan};
    structurePattern.children.add(
        HirMatchPattern{.kind = member.kind,
                        .type = mutation == Mutation::WrongFieldType ? boolType : member.type,
                        .local = member.local,
                        .index = mutation == Mutation::WrongFieldSlot ? 1 : member.index,
                        .field = member.field,
                        .sourceSpan = member.sourceSpan});
    enumerationPattern.children.add(zc::mv(structurePattern));

    zc::Vector<HirMatchArm> arms;
    arms.add(HirMatchArm{zc::mv(enumerationPattern), match.arms[0].guard, match.arms[0].body});
    HirNodeId defaultArm;
    if (mutation == Mutation::FakeDefault) {
      defaultArm = match.arms[1].body;
    } else if (mutation != Mutation::MissingArm) {
      arms.add(HirMatchArm{
          HirMatchPattern{
              .kind = wildcard.kind, .type = wildcard.type, .sourceSpan = wildcard.sourceSpan},
          {},
          match.arms[1].body});
    }
    candidate.table.add(HirMatchStatement{node, match.scrutinee, match.scrutineeType, zc::mv(arms),
                                          defaultArm, match.sourceSpan});
    const auto result = detail::verifyHirMatchAuthority(candidate, checked, signatures, visible,
                                                        identities, types, bound.tree());
    if (mutation == Mutation::None) {
      ZC_EXPECT(result == zc::none);
    } else {
      ZC_EXPECT(ZC_REQUIRE_NONNULL(result) == node.ordinal());
    }
  };
  verify(Mutation::None);
  verify(Mutation::MissingAnchor);
  verify(Mutation::MissingArm);
  verify(Mutation::FakeDefault);
  verify(Mutation::WrongDiscriminant);
  verify(Mutation::WrongPayloadSlot);
  verify(Mutation::WrongFieldSlot);
  verify(Mutation::WrongFieldType);
}

ZC_TEST("HIR gives a returned four-parameter closure its structural code pointer type") {
  const mir::MirPipelineFixture fixture(R"zom(
fn make() -> fn(i32, i32, i32, i32) -> i32 {
  return fn(a: i32, b: i32, c: i32, d: i32) -> i32 {
    mut sum: i32 = a + b;
    if (c > 0) { sum += c; }
    return sum + d;
  };
}
fn apply(callable: fn(i32, i32, i32, i32) -> i32) -> i32 {
  return callable(1, 2, 3, 4);
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(module.functionAddresses().size() == 1);
  ZC_REQUIRE(module.functionValueCalls().size() == 1);
  ZC_EXPECT(module.closureEnvironments().size() == 0);
  const auto& address = module.functionAddresses()[0];
  const auto& call = module.functionValueCalls()[0];
  ZC_EXPECT(call.functionType == address.functionType);
  ZC_EXPECT(call.arguments.size() == 4);
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto& signature = ZC_REQUIRE_NONNULL(
      detail::hirType<type::semantic::FunctionTypeData>(types, address.functionType));
  ZC_EXPECT(signature.parameters.size() == 4);
  bool found = false;
  for (const auto& function : module.functions()) {
    if (function.definition == address.function) {
      found = true;
      ZC_EXPECT(function.parameters.size() == 4);
      ZC_EXPECT(function.resultType == signature.success);
    }
  }
  ZC_EXPECT(found);
  ZC_EXPECT(module.ifStatements().size() == 1);
}

ZC_TEST(
    "HIR verifies ordered Copy and mutable capture fields and the leading environment parameter") {
  const mir::MirPipelineFixture fixture(R"zom(
fn run(seed: i32) -> i32 {
  let bump: i32 = 2;
  mut value: i32 = 0;
  let update = fn(delta: i32) -> i32 {
    value += delta + bump + seed;
    return value;
  };
  let first: i32 = update(4);
  return first + update(5);
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(module.closureEnvironments().size() == 1);
  ZC_REQUIRE(module.closureCalls().size() == 2);
  ZC_REQUIRE(module.placeWrites().size() == 1);
  const auto& environment = module.closureEnvironments()[0];
  ZC_REQUIRE(environment.captures.size() == 3);
  using checker::checked::CaptureMode;
  ZC_EXPECT(environment.captures[0].mode == CaptureMode::Copy);
  ZC_EXPECT(environment.captures[1].mode == CaptureMode::Copy);
  ZC_EXPECT(environment.captures[2].mode == CaptureMode::MutableReference);
  ZC_EXPECT(module.parameterReferences(environment.captures[0].place) != zc::none);
  ZC_EXPECT(module.localReferences(environment.captures[1].place) != zc::none);
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto& reference = ZC_REQUIRE_NONNULL(
      detail::hirType<type::semantic::ReferenceTypeData>(types, environment.captures[2].fieldType));
  ZC_EXPECT(reference.referent == environment.captures[2].type);
  ZC_EXPECT(reference.mutability == type::semantic::Mutability::Mutable);
  const auto& write = module.placeWrites()[0];
  const auto& rhs = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
  const auto& dereferenced = ZC_REQUIRE_NONNULL(module.dereferences(write.place));
  const auto& field = ZC_REQUIRE_NONNULL(module.tupleProjections(dereferenced.operand));
  ZC_EXPECT(rhs.left == write.place);
  ZC_EXPECT(field.index == 2);
  ZC_EXPECT(field.tupleType == environment.type);
  for (const auto& call : module.closureCalls()) {
    ZC_EXPECT(call.closure == environment.closure);
    ZC_EXPECT(call.environmentType == environment.type);
    ZC_EXPECT(!call.consumesEnvironment);
  }
  auto dump = module.dump();
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("closure-environment h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("closure-call h"_zc));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(dump).contains("place-write h"_zc));

  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& repository = ZC_REQUIRE_NONNULL(session.getCheckedFactsRepository());
  const auto& checked = ZC_REQUIRE_NONNULL(repository.lookup(module.checkedEvidenceLease()));
  const auto signatures = session.getVerifiedSignatureFacts()[0].signatures();
  for (const auto& function : module.functions()) {
    if (function.definition != environment.closure) continue;
    ZC_REQUIRE(function.parameters.size() == 2);
    detail::HirNodeTable malformed;
    const auto declaration = malformed.allocateNode();
    const auto construction = malformed.allocateNode();
    zc::Vector<HirParameter> parameters;
    for (const auto& parameter : function.parameters) {
      parameters.add(HirParameter{parameter.key.clone(), parameter.type, parameter.sourceSpan});
    }
    malformed.add(HirFunctionDeclaration{declaration,
                                         function.definition,
                                         function.resultType,
                                         zc::mv(parameters),
                                         zc::none,
                                         function.visibility.clone(),
                                         function.linkage,
                                         function.sourceSpan,
                                         {},
                                         zc::none});
    auto captures = zc::heapArray(environment.captures.asPtr());
    captures[2].mode = CaptureMode::SharedReference;
    malformed.add(HirClosureEnvironmentExpression{
        construction, environment.closure, environment.type,
        zc::Vector<HirClosureCapture>(zc::mv(captures)), environment.sourceSpan});
    const auto rejected = detail::verifyHirClosureAuthority(malformed, checked, bound.definitions(),
                                                            signatures, types);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(rejected) == construction.ordinal());
  }
}

ZC_TEST("Recursive HIR reuses capture environments across closure aliases") {
  const mir::MirPipelineFixture fixture(R"zom(
fn directAlias() -> i32 {
  let seed: i32 = 40;
  let f = fn() -> i32 { return seed + 2; };
  return f();
}
fn copiedCaptures() -> i32 {
  let left: i32 = 20;
  let right: i32 = 22;
  let f = () -> i32 => left + right;
  let g = f;
  let h = g;
  return h();
}
fn copiedLiteralArgument() -> i32 {
  let seed: i32 = 40;
  let f = fn(delta: i32) -> i32 { return seed + delta; };
  let g = f;
  return g(2);
}
fn directLiteralArgument() -> i32 {
  let seed: i32 = 40;
  let f = (delta: i32) -> i32 => seed + delta;
  return f(2);
}
fn namedArgument(input: i32) -> i32 {
  let seed: i32 = 40;
  let f = (delta: i32) -> i32 => seed + delta;
  let g = f;
  return g(input);
}
fn independentCopies() -> i32 {
  let seed: i32 = 42;
  let f = fn() -> i32 { return seed; };
  let g = f;
  let h = f;
  return h();
}
fn runtimeCapture(input: i32) -> i32 {
  let seed: i32 = input;
  let f = fn() -> i32 { return seed; };
  let g = f;
  return g();
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.closureEnvironments().size() == 7);
  ZC_REQUIRE(module.closureCalls().size() == 7);
  size_t captureCount = 0;
  size_t literalArguments = 0;
  size_t parameterArguments = 0;
  for (const auto& environment : module.closureEnvironments()) {
    captureCount += environment.captures.size();
    size_t matchedCalls = 0;
    for (const auto& call : module.closureCalls()) {
      if (call.closure != environment.closure) continue;
      ++matchedCalls;
      ZC_EXPECT(!call.consumesEnvironment);
      ZC_EXPECT(call.environmentType == environment.type);
      const auto& reference = ZC_REQUIRE_NONNULL(module.localReferences(call.environment));
      bool usesOriginal = false;
      for (const auto& binding : module.locals()) {
        if (binding.initializer == environment.node && binding.local == reference.local) {
          usesOriginal = true;
        }
      }
      ZC_EXPECT(usesOriginal);
      for (const auto& argument : call.arguments) {
        const auto value = ZC_REQUIRE_NONNULL(argument.expression);
        literalArguments += module.expressions(value) != zc::none;
        parameterArguments += module.parameterReferences(value) != zc::none;
      }
    }
    ZC_EXPECT(matchedCalls == 1);
  }
  ZC_EXPECT(captureCount == 8);
  ZC_EXPECT(literalArguments == 2);
  ZC_EXPECT(parameterArguments == 1);
}

ZC_TEST("HIR verifies frame-local closure environment transport and mutable places") {
  const mir::MirPipelineFixture fixture(R"zom(
fn run() -> i32 {
  mut left: i32 = 2;
  mut right: i32 = 4;
  let first = fn(delta: i32) -> i32 { left += delta; return left; };
  let second = fn(delta: i32) -> i32 { right += delta; return right; };
  return first(1) + second(2);
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  auto authority = session.materializeCheckerIdentityAuthority();
  const auto& identities = ZC_REQUIRE_NONNULL(authority);
  const auto& bound = ZC_REQUIRE_NONNULL(identities.boundModule(module.module()));
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  ZC_REQUIRE(module.closureEnvironments().size() == 2);
  ZC_REQUIRE(module.closureCalls().size() == 2);
  const auto& first = module.closureEnvironments()[0];
  const auto& second = module.closureEnvironments()[1];
  ZC_REQUIRE(first.type == second.type);
  ZC_REQUIRE(first.captures.size() == 1);
  ZC_REQUIRE(module.expressions().size() != 0);
  const auto& scalar = module.expressions()[0];
  const auto& capture = first.captures[0];
  ZC_REQUIRE(scalar.type == capture.type);
  ZC_REQUIRE(capture.mode == checker::checked::CaptureMode::MutableReference);
  const auto& firstCall = module.closureCalls()[0];
  const auto& secondCall = module.closureCalls()[1];
  ZC_REQUIRE(firstCall.environmentPointerType == secondCall.environmentPointerType);
  zc::Maybe<const HirFunctionDeclaration&> caller;
  for (const auto& function : module.functions()) {
    if (function.parameters.empty()) caller = function;
  }
  const auto& source = ZC_REQUIRE_NONNULL(caller);
  const auto span = source.sourceSpan;
  const auto capturedId = ZC_REQUIRE_NONNULL(HirLocalId::fromOrdinal(1));
  const auto environmentId = ZC_REQUIRE_NONNULL(HirLocalId::fromOrdinal(2));
  const auto otherLocalId = ZC_REQUIRE_NONNULL(HirLocalId::fromOrdinal(3));

  enum class Case {
    DirectEnvironment,
    StoredEnvironment,
    EmptyEnvironment,
    OutOfOrderCapture,
    ImmutableCapture,
    WrongEnvironmentPointer,
    OutOfOrderArgument,
    MissingEnvironmentLocal,
    WrongClosureOrigin,
    EscapingEnvironment,
    MutableWrite,
    ImmutableWrite,
    OutOfOrderWrite,
  };
  for (const auto test :
       {Case::DirectEnvironment, Case::StoredEnvironment, Case::EmptyEnvironment,
        Case::OutOfOrderCapture, Case::ImmutableCapture, Case::WrongEnvironmentPointer,
        Case::OutOfOrderArgument, Case::MissingEnvironmentLocal, Case::WrongClosureOrigin,
        Case::EscapingEnvironment, Case::MutableWrite, Case::ImmutableWrite,
        Case::OutOfOrderWrite}) {
    detail::HirNodeBuilder candidate;
    const auto function = candidate.allocateNode({});
    const auto block = candidate.allocateNode({});
    const auto captured = candidate.allocateNode({});
    const auto initializer = candidate.allocateNode({});
    zc::Vector<HirNodeId> statements;
    statements.add(captured);
    auto addScalar = [&](HirNodeId node) {
      candidate.table.add(HirScalarLiteralExpression{node, scalar.type, scalar.value.clone(),
                                                     HirValueCategory::Value, span});
    };
    auto addReference = [&](HirNodeId node, HirLocalId local, identity::SemanticTypeId type) {
      candidate.table.add(
          HirLocalReferenceExpression{node, local, type, HirValueCategory::Place, span});
    };
    const auto addLocal = [&](HirNodeId node, HirLocalId local, identity::SemanticTypeId type,
                              HirNodeId value, bool mutating) {
      candidate.table.add(HirLocalBinding{node, local, type, value, span, span, {}, mutating});
    };
    addScalar(initializer);
    addLocal(captured, capturedId, scalar.type, initializer, test != Case::ImmutableCapture);

    const bool direct = test == Case::DirectEnvironment;
    const bool escaping = test == Case::EscapingEnvironment;
    const auto environmentStorage = direct ? HirNodeId{} : candidate.allocateNode({});
    auto environment = direct ? HirNodeId{} : candidate.allocateNode({});
    auto capturePlace = direct ? HirNodeId{} : candidate.allocateNode({});
    if (!direct) statements.add(environmentStorage);
    const auto returned = candidate.allocateNode({});
    const auto call = candidate.allocateNode({});
    if (direct) {
      environment = candidate.allocateNode({});
      capturePlace = candidate.allocateNode({});
    }
    if (!direct) addLocal(environmentStorage, environmentId, first.type, environment, true);
    addReference(capturePlace, capturedId, scalar.type);
    const auto passedEnvironment = direct ? environment : candidate.allocateNode({});
    if (!direct) {
      const auto local = test == Case::MissingEnvironmentLocal ? otherLocalId : environmentId;
      addReference(passedEnvironment, local, first.type);
    }
    const auto argument = candidate.allocateNode({});
    addScalar(argument);

    zc::Vector<HirClosureCapture> captures;
    if (test != Case::EmptyEnvironment) {
      const auto place = test == Case::OutOfOrderCapture ? captured : capturePlace;
      captures.add(HirClosureCapture{place, capture.type, capture.fieldType, capture.mode});
    }
    candidate.table.add(HirClosureEnvironmentExpression{environment, first.closure, first.type,
                                                        zc::mv(captures), span});

    zc::Vector<HirDirectCallArgument> arguments;
    const auto argumentExpression = test == Case::OutOfOrderArgument ? passedEnvironment : argument;
    arguments.add(HirDirectCallArgument{scalar.type,
                                        zc::none,
                                        zc::none,
                                        zc::none,
                                        zc::none,
                                        zc::none,
                                        span,
                                        {},
                                        argumentExpression});
    const auto callee = test == Case::WrongClosureOrigin ? second.closure : first.closure;
    const auto pointer = test == Case::WrongEnvironmentPointer ? capture.fieldType
                                                               : firstCall.environmentPointerType;
    candidate.table.add(HirClosureCallExpression{call, callee, passedEnvironment, first.type,
                                                 pointer, scalar.type, zc::mv(arguments), span,
                                                 false});

    HirNodeId write;
    if (test == Case::MutableWrite || test == Case::ImmutableWrite ||
        test == Case::OutOfOrderWrite) {
      const auto destination = candidate.allocateNode({});
      const auto initial = candidate.allocateNode({});
      write = candidate.allocateNode({});
      const auto place = candidate.allocateNode({});
      const auto value = candidate.allocateNode({});
      addLocal(destination, otherLocalId, scalar.type, initial, test != Case::ImmutableWrite);
      addScalar(initial);
      addReference(place, otherLocalId, scalar.type);
      addScalar(value);
      candidate.table.add(HirPlaceWriteStatement{
          write, place, scalar.type, test == Case::OutOfOrderWrite ? place : value, span, span});
      statements.add(destination);
      statements.add(write);
    }

    auto returnedValue = call;
    auto resultType = scalar.type;
    if (escaping) {
      statements.add(call);
      returnedValue = candidate.allocateNode({});
      resultType = first.type;
      addReference(returnedValue, environmentId, resultType);
    }
    statements.add(returned);
    candidate.table.add(HirReturnStatement{returned, resultType, returnedValue, span});
    candidate.table.add(HirBlockStatement{block, zc::mv(statements), span});
    candidate.table.add(HirFunctionDeclaration{function,
                                               source.definition,
                                               resultType,
                                               {},
                                               zc::none,
                                               source.visibility.clone(),
                                               source.linkage,
                                               span,
                                               block,
                                               zc::none});

    const auto rejected = detail::verifyHirStructure(candidate, module.sourceFiles(), bound.tree(),
                                                     module.module(), identities, types);
    switch (test) {
      case Case::DirectEnvironment:
      case Case::StoredEnvironment:
      case Case::MutableWrite:
        ZC_EXPECT(rejected == zc::none);
        break;
      case Case::EmptyEnvironment:
      case Case::OutOfOrderCapture:
      case Case::ImmutableCapture:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(rejected) == environment.ordinal());
        break;
      case Case::WrongEnvironmentPointer:
      case Case::OutOfOrderArgument:
      case Case::MissingEnvironmentLocal:
      case Case::WrongClosureOrigin:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(rejected) == call.ordinal());
        break;
      case Case::EscapingEnvironment:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(rejected) == returned.ordinal());
        break;
      case Case::ImmutableWrite:
      case Case::OutOfOrderWrite:
        ZC_EXPECT(ZC_REQUIRE_NONNULL(rejected) == write.ordinal());
        break;
    }
  }
}

ZC_TEST("HIR keeps the checked destructor write for a moved closure field") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Copy};
struct Parcel { mut value: i32, deinit() { this.value = 0; } }
impl !Copy for Parcel;
fn consume(parcel: Parcel) -> i32 { return parcel.value; }
fn entry() -> i32 {
  let packet = Parcel { value: 42 };
  let deliver = () -> i32 => consume(packet);
  return deliver();
}
)zom"_zc);
  const auto& session = fixture.sessionRef();
  const auto& module = session.getVerifiedHirModules()[0];
  ZC_REQUIRE(module.closureEnvironments().size() == 1);
  const auto& environment = module.closureEnvironments()[0];
  ZC_REQUIRE(environment.captures.size() == 1);
  ZC_EXPECT(environment.captures[0].mode == checker::checked::CaptureMode::Move);
  size_t moveCapturedBindings = 0;
  for (const auto& local : module.locals()) {
    if (local.moveCaptured) {
      ++moveCapturedBindings;
      ZC_EXPECT(local.type == environment.captures[0].type);
    }
  }
  ZC_EXPECT(moveCapturedBindings == 1);
  ZC_REQUIRE(module.parameterFieldWrites().size() == 1);
  const auto& write = module.parameterFieldWrites()[0];
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  bool destructor = false;
  bool closure = false;
  for (const auto& function : module.functions()) {
    if (function.definition == environment.closure) {
      closure = true;
      ZC_EXPECT(function.ownedClosureEnvironment == environment.type);
    }
    ZC_IF_SOME(receiver, function.receiver) {
      destructor = true;
      const auto& receiverType = ZC_REQUIRE_NONNULL(
          detail::hirType<type::semantic::ReferenceTypeData>(types, receiver.type));
      ZC_EXPECT(receiverType.mutability == type::semantic::Mutability::Mutable);
      ZC_EXPECT(receiverType.referent == environment.captures[0].type);
      ZC_EXPECT(write.parameter == receiver.key);
    }
  }
  ZC_EXPECT(closure);
  ZC_EXPECT(destructor);
}

ZC_TEST("HIR forwards a transitive Copy capture into a nested expression closure") {
  const mir::MirPipelineFixture fixture(R"zom(
fn run(seed: i32) -> i32 {
  let outer = fn(delta: i32) -> i32 {
    let offset: i32 = delta + 1;
    let inner = (step: i32) -> i32 => seed + offset + step;
    return inner(1);
  };
  return outer(2);
}
)zom"_zc);
  const auto& module = fixture.sessionRef().getVerifiedHirModules()[0];
  ZC_REQUIRE(module.closureEnvironments().size() == 2);
  ZC_REQUIRE(module.closureCalls().size() == 2);
  bool forwarded = false;
  for (const auto& environment : module.closureEnvironments()) {
    if (environment.captures.size() != 2) continue;
    forwarded = true;
    const auto& inherited =
        ZC_REQUIRE_NONNULL(module.tupleProjections(environment.captures[0].place));
    ZC_EXPECT(inherited.index == 0);
    ZC_EXPECT(module.dereferences(inherited.object) != zc::none);
    ZC_EXPECT(module.localReferences(environment.captures[1].place) != zc::none);
  }
  ZC_EXPECT(forwarded);
}

}  // namespace
}  // namespace zomlang::compiler::hir
