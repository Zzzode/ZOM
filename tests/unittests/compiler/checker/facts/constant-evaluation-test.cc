// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/constant-evaluation.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/definition-site.h"
#include "tests/unittests/compiler/checker/body/primitive-binary-test-fixture.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/checker/facts/signature-facts-test-support.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::constant_evaluation {
namespace {

using signature::CanonicalConstValue;
using signature::CanonicalConstValueTag;
using signature::SignatureSourceDiagnostic;
using signature::ValueSignature;
using signature::test::buildSignatures;
using signature::test::expectSignatureDiagnostics;

class EmptyProvider final : public EvaluationProvider {
public:
  zc::Maybe<identity::SemanticTypeId> resolveSourceType(ast::NodeId) override { return zc::none; }
  zc::Maybe<const signature::SemanticSignature&> lookupSignature(identity::DefId) override {
    return zc::none;
  }
};

uint64_t integerMagnitude(const signature::CanonicalInteger& integer) {
  uint64_t value = 0;
  for (const uint8_t byte : integer.magnitude) { value = value * 256 + byte; }
  return value;
}

ast::NodeId moduleInitializerNode(tests::checker_fixture::CheckerAuthoritySession& session,
                                  zc::StringPtr name) {
  const auto& tree = session.boundModule().tree();
  const auto inventory = binder::DefinitionInventory::collect(tree);
  for (const auto& entry : session.boundModule().definitions().definitions()) {
    if (entry.record.name() != name) continue;
    zc::Maybe<const binder::PatternBindingSite&> site;
    const auto& materialized = entry.site.value();
    if (materialized.is<binder::PatternBindingSite>()) {
      site = materialized.get<binder::PatternBindingSite>();
    } else {
      for (const auto& candidate : inventory.definitions()) {
        if (candidate.node != entry.node || candidate.kind != entry.record.kind()) continue;
        const auto& candidateSite = candidate.site.value();
        if (candidateSite.is<binder::PatternBindingSite>()) {
          site = candidateSite.get<binder::PatternBindingSite>();
        }
      }
    }
    ZC_REQUIRE(site != zc::none);
    const auto& pattern = ZC_ASSERT_NONNULL(site);
    ZC_REQUIRE(tree.contains(pattern.introducer));
    const auto& declarator = tree.node(pattern.introducer);
    ZC_REQUIRE(declarator.kind == ast::SyntaxKind::VariableDeclarator);
    return ast::NodeId(declarator.payload.words[ast::kVariableDeclaratorInitWord]);
  }
  ZC_FAIL_REQUIRE("missing module initializer definition");
}

ZC_TEST("ConstantEvaluation.AdmitsLayeredScalarAndAggregateValues") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
struct Empty {}
struct Pair { value: i32, flag: bool }
enum Color { Red, Blue(i32) }
const unitValue = ();
const truth = true;
const sum: i32 = 1 + 2 * 3;
const bits: u32 = 1 << 5;
const ratio: f64 = 1.5 + 2.5;
const letter: char = 'x';
const text: str = "ab";
const zeroArray: [i32; 0] = [];
const emptyNested: [[u8; 0]; 0] = [];
const numbers = [1, 2];
const zeroStruct: Empty = Empty {};
const pair: Pair = Pair { value: 4, flag: true };
const red: Color = Color::Red;
const blue: Color = Color::Blue(9);
)zom"_zc);
  ZC_REQUIRE(result.is<signature::VerifiedSignatureFacts>());
  const auto& facts = result.get<signature::VerifiedSignatureFacts>();

  size_t constants = 0;
  size_t units = 0;
  size_t bools = 0;
  size_t integers = 0;
  size_t floats = 0;
  size_t chars = 0;
  size_t strings = 0;
  size_t arrays = 0;
  size_t emptyArrays = 0;
  size_t objects = 0;
  size_t enums = 0;
  bool sawSum = false;
  bool sawBits = false;
  bool sawLetter = false;
  bool sawText = false;
  bool sawNumbers = false;
  bool sawZeroStruct = false;
  bool sawPair = false;
  bool sawRed = false;
  bool sawBlue = false;

  for (const auto& entry : facts.signatures()) {
    const auto& payload = entry.payload.variant();
    if (!payload.is<ValueSignature>()) continue;
    const auto& value = payload.get<ValueSignature>();
    if (value.constantValue == zc::none) continue;
    ++constants;
    const auto& constant = ZC_ASSERT_NONNULL(value.constantValue);
    switch (constant.tag()) {
      case CanonicalConstValueTag::Unit:
        ++units;
        break;
      case CanonicalConstValueTag::Bool:
        ++bools;
        break;
      case CanonicalConstValueTag::Integer: {
        ++integers;
        auto integer = constant.integerValue();
        ZC_REQUIRE(integer != zc::none);
        const uint64_t magnitude = integerMagnitude(ZC_ASSERT_NONNULL(integer));
        if (magnitude == 7) sawSum = true;
        if (magnitude == 32) sawBits = true;
        break;
      }
      case CanonicalConstValueTag::Float:
        ++floats;
        break;
      case CanonicalConstValueTag::Char: {
        ++chars;
        const auto scalar = constant.characterValue();
        ZC_REQUIRE(scalar != zc::none);
        if (ZC_ASSERT_NONNULL(scalar) == static_cast<uint32_t>('x')) sawLetter = true;
        break;
      }
      case CanonicalConstValueTag::String: {
        ++strings;
        const auto bytes = constant.stringValue();
        ZC_REQUIRE(bytes != zc::none);
        const auto content = ZC_ASSERT_NONNULL(bytes);
        if (content.size() == 2 && content[0] == static_cast<uint8_t>('a') &&
            content[1] == static_cast<uint8_t>('b')) {
          sawText = true;
        }
        break;
      }
      case CanonicalConstValueTag::Array: {
        ++arrays;
        const auto elements = constant.elements();
        ZC_REQUIRE(elements != zc::none);
        const auto values = ZC_ASSERT_NONNULL(elements);
        if (values.size() == 0) {
          ++emptyArrays;
        } else if (values.size() == 2 && values[0].tag() == CanonicalConstValueTag::Integer &&
                   values[1].tag() == CanonicalConstValueTag::Integer) {
          sawNumbers = true;
        }
        break;
      }
      case CanonicalConstValueTag::Object: {
        ++objects;
        const auto fields = constant.objectFields();
        ZC_REQUIRE(fields != zc::none);
        const auto values = ZC_ASSERT_NONNULL(fields);
        if (values.size() == 0) {
          sawZeroStruct = true;
        } else if (values.size() == 2 && values[0].name.text() == "flag"_zc &&
                   values[1].name.text() == "value"_zc &&
                   values[0].value.tag() == CanonicalConstValueTag::Bool &&
                   values[1].value.tag() == CanonicalConstValueTag::Integer) {
          sawPair = true;
        }
        break;
      }
      case CanonicalConstValueTag::Enum: {
        ++enums;
        const auto enumeration = constant.enumerationValue();
        ZC_REQUIRE(enumeration != zc::none);
        const auto value = ZC_ASSERT_NONNULL(enumeration);
        if (value.payload.size() == 0) sawRed = true;
        if (value.payload.size() == 1 &&
            value.payload[0].tag() == CanonicalConstValueTag::Integer) {
          sawBlue = true;
        }
        break;
      }
      case CanonicalConstValueTag::Null:
      case CanonicalConstValueTag::Tuple:
        ZC_FAIL_REQUIRE("unexpected constant value tag");
    }
  }
  ZC_EXPECT(constants == 14);
  ZC_EXPECT(units == 1);
  ZC_EXPECT(bools == 1);
  ZC_EXPECT(integers == 2);
  ZC_EXPECT(floats == 1);
  ZC_EXPECT(chars == 1);
  ZC_EXPECT(strings == 1);
  ZC_EXPECT(arrays == 3);
  ZC_EXPECT(objects == 2);
  ZC_EXPECT(enums == 2);
  ZC_EXPECT(sawSum);
  ZC_EXPECT(sawBits);
  ZC_EXPECT(sawLetter);
  ZC_EXPECT(sawText);
  ZC_EXPECT(sawNumbers);
  ZC_EXPECT(emptyArrays == 2);
  ZC_EXPECT(sawZeroStruct);
  ZC_EXPECT(sawPair);
  ZC_EXPECT(sawRed);
  ZC_EXPECT(sawBlue);
}

ZC_TEST("ConstantEvaluation.RejectsDeferredAndIllTypedAggregateConstants") {
  struct Case final {
    zc::StringPtr source;
    SignatureSourceDiagnostic diagnostic;
  };
  const Case cases[] = {
      {"class RecoveryOwner {}\nlet values = [];\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet base = [];\nlet derived: i32 = base;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet values: [i32; 2] = [];\n"_zc,
       SignatureSourceDiagnostic::ConstantArrayLengthMismatch},
      {"class RecoveryOwner {}\nlet values: [i32; 0] = [1];\n"_zc,
       SignatureSourceDiagnostic::ConstantArrayLengthMismatch},
      {"class RecoveryOwner {}\nlet values: [i32; 2] = [1, 2];\n"
       "let item: i32 = values[2];\n"_zc,
       SignatureSourceDiagnostic::ConstantIndexOutOfBounds},
      {"class RecoveryOwner {}\nlet values: [i32; 0] = [];\n"
       "let item: i32 = values[0];\n"_zc,
       SignatureSourceDiagnostic::ConstantIndexOutOfBounds},
      {"class RecoveryOwner {}\nenum Empty {}\nlet value = Empty::Missing;\n"_zc,
       SignatureSourceDiagnostic::MemberNotFound},
      {"class RecoveryOwner {}\nenum Pair<T> { None }\nlet value = Pair::None;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nenum Pair<T> { None }\n"
       "let value: Pair<i32> = Pair::None;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nstruct Box<T> {}\nlet value = Box {};\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nenum Empty {}\nlet value: Empty = Empty {};\n"_zc,
       SignatureSourceDiagnostic::TypeCheckerTypeMismatch},
      {"class RecoveryOwner {}\nstruct Pair { value: i32, }\n"
       "let pair: Pair = Pair { other: 1 };\n"_zc,
       SignatureSourceDiagnostic::UnknownStructField},
      {"class RecoveryOwner {}\nstruct Pair { value: i32, }\n"
       "let pair: Pair = Pair { value: 1, value: 2 };\n"_zc,
       SignatureSourceDiagnostic::DuplicateStructField},
      {"class RecoveryOwner {}\nstruct Pair { value: i32, }\n"
       "let pair: Pair = Pair {};\n"_zc,
       SignatureSourceDiagnostic::MissingStructField},
      {"class RecoveryOwner {}\nlet small: u8 = 250 + 10;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet quotient: i32 = 1 / 0;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet infinite: f32 = 1.0e38 * 10.0;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
  };
  for (const auto& test : cases) {
    const SignatureSourceDiagnostic expected[] = {test.diagnostic};
    expectSignatureDiagnostics(test.source, zc::arrayPtr(expected));
  }
}

ZC_TEST("ConstantEvaluation.EnforcesDeterministicStepDepthAndSizeBudgets") {
  ZC_EXPECT(kMaximumEvaluationSteps == 1048576);
  ZC_EXPECT(kMaximumAggregateNestingDepth == 64);
  ZC_EXPECT(kMaximumEncodedValueBytes == 1024 * 1024);

  tests::checker_fixture::CheckerAuthoritySession session(
      "class RecoveryOwner {}\nlet value = 1 + 2 + 3;\n"_zc);
  const auto initializer = moduleInitializerNode(session, "value"_zc);
  EmptyProvider provider;
  const auto defaults = EvaluationLimits::defaults();

  auto evaluateWith = [&](EvaluationLimits limits) {
    return evaluate(EvaluationInput{session.semanticContext(), session.module(),
                                    session.boundModule(), session.identityAuthority(),
                                    session.semanticTypes(), initializer, zc::none, provider,
                                    limits});
  };

  auto accepted = evaluateWith(defaults);
  ZC_REQUIRE(accepted.is<EvaluatedConstant>());
  const auto& evaluated = accepted.get<EvaluatedConstant>();
  auto integer = evaluated.value.integerValue();
  ZC_REQUIRE(integer != zc::none);
  ZC_EXPECT(integerMagnitude(ZC_ASSERT_NONNULL(integer)) == 6);
  ZC_EXPECT(evaluated.directDependencies.size() == 0);

  auto repeated = evaluateWith(defaults);
  ZC_REQUIRE(repeated.is<EvaluatedConstant>());
  auto digest = valueDigest(evaluated.value, session.module(), session.identityAuthority(),
                            session.semanticTypes());
  auto repeatedDigest = valueDigest(repeated.get<EvaluatedConstant>().value, session.module(),
                                    session.identityAuthority(), session.semanticTypes());
  ZC_REQUIRE(digest != zc::none);
  ZC_REQUIRE(repeatedDigest != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(digest) == ZC_ASSERT_NONNULL(repeatedDigest));

  EvaluationLimits stepLimited = defaults;
  stepLimited.maxSteps = 1;
  auto steps = evaluateWith(stepLimited);
  ZC_REQUIRE(steps.is<EvaluationFailure>());
  ZC_EXPECT(steps.get<EvaluationFailure>().kind == FailureKind::LimitExceeded);

  EvaluationLimits sizeLimited = defaults;
  sizeLimited.maxEncodedValueBytes = 0;
  auto size = evaluateWith(sizeLimited);
  ZC_REQUIRE(size.is<EvaluationFailure>());
  ZC_EXPECT(size.get<EvaluationFailure>().kind == FailureKind::LimitExceeded);

  tests::checker_fixture::CheckerAuthoritySession arraySession(
      "class RecoveryOwner {}\nlet value = [1, 2];\n"_zc);
  const auto arrayInitializer = moduleInitializerNode(arraySession, "value"_zc);
  EvaluationLimits depthLimited = defaults;
  depthLimited.maxAggregateDepth = 0;
  auto depth = evaluate(EvaluationInput{
      arraySession.semanticContext(), arraySession.module(), arraySession.boundModule(),
      arraySession.identityAuthority(), arraySession.semanticTypes(), arrayInitializer, zc::none,
      provider, depthLimited});
  ZC_REQUIRE(depth.is<EvaluationFailure>());
  ZC_EXPECT(depth.get<EvaluationFailure>().kind == FailureKind::LimitExceeded);
}

ZC_TEST("ConstantEvaluation.PopulatesTransitiveDependencyClosureAndOrdinals") {
  ::zomlang::compiler::checker::body::primitive_binary_test::PrimitiveBinaryFixture fixture(R"zom(
const A: i32 = 1 + 2;
const B: i32 = A + 3;
const C: [i32; 2] = [B, 4];
fn entry() -> i32 { return 0; }
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.constants().size() == 3);
  const auto& entries = facts.constants().entries();

  const checked::ConstantEvaluationFact* aFact = nullptr;
  const checked::ConstantEvaluationFact* bFact = nullptr;
  const checked::ConstantEvaluationFact* cFact = nullptr;
  bool sawOrdinal0 = false;
  bool sawOrdinal1 = false;
  bool sawOrdinal2 = false;
  for (const auto& entry : entries) {
    const auto& fact = entry.value;
    if (fact.sourceOrdinal == 0) sawOrdinal0 = true;
    if (fact.sourceOrdinal == 1) sawOrdinal1 = true;
    if (fact.sourceOrdinal == 2) sawOrdinal2 = true;
    if (fact.value.tag() == CanonicalConstValueTag::Integer) {
      auto integer = fact.value.integerValue();
      ZC_REQUIRE(integer != zc::none);
      const uint64_t magnitude = integerMagnitude(ZC_ASSERT_NONNULL(integer));
      if (magnitude == 3 && fact.sourceOrdinal == 0) aFact = &fact;
      if (magnitude == 6 && fact.sourceOrdinal == 1) bFact = &fact;
    } else if (fact.value.tag() == CanonicalConstValueTag::Array && fact.sourceOrdinal == 2) {
      cFact = &fact;
    }
  }
  ZC_EXPECT(sawOrdinal0);
  ZC_EXPECT(sawOrdinal1);
  ZC_EXPECT(sawOrdinal2);
  ZC_REQUIRE(aFact != nullptr);
  ZC_REQUIRE(bFact != nullptr);
  ZC_REQUIRE(cFact != nullptr);
  ZC_EXPECT(aFact->dependencies.size() == 0);
  ZC_REQUIRE(bFact->dependencies.size() == 1);
  ZC_EXPECT(bFact->dependencies.entries()[0].key == aFact->definition);
  ZC_REQUIRE(cFact->dependencies.size() == 2);
  bool sawA = false;
  bool sawB = false;
  zc::Maybe<identity::Sha256Digest> aDigestFromB;
  ZC_IF_SOME(dependency, bFact->dependencies.entryFor(aFact->definition)) {
    aDigestFromB = dependency.value;
  }
  ZC_REQUIRE(aDigestFromB != zc::none);
  for (const auto& dependency : cFact->dependencies.entries()) {
    if (dependency.key == aFact->definition) {
      sawA = true;
      ZC_EXPECT(dependency.value == ZC_ASSERT_NONNULL(aDigestFromB));
    }
    if (dependency.key == bFact->definition) sawB = true;
  }
  ZC_EXPECT(sawA);
  ZC_EXPECT(sawB);
}

ZC_TEST("ConstantEvaluation.EnforcesDependencyGraphAndClosureBudgets") {
  ::zomlang::compiler::checker::body::primitive_binary_test::PrimitiveBinaryFixture fixture(
      R"zom(
const A: i32 = 1;
const B: i32 = A + 1;
const C: i32 = A + 2;
const D: i32 = B + C;
fn entry() -> i32 { return 0; }
)zom"_zc);
  const auto& facts = fixture.adoptVerifiedFacts();
  ZC_REQUIRE(facts.constants().size() == 4);
  size_t closure0 = 0;
  size_t closure1 = 0;
  size_t closure2 = 0;
  size_t closure3 = 0;
  bool sawClosure0 = false;
  bool sawClosure1 = false;
  bool sawClosure2 = false;
  bool sawClosure3 = false;
  for (const auto& entry : facts.constants().entries()) {
    const auto& fact = entry.value;
    if (fact.sourceOrdinal == 0) {
      closure0 = fact.dependencies.size();
      sawClosure0 = true;
    } else if (fact.sourceOrdinal == 1) {
      closure1 = fact.dependencies.size();
      sawClosure1 = true;
    } else if (fact.sourceOrdinal == 2) {
      closure2 = fact.dependencies.size();
      sawClosure2 = true;
    } else if (fact.sourceOrdinal == 3) {
      closure3 = fact.dependencies.size();
      sawClosure3 = true;
    }
  }
  ZC_EXPECT(sawClosure0);
  ZC_EXPECT(sawClosure1);
  ZC_EXPECT(sawClosure2);
  ZC_EXPECT(sawClosure3);
  ZC_EXPECT(closure0 == 0);
  ZC_EXPECT(closure1 == 1);
  ZC_EXPECT(closure2 == 1);
  ZC_EXPECT(closure3 == 3);
  const auto checkLimit = [&](const EvaluationLimits& limits) {
    fixture.setConstantEvaluationLimits(limits);
    auto rejected = fixture.runBodyChecker();
    ZC_REQUIRE(rejected.is<checked::CheckedFactsSourceRejected>());
    const auto& failures = rejected.get<checked::CheckedFactsSourceRejected>().failures;
    ZC_REQUIRE(failures.size() == 1);
    ZC_EXPECT(failures[0].diagnostic == checked::CheckerErrorId::ConstantEvaluationLimitExceeded());
  };
  auto nodeLimited = EvaluationLimits::defaults();
  nodeLimited.maxDependencyGraphNodes = 3;
  checkLimit(nodeLimited);
  auto edgeLimited = EvaluationLimits::defaults();
  edgeLimited.maxDependencyGraphEdges = 3;
  checkLimit(edgeLimited);
  auto closureLimited = EvaluationLimits::defaults();
  closureLimited.maxDependencyClosureEntries = 4;
  checkLimit(closureLimited);
  auto exact = EvaluationLimits::defaults();
  exact.maxDependencyGraphNodes = 4;
  exact.maxDependencyGraphEdges = 4;
  exact.maxDependencyClosureEntries = 5;
  fixture.setConstantEvaluationLimits(exact);
  auto accepted = fixture.runBodyChecker();
  ZC_REQUIRE(accepted.is<checked::CheckedFactsCandidate>());
}

}  // namespace
}  // namespace zomlang::compiler::checker::constant_evaluation
