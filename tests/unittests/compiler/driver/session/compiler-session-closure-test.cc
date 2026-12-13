// Copyright (c) 2025 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#include "tests/unittests/compiler/driver/session/compiler-session-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::driver::session_test {
namespace {

static void expectNonCapturingClosureCall(const CompilerSession& session, size_t arity) {
  const auto modules = session.getVerifiedHirModules();
  ZC_REQUIRE(modules.size() == 1);
  const auto& hir = modules[0];
  ZC_REQUIRE(hir.functionAddresses().size() == 1);
  ZC_REQUIRE(hir.functionValueCalls().size() == 1);
  const auto& address = hir.functionAddresses()[0];
  const auto& call = hir.functionValueCalls()[0];
  ZC_EXPECT(call.functionType == address.functionType);
  ZC_REQUIRE(hir.functions().size() == 2);
  const auto& caller = hir.functions()[hir.functions()[0].definition == address.function ? 1 : 0];
  const auto body = hir.blocks(caller.body);
  ZC_REQUIRE(body != zc::none);
  const auto& statements = ZC_ASSERT_NONNULL(body).statements;
  ZC_REQUIRE(call.arguments.size() == arity);
  for (const auto& argument : call.arguments) {
    ZC_REQUIRE(argument.expression != zc::none);
    ZC_EXPECT(hir.expressions(ZC_ASSERT_NONNULL(argument.expression)) != zc::none);
  }

  auto callable = call.function;
  for (size_t step = 0; step < statements.size() && callable != address.node; ++step) {
    const auto reference = hir.localReferences(callable);
    ZC_REQUIRE(reference != zc::none);
    const auto local = ZC_ASSERT_NONNULL(reference).local;
    for (const auto statement : statements) {
      ZC_IF_SOME(binding, hir.locals(statement)) {
        if (binding.local != local) continue;
        ZC_REQUIRE(binding.initializer != zc::none);
        callable = ZC_ASSERT_NONNULL(binding.initializer);
        break;
      }
    }
  }
  ZC_EXPECT(callable == address.node);

  const auto checked = session.getOwnershipCheckedMirModules();
  ZC_REQUIRE(checked.size() == 1);
  const auto functions = checked[0].builtMir().functions();
  ZC_REQUIRE(functions.size() == 2);
  size_t addresses = 0;
  size_t calls = 0;
  size_t closures = 0;
  for (const auto& function : functions) {
    if (function.owner == address.function) {
      ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Closure);
      ++closures;
    }
    for (const auto& block : function.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& value = statement.assignmentValue().value;
        if (value.kind() != mir::MirRvalueKind::FunctionAddress) continue;
        ZC_EXPECT(value.functionAddressValue().function == address.function);
        ++addresses;
      }
      if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
        ZC_EXPECT(block.terminator.codePointerCallValue().arguments.size() == arity);
        ++calls;
      }
    }
  }
  ZC_EXPECT(closures == 1);
  ZC_EXPECT(addresses == 1);
  ZC_EXPECT(calls == 1);
}

ZC_TEST("CompilerSessionTest.LowersZeroCaptureClosureAliasCallToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    ZC_EXPECT(hir.blocks().size() == 2);
    ZC_EXPECT(hir.returns().size() == 2);
    ZC_EXPECT(hir.expressions().size() == 1);
    expectNonCapturingClosureCall(*session, 0);
    ZC_EXPECT(hir.locals().size() == 1);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  expectLowered("fn entry() -> i32 { let f = fn() -> i32 { return 42; }; return f(); }\n"_zc);
  expectLowered("fn entry() -> i32 { let f = () -> i32 => 42; return f(); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ZeroArgumentCopiedClosureValueCallLowersToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 0);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  expectLowered(
      "fn entry() -> i32 { let f = fn() -> i32 { return 42; }; "
      "let g = f; return g(); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = () -> i32 => 42; "
      "let g = f; return g(); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterParameterReferenceClosureValueCallLowersToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 3);
    ZC_EXPECT(hir.parameterReferences().size() == 1);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => c; "
      "let g = f; return g(1, 2, 3); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return c; }; "
      "let g = f; return g(1, 2, 3); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterFlatBodyArmClosuresLowerToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 3);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Expression-body lambda spelling for each flat arm.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => -b; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => b + 1; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + b; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
  // Block-body function-expression spelling of the two-identifier arm.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a + b; }; "
      "let g = f; return g(20, 21, 22); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterNestedBodyArmClosuresLowerToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 3);
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
    ZC_EXPECT(hir.parameterReferences().size() == 3);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Inner binary on the left: (a + b) + c.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + b + c; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Mirrored orientation: a + (b + c).
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + (b + c); "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Repeated inner operand reads one parameter local twice.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a + a + c; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Left-associative subtraction must not be reassociated.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => a - b - c; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ThreeParameterNestedBlockSpellingsLowerToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 3);
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
    ZC_EXPECT(hir.parameterReferences().size() == 3);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Block-body function-expression spelling, inner on the left.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a + b + c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body function-expression spelling, mirrored orientation.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a + (b + c); }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body function-expression spelling, subtraction order.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return a - b - c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body paren-arrow lambda spelling.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { return a + b + c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body paren-arrow lambda spelling, subtraction order.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { return a - b - c; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.RecursiveClosuresSupportBothBlockSpellings") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_REQUIRE(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
    ZC_EXPECT(session->getIncidents().empty());
  };
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { return a + b; }; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { return (a + b) + (a + 1); "
      "}; "
      "let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32, d: i32) -> i32 { return a + b + c + "
      "d; }; "
      "let g = f; return g(10, 20, 30, 40); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ParameterizedBlockBodyLambda") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (x: i32) -> i32 => { return x; }; "
      "return f(1); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.SingleParameterNonCapturingClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(n: i32) -> i32 { return n; }; "
      "return f(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // Exactly one HIR function carries a parameter: the closure, with one.
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  // The single call carries the explicit literal argument.
  expectNonCapturingClosureCall(*session, 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterNonCapturingClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { return a; }; "
      "return f(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  // Exactly one HIR function carries a parameter: the closure, with two.
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  // The single call carries the two explicit literal arguments.
  expectNonCapturingClosureCall(*session, 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.NonCapturingClosureSupportsFourParameters") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_REQUIRE(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
    ZC_EXPECT(session->getIncidents().empty());
  };
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32, d: i32) -> i32 => d; "
      "return f(1, 2, 3, 4); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => { return n; }; "
      "return f(42); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ExpressionBodyLambdaParameterLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => n; "
      "return f(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  expectNonCapturingClosureCall(*session, 1);
  // A one-parameter binary that names the sole parameter twice (`x + x`) is
  // now admitted as a repeated-operand closure; see the dedicated
  // OneParameterRepeatedOperandClosureLowersToHirAndMir test for its HIR/MIR
  // shape and native lowering.
}

ZC_TEST("CompilerSessionTest.TwoParameterExpressionBodyCopiedLambdaLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a; "
      "let g = f; return g(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.calls().size() == 0);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.CopiedClosureValueCallLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(n: i32) -> i32 { return n; }; "
      "let g = f; return g(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  // The entry and the closure.
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 1);
  ZC_EXPECT(hir.calls().size() == 0);
  // The entry owns two pointer-chain locals and the closure owns one parameter.
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterCopiedClosureValueCallLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { return a; }; "
      "let g = f; return g(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.calls().size() == 0);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterArithmeticExpressionBodyClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a + b; "
      "let g = f; return g(40, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterNestedBinaryExpressionClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => (a + b) + 1; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterNestedBinaryInnerOnRightClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => 1 + (a + b); "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterSequentialLocalBlockClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { "
      "let t = a + b; return t + 1; }; let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.ThreeParameterSequentialLocalBlockClosuresLowerToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 3);
    // One binding binary and one trailing return binary, plus the local binding.
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == 2);
    size_t parameterBearingFunctions = 0;
    size_t closureParameterTotal = 0;
    for (const auto& function : hir.functions()) {
      if (function.parameters.size() == 0) { continue; }
      ++parameterBearingFunctions;
      closureParameterTotal += function.parameters.size();
    }
    ZC_EXPECT(parameterBearingFunctions == 1);
    ZC_EXPECT(closureParameterTotal == 3);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Block-body function-expression, parameter and literal returns.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; return t + c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; return t + 1; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a - b; return t - c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; return c + t; }; let g = f; return g(10, 20, 30); }\n"_zc);
  // Block-body paren-arrow lambda spelling.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; return t + c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; return t + 1; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a - b; return t - c; }; let g = f; return g(10, 20, 30); }\n"_zc);
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; return c + t; }; let g = f; return g(10, 20, 30); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.SequentialBlockLambdaCopiesLocal") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; let u = t; return u + c; }; let g = f; return g(10, 20, 30); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.GeneralSequentialLocalBlockClosuresLowerToHirAndMir") {
  const auto expectLowered = [](zc::StringPtr source, size_t bindingCount) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());
    ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
    const auto& hir = session->getVerifiedHirModules()[0];
    ZC_EXPECT(hir.functions().size() == 2);
    expectNonCapturingClosureCall(*session, 3);
    // One primitive binary per binding plus the trailing return binary.
    ZC_EXPECT(hir.primitiveBinaryOperations().size() == bindingCount + 1);
    ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
    ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
  };
  // Three statements, two bindings, local chain in the function-expression
  // spelling (`t` feeds `u`).
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = a + b; let u = t + c; return u + 1; }; let g = f; "
      "return g(10, 20, 30); }\n"_zc,
      2);
  // Three statements in the block-body lambda spelling.
  expectLowered(
      "fn entry() -> i32 { let f = (a: i32, b: i32, c: i32) -> i32 => { "
      "let t = a + b; let u = t + c; return u + 1; }; let g = f; "
      "return g(10, 20, 30); }\n"_zc,
      2);
  // Four statements, three bindings, with an earlier local reused twice and a
  // non-canonical operand order in the first binding.
  expectLowered(
      "fn entry() -> i32 { let f = fn (a: i32, b: i32, c: i32) -> i32 { "
      "let t = b + a; let u = c + t; let v = u + a; return v + 1; }; let g = f; "
      "return g(10, 20, 30); }\n"_zc,
      3);
}

ZC_TEST("CompilerSessionTest.SequentialBlockClosureCapturesOuterLocal") {
  auto session = packageSession(
      "fn entry() -> i32 { let outer = 5; let f = fn (a: i32, b: i32) -> i32 { "
      "let t = outer + a; return t + 1; }; let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.SequentialBlockClosureCopiesLocal") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(a: i32, b: i32) -> i32 { "
      "let t = a + b; let u = t; return u + 1; }; let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.TwoParameterRepeatedOperandClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a + a; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 2);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == hir.parameterReferences()[1].parameter);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterRepeatedOperandComparisonClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> bool { let f = (a: i32, b: i32) -> bool => a < a; "
      "let g = f; return g(20, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_REQUIRE(hir.parameterReferences().size() == 2);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == hir.parameterReferences()[1].parameter);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterRepeatedOperandClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => n + n; "
      "let g = f; return g(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 2);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == hir.parameterReferences()[1].parameter);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterComparisonClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> bool { let f = (a: i32, b: i32) -> bool => a < b; "
      "let g = f; return g(1, 2); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  const auto& comparison = hir.primitiveBinaryOperations()[0];
  ZC_EXPECT(comparison.operandType != comparison.type);
  size_t parameterBearingFunctions = 0;
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 0) { continue; }
    ++parameterBearingFunctions;
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(parameterBearingFunctions == 1);
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterLiteralArithmeticClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => n + 1; "
      "let g = f; return g(41); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterUnusedSecondLiteralArithmeticClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => a + 1; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(hir.parameterReferences().size() == 1);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterSecondPositionLiteralArithmeticClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => b + 1; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 1);
  const hir::HirFunctionDeclaration* closureFunction = nullptr;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 2) { closureFunction = &function; }
  }
  ZC_REQUIRE(closureFunction != nullptr);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == closureFunction->parameters[1].key);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterUnaryClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => -n; "
      "let g = f; return g(5); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 1);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 1);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterUnusedSecondUnaryClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => -a; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(hir.parameterReferences().size() == 1);
  size_t closureParameterTotal = 0;
  for (const auto& function : hir.functions()) {
    closureParameterTotal += function.parameters.size();
  }
  ZC_EXPECT(closureParameterTotal == 2);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.TwoParameterSecondPositionUnaryClosureLowersToHirAndMir") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = (a: i32, b: i32) -> i32 => -b; "
      "let g = f; return g(20, 21); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  expectNonCapturingClosureCall(*session, 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(hir.parameterReferences().size() == 1);
  const hir::HirFunctionDeclaration* closureFunction = nullptr;
  for (const auto& function : hir.functions()) {
    if (function.parameters.size() == 2) { closureFunction = &function; }
  }
  ZC_REQUIRE(closureFunction != nullptr);
  ZC_EXPECT(hir.parameterReferences()[0].parameter == closureFunction->parameters[1].key);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.OneParameterBitNotUnaryClosureLowersToHirAndMir") {
  // RFC 0057 slice 2: a non-capturing one-parameter closure whose body is one
  // bitwise-not unary over its declared parameter (`(n) -> i32 => ~n`), reached
  // through a whole-local copy chain. The unary desugars to n ^ -1, exercising
  // the BitXor arithmetic operator distinct from the Add/Sub of the other
  // integer unary spellings. HIR and MIR publish with zero diagnostics.
  auto session = packageSession(
      "fn entry() -> i32 { let f = (n: i32) -> i32 => ~n; "
      "let g = f; return g(0); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_REQUIRE(session->getVerifiedHirModules().size() == 1);
  const auto& hir = session->getVerifiedHirModules()[0];
  ZC_EXPECT(hir.functions().size() == 2);
  ZC_EXPECT(hir.primitiveBinaryOperations().size() == 1);
  ZC_EXPECT(hir.primitiveBinaryOperations()[0].isUnaryDesugar);
  ZC_REQUIRE(session->getOwnershipCheckedMirModules().size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules()[0].builtMir().functions().size() == 2);
}

ZC_TEST("CompilerSessionTest.LogicalNotClosure") {
  auto session = packageSession(
      "fn entry() -> bool { let f = (b: bool) -> bool => !b; "
      "let g = f; return g(true); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

}  // namespace
}  // namespace zomlang::compiler::driver::session_test
