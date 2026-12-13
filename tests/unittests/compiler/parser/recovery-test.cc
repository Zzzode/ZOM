// Copyright (c) 2024-2025 Zode.Z. All rights reserved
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
// See the License for the specific language governing permissions and
// limitations under the License.

// Recovery contract tests per RFC 0002.
//
// These tests verify the parser's error-recovery guarantees:
//   1. Bounded diagnostics (retained facts stay within the fail-closed ceiling)
//   2. EOF termination (parser always terminates at EOF)
//   3. Progress invariants (recovery always advances the token cursor)
//   4. Fail closed on error (parse() returns zc::none)

#include <cstddef>
#include <cstring>

#include "compiler/ast/tree.h"
#include "compiler/basic/string-pool.h"
#include "compiler/basic/zomlang-opts.h"
#include "compiler/diagnostics/fact/source-diagnostic-draft-buffer.h"
#include "compiler/parser/parser.h"
#include "compiler/source/manager.h"
#include "zc/core/common.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang {
namespace compiler {
namespace parser {

namespace {

/// \brief Display budget applied by `DiagnosticPolicy` at the consumer boundary.
///
/// Production is deliberately not bounded by this value: RFC 0047 keeps display
/// budgeting a consumer policy that never suppresses a retained fact.
constexpr size_t kDisplayErrorBudget = 100;

/// \brief Fail-closed ceiling on retained source diagnostic facts.
constexpr size_t kMaximumSourceFacts = 4096;

zc::String repeatSource(zc::StringPtr source, size_t count) {
  zc::String result = zc::heapString(source.size() * count);
  char* cursor = result.begin();
  for (size_t i = 0; i < count; ++i) {
    memcpy(cursor, source.begin(), source.size());
    cursor += source.size();
  }
  return result;
}

/// Helper: create a parser for the given source code and run parse().
/// Returns the parse result and sets hadErrors / errorCount from the engine.
struct ParseOutcome {
  zc::Maybe<ast::Tree> result;
  bool hadErrors = false;
  size_t errorCount = 0;
  zc::Vector<diagnostics::ParserRecoveryDiagnostic> parserErrors;
};

ParseOutcome parseSource(zc::StringPtr source) {
  auto sourceManager = zc::heap<source::SourceManager>();
  basic::LangOptions langOpts;
  basic::StringPool stringPool;

  auto bufferId = sourceManager->addMemBufferCopy(source.asBytes(), "recovery-test.zom");
  diagnostics::SourceDiagnosticDraftBuffer diagnosticFacts(*sourceManager, bufferId);
  Parser parser(*sourceManager, diagnosticFacts, langOpts, stringPool, bufferId);

  ParseOutcome outcome;
  outcome.result = parser.parse();
  outcome.hadErrors = diagnosticFacts.hasErrors();
  outcome.errorCount = diagnosticFacts.errorCount();
  outcome.parserErrors = diagnosticFacts.copyParserRecoveryDiagnostics();
  return outcome;
}

}  // namespace

// ============================================================================
// 1. Bounded diagnostics -- production is bounded by the fail-closed fact
//    ceiling, not by a display budget
// ============================================================================

ZC_TEST("RecoveryTest.BoundedDiagnostics") {
  // Each "let = ;" on its own line produces errors at unique locations. Every
  // produced fact is retained: per RFC 0047 display budgeting is a consumer
  // policy and never suppresses a fact that reached the request root. The only
  // production bound is the fail-closed source fact ceiling.
  zc::String source = repeatSource("let = ;\n"_zc, 200);
  auto outcome = parseSource(source.asPtr());

  ZC_EXPECT(outcome.hadErrors, "Invalid source should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed on invalid input");
  ZC_EXPECT(outcome.errorCount > kDisplayErrorBudget,
            "Production retains every fact rather than stopping at the display budget");
  ZC_EXPECT(outcome.errorCount <= kMaximumSourceFacts,
            "Retained facts must stay within the fail-closed source fact ceiling");
}

ZC_TEST("RecoveryTest.BoundedDiagnosticsManyInvalidStatements") {
  // Alternative path: many malformed expression-statement-like tokens, each on
  // its own line, so every fact carries a distinct occurrence.
  zc::String source = repeatSource("} } } } } } } } } }\n"_zc, 25);
  auto outcome = parseSource(source.asPtr());

  ZC_EXPECT(outcome.hadErrors, "Unbalanced braces should produce errors");
  ZC_EXPECT(outcome.errorCount <= kMaximumSourceFacts,
            "Retained facts must stay within the fail-closed source fact ceiling");
}

// ============================================================================
// 2. EOF termination -- parser always terminates cleanly at EOF
// ============================================================================

ZC_TEST("RecoveryTest.EofTerminationMidLet") {
  // Source ends mid-let-statement without a value or semicolon.
  // The parser must reach EOF and return rather than looping.
  auto outcome = parseSource("let x = ");

  ZC_EXPECT(outcome.hadErrors, "Incomplete let statement should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed");
  // If we reach here, the parser terminated -- no infinite loop.
}

ZC_TEST("RecoveryTest.EofTerminationMidFunction") {
  // Source ends mid-function-body without a closing brace.
  auto outcome = parseSource("fn foo() { let x = 1;");

  ZC_EXPECT(outcome.hadErrors, "Unclosed function body should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed");
}

ZC_TEST("RecoveryTest.EofTerminationMidExpression") {
  // Source ends mid-binary-expression.
  auto outcome = parseSource("let x = 1 +");

  ZC_EXPECT(outcome.hadErrors, "Incomplete expression should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed");
}

ZC_TEST("RecoveryTest.EofTerminationMidString") {
  // Source ends with an unterminated string literal.
  auto outcome = parseSource("let x = \"hello");

  ZC_EXPECT(outcome.hadErrors, "Unterminated string should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed");
}

ZC_TEST("RecoveryTest.EofTerminationEmptySource") {
  // Empty source should parse successfully and terminate.
  auto outcome = parseSource("");

  ZC_EXPECT(!outcome.hadErrors, "Empty source should not produce errors");
  ZC_EXPECT(outcome.result != zc::none, "Empty source should parse successfully");
}

// ============================================================================
// 3. Progress invariant -- recovery always advances the token cursor
// ============================================================================

ZC_TEST("RecoveryTest.ProgressInvariantManyInvalidTokens") {
  // Feed a large number of consecutive invalid tokens.  If the recovery
  // system ever failed to advance the cursor, this would hang forever.
  // The fact that parse() returns proves the progress invariant holds.
  zc::String source = repeatSource("} "_zc, 1000);
  auto outcome = parseSource(source.asPtr());

  // Parser returned -- progress invariant verified.
  ZC_EXPECT(outcome.hadErrors, "Many invalid tokens should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed");
}

ZC_TEST("RecoveryTest.ProgressInvariantRepeatedMalformedLets") {
  // Each "let = ;" triggers a recovery.  Verify that the parser
  // processes all of them and returns (no infinite loop).
  zc::String source = repeatSource("let = ;\n"_zc, 500);
  auto outcome = parseSource(source.asPtr());

  // Parser returned -- each recovery step advanced the cursor.
  ZC_EXPECT(outcome.hadErrors, "Malformed let statements should produce errors");
  ZC_EXPECT(outcome.errorCount <= kMaximumSourceFacts,
            "Retained facts must stay within the fail-closed source fact ceiling");
}

ZC_TEST("RecoveryTest.ProgressInvariantMixedGarbage") {
  // Mix of valid-but-out-of-context tokens to stress recovery paths.
  // Uses statement-level malformed constructs that recovery can handle.
  zc::String source = repeatSource("let = ;\nfn ( { }\nlet x = ;\n"_zc, 50);
  auto outcome = parseSource(source.asPtr());

  // Parser returned -- progress holds across mixed garbage.
  ZC_EXPECT(outcome.hadErrors, "Mixed garbage should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed");
  ZC_EXPECT(outcome.errorCount <= kMaximumSourceFacts,
            "Retained facts must stay within the fail-closed source fact ceiling");
}

// ============================================================================
// 4. Fail closed on error -- parse() returns zc::none after any error
// ============================================================================

ZC_TEST("RecoveryTest.FailClosedMissingInitializer") {
  auto outcome = parseSource("let x = ;");

  ZC_EXPECT(outcome.hadErrors, "Missing initializer should produce errors");
  ZC_EXPECT(outcome.result == zc::none,
            "Parser must fail closed (return zc::none) for missing initializer");
}

ZC_TEST("RecoveryTest.FailClosedMissingSemicolon") {
  auto outcome = parseSource("let x = 1 let y = 2;");

  ZC_EXPECT(outcome.hadErrors, "Missing semicolon should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed for missing semicolons");
}

ZC_TEST("RecoveryTest.FailClosedMissingClosingBrace") {
  auto outcome = parseSource("fn foo() { let x = 1;");

  ZC_EXPECT(outcome.hadErrors, "Missing closing brace should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed for unclosed function body");
}

ZC_TEST("RecoveryTest.FailClosedUnterminatedString") {
  auto outcome = parseSource("let x = \"hello");

  ZC_EXPECT(outcome.hadErrors, "Unterminated string should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed for unterminated string literal");
}

ZC_TEST("RecoveryTest.FailClosedInvalidTokenSequence") {
  auto outcome = parseSource("let = ;");

  ZC_EXPECT(outcome.hadErrors, "Invalid token sequence should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed for invalid token sequences");
}

ZC_TEST("RecoveryTest.FailClosedExtraTokens") {
  auto outcome = parseSource("let x = 1; } extra");

  ZC_EXPECT(outcome.hadErrors, "Extra tokens after statement should produce errors");
  ZC_EXPECT(outcome.result == zc::none, "Parser must fail closed for extra tokens");
}

ZC_TEST("RecoveryTest.FailClosedMisplacedModule") {
  auto outcome = parseSource("import math::geometry;\nmodule graphics;\nlet x = 1;\n");

  ZC_EXPECT(outcome.hadErrors, "Late module declaration should produce errors");
  ZC_EXPECT(outcome.result == zc::none,
            "Parser must fail closed for misplaced module declarations");
}

ZC_TEST("RecoveryTest.MatchRequiresBothParenthesesInStatementsAndExpressions") {
  const auto expectMissing = [](zc::StringPtr source, zc::StringPtr token) {
    const auto outcome = parseSource(source);
    ZC_EXPECT(outcome.result == zc::none);
    ZC_REQUIRE(outcome.parserErrors.size() == 1);
    const auto& error = outcome.parserErrors[0];
    ZC_EXPECT(error.code == diagnostics::DiagID::ExpectedToken);
    ZC_REQUIRE(error.arguments.size() == 1);
    ZC_EXPECT(error.arguments[0] == token);
  };
  expectMissing("fn f() { match x { default => return; } }", "(");
  expectMissing("fn f() { let n = match x { default => 1; }; }", "(");
  expectMissing("fn f() { match (g(x) { default => return; } }", ")");
  expectMissing("fn f() { let n = match (g(x) { default => 1; }; }", ")");
}

ZC_TEST("RecoveryTest.MatchAcceptsNestedParentheses") {
  const auto outcome = parseSource(
      "fn f() { match (g(x)) { default => return; } "
      "let n = match (g(x)) { default => 1; }; }");
  ZC_EXPECT(outcome.result != zc::none);
  ZC_EXPECT(outcome.errorCount == 0);
}

ZC_TEST("RecoveryTest.DynPrincipalArgumentsAndBindingsRemainDistinct") {
  const auto outcome = parseSource(
      "alias Bound = dyn Sub<Item = i32> + Mark; "
      "let top: dyn Sub<Item = i32> + Mark; "
      "fn f(x: dyn Sub<Item = i32> + Mark) -> dyn Sub<Item = i32> + Mark { "
      "let local: dyn Sub<Item = i32> + Mark; "
      "let copy: dyn Sub<Item = i32> + Mark = x; "
      "let generic: dyn Generic<T> + Mark; "
      "let bound: dyn Generic<T><Item = i32> + Mark = x; return copy; }");
  const auto& tree = ZC_REQUIRE_NONNULL(outcome.result);
  size_t heads = 0;
  size_t markers = 0;
  size_t bindings = 0;
  for (const auto& node : tree.nodes()) {
    if (node.kind == ast::SyntaxKind::DynTypeExpr) { ++heads; }
    if (node.kind == ast::SyntaxKind::DynTypeMarkerList) { ++markers; }
    if (node.kind == ast::SyntaxKind::DynTypeAssocBinding) { ++bindings; }
  }
  ZC_EXPECT(heads == 8);
  ZC_EXPECT(markers == 8);
  ZC_EXPECT(bindings == 7);
}

ZC_TEST("RecoveryTest.DynRejectsMalformedPrincipalAndBindingLists") {
  const auto expectMissing = [](zc::StringPtr source, zc::StringPtr token) {
    const auto outcome = parseSource(source);
    ZC_EXPECT(outcome.result == zc::none);
    size_t matches = 0;
    for (const auto& error : outcome.parserErrors) {
      if (error.code == diagnostics::DiagID::ExpectedToken && error.arguments.size() == 1 &&
          error.arguments[0] == token) {
        ++matches;
      }
    }
    ZC_EXPECT(matches == 1);
  };
  expectMissing("fn f() { let x: dyn Generic<T; }", ">");
  expectMissing("fn f() { let x: dyn Generic<T><Item = i32; }", ">");
  expectMissing("fn f() { let x: dyn Generic<T><U> + Mark; }", "=");
}

ZC_TEST("RecoveryTest.StructFieldRejectsLetAtTheKeyword") {
  auto outcome = parseSource("struct S { let x: i32 }");
  ZC_EXPECT(outcome.result == zc::none);
  ZC_REQUIRE(outcome.parserErrors.size() == 1);
  const auto& error = outcome.parserErrors[0];
  ZC_EXPECT(error.code == diagnostics::DiagID::ExceptedIdentifier);
  ZC_EXPECT(error.primaryByteOffset == "struct S { "_zc.size());
  ZC_REQUIRE(error.arguments.size() == 1);
  ZC_EXPECT(error.arguments[0] == "let"_zc);
}

ZC_TEST("RecoveryTest.StructSkipsInvalidFieldAndResumesAtNextMember") {
  source::SourceManager sources;
  basic::LangOptions options;
  basic::StringPool strings;
  const auto buffer =
      sources.addMemBufferCopy("struct S { public let x: i32, y: i32 }"_zcb, "recovery-test.zom");
  diagnostics::SourceDiagnosticDraftBuffer facts(sources, buffer);
  Parser parser(sources, facts, options, strings, buffer);
  auto syntax = parser.parseRecoverableSyntax();
  const auto& tree = ZC_REQUIRE_NONNULL(syntax);
  ZC_EXPECT(tree.parserErrorCount() == 1);
  size_t fields = 0;
  for (const auto& event : tree.parserEvents()) {
    ZC_IF_SOME(node, event.tryGet<cst::ParserNodeEvent>()) {
      if (node.kind == ast::SyntaxKind::FieldDecl) {
        ++fields;
        ZC_EXPECT(node.range.start == "struct S { public let x: i32, "_zc.size());
      }
    }
  }
  ZC_EXPECT(fields == 1);
}

ZC_TEST("RecoveryTest.StructPreservesFieldModifiersAndLocalBindings") {
  auto outcome = parseSource(
      "struct S { x: i32, mut y: i32, readonly z: i32, "
      "fn f() { let a = 1; } init() { let b = 2; } deinit() { let c = 3; } }");
  const auto& tree = ZC_REQUIRE_NONNULL(outcome.result);
  size_t fields = 0;
  size_t locals = 0;
  for (const auto& node : tree.nodes()) {
    if (node.kind == ast::SyntaxKind::FieldDecl) { ++fields; }
    if (node.kind == ast::SyntaxKind::VariableDeclarator) { ++locals; }
  }
  ZC_EXPECT(fields == 3);
  ZC_EXPECT(locals == 3);
}

ZC_TEST("RecoveryTest.OtherNamedTypesKeepTheirMembers") {
  auto outcome =
      parseSource("class C { let x: i32; } impl I for C { let y: i32; } error E { code: i32 }");
  ZC_EXPECT(outcome.result != zc::none);
  ZC_EXPECT(outcome.errorCount == 0);
}

ZC_TEST("RecoveryTest.FailClosedValidSourceReturnsTree") {
  // Sanity check: valid source returns a tree (not zc::none).
  auto outcome = parseSource("let x: i32 = 42;");

  ZC_EXPECT(!outcome.hadErrors, "Valid source should not produce errors");
  ZC_EXPECT(outcome.result != zc::none, "Valid source should return a tree (not zc::none)");
  ZC_EXPECT(outcome.errorCount == 0, "Valid source should have zero errors");
}

}  // namespace parser
}  // namespace compiler
}  // namespace zomlang
