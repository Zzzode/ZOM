// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/constant-evaluation.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/binder/metadata/definition-site.h"
#include "compiler/checker/facts/constant-evaluation-internal.h"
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

const ValueSignature& valueSignatureNamed(signature::test::SourceFactsFixture& fixture,
                                          zc::StringPtr name) {
  identity::DefId definition;
  bool found = false;
  for (const auto& entry : fixture.session.boundModule().definitions().definitions()) {
    if (entry.record.name() != name) continue;
    definition = entry.definition;
    found = true;
    break;
  }
  ZC_REQUIRE(found);
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    if (signature.definition != definition) continue;
    const auto& payload = signature.payload.variant();
    ZC_REQUIRE(payload.is<ValueSignature>());
    return payload.get<ValueSignature>();
  }
  ZC_FAIL_REQUIRE("missing named value signature");
}

const CanonicalConstValue& namedConstant(signature::test::SourceFactsFixture& fixture,
                                         zc::StringPtr name) {
  const auto& value = valueSignatureNamed(fixture, name);
  ZC_REQUIRE(value.constantValue != zc::none);
  return ZC_ASSERT_NONNULL(value.constantValue);
}

void expectIntegerConstant(signature::test::SourceFactsFixture& fixture, zc::StringPtr name,
                           uint64_t magnitude, bool negative) {
  const auto& constant = namedConstant(fixture, name);
  ZC_REQUIRE(constant.tag() == CanonicalConstValueTag::Integer);
  auto integer = constant.integerValue();
  ZC_REQUIRE(integer != zc::none);
  const auto& value = ZC_ASSERT_NONNULL(integer);
  ZC_EXPECT(integerMagnitude(value) == magnitude);
  ZC_EXPECT((value.sign == signature::IntegerSign::Negative) == negative);
}

void expectBoolConstant(signature::test::SourceFactsFixture& fixture, zc::StringPtr name,
                        bool expected) {
  const auto& constant = namedConstant(fixture, name);
  ZC_REQUIRE(constant.tag() == CanonicalConstValueTag::Bool);
  auto value = constant.booleanValue();
  ZC_REQUIRE(value != zc::none);
  const auto& boolean = ZC_ASSERT_NONNULL(value);
  ZC_EXPECT(boolean == expected);
}

void expectFloatConstant(signature::test::SourceFactsFixture& fixture, zc::StringPtr name,
                         uint64_t bits, signature::CanonicalFloatWidth width) {
  const auto& constant = namedConstant(fixture, name);
  ZC_REQUIRE(constant.tag() == CanonicalConstValueTag::Float);
  auto value = constant.floatValue();
  ZC_REQUIRE(value != zc::none);
  const auto& floatValue = ZC_ASSERT_NONNULL(value);
  ZC_EXPECT(floatValue.width == width);
  ZC_EXPECT(floatValue.bits == bits);
}

void expectStringConstant(signature::test::SourceFactsFixture& fixture, zc::StringPtr name,
                          zc::StringPtr expected) {
  const auto& constant = namedConstant(fixture, name);
  ZC_REQUIRE(constant.tag() == CanonicalConstValueTag::String);
  auto bytes = constant.stringValue();
  ZC_REQUIRE(bytes != zc::none);
  const auto content = ZC_ASSERT_NONNULL(bytes);
  ZC_REQUIRE(content.size() == expected.size());
  for (size_t index = 0; index < expected.size(); ++index) {
    ZC_EXPECT(content[index] == static_cast<uint8_t>(expected[index]));
  }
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
)zom"_zc,
                                true);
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
    expectSignatureDiagnostics(test.source, zc::arrayPtr(expected), true);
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

ZC_TEST("ConstantEvaluation.FoldsIntegerArithmeticAndBitwiseOperators") {
  signature::test::SourceFactsFixture fixture(R"zom(class RecoveryOwner {}
const add: i32 = 3 + 4;
const sub: i32 = 3 - 4;
const mul: i32 = 3 * 4;
const div: i32 = -7 / 2;
const rem: i32 = 7 % 2;
const negRem: i32 = -7 % 2;
const pow: i32 = 2 ** 10;
const powZero: i32 = 5 ** 0;
const powNegBase: i32 = (-2) ** 3;
const shl: u32 = 1 << 5;
const shr64: i64 = -8 >> 1;
const shr64Zero: i64 = -8 >> 0;
const shr32: i32 = -8 >> 1;
const ushr: u32 = 4294967288 >>> 1;
const ushrSigned: i32 = -8 >>> 1;
const band: u8 = 15 & 10;
const bor: u8 = 15 | 10;
const bxor: u8 = 15 ^ 10;
const negAnd: i8 = -1 & 7;
)zom"_zc,
                                              true);
  expectIntegerConstant(fixture, "add"_zc, 7, false);
  expectIntegerConstant(fixture, "sub"_zc, 1, true);
  expectIntegerConstant(fixture, "mul"_zc, 12, false);
  expectIntegerConstant(fixture, "div"_zc, 3, true);
  expectIntegerConstant(fixture, "rem"_zc, 1, false);
  expectIntegerConstant(fixture, "negRem"_zc, 1, true);
  expectIntegerConstant(fixture, "pow"_zc, 1024, false);
  expectIntegerConstant(fixture, "powZero"_zc, 1, false);
  expectIntegerConstant(fixture, "powNegBase"_zc, 8, true);
  expectIntegerConstant(fixture, "shl"_zc, 32, false);
  expectIntegerConstant(fixture, "shr64"_zc, 4, true);
  expectIntegerConstant(fixture, "shr64Zero"_zc, 8, true);
  expectIntegerConstant(fixture, "shr32"_zc, 4, true);
  expectIntegerConstant(fixture, "ushr"_zc, 2147483644, false);
  expectIntegerConstant(fixture, "ushrSigned"_zc, 2147483644, false);
  expectIntegerConstant(fixture, "band"_zc, 10, false);
  expectIntegerConstant(fixture, "bor"_zc, 15, false);
  expectIntegerConstant(fixture, "bxor"_zc, 5, false);
  expectIntegerConstant(fixture, "negAnd"_zc, 7, false);
}

ZC_TEST("ConstantEvaluation.FoldsComparisonAndLogicalOperators") {
  signature::test::SourceFactsFixture fixture(R"zom(class RecoveryOwner {}
const eqInt = 1 == 1;
const neInt = 1 != 2;
const ltInt = 1 < 2;
const leInt = 2 <= 2;
const gtInt = 2 > 1;
const geInt = 1 >= 1;
const negLt = -1 < 0;
const eqBool = true == true;
const neBool = true != false;
const bandBool = true & false;
const borBool = true | false;
const bxorBool = true ^ true;
const andBool = true && false;
const orBool = false || true;
const notBool = !true;
const eqChar = 'a' == 'a';
const neChar = 'a' != 'b';
const ltChar = 'a' < 'b';
const leChar = 'b' <= 'b';
const gtChar = 'b' > 'a';
const geChar = 'a' >= 'a';
const eqStr = "ab" == "ab";
const neStr = "ab" != "cd";
const eqFloat = 1.5 == 1.5;
const neFloat = 1.5 != 2.5;
const ltFloat = 1.5 < 2.5;
const leFloat = 2.5 <= 2.5;
const gtFloat = 2.5 > 1.5;
const geFloat = 1.5 >= 1.5;
)zom"_zc,
                                              true);
  expectBoolConstant(fixture, "eqInt"_zc, true);
  expectBoolConstant(fixture, "neInt"_zc, true);
  expectBoolConstant(fixture, "ltInt"_zc, true);
  expectBoolConstant(fixture, "leInt"_zc, true);
  expectBoolConstant(fixture, "gtInt"_zc, true);
  expectBoolConstant(fixture, "geInt"_zc, true);
  expectBoolConstant(fixture, "negLt"_zc, true);
  expectBoolConstant(fixture, "eqBool"_zc, true);
  expectBoolConstant(fixture, "neBool"_zc, true);
  expectBoolConstant(fixture, "bandBool"_zc, false);
  expectBoolConstant(fixture, "borBool"_zc, true);
  expectBoolConstant(fixture, "bxorBool"_zc, false);
  expectBoolConstant(fixture, "andBool"_zc, false);
  expectBoolConstant(fixture, "orBool"_zc, true);
  expectBoolConstant(fixture, "notBool"_zc, false);
  expectBoolConstant(fixture, "eqChar"_zc, true);
  expectBoolConstant(fixture, "neChar"_zc, true);
  expectBoolConstant(fixture, "ltChar"_zc, true);
  expectBoolConstant(fixture, "leChar"_zc, true);
  expectBoolConstant(fixture, "gtChar"_zc, true);
  expectBoolConstant(fixture, "geChar"_zc, true);
  expectBoolConstant(fixture, "eqStr"_zc, true);
  expectBoolConstant(fixture, "neStr"_zc, true);
  expectBoolConstant(fixture, "eqFloat"_zc, true);
  expectBoolConstant(fixture, "neFloat"_zc, true);
  expectBoolConstant(fixture, "ltFloat"_zc, true);
  expectBoolConstant(fixture, "leFloat"_zc, true);
  expectBoolConstant(fixture, "gtFloat"_zc, true);
  expectBoolConstant(fixture, "geFloat"_zc, true);
}

ZC_TEST("ConstantEvaluation.FoldsFloatingPointAndUnaryOperators") {
  signature::test::SourceFactsFixture fixture(R"zom(class RecoveryOwner {}
const add: f64 = 1.5 + 2.5;
const sub: f32 = 3.5 - 1.5;
const mul: f64 = 2.5 * 2.0;
const div: f64 = 7.0 / 2.0;
const rem: f64 = 7.5 % 2.0;
const neg32: f32 = -1.5;
const neg64: f64 = -2.5;
const plus: i32 = +5;
const negInt: i32 = -5;
const notTrue: bool = !true;
const notFalse: bool = !false;
const bitNotU8: u8 = ~0;
const bitNotI32: i32 = ~0;
)zom"_zc,
                                              true);
  expectFloatConstant(fixture, "add"_zc, 0x4010000000000000ULL,
                      signature::CanonicalFloatWidth::Bits64);
  expectFloatConstant(fixture, "sub"_zc, 0x40000000ULL, signature::CanonicalFloatWidth::Bits32);
  expectFloatConstant(fixture, "mul"_zc, 0x4014000000000000ULL,
                      signature::CanonicalFloatWidth::Bits64);
  expectFloatConstant(fixture, "div"_zc, 0x400C000000000000ULL,
                      signature::CanonicalFloatWidth::Bits64);
  expectFloatConstant(fixture, "rem"_zc, 0x3FF8000000000000ULL,
                      signature::CanonicalFloatWidth::Bits64);
  expectFloatConstant(fixture, "neg32"_zc, 0xBFC00000ULL, signature::CanonicalFloatWidth::Bits32);
  expectFloatConstant(fixture, "neg64"_zc, 0xC004000000000000ULL,
                      signature::CanonicalFloatWidth::Bits64);
  expectIntegerConstant(fixture, "plus"_zc, 5, false);
  expectIntegerConstant(fixture, "negInt"_zc, 5, true);
  expectBoolConstant(fixture, "notTrue"_zc, false);
  expectBoolConstant(fixture, "notFalse"_zc, true);
  expectIntegerConstant(fixture, "bitNotU8"_zc, 255, false);
  expectIntegerConstant(fixture, "bitNotI32"_zc, 1, true);
}

ZC_TEST("ConstantEvaluation.RejectsInvalidOperandsAndArithmeticOverflow") {
  struct Case final {
    zc::StringPtr source;
    SignatureSourceDiagnostic diagnostic;
  };
  const Case cases[] = {
      {"class RecoveryOwner {}\nlet value = -true;\n"_zc,
       SignatureSourceDiagnostic::InvalidUnaryOperands},
      {"class RecoveryOwner {}\nlet value = !1;\n"_zc,
       SignatureSourceDiagnostic::InvalidUnaryOperands},
      {"class RecoveryOwner {}\nlet value = ~true;\n"_zc,
       SignatureSourceDiagnostic::InvalidUnaryOperands},
      {"class RecoveryOwner {}\nlet value: u8 = -1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = 2147483647 + 1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = -2147483647 - 2;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: u8 = 16 * 16;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = 1 % 0;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = 2 ** -1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: u64 = 2 ** 64;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = 1 << 32;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = 1 << -1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: u64 = 9223372036854775808 << 1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = 2147483647 << 1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = (-2147483647 - 1) / -1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = (-2147483647 - 1) * -1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: i32 = (-2147483647 - 1) - 1;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nconst min: i32 = -2147483647 - 1;\n"
       "let value: i32 = -min;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: f64 = 2.0 ** 3.0;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: f64 = 1.0 / 0.0;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value: f64 = 1.0 % 0.0;\n"_zc,
       SignatureSourceDiagnostic::ConstantArithmeticFailure},
      {"class RecoveryOwner {}\nlet value = 1 === 1;\n"_zc,
       SignatureSourceDiagnostic::BinaryOperatorSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet value = 1 !== 1;\n"_zc,
       SignatureSourceDiagnostic::BinaryOperatorSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet value = true + 1;\n"_zc,
       SignatureSourceDiagnostic::InvalidBinaryOperands},
      {"class RecoveryOwner {}\nlet value = 1 && 2;\n"_zc,
       SignatureSourceDiagnostic::InvalidBinaryOperands},
      {"class RecoveryOwner {}\nlet value = 1 == true;\n"_zc,
       SignatureSourceDiagnostic::InvalidComparisonOperands},
      {"class RecoveryOwner {}\nlet value = \"a\" < \"b\";\n"_zc,
       SignatureSourceDiagnostic::InvalidComparisonOperands},
      {"class RecoveryOwner {}\nlet value: i32 = true;\n"_zc,
       SignatureSourceDiagnostic::TypeCheckerTypeMismatch},
  };
  for (const auto& test : cases) {
    const SignatureSourceDiagnostic expected[] = {test.diagnostic};
    expectSignatureDiagnostics(test.source, zc::arrayPtr(expected), true);
  }
}

ZC_TEST("ConstantEvaluation.RejectsUnsupportedInitializerForms") {
  struct Case final {
    zc::StringPtr source;
    SignatureSourceDiagnostic diagnostic;
  };
  const Case cases[] = {
      {"class RecoveryOwner {}\nlet value = null;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet value = *1;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet value = &1;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet value = ++1;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nfn helper() -> i32 { return 1; }\n"
       "let value: i32 = helper();\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nconst text: str = \"ab\";\nlet value = text.length;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nenum Color { Red, Blue(i32) }\nlet value = Color::Blue;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nstruct Pair { value: i32, }\nlet value = Pair::value;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nalias Num = i32;\nlet value = Num {};\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nstruct Pair { value: i32, }\nconst value: i32 = 1;\n"
       "let pair = Pair { value };\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nconst text: str = \"ab\";\nlet value = text[0];\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet values: [i32; 2] = [1, 2];\n"
       "let value = values[true];\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nlet values: [i32; 2] = [1, 2];\n"
       "let item: i32 = values[-1];\n"_zc,
       SignatureSourceDiagnostic::ConstantIndexOutOfBounds},
      {"class RecoveryOwner {}\nmut counter: i32 = 1;\n"
       "const derived: i32 = counter;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nfn helper() -> i32 { return 1; }\n"
       "const derived: i32 = helper;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
  };
  for (const auto& test : cases) {
    const SignatureSourceDiagnostic expected[] = {test.diagnostic};
    expectSignatureDiagnostics(test.source, zc::arrayPtr(expected), true);
  }
}

ZC_TEST("ConstantEvaluation.FoldsAggregatesAndMemberAccess") {
  signature::test::SourceFactsFixture fixture(R"zom(class RecoveryOwner {}
struct Inner { x: i32, }
struct Outer { inner: Inner, flag: bool, }
struct Pair { value: i32, flag: bool, }
enum Color { Red, Blue(i32) }
const nested: Outer = Outer { inner: Inner { x: 7 }, flag: false };
const extracted: i32 = nested.inner.x;
const pair: Pair = Pair { value: 4, flag: true };
const pairFlag: bool = pair.flag;
const values: [i32; 2] = [1, 2];
const first: i32 = values[0];
const matrix = [[1, 2], [3, 4]];
const red: Color = Color::Red;
const blue: Color = Color::Blue(9);
)zom"_zc,
                                              true);
  expectIntegerConstant(fixture, "extracted"_zc, 7, false);
  expectBoolConstant(fixture, "pairFlag"_zc, true);
  expectIntegerConstant(fixture, "first"_zc, 1, false);
  auto nestedFields = namedConstant(fixture, "nested"_zc).objectFields();
  ZC_REQUIRE(nestedFields != zc::none);
  const auto nestedValues = ZC_ASSERT_NONNULL(nestedFields);
  ZC_REQUIRE(nestedValues.size() == 2);
  ZC_EXPECT(nestedValues[0].name.text() == "flag"_zc);
  ZC_EXPECT(nestedValues[1].name.text() == "inner"_zc);
  auto innerFields = nestedValues[1].value.objectFields();
  ZC_REQUIRE(innerFields != zc::none);
  const auto innerValues = ZC_ASSERT_NONNULL(innerFields);
  ZC_REQUIRE(innerValues.size() == 1);
  ZC_EXPECT(innerValues[0].name.text() == "x"_zc);
  auto matrixElements = namedConstant(fixture, "matrix"_zc).elements();
  ZC_REQUIRE(matrixElements != zc::none);
  const auto rows = ZC_ASSERT_NONNULL(matrixElements);
  ZC_REQUIRE(rows.size() == 2);
  for (const auto& row : rows) {
    auto columns = row.elements();
    ZC_REQUIRE(columns != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(columns).size() == 2);
  }
  auto redValue = namedConstant(fixture, "red"_zc).enumerationValue();
  ZC_REQUIRE(redValue != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(redValue).payload.size() == 0);
  auto blueValue = namedConstant(fixture, "blue"_zc).enumerationValue();
  ZC_REQUIRE(blueValue != zc::none);
  const auto bluePayload = ZC_ASSERT_NONNULL(blueValue).payload;
  ZC_REQUIRE(bluePayload.size() == 1);
  ZC_EXPECT(bluePayload[0].tag() == CanonicalConstValueTag::Integer);
}

ZC_TEST("ConstantEvaluation.RejectsAggregateAndMemberErrors") {
  struct Case final {
    zc::StringPtr source;
    SignatureSourceDiagnostic diagnostic;
  };
  const Case cases[] = {
      {"class RecoveryOwner {}\nstruct Pair { value: i32, flag: bool, }\n"
       "let pair: Pair = Pair { value: 1, flag: true };\n"
       "let bad: i32 = pair.missing;\n"_zc,
       SignatureSourceDiagnostic::MemberNotFound},
      {"class RecoveryOwner {}\nstruct Pair { value: i32, }\n"
       "let pair: Pair = Pair { value: true };\n"_zc,
       SignatureSourceDiagnostic::TypeCheckerTypeMismatch},
      {"class RecoveryOwner {}\nenum Color { Red, Blue(i32) }\n"
       "let value: Color = Color::Blue(1, 2);\n"_zc,
       SignatureSourceDiagnostic::CallArgumentCountMismatch},
      {"class RecoveryOwner {}\nenum Color { Red, Blue(i32) }\n"
       "let value: Color = Color::Blue(true);\n"_zc,
       SignatureSourceDiagnostic::TypeCheckerTypeMismatch},
      {"class RecoveryOwner {}\nenum Color { Red, Blue(i32) }\n"
       "let value: Color = Color::Blue();\n"_zc,
       SignatureSourceDiagnostic::CallArgumentCountMismatch},
      {"class RecoveryOwner {}\nenum Color { Red, Blue(i32) }\n"
       "let value: Color = Color::Red(1);\n"_zc,
       SignatureSourceDiagnostic::CallArgumentCountMismatch},
  };
  for (const auto& test : cases) {
    const SignatureSourceDiagnostic expected[] = {test.diagnostic};
    expectSignatureDiagnostics(test.source, zc::arrayPtr(expected), true);
  }
}

ZC_TEST("ConstantEvaluation.ClassifiesModuleBindingMutability") {
  signature::test::SourceFactsFixture fixture(R"zom(class RecoveryOwner {}
const folded: i32 = 1 + 2;
let immutable: i32 = 3 + 4;
mut mutableValue: i32 = 5;
mut inferred = true;
let text: str = "hi";
)zom"_zc,
                                              true);
  const auto& folded = valueSignatureNamed(fixture, "folded"_zc);
  ZC_EXPECT(folded.mutability == signature::Mutability::Const);
  ZC_REQUIRE(folded.constantValue != zc::none);
  const auto& immutable = valueSignatureNamed(fixture, "immutable"_zc);
  ZC_EXPECT(immutable.mutability == signature::Mutability::Const);
  ZC_REQUIRE(immutable.constantValue != zc::none);
  const auto& mutableValue = valueSignatureNamed(fixture, "mutableValue"_zc);
  ZC_EXPECT(mutableValue.mutability == signature::Mutability::Mutable);
  ZC_EXPECT(mutableValue.hasInitializer);
  ZC_EXPECT(mutableValue.constantValue != zc::none);
  const auto& inferred = valueSignatureNamed(fixture, "inferred"_zc);
  ZC_EXPECT(inferred.mutability == signature::Mutability::Mutable);
  ZC_EXPECT(inferred.constantValue != zc::none);
  expectIntegerConstant(fixture, "folded"_zc, 3, false);
  expectIntegerConstant(fixture, "immutable"_zc, 7, false);
  expectStringConstant(fixture, "text"_zc, "hi"_zc);
  bool sawConstantKind = false;
  bool sawStaticKinds = false;
  for (const auto& entry : fixture.session.boundModule().definitions().definitions()) {
    if (entry.record.name() == "folded"_zc) {
      sawConstantKind = entry.record.kind() == identity::DefinitionKind::Constant;
    }
    if (entry.record.name() == "mutableValue"_zc) {
      sawStaticKinds = entry.record.kind() == identity::DefinitionKind::Static;
    }
  }
  ZC_EXPECT(sawConstantKind);
  ZC_EXPECT(sawStaticKinds);
}

ZC_TEST("ConstantEvaluation.RejectsMutableAndExternModuleBindings") {
  struct Case final {
    zc::StringPtr source;
    SignatureSourceDiagnostic diagnostic;
  };
  const Case cases[] = {
      {"class RecoveryOwner {}\nmut late: i32;\n"_zc,
       SignatureSourceDiagnostic::ModuleBindingInitializerRequired},
      {"class RecoveryOwner {}\nfn make() -> i32 { return 1; }\nmut call = make();\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nmut empty = null;\n"_zc,
       SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable},
      {"class RecoveryOwner {}\nmut narrow: u8 = 256;\n"_zc,
       SignatureSourceDiagnostic::BodyLiteralOutOfRange},
      {"class RecoveryOwner {}\nextern \"C\" { variable errno: i32; }\n"_zc,
       SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable},
  };
  for (const auto& test : cases) {
    const SignatureSourceDiagnostic expected[] = {test.diagnostic};
    expectSignatureDiagnostics(test.source, zc::arrayPtr(expected), true);
  }
}

ZC_TEST("ConstantEvaluation.PropagatesDependencyFailuresOnce") {
  constexpr auto source = R"zom(class RecoveryOwner {}
const Base: i32 = 1 / 0;
const Derived: i32 = Base + 1;
)zom"_zc;
  const SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::ConstantArithmeticFailure};
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("ConstantEvaluation.EnforcesAggregateNestingDepthLimitFromSource") {
  constexpr zc::StringPtr prefix = "class RecoveryOwner {}\nlet deep = "_zc;
  constexpr size_t depth = kMaximumAggregateNestingDepth + 1;
  zc::String source = zc::heapString(prefix.size() + depth * 2 + 2);
  size_t offset = 0;
  for (const char character : prefix) source[offset++] = character;
  for (size_t index = 0; index < depth; ++index) source[offset++] = '[';
  source[offset++] = '1';
  for (size_t index = 0; index < depth; ++index) source[offset++] = ']';
  source[offset++] = ';';
  const SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::ConstantEvaluationLimitExceeded};
  expectSignatureDiagnostics(source.asPtr(), zc::arrayPtr(expected));
}

ZC_TEST("ConstantEvaluation.DetectsInvalidIntegerDivisors") {
  const auto zero = CanonicalConstValue::integer(
      signature::CanonicalInteger::fromScalar(signature::IntegerSign::NonNegative, 0));
  const auto two = CanonicalConstValue::integer(
      signature::CanonicalInteger::fromScalar(signature::IntegerSign::NonNegative, 2));
  const auto truth = CanonicalConstValue::boolean(true);
  ZC_EXPECT(hasInvalidIntegerDivisor(PrimitiveOperation::Div, zero));
  ZC_EXPECT(hasInvalidIntegerDivisor(PrimitiveOperation::Rem, zero));
  ZC_EXPECT(!hasInvalidIntegerDivisor(PrimitiveOperation::Div, two));
  ZC_EXPECT(!hasInvalidIntegerDivisor(PrimitiveOperation::Add, zero));
  ZC_EXPECT(!hasInvalidIntegerDivisor(PrimitiveOperation::Rem, truth));
}

ZC_TEST("ConstantEvaluation.RejectsInvalidReceiptsAndUnresolvedStructTypes") {
  tests::checker_fixture::CheckerAuthoritySession session(
      "class RecoveryOwner {}\nconst value: i32 = 1;\n"
      "struct Pair { value: i32, }\nlet pair = Pair { value: 1 };\n"_zc);
  EmptyProvider provider;
  const auto valueInitializer = moduleInitializerNode(session, "value"_zc);
  auto invalid = evaluate(EvaluationInput{identity::SemanticContextBrand(), session.module(),
                                          session.boundModule(), session.identityAuthority(),
                                          session.semanticTypes(), valueInitializer, zc::none,
                                          provider, EvaluationLimits::defaults()});
  ZC_REQUIRE(invalid.is<EvaluationInvariant>());
  ZC_EXPECT(invalid.get<EvaluationInvariant>().failures.size() == 1);

  const auto pairInitializer = moduleInitializerNode(session, "pair"_zc);
  auto unresolved =
      evaluate(EvaluationInput{session.semanticContext(), session.module(), session.boundModule(),
                               session.identityAuthority(), session.semanticTypes(),
                               pairInitializer, zc::none, provider, EvaluationLimits::defaults()});
  ZC_REQUIRE(unresolved.is<EvaluationFailure>());
  ZC_EXPECT(unresolved.get<EvaluationFailure>().kind == FailureKind::TypeResolutionFailed);
}

}  // namespace

ZC_TEST("ConstantEvaluation.TriStateUnaryMirrorRejectsIntegerWidthOverflows") {
  struct OverflowCase final {
    type::semantic::PrimitiveKind kind;
    uint64_t magnitude;
  };
  const OverflowCase cases[] = {
      {type::semantic::PrimitiveKind::I8, 128},
      {type::semantic::PrimitiveKind::I16, 32768},
      {type::semantic::PrimitiveKind::I32, 2147483648ULL},
      {type::semantic::PrimitiveKind::I64, 0x8000000000000000ULL},
      {type::semantic::PrimitiveKind::Isize, 0x8000000000000000ULL},
  };
  for (const auto& test : cases) {
    auto integer =
        signature::CanonicalInteger::fromScalar(signature::IntegerSign::Negative, test.magnitude);
    EvaluatedConstant value{
        CanonicalConstValue::integer(zc::mv(integer)), identity::SemanticTypeId(), {}};
    value.runtimeSymbolic = true;
    value.runtimeSlot = 0;
    value.runtimeConstantKnown = true;
    auto folded = constantUnaryMirror(PrimitiveOperation::Neg, value, test.kind);
    ZC_EXPECT(folded.status == ConstantMirrorStatus::ArithmeticFailure);
  }
  auto positive = signature::CanonicalInteger::fromScalar(signature::IntegerSign::NonNegative, 1);
  EvaluatedConstant one{
      CanonicalConstValue::integer(zc::mv(positive)), identity::SemanticTypeId(), {}};
  one.runtimeSymbolic = true;
  one.runtimeSlot = 0;
  one.runtimeConstantKnown = true;
  auto valid =
      constantUnaryMirror(PrimitiveOperation::Neg, one, type::semantic::PrimitiveKind::Isize);
  ZC_EXPECT(valid.status == ConstantMirrorStatus::KnownValue);
}

ZC_TEST("ConstantEvaluation.TriStateFloatMirrorPropagatesNonFiniteResults") {
  const auto makeFloat64 = [](uint64_t bits) {
    EvaluatedConstant value{CanonicalConstValue::float64(bits), identity::SemanticTypeId(), {}};
    value.runtimeSymbolic = true;
    value.runtimeSlot = 0;
    value.runtimeConstantKnown = true;
    return value;
  };
  const auto finiteOne = makeFloat64(0x3ff0000000000000ULL);
  const auto infinite = makeFloat64(0x7ff0000000000000ULL);
  const auto nanValue = makeFloat64(0x7ff8000000000000ULL);
  auto negInf =
      constantUnaryMirror(PrimitiveOperation::Neg, infinite, type::semantic::PrimitiveKind::F64);
  ZC_EXPECT(negInf.status == ConstantMirrorStatus::ArithmeticFailure);
  auto plusNan = constantUnaryMirror(PrimitiveOperation::UnaryPlus, nanValue,
                                     type::semantic::PrimitiveKind::F64);
  ZC_EXPECT(plusNan.status == ConstantMirrorStatus::ArithmeticFailure);
  auto negFinite =
      constantUnaryMirror(PrimitiveOperation::Neg, finiteOne, type::semantic::PrimitiveKind::F64);
  ZC_EXPECT(negFinite.status == ConstantMirrorStatus::KnownValue);
  auto infAdd = binaryConstantMirror(PrimitiveOperation::Add, infinite, finiteOne,
                                     type::semantic::PrimitiveKind::F64, ast::NodeId{});
  ZC_EXPECT(infAdd.status == ConstantMirrorStatus::ArithmeticFailure);
  auto finiteAdd = binaryConstantMirror(PrimitiveOperation::Add, finiteOne, finiteOne,
                                        type::semantic::PrimitiveKind::F64, ast::NodeId{});
  ZC_EXPECT(finiteAdd.status == ConstantMirrorStatus::KnownValue);
  auto unknownNeg = makeFloat64(0x3ff0000000000000ULL);
  unknownNeg.runtimeConstantKnown = false;
  auto unknownResult =
      constantUnaryMirror(PrimitiveOperation::Neg, unknownNeg, type::semantic::PrimitiveKind::F64);
  ZC_EXPECT(unknownResult.status == ConstantMirrorStatus::Unknown);
}

}  // namespace zomlang::compiler::checker::constant_evaluation
