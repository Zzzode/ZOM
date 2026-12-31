// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-module.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/driver/session/compiler-session.h"
#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/checked-module.h"
#include "compiler/hir/hir-internal.h"
#include "compiler/hir/hir-node-table.h"
#include "compiler/hir/hir-structure.h"
#include "compiler/mono/instance-set.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-record.h"
#include "compiler/type/error-union-type.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/semantic-type-store.h"
#include "tests/unittests/compiler/driver/core/core-library-test-fixture.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/encoding.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::hir::test {
struct HirCandidateTestAccess final {
  static zc::Vector<HirValueDeclaration>& declarations(detail::HirNodeBuilder& builder) {
    return builder.table.declarationsRecords;
  }
};
}  // namespace zomlang::compiler::hir::test

namespace zomlang::compiler::hir {
namespace {

namespace package = ::zomlang::compiler::package;

template <typename Scalar>
Scalar scalar(zc::StringPtr text) {
  auto result = Scalar::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid HIR fixture scalar");
}

identity::SortedFeatureSet emptyFeatures() {
  zc::Vector<identity::FeatureName> values;
  auto result = identity::SortedFeatureSet::from(zc::mv(values));
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid HIR fixture feature set");
}

identity::CanonicalPackageSource packageSource() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  return identity::CanonicalPackageSource::localPath(
      identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments)));
}

identity::PackageBaseKey packageBase() {
  return identity::PackageBaseKey::from(packageSource(), scalar<identity::PackageName>("app"_zc),
                                        scalar<identity::ResolvedVersion>("1.0.0"_zc));
}

identity::PackageKey packageKey() {
  return identity::PackageKey::from(packageSource(), scalar<identity::PackageName>("app"_zc),
                                    scalar<identity::ResolvedVersion>("1.0.0"_zc), emptyFeatures());
}

identity::CanonicalRelativePath mainPath() {
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(scalar<identity::CanonicalPathSegment>("src"_zc));
  segments.add(scalar<identity::CanonicalPathSegment>("main.zom"_zc));
  return identity::CanonicalRelativePath::from(zc::mv(segments));
}

identity::CanonicalTargetSpecificationKey targetProjection() {
  zc::Vector<identity::TargetFeatureName> features;
  auto sorted = identity::SortedTargetFeatureSet::from(zc::mv(features));
  ZC_REQUIRE(sorted != zc::none);
  ZC_IF_SOME(values, sorted) {
    auto result = identity::CanonicalTargetSpecificationKey::from(
        scalar<identity::TargetComponentName>("x86_64"_zc),
        scalar<identity::TargetComponentName>("zom"_zc),
        scalar<identity::TargetComponentName>("none"_zc),
        scalar<identity::TargetComponentName>("unknown"_zc),
        scalar<identity::TargetComponentName>("zom"_zc), 64, identity::Endianness::Little,
        zc::mv(values));
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid HIR fixture target projection");
}

target::RegisteredTargetProfileName targetProfileName() {
  auto result = target::RegisteredTargetProfileName::from("host"_zc);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid HIR fixture target profile name");
}

target::TargetRegistrySnapshot targetRegistry() {
  zc::Vector<target::CanonicalTargetFeature> targetFeatures;
  auto targetSpec = target::CanonicalTargetSpec::from(
      "x86_64-zom-none"_zc, "e-p:64:64"_zc, "generic"_zc, zc::mv(targetFeatures), "zom"_zc,
      target::BackendPanicStrategy::Unwind, target::ObjectFormat::Elf);
  ZC_REQUIRE(targetSpec != zc::none);
  zc::Vector<identity::TargetFeatureName> semanticFeatures;
  zc::Vector<target::CanonicalTargetSpec> specifications;
  ZC_IF_SOME(value, targetSpec) { specifications.add(zc::mv(value)); }
  auto profile = target::RegisteredTargetProfileRecord::from(
      targetProfileName(), targetProjection(), zc::mv(semanticFeatures), zc::mv(specifications));
  ZC_REQUIRE(profile != zc::none);
  zc::Vector<target::RegisteredTargetProfileRecord> profiles;
  ZC_IF_SOME(value, profile) { profiles.add(zc::mv(value)); }
  auto registry = target::TargetRegistrySnapshot::from(targetProfileName(), zc::mv(profiles));
  ZC_IF_SOME(value, registry) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid HIR fixture target registry");
}

target::RegisteredTargetSelection targetSelection(const target::TargetRegistrySnapshot& registry) {
  auto service = registry.packageTargetService();
  ZC_REQUIRE(service != zc::none);
  ZC_IF_SOME(targets, service) {
    auto result = targets.select(zc::none, target::PackagePanicStrategy::Unwind);
    ZC_IF_SOME(value, result) { return zc::mv(value); }
  }
  ZC_FAIL_REQUIRE("invalid HIR fixture target selection");
}

target::VerifiedTargetSelection verifiedTargetSelection(
    const target::TargetRegistrySnapshot& registry) {
  auto result = registry.verify(targetSelection(registry));
  ZC_REQUIRE(result.is<target::VerifiedTargetSelection>());
  return zc::mv(result.get<target::VerifiedTargetSelection>());
}

package::VerifiedPackageCompilationRequest compilationRequest(
    const target::TargetRegistrySnapshot& registry) {
  zc::Vector<package::VerifiedCompilationRoot> roots;
  roots.add(package::VerifiedCompilationRoot::from(packageKey(), identity::CrateTargetKind::Binary,
                                                   scalar<identity::TargetName>("app"_zc), 2026,
                                                   false, mainPath()));
  auto result = package::VerifiedPackageCompilationRequest::from(
      zc::mv(roots), targetSelection(registry), targetSelection(registry),
      package::SelectedLanguageOptions{}, package::PackageLockMode::PreferLocked);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid HIR fixture compilation request");
}

class MemoryFreshDirectory final : public package::FreshSourceDirectory {
public:
  MemoryFreshDirectory() : rootValue(zc::newInMemoryDirectory(zc::nullClock())) {}
  ~MemoryFreshDirectory() noexcept override = default;
  const zc::Directory& root() const override { return *rootValue; }
  zc::Maybe<package::MaterializationIssue> finish() override { return zc::none; }

private:
  zc::Own<zc::Directory> rootValue;
};

class MemoryFreshDirectoryFactory final : public package::FreshSourceDirectoryFactory {
public:
  package::FreshSourceDirectoryResult create() override {
    zc::Own<package::FreshSourceDirectory> result = zc::heap<MemoryFreshDirectory>();
    return zc::mv(result);
  }
};

package::DigestVerifiedSourceSnapshot sourceSnapshot(zc::StringPtr sourceText) {
  auto sourceDirectory = zc::newInMemoryDirectory(zc::nullClock());
  sourceDirectory
      ->openFile(zc::Path({"src"_zc, "main.zom"_zc}),
                 zc::WriteMode::CREATE | zc::WriteMode::CREATE_PARENT)
      ->writeAll(sourceText);
  MemoryFreshDirectoryFactory factory;
  package::SourceDirectoryMaterializer materializer;
  auto result = materializer.materialize(*sourceDirectory, factory);
  ZC_REQUIRE(result.is<package::DigestVerifiedSourceSnapshot>());
  return zc::mv(result.get<package::DigestVerifiedSourceSnapshot>());
}

package::ResolutionOutput resolution(zc::MemoryResource& resource, zc::StringPtr sourceText) {
  package::ManifestParser parser;
  zc::Vector<identity::CanonicalRelativePath> files;
  auto inventory = package::PackageSourceInventory::from(zc::mv(files));
  ZC_REQUIRE(inventory != zc::none);
  package::NormalizedManifest normalized = [&]() {
    ZC_IF_SOME(sourceInventory, inventory) {
      zc::Vector<identity::CanonicalPathSegment> documentSegments;
      documentSegments.add(scalar<identity::CanonicalPathSegment>("Zom.toml"_zc));
      auto parsed = parser.parseWorkspaceManifest(
          identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(documentSegments)),
          "[package]\nname = \"app\"\nversion = \"1.0.0\"\nedition = \"2026\"\n"_zc,
          sourceInventory);
      ZC_REQUIRE(parsed.is<package::NormalizedManifest>());
      return zc::mv(parsed.get<package::NormalizedManifest>());
    }
    ZC_UNREACHABLE
  }();
  auto record = package::LocalPackageRecord::from(packageBase(), zc::mv(normalized),
                                                  sourceSnapshot(sourceText));
  ZC_REQUIRE(record != zc::none);
  zc::Vector<package::ResolverRelease> releases;
  ZC_IF_SOME(value, record) { releases.add(package::ResolverRelease::fromLocal(value)); }
  zc::Vector<package::ResolverRoot> roots;
  roots.add(package::ResolverRoot::from(packageBase(), emptyFeatures(), false, false));
  auto result = package::PackageResolver::resolve(resource, roots, releases);
  ZC_REQUIRE(result.is<package::ResolutionOutput>());
  return zc::mv(result.get<package::ResolutionOutput>());
}

zc::Vector<package::ResolvedPackageSourceSnapshot> resolvedSnapshots(zc::StringPtr sourceText) {
  zc::Vector<package::ResolvedPackageSourceSnapshot> snapshots;
  snapshots.add(
      package::ResolvedPackageSourceSnapshot::from(packageBase(), sourceSnapshot(sourceText)));
  return snapshots;
}

class HirPipelineFixture final {
public:
  // Installs the one-file package input and drives parse, bind, and check for a
  // caller-owned session. Drain tests embed their own session and stop here to
  // observe the HIR-phase capability diagnostic; returns the checkSources()
  // result, which is false when a capability diagnostic is published.
  static bool prepareCheckedSession(driver::CompilerSession& session, zc::StringPtr sourceText,
                                    zc::Maybe<driver::CoreSourceInput> extraCore = zc::none) {
    auto registry = targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        compilationRequest(registry), verifiedTargetSelection(registry),
        verifiedTargetSelection(registry),
        resolution(session.getPackageResolutionMemoryResource(), sourceText),
        resolvedSnapshots(sourceText));
    ZC_REQUIRE(input != zc::none);
    ZC_IF_SOME(value, input) { ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(value))); }
    auto coreInputs = driver::core_library_test::coreSourceInputs();
    ZC_IF_SOME(core, extraCore) { coreInputs.add(zc::mv(core)); }
    ZC_REQUIRE(session.installCoreSources(zc::mv(coreInputs)));
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
    return session.checkSources();
  }

  explicit HirPipelineFixture(zc::StringPtr sourceText,
                              zc::Maybe<driver::CoreSourceInput> extraCore = zc::none)
      : session(contextFactory, languageOptions, compilerOptions) {
    ZC_REQUIRE(prepareCheckedSession(session, sourceText, zc::mv(extraCore)));
    ZC_REQUIRE(!session.hasDiagnosticErrors());
    auto identities = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(identities != zc::none);
    ZC_REQUIRE(driver::core_library_test::userBoundModuleCount(ZC_REQUIRE_NONNULL(identities)) ==
               1);
    ZC_REQUIRE(session.getVerifiedModuleInterfaces().size() == 1);
    ZC_REQUIRE(session.getCheckedEvidenceLeases().size() == 1);
    ZC_REQUIRE(session.getBorrowEvidenceRepository() != zc::none);
    ZC_REQUIRE(session.getVerifiedHirModules().size() == 1);
  }

  const VerifiedHirModule& hirModule() const { return session.getVerifiedHirModules()[0]; }

  driver::CompilerSession& compilerSession() noexcept { return session; }

private:
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  identity::SemanticContextFactory contextFactory;
  driver::CompilerSession session;
};

void cloneHirValueDeclarations(const VerifiedHirModule& module, detail::HirNodeBuilder& builder) {
  for (const auto& source : module.declarations()) {
    const auto node = builder.allocateNode(ast::NodeId{});
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
    ZC_IF_SOME(value, source.constantValue) { constant = value.clone(); }
    zc::Vector<HirConstantDependency> dependencies;
    dependencies.reserve(source.dependencies.size());
    for (const auto& dependency : source.dependencies) {
      dependencies.add(HirConstantDependency{dependency.definition, dependency.digest});
    }
    builder.table.add(
        HirValueDeclaration{node, source.definition, source.definitionKind, source.declaredType,
                            source.inferredType, source.mutability, source.visibility.clone(),
                            source.linkage, source.sourceSpan, source.pattern, source.initializer,
                            zc::mv(constant), zc::mv(dependencies), source.sourceOrdinal});
  }
}

bool rejectsHirValueConstants(HirPipelineFixture& fixture, const detail::HirNodeBuilder& builder) {
  const auto& module = fixture.hirModule();
  auto repository = fixture.compilerSession().getCheckedFactsRepository();
  ZC_REQUIRE(repository != zc::none);
  auto facts = ZC_ASSERT_NONNULL(repository).lookup(module.checkedEvidenceLease());
  ZC_REQUIRE(facts != zc::none);
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  auto store = fixture.compilerSession().getSemanticTypeStore();
  ZC_REQUIRE(store != zc::none);
  return detail::verifyHirValueConstants(builder, ZC_ASSERT_NONNULL(facts),
                                         ZC_ASSERT_NONNULL(authority), ZC_ASSERT_NONNULL(store),
                                         module.module()) != zc::none;
}

using checker::PrimitiveOperation;
using type::semantic::PrimitiveKind;

class HirTestTypes final {
public:
  HirTestTypes()
      : context(ZC_REQUIRE_NONNULL(factory.issue())),
        interners(ZC_REQUIRE_NONNULL(identity::IdentityInternerSet::create(factory, context))),
        store(ZC_REQUIRE_NONNULL(factory.issueSemanticTypeStoreConstructionToken(context)),
              interners) {}

  identity::SemanticTypeId intern(type::semantic::TypeData data) {
    auto canonical = store.canonicalizeClosed(zc::mv(data));
    ZC_REQUIRE(canonical.is<type::semantic::CanonicalTypeData>());
    auto result = store.intern(zc::mv(canonical).get<type::semantic::CanonicalTypeData>());
    ZC_REQUIRE(result.is<type::SemanticTypeInterned>());
    return result.get<type::SemanticTypeInterned>().id;
  }

  identity::SemanticTypeId primitive(PrimitiveKind kind) {
    return intern(type::semantic::TypeData(type::semantic::PrimitiveTypeData{kind}));
  }

private:
  identity::SemanticContextFactory factory;
  identity::SemanticContextBrand context;
  identity::IdentityInternerSet interners;

public:
  type::SemanticTypeStore store;
};

void checkIntegerValue(const checker::checked::CanonicalConstValue& value, uint8_t expected);

ZC_TEST("HIR call arithmetic retains both binding forms for every fixed-width integer") {
  const zc::StringPtr widths[] = {"i8"_zc, "i16"_zc, "i32"_zc, "i64"_zc,
                                  "u8"_zc, "u16"_zc, "u32"_zc, "u64"_zc};
  for (const auto width : widths) {
    const auto source =
        zc::str("fn callee() -> "_zc, width, " { return 40; }\n"_zc, "fn literal() -> "_zc, width,
                " { let input = callee(); let result = input + 2; return result; }\n"_zc,
                "fn named() -> "_zc, width, " { let input = callee(); let increment: "_zc, width,
                " = 2; let result = input + increment; return result; }\n"_zc);
    HirPipelineFixture fixture(source);
    const auto& module = fixture.hirModule();
    ZC_REQUIRE(module.functions().size() == 3);
    ZC_REQUIRE(module.calls().size() == 2);
    const auto target = module.calls()[0].callee;
    for (const auto& function : module.functions()) {
      const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
      if (function.definition == target) {
        ZC_REQUIRE(body.statements.size() == 1);
        const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[0]));
        checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(returned.value)).value, 40);
        continue;
      }
      ZC_REQUIRE(body.statements.size() == 3 || body.statements.size() == 4);
      const auto& input = ZC_REQUIRE_NONNULL(module.locals(body.statements[0]));
      const auto& call = ZC_REQUIRE_NONNULL(module.calls(ZC_REQUIRE_NONNULL(input.initializer)));
      const auto& result =
          ZC_REQUIRE_NONNULL(module.locals(body.statements[body.statements.size() - 2]));
      const auto& add = ZC_REQUIRE_NONNULL(
          module.primitiveBinaryOperations(ZC_REQUIRE_NONNULL(result.initializer)));
      const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements.back()));
      ZC_EXPECT(call.callee == target);
      ZC_EXPECT(call.resultType == function.resultType);
      ZC_EXPECT(add.type == function.resultType);
      ZC_EXPECT(add.operandType == input.type);
      ZC_EXPECT(add.operation == PrimitiveOperation::Add);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(add.left)).local == input.local);
      if (body.statements.size() == 4) {
        const auto& increment = ZC_REQUIRE_NONNULL(module.locals(body.statements[1]));
        ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(add.right)).local == increment.local);
        const auto& value =
            ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(increment.initializer)));
        checkIntegerValue(value.value, 2);
      } else {
        checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(add.right)).value, 2);
      }
      ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == result.local);
    }
  }
}

ZC_TEST("HIR and Built MIR retain a call's owner and parameter across local arithmetic") {
  HirPipelineFixture fixture(
      "fn callee(value: i32) -> i32 { let step = value + 1; return step; }\n"
      "fn unrelated() -> i32 { return 7; }\n"
      "fn entry() -> i32 { let input = callee(39); let result = input + 2; return result; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& session = fixture.compilerSession();
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  zc::Maybe<identity::DefId> caller;
  for (const auto& function : module.functions()) {
    const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
    if (function.definition == call.callee) {
      ZC_REQUIRE(function.parameters.size() == 1);
      ZC_REQUIRE(body.statements.size() == 2);
      const auto& step = ZC_REQUIRE_NONNULL(module.locals(body.statements[0]));
      const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[1]));
      ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == step.local);
      continue;
    }
    const auto input = module.locals(body.statements[0]);
    if (input == zc::none || ZC_REQUIRE_NONNULL(input).initializer != call.node) continue;
    caller = function.definition;
    ZC_REQUIRE(body.statements.size() == 3);
    const auto& result = ZC_REQUIRE_NONNULL(module.locals(body.statements[1]));
    const auto& add = ZC_REQUIRE_NONNULL(
        module.primitiveBinaryOperations(ZC_REQUIRE_NONNULL(result.initializer)));
    ZC_EXPECT(add.operation == PrimitiveOperation::Add);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(add.left)).local ==
              ZC_REQUIRE_NONNULL(input).local);
    const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[2]));
    ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == result.local);
    ZC_EXPECT(returned.resultType == function.resultType);
  }
  ZC_REQUIRE(caller != zc::none);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[0].expression)));
  checkIntegerValue(argument.value, 39);
  ZC_REQUIRE(session.getOwnershipCheckedMirModules().size() == 1);
  const auto& built = session.getOwnershipCheckedMirModules()[0].builtMir();
  ZC_REQUIRE(built.functions().size() == 3);
  size_t matches = 0;
  for (const auto& function : built.functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::Call) continue;
      ZC_EXPECT(function.owner == ZC_REQUIRE_NONNULL(caller));
      ZC_EXPECT(block.terminator.callValue().callee.isSourceFor(call.callee));
      ++matches;
    }
  }
  ZC_EXPECT(matches == 1);
}

HirNodeId onlyBlockStatement(const VerifiedHirModule& module, HirNodeId id) {
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(id));
  ZC_REQUIRE(block.statements.size() == 1);
  return block.statements[0];
}

ZC_TEST("HIR collects local increments, compound assignments, and nested write operands") {
  HirPipelineFixture fixture(
      "fn prefix_statement() -> i32 { mut x = 41; ++x; return x; }\n"
      "fn postfix_return() -> i32 { mut x = 42; return x--; }\n"
      "fn compound(p: i32) -> i32 { mut x = 30; x += p; x += 1; return x; }\n"
      "fn nested() -> i32 { mut x = 1; x = (x + 1) * 2; return x; }\n"
      "fn unary() -> i32 { let x = 1; return -x; }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.functions().size() == 5);
  ZC_EXPECT(module.localWrites().size() == 5);
  ZC_EXPECT(module.primitiveBinaryOperations().size() >= 6);
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  }
}

ZC_TEST("HIR resolves sequential enum, postfix, parameter, and cast initializers") {
  HirPipelineFixture fixture(
      "enum Flag { Clear, Set }\n"
      "fn selected() -> i32 { let flag = Flag::Set; let a = 20; let b = a + 22; return b; }\n"
      "fn postfix() -> i32 { mut x = 42; let y = x++; return y; }\n"
      "fn cast() -> i32 { let a = 41 as i32; let b = a + 1; return b; }\n"
      "fn parameter(p: i32) -> i32 { let x = 2; let y = p + (x * 2); return y; }\n"
      "fn choose(p: bool) -> i32 { let x = p ? 40 : 0; let y = x + 2; return y; }\n"
      "fn choose_local() -> i32 { let b = true; let x = b ? 40 : 42; return x; }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.functions().size() == 6);
  ZC_EXPECT(module.locals().size() >= 13);
  ZC_EXPECT(module.localWrites().size() == 1);
  ZC_EXPECT(module.parameterReferences().size() != 0);
  ZC_EXPECT(module.conditionals().size() == 2);
  ZC_REQUIRE(module.scopeExpressions().size() == 1);
  const auto& sequence = module.scopeExpressions()[0];
  ZC_REQUIRE(sequence.statements.size() == 2);
  const auto& previous = ZC_REQUIRE_NONNULL(module.locals(sequence.statements[0]));
  ZC_EXPECT(module.localWrites(sequence.statements[1]) != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(sequence.value)).local == previous.local);
}

ZC_TEST("HIR collects parameter operands in both conditional initialization arms") {
  HirPipelineFixture fixture(
      "fn choose(flag: bool, left: i32, right: i32) -> i32 {\n"
      "  let result: i32;\n"
      "  if (flag) { result = left; } else { result = right; }\n"
      "  return result;\n"
      "}\n"
      "fn compare(limit: i32, value: i32) -> i32 {\n"
      "  mut result: i32 = 0;\n"
      "  if (limit > 1) { result = value; } else { result = limit; }\n"
      "  return result;\n"
      "}\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.ifStatements().size() == 2);
  ZC_EXPECT(module.localWrites().size() == 4);
  ZC_EXPECT(module.parameterReferences().size() >= 6);
}

ZC_TEST("HIR separates a raw pointer write from the returned unsafe read") {
  HirPipelineFixture fixture(
      "fn update(ptr: *mut i32) -> i32 {\n"
      "  unsafe { *ptr = 41; };\n"
      "  return unsafe { *ptr };\n"
      "}\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.unsafeStatements().size() == 1);
  const auto& region = module.unsafeStatements()[0];
  ZC_REQUIRE(region.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.dereferenceWrites(region.statements[0]));
  ZC_EXPECT(write.isRawPointer);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(write.value)).value, 41);
  ZC_EXPECT(module.unsafeBlocks().size() >= 1);
  ZC_EXPECT(module.returns().size() == 1);
  const auto dumped = module.dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  for (const auto& unsafeBlock : module.unsafeBlocks()) {
    ZC_EXPECT(dump.contains(zc::str("unsafe-block h"_zc, unsafeBlock.node.ordinal(), " body=h"_zc,
                                    unsafeBlock.body.ordinal(), " type="_zc)));
  }
}

ZC_TEST("HIR preserves dynamic erasure across aggregate fields and both call positions") {
  HirPipelineFixture fixture(
      "interface Animal { fn speak(this) -> i32; }\n"
      "struct Dog { tag: i32, }\n"
      "impl Animal for Dog { fn speak(this) -> i32 { return 41; } }\n"
      "struct Zoo { animal: dyn Animal, size: i32, }\n"
      "fn make_zoo() -> Zoo { return Zoo { animal: Dog { tag: 0 }, size: 1 }; }\n"
      "fn make_animal() -> dyn Animal { return Dog { tag: 0 }; }\n"
      "fn call_speak(a: dyn Animal) -> i32 { return a.speak(); }\n"
      "fn call_result() -> i32 { let a: dyn Animal = make_animal(); return call_speak(a); }\n"
      "fn call_concrete() -> i32 { let dog = Dog { tag: 0 }; return call_speak(dog); }\n"
      "fn read_field() -> i32 {\n"
      "  let zoo = Zoo { animal: Dog { tag: 41 }, size: 2 };\n"
      "  let a: dyn Animal = zoo.animal;\n"
      "  return a.speak();\n"
      "}\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.receiverCalls().size() == 2);
  ZC_EXPECT(module.calls().size() >= 3);
  ZC_REQUIRE(module.fieldProjections().size() == 1);
  const auto& projection = module.fieldProjections()[0];
  const auto& object = ZC_REQUIRE_NONNULL(module.localReferences(projection.object));
  ZC_EXPECT(object.type == projection.receiverType);
  ZC_EXPECT(module.aggregates().size() >= 4);
}

ZC_TEST("HIR preserves only live erasure and distinguishes concrete from virtual dispatch") {
  HirPipelineFixture fixture(R"zom(
interface Animal { fn speak(this) -> i32; }
struct Dog { tag: i32, }
impl Animal for Dog { fn speak(this) -> i32 { return 41; } }

fn discarded() -> i32 {
  let dog: Dog = Dog { tag: 0 };
  let unused: dyn Animal = dog;
  let base = 40;
  let answer = base + 1;
  return answer;
}

fn resolved() -> i32 {
  let animal: dyn Animal = Dog { tag: 1 };
  return animal.speak();
}

fn dispatched(animal: dyn Animal) -> i32 { return animal.speak(); }

fn stored() -> i32 {
  let animal: dyn Animal = Dog { tag: 2 };
  return dispatched(animal);
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.aggregates().size() == 3);
  ZC_REQUIRE(module.receiverCalls().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& storedCall = module.calls()[0];
  ZC_REQUIRE(storedCall.arguments.size() == 1);
  const auto& argument = storedCall.arguments[0];
  const auto& passed =
      ZC_REQUIRE_NONNULL(module.localReferences(ZC_REQUIRE_NONNULL(argument.expression)));
  size_t storedErasures = 0;
  for (const auto& local : module.locals()) {
    ZC_IF_SOME(erasure, local.erasure) {
      ++storedErasures;
      ZC_EXPECT(local.local == passed.local);
      ZC_EXPECT(erasure.targetType == argument.type);
      ZC_EXPECT(erasure.targetType == local.type);
      const auto& concrete =
          ZC_REQUIRE_NONNULL(module.aggregates(ZC_REQUIRE_NONNULL(local.initializer)));
      ZC_EXPECT(concrete.type == erasure.sourceType);
      ZC_EXPECT(concrete.type != local.type);
    }
  }
  ZC_EXPECT(storedErasures == 1);
  size_t devirtualized = 0;
  for (const auto& call : module.receiverCalls()) {
    if (call.interface == zc::none) {
      ++devirtualized;
      const auto& receiver = ZC_REQUIRE_NONNULL(module.localReferences(call.receiver));
      ZC_EXPECT(receiver.type == call.receiverSourceType);
      ZC_EXPECT(receiver.type != argument.type);
      ZC_EXPECT(call.callee != storedCall.callee);
    } else {
      const auto& receiver = ZC_REQUIRE_NONNULL(module.parameterReferences(call.receiver));
      ZC_EXPECT(receiver.type == argument.type);
      ZC_EXPECT(call.receiverSourceType == argument.type);
    }
  }
  ZC_EXPECT(devirtualized == 1);
}

ZC_TEST("HIR publishes folded scalar returns and an enum payload return") {
  HirPipelineFixture fixture(
      "enum Answer { Yes(i32), No(i32) }\n"
      "fn text() -> str { return \"hello\" + \" world\"; }\n"
      "fn integer() -> i32 { return 1.5 as i32; }\n"
      "fn payload() -> Answer { return Answer::Yes(41); }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.enumConstructions().size() == 1);
  const auto& payload = module.enumConstructions()[0];
  ZC_REQUIRE(payload.elements.size() == 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(payload.elements[0].expression)).value,
                    41);
  ZC_EXPECT(module.returns()[2].value == payload.node);
  const auto& integer = ZC_REQUIRE_NONNULL(module.expressions(module.returns()[1].value));
  checkIntegerValue(integer.value, 1);
  const auto& string = ZC_REQUIRE_NONNULL(module.expressions(module.returns()[0].value));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(string.value.stringValue()).size() == 11);
}

ZC_TEST("HIR keeps impl receiver projections and scalar argument carriers") {
  HirPipelineFixture fixture(
      "struct Cell {\n"
      "  value: i32,\n"
      "  mutating fn bump(this) -> i32 { this.value = 42; return this.value; }\n"
      "}\n"
      "interface Read { fn read(this) -> i32; }\n"
      "impl Read for Cell { fn read(this) -> i32 { return this.value; } }\n"
      "fn get_cell() -> i32 { let cell = Cell { value: 41 }; return cell.read(); }\n"
      "fn bump_cell() -> i32 { mut cell = Cell { value: 0 }; return cell.bump(); }\n"
      "fn doubled(x: i32) -> i32 { let r: i32 = x + x; return r; }\n"
      "fn double_local() -> i32 { let a: i32 = 21; return doubled(a); }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.parameterFieldProjections().size() == 2);
  ZC_EXPECT(module.parameterFieldWrites().size() == 1);
  ZC_EXPECT(module.receiverCalls().size() == 2);
  ZC_EXPECT(module.calls().size() == 1);
}

const checker::CheckerBoundModuleView& checkerBoundModule(
    const checker::CheckerIdentityAuthority& authority, identity::ModuleId module) {
  auto bound = authority.boundModule(module);
  ZC_REQUIRE(bound != zc::none);
  return ZC_REQUIRE_NONNULL(bound);
}

// Fetches the live canonical MIR function record for one owning definition. The
// record is produced by the production canonical encoder; no bytes are fabricated.
zc::Maybe<zc::Array<uint8_t>> canonicalRecordForOwner(const mir::VerifiedBuiltMir& verified,
                                                      identity::DefId owner,
                                                      const driver::CompilerSession& session) {
  zc::Maybe<checker::checked::CheckedFactsRecordView> records;
  for (const auto& lease : session.getCheckedEvidenceLeases()) {
    if (lease.module() == verified.module()) {
      records.emplace(ZC_REQUIRE_NONNULL(session.getCheckedFactsRepository()), lease);
      break;
    }
  }
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  for (const auto& function : verified.functions()) {
    if (function.owner == owner) { return verified.encodeFunctionRecord(function, types, records); }
  }
  return zc::none;
}

// Re-frames one canonical function record through the live revision codec and
// derives its digest. Re-framing the same record must reproduce the same digest;
// this pins call-terminator byte identity without fabricating oracle bytes.
zc::String framedRecordDigest(zc::ArrayPtr<const uint8_t> record) {
  uint8_t moduleKey[32];
  for (auto& value : moduleKey) value = uint8_t{0};
  ZC_IF_SOME(fingerprint, identity::Sha256Digest::fromBytes(zc::arrayPtr(moduleKey))) {
    const uint8_t moduleId[] = {0xa1};
    zc::Vector<zc::Array<uint8_t>> records;
    records.add(zc::heapArray(record));
    auto encoded = mir::MirRevisionCodec::encodeBuiltFramed(
        fingerprint, zc::arrayPtr(moduleId), fingerprint, fingerprint, fingerprint, records.asPtr(),
        zc::ArrayPtr<const zc::Array<uint8_t>>());
    ZC_REQUIRE(encoded != zc::none);
    auto digest = identity::sha256(ZC_REQUIRE_NONNULL(encoded).asPtr());
    ZC_REQUIRE(digest != zc::none);
    return zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
  }
  ZC_FAIL_REQUIRE("invalid digest fixture");
}

const mir::MirBorrowCreationStatement& receiverBorrow(const mir::MirBasicBlock& block,
                                                      const mir::MirCallTerminator& call,
                                                      mir::MirLocalId owner,
                                                      mir::MirBorrowKind kind) {
  ZC_REQUIRE(!call.arguments.empty());
  ZC_REQUIRE(call.arguments[0].kind() != mir::MirOperandKind::Constant);
  const auto& receiver = call.arguments[0].place();
  ZC_EXPECT(receiver.projections().size() == 0);
  size_t count = 0;
  zc::Maybe<const mir::MirBorrowCreationStatement&> resolved;
  for (const auto& statement : block.statements) {
    if (statement.kind() != mir::MirStatementKind::BorrowCreation) continue;
    const auto& borrow = statement.borrowCreationValue();
    if (borrow.destination.local() != receiver.local()) continue;
    ++count;
    resolved = borrow;
  }
  ZC_REQUIRE(count == 1);
  const auto& borrow = ZC_REQUIRE_NONNULL(resolved);
  ZC_EXPECT(borrow.kind == kind);
  ZC_EXPECT(borrow.source.local() == owner);
  ZC_EXPECT(borrow.destination.resultType() == receiver.resultType());
  return borrow;
}

void checkReturnedPlace(const mir::MirBasicBlock& block, const mir::MirPlace& place) {
  ZC_REQUIRE(block.terminator.kind() == mir::MirTerminatorKind::Return);
  const auto& result = ZC_REQUIRE_NONNULL(block.terminator.returnValue().value);
  ZC_REQUIRE(result.kind() != mir::MirOperandKind::Constant);
  ZC_EXPECT(result.place().local() == place.local());
  ZC_EXPECT(result.place().resultType() == place.resultType());
  ZC_EXPECT(result.place().projections().size() == place.projections().size());
}

void checkIntegerValue(const checker::checked::CanonicalConstValue& value, uint8_t expected) {
  const auto& integer = ZC_REQUIRE_NONNULL(value.integerValue());
  ZC_EXPECT(integer.sign == checker::signature::IntegerSign::NonNegative);
  const auto bytes = integer.magnitude.asPtr();
  ZC_REQUIRE(bytes.size() == (expected == 0 ? 0u : 1u));
  if (bytes.size() != 0) { ZC_EXPECT(bytes[0] == expected); }
}

void checkIntegerOperand(const mir::MirOperand& operand, uint8_t expected) {
  ZC_REQUIRE(operand.kind() == mir::MirOperandKind::Constant);
  checkIntegerValue(operand.constantValue().value, expected);
}

ZC_TEST("HIR returns a typed parameter-to-literal comparison") {
  HirPipelineFixture fixture("fn compare(input: i32) -> bool { return input >= 41; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned =
      ZC_REQUIRE_NONNULL(module.returns(onlyBlockStatement(module, function.body)));
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(returned.value));
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  const auto& right = ZC_REQUIRE_NONNULL(module.expressions(comparison.right));
  ZC_REQUIRE(function.parameters.size() == 1);
  ZC_EXPECT(comparison.operation == PrimitiveOperation::Ge);
  ZC_EXPECT(comparison.operandType == function.parameters[0].type);
  ZC_EXPECT(comparison.type == function.resultType);
  ZC_EXPECT(comparison.operandType != comparison.type);
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(left.type == right.type);
  ZC_EXPECT(left.sourceSpan != right.sourceSpan);
  ZC_EXPECT(module.sourceFiles().contains(left.sourceSpan));
  ZC_EXPECT(module.sourceFiles().contains(right.sourceSpan));
  checkIntegerValue(right.value, 41);
}

ZC_TEST("HIR preserves scalar writes and their operand identities") {
  HirPipelineFixture fixture(
      "fn update(input: i32) -> i32 { mut value = 3; value = 8; value = input; "
      "value = value * 2; value = value - input; return value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  ZC_REQUIRE(function.parameters.size() == 1);
  const auto& parameter = function.parameters[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(body.statements.size() == 6);
  const auto& binding = ZC_REQUIRE_NONNULL(module.locals(body.statements[0]));
  const auto& initial =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(binding.initializer)));
  checkIntegerValue(initial.value, 3);
  ZC_REQUIRE(module.localWrites().size() == 4);
  for (size_t index = 1; index != 5; ++index) {
    const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(body.statements[index]));
    ZC_EXPECT(write.local == binding.local);
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
    ZC_EXPECT(write.type == parameter.type);
  }
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(module.localWrites()[0].value)).value, 8);
  const auto& copied =
      ZC_REQUIRE_NONNULL(module.parameterReferences(module.localWrites()[1].value));
  ZC_EXPECT(copied.parameter == parameter.key);
  const auto& multiplied =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(module.localWrites()[2].value));
  ZC_EXPECT(multiplied.operation == PrimitiveOperation::Mul);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(multiplied.left)).local == binding.local);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(multiplied.right)).value, 2);
  const auto& subtracted =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(module.localWrites()[3].value));
  ZC_EXPECT(subtracted.operation == PrimitiveOperation::Sub);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(subtracted.left)).local == binding.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(subtracted.right)).parameter ==
            parameter.key);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[5]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == binding.local);
}

ZC_TEST("HIR compound assignment classification agrees with its primitive operation") {
  using Assignment = ast::AssignmentOperatorKind;
  struct CompoundCase {
    Assignment assignment;
    PrimitiveOperation operation;
  };
  const CompoundCase compound[] = {
      {Assignment::AddAssign, PrimitiveOperation::Add},
      {Assignment::SubAssign, PrimitiveOperation::Sub},
      {Assignment::MulAssign, PrimitiveOperation::Mul},
      {Assignment::DivAssign, PrimitiveOperation::Div},
      {Assignment::ModAssign, PrimitiveOperation::Rem},
      {Assignment::ShlAssign, PrimitiveOperation::Shl},
      {Assignment::ShrAssign, PrimitiveOperation::Shr},
      {Assignment::BitAndAssign, PrimitiveOperation::BitAnd},
      {Assignment::BitOrAssign, PrimitiveOperation::BitOr},
      {Assignment::BitXorAssign, PrimitiveOperation::BitXor},
  };
  for (const auto& item : compound) {
    ZC_EXPECT(detail::isCompoundAssignment(item.assignment));
    ZC_EXPECT(detail::compoundAssignmentBinaryOperation(item.assignment) == item.operation);
  }
  for (const auto assignment : {Assignment::Assign, Assignment::PowAssign, Assignment::UShrAssign,
                                Assignment::LogicalAndAssign, Assignment::LogicalOrAssign,
                                Assignment::NullCoalesceAssign}) {
    ZC_EXPECT(!detail::isCompoundAssignment(assignment));
    ZC_EXPECT(detail::compoundAssignmentBinaryOperation(assignment) == zc::none);
  }
}

ZC_TEST("HIR linkage preserves the declared ABI for both values and callables") {
  using checker::signature::ExternAbi;
  struct LinkageCase {
    ExternAbi abi;
    HirLinkage linkage;
  };
  HirTestTypes types;
  const auto integer = types.primitive(PrimitiveKind::I32);
  checker::signature::ValueSignature value{
      integer, checker::signature::Mutability::Const, false, zc::none, zc::none, zc::none};
  checker::signature::CallableSignature callable{{},       zc::none, {},      integer,
                                                 zc::none, zc::none, zc::none};
  ZC_EXPECT(detail::linkage(value) == HirLinkage::Internal);
  ZC_EXPECT(detail::linkage(callable) == HirLinkage::Internal);
  const LinkageCase cases[] = {{ExternAbi::Cdecl, HirLinkage::ExternalCdecl},
                               {ExternAbi::Stdcall, HirLinkage::ExternalStdcall},
                               {ExternAbi::ZomNative, HirLinkage::ExternalZomNative}};
  for (const auto& item : cases) {
    value.abi = item.abi;
    callable.abi = item.abi;
    ZC_EXPECT(detail::linkage(value) == item.linkage);
    ZC_EXPECT(detail::linkage(callable) == item.linkage);
  }
}

ZC_TEST("HIR expression callable rejects mismatched scope, ownership, and parameter facts") {
  HirPipelineFixture fixture(
      "fn choose(flag: bool) -> i32 { if (flag) { return 41; } else { return 7; } }"_zc);
  const auto& module = fixture.hirModule();
  auto& session = fixture.compilerSession();
  const auto materialized = session.materializeCheckerIdentityAuthority();
  const auto& authority = ZC_REQUIRE_NONNULL(materialized);
  const auto& bound = checkerBoundModule(authority, module.module());
  const auto admission = ownership::SurfaceAdmissionBuilder::admit(bound.retain());
  ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
  const auto& admitted = admission.get<ownership::AdmittedBoundModule>();
  const auto& types = ZC_REQUIRE_NONNULL(session.getSemanticTypeStore());
  const auto& repository = ZC_REQUIRE_NONNULL(session.getCheckedFactsRepository());
  const auto& checked = ZC_REQUIRE_NONNULL(repository.lookup(module.checkedEvidenceLease()));
  const auto& bundle = session.getVerifiedModuleInterfaces()[0].signatures();
  const auto& localSignatures = session.getVerifiedSignatureFacts()[0];
  const auto dispatch = session.getVerifiedDispatchFacts()[0].facts();
  ZC_REQUIRE(bundle.roots.size() == 1);
  ZC_REQUIRE(bundle.definitions.size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  HirTestTypes scratch;
  const auto reject = [&](const auto& signatures, const auto& checkedTypes) {
    const auto& parsed = admitted.parsedModule();
    ir::SourceFileTable sourceFiles(parsed.source(), parsed.byteLength());
    detail::HirBuildContext context(admitted, authority, checked, signatures, localSignatures,
                                    session.getImportedSignatureViews()[0], dispatch, checkedTypes,
                                    scratch.store, sourceFiles, module.module(), nullptr);
    const auto collected = context.collect();
    ZC_REQUIRE(collected.is<detail::HirBuildResult>());
    const auto& failure = collected.get<detail::HirBuildResult>();
    ZC_REQUIRE(failure.isIrInvariantRejected());
    const auto facts = failure.invariantFailures().facts();
    ZC_REQUIRE(facts.size() == 1);
    ZC_EXPECT(facts[0].phase() == ir::IrFailurePhase::HirConstruction);
    ZC_EXPECT(facts[0].kind() == ir::IrFailureKind::InvalidFact);
    ZC_EXPECT(facts[0].owner().moduleId() == module.module());
  };

  auto wrongScope = bundle.clone();
  wrongScope.definitions[0].scope = checker::signature::SignatureScope(
      checker::signature::EnclosedSignatureScope{bundle.definitions[0].definition});
  reject(wrongScope, types);

  auto wrongModule = bundle.clone();
  wrongModule.roots[0].sourceModule = identity::ModuleId{};
  reject(wrongModule, types);

  reject(bundle, scratch.store);
}

ZC_TEST("CheckedModuleBuilder rejects a foreign checker identity authority") {
  HirPipelineFixture sourceFixture(""_zc);
  HirPipelineFixture foreignFixture(""_zc);
  auto sourceAuthority = sourceFixture.compilerSession().materializeCheckerIdentityAuthority();
  auto foreignAuthority = foreignFixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(sourceAuthority != zc::none);
  ZC_REQUIRE(foreignAuthority != zc::none);
  ZC_IF_SOME(sourceIdentities, sourceAuthority) {
    ZC_IF_SOME(foreignIdentities, foreignAuthority) {
      const auto& session = sourceFixture.compilerSession();
      const auto& bound = checkerBoundModule(sourceIdentities, sourceFixture.hirModule().module());
      const auto interfaces = session.getVerifiedModuleInterfaces();
      const auto signatures = session.getVerifiedSignatureFacts();
      const auto importedViews = session.getImportedSignatureViews();
      const auto dispatchFacts = session.getVerifiedDispatchFacts();
      const auto leases = session.getCheckedEvidenceLeases();
      zc::Vector<interface::VerifiedInterfaceSource> interfaceSources(interfaces.size());
      for (const auto& interface : interfaces) {
        interfaceSources.add(interface::VerifiedInterfaceSource{interface});
      }
      auto checkedRepository = session.getCheckedFactsRepository();
      auto borrowRepository = session.getBorrowEvidenceRepository();
      auto semanticTypes = session.getSemanticTypeStore();
      ZC_REQUIRE(interfaces.size() == 1);
      ZC_REQUIRE(signatures.size() == 1);
      ZC_REQUIRE(importedViews.size() == 1);
      ZC_REQUIRE(dispatchFacts.size() == 1);
      ZC_REQUIRE(leases.size() == 1);
      ZC_REQUIRE(checkedRepository != zc::none);
      ZC_REQUIRE(borrowRepository != zc::none);
      ZC_REQUIRE(semanticTypes != zc::none);
      ZC_IF_SOME(repository, checkedRepository) {
        auto lease = repository.lease(bound.module(), leases[0].revision());
        ZC_REQUIRE(lease != zc::none);
        ZC_IF_SOME(evidenceLease, lease) {
          ZC_IF_SOME(borrow, borrowRepository) {
            ZC_IF_SOME(types, semanticTypes) {
              auto admission = ownership::SurfaceAdmissionBuilder::admit(bound.retain());
              ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
              auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
              auto result = CheckedModuleBuilder::build(CheckedModuleBuildInput{
                  admitted, signatures[0], interfaces[0], importedViews[0],
                  interfaceSources.asPtr(), zc::mv(evidenceLease), repository, dispatchFacts[0],
                  const_cast<interface::borrow_evidence::BorrowEvidenceRepository&>(borrow),
                  foreignIdentities, types});
              ZC_EXPECT(result.isIdentityInvariantRejected());
              return;
            }
          }
        }
      }
    }
  }
  ZC_UNREACHABLE;
}

ZC_TEST("CheckedModuleBuilder rejects a missing imported interface source") {
  HirPipelineFixture fixture(""_zc);
  const auto& session = fixture.compilerSession();
  auto authority = session.materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  ZC_IF_SOME(identities, authority) {
    const auto& bound = checkerBoundModule(identities, fixture.hirModule().module());
    const auto interfaces = session.getVerifiedModuleInterfaces();
    const auto signatures = session.getVerifiedSignatureFacts();
    const auto importedViews = session.getImportedSignatureViews();
    const auto dispatchFacts = session.getVerifiedDispatchFacts();
    const auto leases = session.getCheckedEvidenceLeases();
    auto checkedRepository = session.getCheckedFactsRepository();
    auto borrowRepository = session.getBorrowEvidenceRepository();
    auto semanticTypes = session.getSemanticTypeStore();
    ZC_REQUIRE(interfaces.size() == 1);
    ZC_REQUIRE(signatures.size() == 1);
    ZC_REQUIRE(importedViews.size() == 1);
    ZC_REQUIRE(dispatchFacts.size() == 1);
    ZC_REQUIRE(leases.size() == 1);
    ZC_REQUIRE(checkedRepository != zc::none);
    ZC_REQUIRE(borrowRepository != zc::none);
    ZC_REQUIRE(semanticTypes != zc::none);
    ZC_IF_SOME(repository, checkedRepository) {
      auto lease = repository.lease(bound.module(), leases[0].revision());
      ZC_REQUIRE(lease != zc::none);
      ZC_IF_SOME(evidenceLease, lease) {
        ZC_IF_SOME(borrow, borrowRepository) {
          ZC_IF_SOME(types, semanticTypes) {
            auto admission = ownership::SurfaceAdmissionBuilder::admit(bound.retain());
            ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
            auto admitted = zc::mv(admission).get<ownership::AdmittedBoundModule>();
            auto result = CheckedModuleBuilder::build(CheckedModuleBuildInput{
                admitted,
                signatures[0],
                interfaces[0],
                importedViews[0],
                {},
                zc::mv(evidenceLease),
                repository,
                dispatchFacts[0],
                const_cast<interface::borrow_evidence::BorrowEvidenceRepository&>(borrow),
                identities,
                types});
            ZC_EXPECT(result.isIrInvariantRejected());
            return;
          }
        }
      }
    }
  }
  ZC_UNREACHABLE;
}

ZC_TEST("HIR pipeline publishes an exact empty module") {
  HirPipelineFixture fixture(""_zc);
  const auto& module = fixture.hirModule();
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& bound = driver::core_library_test::soleUserBoundModule(ZC_REQUIRE_NONNULL(authority));
  const auto& checkerBound = checkerBoundModule(ZC_REQUIRE_NONNULL(authority), bound.module());
  const auto& interface = fixture.compilerSession().getVerifiedModuleInterfaces()[0];
  auto coherenceInput = interface.projectCoherenceInput();
  auto retainedInterfaceBoundModule = interface.retainBoundModule();
  ZC_EXPECT(coherenceInput.module() == interface.module());
  ZC_EXPECT(coherenceInput.interfaceRevision().digest() == interface.revision().digest());
  ZC_EXPECT(coherenceInput.markerPolicyRegistryRevision().digest() ==
            interface.markerPolicyRegistryRevision().digest());
  ZC_EXPECT(coherenceInput.implHeads().size() == interface.coherenceImplHeads().size());
  ZC_EXPECT(coherenceInput.markerFacts().size() == interface.markerFacts().size());
  ZC_EXPECT(retainedInterfaceBoundModule.semanticContext() == interface.semanticContext());
  ZC_EXPECT(retainedInterfaceBoundModule.module() == interface.module());
  ZC_EXPECT(module.semanticContext() == checkerBound.semanticContext());
  ZC_EXPECT(module.contextFingerprint().digest() == checkerBound.semanticFingerprint().digest());
  ZC_EXPECT(module.compilationUnit() == checkerBound.compilationUnit());
  ZC_EXPECT(module.crate() == checkerBound.crate());
  ZC_EXPECT(module.module() == checkerBound.module());
  ZC_EXPECT(module.sourceContentDigest() == checkerBound.parsedModule().contentDigest());
  ZC_EXPECT(module.parsedModuleReceiptDigest() == checkerBound.parsedModule().receipt().digest());
  const auto& ownInterfaceRevision = module.ownInterface().revision.variant();
  ZC_EXPECT(ownInterfaceRevision.value.digest() == interface.revision().digest());
  ZC_EXPECT(module.checkedEvidenceLease().revision().digest() ==
            module.checkedFactsRevision().digest());
  ZC_EXPECT(module.borrowEvidenceLease().key().revision.digest() ==
            module.borrowEvidenceRevision().digest());
  auto repository = fixture.compilerSession().getCheckedFactsRepository();
  ZC_REQUIRE(repository != zc::none);
  ZC_IF_SOME(value, repository) {
    ZC_EXPECT(value.lookup(module.checkedEvidenceLease()) != zc::none);
  }
  auto borrowRepository = fixture.compilerSession().getBorrowEvidenceRepository();
  ZC_REQUIRE(borrowRepository != zc::none);
  ZC_IF_SOME(value, borrowRepository) {
    const auto capability = value.capability();
    const auto evidence = capability.lookup(module.borrowEvidenceLease());
    ZC_REQUIRE(evidence.isResolved());
    ZC_EXPECT(evidence.evidence().revision().digest() == module.borrowEvidenceRevision().digest());
  }
  ZC_REQUIRE(module.visibleImportedInterfaces().size() == 1);
  ZC_IF_SOME(prelude, checkerBound.preludeSurface()) {
    ZC_EXPECT(module.visibleImportedInterfaces()[0].module == prelude.module);
  }
  ZC_EXPECT(module.declarations().size() == 0);
  ZC_EXPECT(module.patterns().size() == 0);
  ZC_EXPECT(module.expressions().size() == 0);
  ZC_EXPECT(module.lookupHirNodeKind(HirNodeId{}) == zc::none);
  auto dump = module.dump();
  auto repeated = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_REQUIRE(repeated != zc::none);
  ZC_IF_SOME(left, dump) {
    ZC_IF_SOME(right, repeated) {
      ZC_EXPECT(left == right);
      ZC_EXPECT(left.startsWith("zom.hir\n"_zc));
      ZC_EXPECT(left.contains("\ninterface user:"_zc));
      ZC_EXPECT(left.contains("import-interface"_zc));
    }
  }
}

ZC_TEST("HIR pipeline resolves a verified block, return, and literal by node ID") {
  HirPipelineFixture fixture("fn answer() -> i32 { return 41; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto function = module.functions()[0].node;
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.lookupHirNodeKind(function)) == HirNodeKind::Function);
  ZC_EXPECT(module.blocks(function) == zc::none);
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  const auto& statement = ZC_REQUIRE_NONNULL(module.returns(block.statements[0]));
  const auto& literal = ZC_REQUIRE_NONNULL(module.expressions(statement.value));
  ZC_EXPECT(&literal == &module.expressions()[0]);
}

ZC_TEST("HIR dump retains indirect closure targets and generic call evidence") {
  HirPipelineFixture fixture(R"zom(
fn indirect() -> i32 {
  let function = fn (a: i32, b: i32) -> i32 { return a; };
  let copied = function;
  return copied(41, 7);
}

fn identity<T>(value: T) -> T { return value; }
fn specialized() -> i32 { return identity(42); }
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functionAddresses().size() == 1);
  ZC_REQUIRE(module.functionValueCalls().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& address = module.functionAddresses()[0];
  const auto& indirect = module.functionValueCalls()[0];
  ZC_EXPECT(indirect.functionType == address.functionType);
  ZC_REQUIRE(module.localReferences(indirect.function) != zc::none);
  ZC_REQUIRE(indirect.arguments.size() == 2);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(indirect.arguments[0].expression)))
          .value,
      41);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(indirect.arguments[1].expression)))
          .value,
      7);
  const auto& generic = module.calls()[0];
  ZC_EXPECT(generic.substitution != zc::none);
  ZC_EXPECT(generic.witnesses != zc::none);
  ZC_REQUIRE(generic.arguments.size() == 1);
  const auto& argument =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(generic.arguments[0].expression)));
  checkIntegerValue(argument.value, 42);
  const auto mono = fixture.compilerSession().getVerifiedMonoInstanceSets();
  ZC_REQUIRE(mono.size() == 1);
  ZC_REQUIRE(mono[0].instances().size() == 1);
  ZC_EXPECT(mono[0].instances()[0].body.resultType == generic.resultType);
  ZC_EXPECT(mono[0].instances()[0].callSiteSpan == generic.sourceSpan);

  const auto dumped = module.dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  ZC_EXPECT(dump.contains(zc::str("function-address h"_zc, address.node.ordinal(), " def="_zc)));
  ZC_EXPECT(dump.contains(zc::str("function-value-call h"_zc, indirect.node.ordinal(),
                                  " function=h"_zc, indirect.function.ordinal(), " fn-type="_zc)));
  ZC_EXPECT(dump.contains(" nargs=1 generic= witnessed= arg0-type="_zc));
}

ZC_TEST("HIR retains the value and statements of lexical scopes") {
  HirPipelineFixture fixture(
      "fn entry() -> i64 {"
      "  mut acc: i64 = 0;"
      "  let v = scope { let x: i64 = 3; x };"
      "  scope { let w: i64 = v; acc = w; };"
      "  return acc;"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.scopeExpressions().size() == 1);
  ZC_REQUIRE(module.scopeStatements().size() == 1);
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(block.statements.size() == 4);
  const auto& result = ZC_REQUIRE_NONNULL(module.locals(block.statements[1]));
  const auto& expression =
      ZC_REQUIRE_NONNULL(module.scopeExpressions(ZC_REQUIRE_NONNULL(result.initializer)));
  ZC_REQUIRE(expression.statements.size() == 1);
  const auto& binding = ZC_REQUIRE_NONNULL(module.locals(expression.statements[0]));
  const auto& value = ZC_REQUIRE_NONNULL(module.localReferences(expression.value));
  ZC_EXPECT(value.local == binding.local);
  ZC_EXPECT(expression.type == result.type);
  ZC_EXPECT(module.sourceFiles().contains(expression.sourceSpan));

  const auto& statement = ZC_REQUIRE_NONNULL(module.scopeStatements(block.statements[2]));
  ZC_REQUIRE(statement.statements.size() == 2);
  ZC_REQUIRE(module.locals(statement.statements[0]) != zc::none);
  ZC_REQUIRE(module.localWrites(statement.statements[1]) != zc::none);
  ZC_EXPECT(module.sourceFiles().contains(statement.sourceSpan));
  ZC_REQUIRE(module.returns(block.statements[3]) != zc::none);

  const auto dumped = module.dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  ZC_EXPECT(
      dump.contains(zc::str("scope-expression h"_zc, expression.node.ordinal(), " statement=h"_zc,
                            binding.node.ordinal(), " value=h"_zc, expression.value.ordinal())));
  ZC_EXPECT(dump.contains(zc::str("scope-statement h"_zc, statement.node.ordinal(),
                                  " statement=h"_zc, statement.statements[0].ordinal(),
                                  " statement=h"_zc, statement.statements[1].ordinal())));
}

ZC_TEST("HIR retains both indexed overwrites before an array read") {
  HirPipelineFixture fixture(
      "fn choose(flag: bool) -> i32 {"
      "  mut a: [i32; 3] = [3, 4, 5];"
      "  if (flag) { a[0] = 41; } else { a[0] = 5; }"
      "  return a[0];"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(block.statements.size() == 3);
  const auto& array = ZC_REQUIRE_NONNULL(module.locals(block.statements[0]));
  const auto& initializer =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(array.initializer)));
  ZC_REQUIRE(initializer.value.tag() == checker::signature::CanonicalConstValueTag::Array);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(initializer.value.elements()).size() == 3);

  const auto& branch = ZC_REQUIRE_NONNULL(module.ifStatements(block.statements[1]));
  const auto thenWriteId = onlyBlockStatement(module, branch.thenBlock);
  const auto elseWriteId = onlyBlockStatement(module, branch.elseBlock);
  const auto& thenWrite = ZC_REQUIRE_NONNULL(module.localWrites(thenWriteId));
  const auto& elseWrite = ZC_REQUIRE_NONNULL(module.localWrites(elseWriteId));
  for (const auto node : {thenWriteId, elseWriteId}) {
    const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(node));
    ZC_EXPECT(write.local == array.local);
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
    ZC_REQUIRE(module.expressions(write.index) != zc::none);
  }
  ZC_EXPECT(thenWrite.value != elseWrite.value);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(block.statements[2]));
  const auto& element = ZC_REQUIRE_NONNULL(module.localIndexProjections(returned.value));
  ZC_EXPECT(element.local == array.local);
  ZC_EXPECT(element.arrayType == array.type);
  ZC_REQUIRE(module.expressions(element.index) != zc::none);
  const auto dumped = module.dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  ZC_EXPECT(dump.contains(zc::str("local-index h"_zc, element.node.ordinal(), " l"_zc,
                                  array.local.ordinal(), " index=h"_zc, element.index.ordinal())));
  ZC_EXPECT(
      dump.contains(zc::str(" kind=overwrite index=h"_zc, thenWrite.index.ordinal(), "\n"_zc)));
  ZC_EXPECT(dump.contains(zc::str(
      "if-statement h"_zc, branch.node.ordinal(), " condition=h"_zc, branch.condition.ordinal(),
      " then=h"_zc, branch.thenBlock.ordinal(), " else=h"_zc, branch.elseBlock.ordinal())));
}

ZC_TEST("HIR preserves the typed field operand of a receiver call comparison") {
  HirPipelineFixture fixture(
      "struct Cell {"
      "  value: i32,"
      "  fn choose(this, flag: bool) -> i32 {"
      "    if (flag) { return 42; } else { return 0; }"
      "  }"
      "}"
      "fn entry() -> i32 {"
      "  let cell = Cell { value: 0 };"
      "  return cell.choose(5 > cell.value);"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& call = module.receiverCalls()[0];
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& arg = call.arguments[0];
  const auto& comparison =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(ZC_REQUIRE_NONNULL(arg.expression)));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Gt);
  ZC_EXPECT(comparison.type == arg.type);
  const auto& projection = ZC_REQUIRE_NONNULL(module.localFieldProjections(comparison.right));
  ZC_EXPECT(comparison.operandType == projection.type);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(comparison.left)).value, 5);
}

ZC_TEST("HIR attaches paired generic evidence to a concrete receiver call") {
  HirPipelineFixture fixture(
      "interface Echo { fn identity<T>(this, x: T) -> T; }"
      "struct Dog { count: i32 }"
      "impl Echo for Dog { fn identity<T>(this, x: T) -> T { return x; } }"
      "fn entry() -> i32 { let d = Dog { count: 7 }; return d.identity<i32>(3); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(call.interface == zc::none);
  ZC_EXPECT(call.substitution != zc::none);
  ZC_EXPECT(call.witnesses != zc::none);
}

ZC_TEST("HIR leaves generic evidence absent for a non-generic receiver call") {
  HirPipelineFixture fixture(
      "interface Count { fn get(this) -> i32; }"
      "struct Cell { value: i32 }"
      "impl Count for Cell { fn get(this) -> i32 { return this.value; } }"
      "fn entry() -> i32 { let c = Cell { value: 3 }; return c.get(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(call.interface == zc::none);
  ZC_EXPECT(call.substitution == zc::none);
  ZC_EXPECT(call.witnesses == zc::none);
}

ZC_TEST("HIR node table resolves a large mixed sequence in arbitrary order") {
  HirPipelineFixture fixture("fn answer() -> i32 { return 41; }"_zc);
  const auto& sourceSpan = fixture.hirModule().functions()[0].sourceSpan;
  constexpr uint32_t count = 65536;
  detail::HirNodeTable table;
  for (uint32_t i = 0; i < count; ++i) { table.allocateNode(); }
  // Write payloads in reverse order so ordinals and slice positions differ.
  for (uint32_t ordinal = count; ordinal > 0; --ordinal) {
    const auto node = ZC_REQUIRE_NONNULL(HirNodeId::fromOrdinal(ordinal));
    if (ordinal % 2 == 0) {
      table.add(HirBlockStatement{node, {}, sourceSpan});
    } else {
      table.add(HirReturnStatement{node, {}, {}, sourceSpan});
    }
  }
  const auto& clock = zc::systemPreciseMonotonicClock();
  const auto start = clock.now();
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t ordinal = (i * 2654435761u) % count + 1;
    const auto node = ZC_REQUIRE_NONNULL(HirNodeId::fromOrdinal(ordinal));
    const auto& entry = ZC_REQUIRE_NONNULL(table.entry(node));
    if (ordinal % 2 == 0) {
      ZC_REQUIRE(entry.kind == HirNodeKind::Block);
      ZC_REQUIRE(ZC_REQUIRE_NONNULL(table.blocks(node)).node == node);
      ZC_REQUIRE(table.returns(node) == zc::none);
    } else {
      ZC_REQUIRE(entry.kind == HirNodeKind::Return);
      ZC_REQUIRE(ZC_REQUIRE_NONNULL(table.returns(node)).node == node);
      ZC_REQUIRE(table.blocks(node) == zc::none);
    }
  }
  const auto elapsed = clock.now() - start;
  ZC_LOG(INFO, "HIR lookup duration", elapsed);
  ZC_EXPECT(elapsed < 500 * zc::MILLISECONDS, elapsed);
  ZC_EXPECT(table.entry(HirNodeId{}) == zc::none);
  ZC_EXPECT(table.entry(ZC_REQUIRE_NONNULL(HirNodeId::fromOrdinal(count + 1))) == zc::none);
}

ZC_TEST("HIR pipeline lowers one module-scope scalar let without AST identity") {
  HirPipelineFixture fixture("let value = 0;"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 1);
  ZC_REQUIRE(module.patterns().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& declaration = module.declarations()[0];
  const auto& pattern = module.patterns()[0];
  const auto& expression = module.expressions()[0];
  ZC_EXPECT(declaration.node.ordinal() == 1);
  ZC_EXPECT(pattern.node.ordinal() == 2);
  ZC_EXPECT(expression.node.ordinal() == 3);
  ZC_EXPECT(declaration.pattern == pattern.node);
  ZC_EXPECT(declaration.initializer == expression.node);
  ZC_EXPECT(declaration.definitionKind == identity::DefinitionKind::Static);
  ZC_REQUIRE(declaration.constantValue != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(declaration.constantValue).tag() ==
            checker::signature::CanonicalConstValueTag::Integer);
  ZC_EXPECT(declaration.sourceOrdinal == 0);
  ZC_EXPECT(expression.value.tag() == checker::signature::CanonicalConstValueTag::Integer);
  auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_IF_SOME(text, dump) { ZC_EXPECT(!text.contains("NodeId"_zc)); }
}

ZC_TEST("HIR pipeline retains module-scope values beside a named entry function") {
  HirPipelineFixture fixture(
      "let first = 1;\nconst second: i32 = 2;\nfn main() -> i32 { return 42; }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 2);
  ZC_REQUIRE(module.functions().size() == 1);
  bool sawStatic = false;
  bool sawConstant = false;
  for (const auto& declaration : module.declarations()) {
    sawStatic = sawStatic || declaration.definitionKind == identity::DefinitionKind::Static;
    sawConstant = sawConstant || declaration.definitionKind == identity::DefinitionKind::Constant;
  }
  ZC_EXPECT(sawStatic);
  ZC_EXPECT(sawConstant);
}

ZC_TEST("HIR pipeline retains the exact canonical scalar const value") {
  HirPipelineFixture fixture("const value = 42;"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& declaration = module.declarations()[0];
  ZC_EXPECT(declaration.definitionKind == identity::DefinitionKind::Constant);
  ZC_EXPECT(declaration.constantValue != zc::none);
  ZC_EXPECT(module.expressions()[0].value.tag() ==
            checker::signature::CanonicalConstValueTag::Integer);
}

ZC_TEST("HIR pipeline retains aggregate constants with ordinals and dependency closures") {
  HirPipelineFixture fixture(R"zom(
struct Pair { value: i32, flag: bool }
enum Color { Red }
const base: i32 = 1 + 2;
const pair: Pair = Pair { value: base, flag: true };
const empty: [i32; 0] = [];
const color: Color = Color::Red;
fn entry() -> i32 { return 0; }
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 4);
  bool sawBase = false;
  bool sawPair = false;
  bool sawEmpty = false;
  bool sawColor = false;
  for (const auto& declaration : module.declarations()) {
    ZC_REQUIRE(declaration.constantValue != zc::none);
    const auto tag = ZC_ASSERT_NONNULL(declaration.constantValue).tag();
    if (declaration.sourceOrdinal == 0) {
      ZC_EXPECT(tag == checker::signature::CanonicalConstValueTag::Integer);
      ZC_EXPECT(declaration.dependencies.size() == 0);
      sawBase = true;
    } else if (declaration.sourceOrdinal == 1) {
      ZC_EXPECT(tag == checker::signature::CanonicalConstValueTag::Object);
      ZC_REQUIRE(declaration.dependencies.size() == 1);
      sawPair = true;
    } else if (declaration.sourceOrdinal == 2) {
      ZC_EXPECT(tag == checker::signature::CanonicalConstValueTag::Array);
      ZC_EXPECT(declaration.dependencies.size() == 0);
      sawEmpty = true;
    } else if (declaration.sourceOrdinal == 3) {
      ZC_EXPECT(tag == checker::signature::CanonicalConstValueTag::Enum);
      ZC_EXPECT(declaration.dependencies.size() == 0);
      sawColor = true;
    }
  }
  ZC_EXPECT(sawBase);
  ZC_EXPECT(sawPair);
  ZC_EXPECT(sawEmpty);
  ZC_EXPECT(sawColor);
  identity::DefId baseDefinition;
  for (const auto& declaration : module.declarations()) {
    if (declaration.sourceOrdinal == 0) baseDefinition = declaration.definition;
  }
  for (const auto& declaration : module.declarations()) {
    if (declaration.sourceOrdinal == 1) {
      ZC_REQUIRE(declaration.dependencies.size() == 1);
      ZC_EXPECT(declaration.dependencies[0].definition == baseDefinition);
    }
  }
}

ZC_TEST("HIR pipeline retains zero-field struct and nested empty array constants") {
  HirPipelineFixture fixture(R"zom(
struct Empty {}
const emptyStruct: Empty = Empty {};
const nestedEmpty: [[u8; 0]; 0] = [];
fn entry() -> i32 { return 0; }
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 2);
  const auto& store = ZC_REQUIRE_NONNULL(fixture.compilerSession().getSemanticTypeStore());
  bool sawEmptyStruct = false;
  bool sawNestedEmpty = false;
  for (const auto& declaration : module.declarations()) {
    ZC_REQUIRE(declaration.constantValue != zc::none);
    const auto& constant = ZC_ASSERT_NONNULL(declaration.constantValue);
    ZC_EXPECT(declaration.dependencies.size() == 0);
    if (declaration.sourceOrdinal == 0) {
      ZC_EXPECT(constant.tag() == checker::signature::CanonicalConstValueTag::Object);
      const auto fields = constant.objectFields();
      ZC_REQUIRE(fields != zc::none);
      ZC_EXPECT(ZC_ASSERT_NONNULL(fields).size() == 0);
      sawEmptyStruct = true;
    } else if (declaration.sourceOrdinal == 1) {
      ZC_EXPECT(constant.tag() == checker::signature::CanonicalConstValueTag::Array);
      const auto elements = constant.elements();
      ZC_REQUIRE(elements != zc::none);
      ZC_EXPECT(ZC_ASSERT_NONNULL(elements).size() == 0);
      const auto outer = store.get(declaration.inferredType);
      ZC_REQUIRE(outer.is<type::SemanticTypeLookup>());
      const auto& outerData = outer.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(outerData.is<type::semantic::FixedArrayTypeData>());
      const auto& outerArray = outerData.get<type::semantic::FixedArrayTypeData>();
      ZC_EXPECT(outerArray.length == 0);
      const auto inner = store.get(outerArray.element);
      ZC_REQUIRE(inner.is<type::SemanticTypeLookup>());
      const auto& innerData = inner.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(innerData.is<type::semantic::FixedArrayTypeData>());
      const auto& innerArray = innerData.get<type::semantic::FixedArrayTypeData>();
      ZC_EXPECT(innerArray.length == 0);
      const auto element = store.get(innerArray.element);
      ZC_REQUIRE(element.is<type::SemanticTypeLookup>());
      const auto& elementData = element.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(elementData.is<type::semantic::PrimitiveTypeData>());
      ZC_EXPECT(elementData.get<type::semantic::PrimitiveTypeData>().kind ==
                type::semantic::PrimitiveKind::U8);
      sawNestedEmpty = true;
    }
  }
  ZC_EXPECT(sawEmptyStruct);
  ZC_EXPECT(sawNestedEmpty);
}

ZC_TEST("HIR value verifier rejects out-of-order source ordinals") {
  HirPipelineFixture fixture(R"zom(
const base: i32 = 1;
const derived: i32 = base + 2;
fn entry() -> i32 { return 0; }
)zom"_zc);
  detail::HirNodeBuilder builder;
  cloneHirValueDeclarations(fixture.hirModule(), builder);
  auto& records = test::HirCandidateTestAccess::declarations(builder);
  ZC_REQUIRE(records.size() == 2);
  const auto firstOrdinal = records[0].sourceOrdinal;
  records[0].sourceOrdinal = records[1].sourceOrdinal;
  records[1].sourceOrdinal = firstOrdinal;
  ZC_EXPECT(rejectsHirValueConstants(fixture, builder));
}

ZC_TEST("HIR value verifier rejects dependency digest mismatch") {
  HirPipelineFixture fixture(R"zom(
const base: i32 = 1;
const derived: i32 = base + 2;
fn entry() -> i32 { return 0; }
)zom"_zc);
  detail::HirNodeBuilder builder;
  cloneHirValueDeclarations(fixture.hirModule(), builder);
  auto& records = test::HirCandidateTestAccess::declarations(builder);
  size_t dependent = records.size();
  for (size_t index = 0; index < records.size(); ++index) {
    if (records[index].dependencies.size() != 0) dependent = index;
  }
  ZC_REQUIRE(dependent < records.size());
  const uint8_t wrongByte = 0x5a;
  auto wrongDigest = identity::sha256(zc::arrayPtr(&wrongByte, 1));
  ZC_REQUIRE(wrongDigest != zc::none);
  records[dependent].dependencies[0].digest = ZC_ASSERT_NONNULL(wrongDigest);
  ZC_EXPECT(rejectsHirValueConstants(fixture, builder));
}

ZC_TEST("HIR value verifier rejects dependency cycles") {
  HirPipelineFixture fixture(R"zom(
const base: i32 = 1;
const derived: i32 = base + 2;
fn entry() -> i32 { return 0; }
)zom"_zc);
  detail::HirNodeBuilder builder;
  cloneHirValueDeclarations(fixture.hirModule(), builder);
  auto& records = test::HirCandidateTestAccess::declarations(builder);
  size_t dependent = records.size();
  size_t base = records.size();
  for (size_t index = 0; index < records.size(); ++index) {
    if (records[index].dependencies.size() != 0) {
      dependent = index;
    } else {
      base = index;
    }
  }
  ZC_REQUIRE(dependent < records.size());
  ZC_REQUIRE(base < records.size());
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  auto clean = detail::verifyHirConstantDependencyCycles(
      records.asPtr(), ZC_ASSERT_NONNULL(authority), fixture.hirModule().module());
  ZC_EXPECT(clean == zc::none);
  const auto digest = records[dependent].dependencies[0].digest;
  records[base].dependencies.add(HirConstantDependency{records[dependent].definition, digest});
  auto cycle = detail::verifyHirConstantDependencyCycles(
      records.asPtr(), ZC_ASSERT_NONNULL(authority), fixture.hirModule().module());
  ZC_EXPECT(cycle != zc::none);
  ZC_EXPECT(rejectsHirValueConstants(fixture, builder));
}

ZC_TEST("HIR value verifier rejects missing dependencies") {
  HirPipelineFixture fixture(R"zom(
const base: i32 = 1;
const derived: i32 = base + 2;
fn entry() -> i32 { return 0; }
)zom"_zc);
  detail::HirNodeBuilder builder;
  cloneHirValueDeclarations(fixture.hirModule(), builder);
  auto& records = test::HirCandidateTestAccess::declarations(builder);
  size_t dependent = records.size();
  for (size_t index = 0; index < records.size(); ++index) {
    if (records[index].dependencies.size() != 0) dependent = index;
  }
  ZC_REQUIRE(dependent < records.size());
  records[dependent].dependencies.clear();
  ZC_EXPECT(rejectsHirValueConstants(fixture, builder));
}

ZC_TEST("HIR value verifier rejects non-value dependency definitions") {
  HirPipelineFixture fixture(R"zom(
const base: i32 = 1;
const derived: i32 = base + 2;
fn entry() -> i32 { return 0; }
)zom"_zc);
  detail::HirNodeBuilder builder;
  cloneHirValueDeclarations(fixture.hirModule(), builder);
  auto& records = test::HirCandidateTestAccess::declarations(builder);
  size_t dependent = records.size();
  for (size_t index = 0; index < records.size(); ++index) {
    if (records[index].dependencies.size() != 0) dependent = index;
  }
  ZC_REQUIRE(dependent < records.size());
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  identity::DefId externalInterface;
  for (const auto& visible : ZC_ASSERT_NONNULL(authority).modules()) {
    if (visible.module() == fixture.hirModule().module()) continue;
    for (const auto& candidate : visible.definitions().identities().definitions()) {
      if (candidate.record().kind() == identity::DefinitionKind::Interface) {
        externalInterface = candidate.handle();
        break;
      }
    }
    if (externalInterface != identity::DefId{}) break;
  }
  ZC_REQUIRE(externalInterface != identity::DefId{});
  ZC_EXPECT(!rejectsHirValueConstants(fixture, builder));
  records[dependent].dependencies[0].definition = externalInterface;
  ZC_EXPECT(rejectsHirValueConstants(fixture, builder));
}

ZC_TEST("HIR text dump renders the projected field of a local field write") {
  // A field write (`cell.a = 7`) pools a HirLocalWriteStatement carrying the
  // projected field definition. The text dump must render it after the write
  // kind so a field write is distinguishable from a whole-local write instead
  // of appearing as an unexplained local-write record.
  HirPipelineFixture fixture(
      "struct Cell { public mut a: i32, }\n"
      "fn entry() -> i32 { mut cell: Cell; cell.a = 7; return cell.a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.localWrites()[0].field != zc::none);
  auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_IF_SOME(text, dump) {
    ZC_EXPECT(text.contains("local-write h"_zc));
    ZC_EXPECT(text.contains(" kind=initialize field="_zc));
  }
}

ZC_TEST("HIR pipeline retains verified direct calls separately from literals") {
  HirPipelineFixture fixture(
      "fn helper() -> i32 { return 0; }\n"
      "fn entry() -> i32 { return helper(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& helper = module.functions()[0];
  const auto& entry = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(module.expressions()[0].node == module.returns()[0].value);
  ZC_EXPECT(call.node == module.returns()[1].value);
  ZC_EXPECT(call.callee == helper.definition);
  ZC_EXPECT(call.resultType == entry.resultType);
  auto repository = fixture.compilerSession().getBorrowEvidenceRepository();
  ZC_REQUIRE(repository != zc::none);
  ZC_IF_SOME(value, repository) {
    const auto capability = value.capability();
    const auto evidence = capability.lookup(module.borrowEvidenceLease());
    ZC_REQUIRE(evidence.isResolved());
    const auto summaries = evidence.evidence().localSummaries();
    ZC_REQUIRE(summaries.size() == 2);
    bool foundHelper = false;
    bool foundEntry = false;
    for (const auto& summary : summaries) {
      ZC_EXPECT(summary.directInputs.size() == 0);
      ZC_EXPECT(summary.returnRelation.tag() == checker::borrow::BorrowReturnRelationTag::None);
      if (summary.callable == helper.definition) foundHelper = true;
      if (summary.callable == entry.definition) foundEntry = true;
    }
    ZC_EXPECT(foundHelper);
    ZC_EXPECT(foundEntry);
  }
  auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_IF_SOME(text, dump) { ZC_EXPECT(text.contains("call h"_zc)); }
}

ZC_TEST("HIR pipeline retains verified scalar direct call arguments") {
  HirPipelineFixture fixture(
      "fn helper(value: i32) -> i32 { return value; }\n"
      "fn entry() -> i32 { return helper(7); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& helper = module.functions()[0];
  const auto& entry = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == helper.definition);
  ZC_EXPECT(call.resultType == entry.resultType);
  ZC_REQUIRE(call.arguments.size() == 1);
  ZC_EXPECT(call.arguments[0].type == helper.parameters[0].type);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[0].expression)))
          .value,
      7);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> caller;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == entry.definition) caller = function;
  }
  ZC_REQUIRE(caller != zc::none);
  ZC_IF_SOME(function, caller) {
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& terminator = function.blocks[0].terminator;
    ZC_REQUIRE(terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = terminator.callValue();
    ZC_REQUIRE(mirCall.arguments.size() == 1);
    ZC_EXPECT(mirCall.arguments[0].kind() == mir::MirOperandKind::Constant);
    ZC_EXPECT(mirCall.arguments[0].constantValue().type == call.arguments[0].type);
    ZC_EXPECT(mirCall.arguments[0].constantValue().value.tag() ==
              checker::signature::CanonicalConstValueTag::Integer);
  }
}

ZC_TEST("HIR pipeline lowers a two-argument direct call to two MIR operands") {
  // KR1.3 (RFC 0009 call-dispatch widening): a same-module direct call with two
  // arguments (a parameter reference and a scalar literal) lowers end-to-end to
  // a Built MIR Call terminator carrying two operands, one place-use and one
  // constant. This closes the admission-outruns-lowering gap recorded in the
  // lowerable-constructs inventory row 4.
  HirPipelineFixture fixture(
      "fn callee(a: i32, b: i32) -> i32 { return a; }\n"
      "fn caller(x: i32, y: i32) -> i32 { return callee(x, y); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& callee = module.functions()[0];
  const auto& caller = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == callee.definition);
  ZC_EXPECT(call.resultType == caller.resultType);
  ZC_REQUIRE(call.arguments.size() == 2);
  // Both arguments are parameter references (carry a parameter key, no value).
  ZC_EXPECT(call.arguments[0].type == callee.parameters[0].type);
  ZC_EXPECT(call.arguments[0].value == zc::none);
  ZC_REQUIRE(caller.parameters.size() == 2);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(
                module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)))
                .parameter == caller.parameters[0].key);
  ZC_EXPECT(call.arguments[1].type == callee.parameters[1].type);
  ZC_EXPECT(call.arguments[1].value == zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(
                module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[1].expression)))
                .parameter == caller.parameters[1].key);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> callerFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == caller.definition) callerFunction = function;
  }
  ZC_REQUIRE(callerFunction != zc::none);
  ZC_IF_SOME(function, callerFunction) {
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& terminator = function.blocks[0].terminator;
    ZC_REQUIRE(terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = terminator.callValue();
    ZC_REQUIRE(mirCall.arguments.size() == 2);
    // Each parameter argument lowers to a place-use (copy) of its parameter local.
    ZC_EXPECT(mirCall.arguments[0].kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(mirCall.arguments[0].place().local() == function.locals[0].id);
    ZC_EXPECT(mirCall.arguments[0].place().resultType() == call.arguments[0].type);
    ZC_EXPECT(mirCall.arguments[1].kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(mirCall.arguments[1].place().local() == function.locals[1].id);
    ZC_EXPECT(mirCall.arguments[1].place().resultType() == call.arguments[1].type);
  }
}

ZC_TEST("HIR pipeline lowers a direct call parameter argument to a place operand") {
  HirPipelineFixture fixture(
      "fn helper(value: i32) -> i32 { return value; }\n"
      "fn entry(input: i32) -> i32 { return helper(input); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& helper = module.functions()[0];
  const auto& entry = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == helper.definition);
  ZC_EXPECT(call.resultType == entry.resultType);
  ZC_REQUIRE(call.arguments.size() == 1);
  ZC_EXPECT(call.arguments[0].type == helper.parameters[0].type);
  // A parameter-reference argument carries a parameter key and no constant.
  ZC_EXPECT(call.arguments[0].value == zc::none);
  ZC_REQUIRE(entry.parameters.size() == 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(
                module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)))
                .parameter == entry.parameters[0].key);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> caller;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == entry.definition) caller = function;
  }
  ZC_REQUIRE(caller != zc::none);
  ZC_IF_SOME(function, caller) {
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& terminator = function.blocks[0].terminator;
    ZC_REQUIRE(terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = terminator.callValue();
    ZC_REQUIRE(mirCall.arguments.size() == 1);
    // The parameter argument lowers to a place-use (copy) of the leading
    // parameter local, not a constant operand.
    ZC_EXPECT(mirCall.arguments[0].kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(mirCall.arguments[0].place().local() == function.locals[0].id);
    ZC_EXPECT(mirCall.arguments[0].place().resultType() == call.arguments[0].type);
  }
}

ZC_TEST("HIR fingerprint discriminates direct call argument values") {
  HirPipelineFixture sevenFixture(
      "fn helper(value: i32) -> i32 { return value; }\n"
      "fn entry() -> i32 { return helper(7); }"_zc);
  HirPipelineFixture eightFixture(
      "fn helper(value: i32) -> i32 { return value; }\n"
      "fn entry() -> i32 { return helper(8); }"_zc);
  auto sevenDump = sevenFixture.hirModule().dump();
  auto eightDump = eightFixture.hirModule().dump();
  ZC_REQUIRE(sevenDump != zc::none);
  ZC_REQUIRE(eightDump != zc::none);
  // The two modules differ only in the call argument constant; the fingerprint
  // now encodes call arguments, so their canonical text must differ.
  ZC_IF_SOME(sevenText, sevenDump) {
    ZC_IF_SOME(eightText, eightDump) { ZC_EXPECT(sevenText != eightText); }
  }
}

ZC_TEST("HIR pipeline retains a direct-call local initializer") {
  HirPipelineFixture fixture(
      "fn helper() -> i32 { return 0; }\n"
      "fn entry() -> i32 { let value = helper(); return value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& helper = module.functions()[0];
  const auto& entry = module.functions()[1];
  const auto& local = module.locals()[0];
  const auto& reference = module.localReferences()[0];
  const auto& call = module.calls()[0];
  ZC_EXPECT(module.expressions()[0].node == module.returns()[0].value);
  ZC_EXPECT(call.node == local.initializer);
  ZC_EXPECT(call.node != module.returns()[1].value);
  ZC_EXPECT(call.callee == helper.definition);
  ZC_EXPECT(call.resultType == entry.resultType);
  ZC_EXPECT(local.local == reference.local);
  ZC_EXPECT(reference.node == module.returns()[1].value);
  ZC_EXPECT(reference.category == HirValueCategory::Place);
}

ZC_TEST("HIR pipeline preserves a returned function local without binder identity") {
  HirPipelineFixture fixture("fn entry() -> i32 { let value = 0; return value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  const auto& local = module.locals()[0];
  const auto& initializer = module.expressions()[0];
  const auto& reference = module.localReferences()[0];
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(initializer.node.ordinal() == 4);
  ZC_EXPECT(returned.node.ordinal() == 5);
  ZC_EXPECT(reference.node.ordinal() == 6);
  ZC_EXPECT(block.statements.size() == 2);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == returned.node);
  ZC_EXPECT(local.initializer == initializer.node);
  ZC_EXPECT(returned.value == reference.node);
  ZC_EXPECT(local.local == reference.local);
  ZC_EXPECT(local.type == function.resultType);
  ZC_EXPECT(reference.type == local.type);
  ZC_EXPECT(reference.category == HirValueCategory::Place);
  auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_IF_SOME(text, dump) {
    ZC_EXPECT(text.contains("local h3 l1"_zc));
    ZC_EXPECT(text.contains("local-ref h6 l1"_zc));
    ZC_EXPECT(!text.contains("OwnerLocalBinding"_zc));
  }
}

ZC_TEST("HIR pipeline lowers a parameter-initialized single local body") {
  HirPipelineFixture fixture("fn entry(a: i32) -> i32 { let value: i32 = a; return value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 0);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  const auto& local = module.locals()[0];
  const auto& initializer = module.parameterReferences()[0];
  const auto& reference = module.localReferences()[0];
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(initializer.node.ordinal() == 4);
  ZC_EXPECT(returned.node.ordinal() == 5);
  ZC_EXPECT(reference.node.ordinal() == 6);
  ZC_EXPECT(block.statements.size() == 2);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == returned.node);
  ZC_EXPECT(local.initializer == initializer.node);
  ZC_EXPECT(returned.value == reference.node);
  ZC_EXPECT(local.local == reference.local);
  ZC_EXPECT(local.type == function.resultType);
  ZC_EXPECT(initializer.type == local.type);
  ZC_EXPECT(reference.type == local.type);
  ZC_EXPECT(initializer.category == HirValueCategory::Place);
  ZC_EXPECT(reference.category == HirValueCategory::Place);
}

ZC_TEST("HIR pipeline lowers a three-binding sequential local body") {
  HirPipelineFixture fixture(
      "fn entry(a: i32) -> i32 { let x: i32 = a; let y: i32 = x; let z: i32 = 5; return z; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // Three bindings: x copies parameter a (one parameter reference), y copies
  // local x (one local reference), z is a literal (one scalar expression). The
  // return of z adds a second local reference.
  ZC_REQUIRE(module.locals().size() == 3);
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 2);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  // Fixed-id layout: F+0 function, F+1 block, then binding i at F+2+2i local and
  // F+3+2i initializer, then return at F+2+2N and its value at F+3+2N (N = 3).
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(block.statements.size() == 4);
  const auto& xLocal = module.locals()[0];
  const auto& yLocal = module.locals()[1];
  const auto& zLocal = module.locals()[2];
  ZC_EXPECT(xLocal.node.ordinal() == 3);
  ZC_EXPECT(yLocal.node.ordinal() == 5);
  ZC_EXPECT(zLocal.node.ordinal() == 7);
  ZC_EXPECT(xLocal.local.ordinal() == 1);
  ZC_EXPECT(yLocal.local.ordinal() == 2);
  ZC_EXPECT(zLocal.local.ordinal() == 3);
  ZC_EXPECT(block.statements[0] == xLocal.node);
  ZC_EXPECT(block.statements[1] == yLocal.node);
  ZC_EXPECT(block.statements[2] == zLocal.node);
  ZC_EXPECT(block.statements[3] == returned.node);
  ZC_EXPECT(returned.node.ordinal() == 9);
  ZC_EXPECT(returned.value.ordinal() == 10);
  // x's initializer is a parameter reference at node 4.
  const auto& parameterReference = module.parameterReferences()[0];
  ZC_EXPECT(parameterReference.node == xLocal.initializer);
  ZC_EXPECT(parameterReference.node.ordinal() == 4);
  ZC_EXPECT(parameterReference.category == HirValueCategory::Place);
  // y's initializer is a local reference to x (node 6); the return value is a
  // local reference to z (node 10).
  const auto& yInitializer = module.localReferences()[0];
  const auto& returnReference = module.localReferences()[1];
  ZC_EXPECT(yInitializer.node == yLocal.initializer);
  ZC_EXPECT(yInitializer.node.ordinal() == 6);
  ZC_EXPECT(yInitializer.local == xLocal.local);
  ZC_EXPECT(returnReference.node == returned.value);
  ZC_EXPECT(returnReference.node.ordinal() == 10);
  ZC_EXPECT(returnReference.local == zLocal.local);
  // z's initializer is the scalar literal at node 8.
  const auto& literal = module.expressions()[0];
  ZC_EXPECT(literal.node == zLocal.initializer);
  ZC_EXPECT(literal.node.ordinal() == 8);

  // The body lowers through the recursive sequential N-local arm: one
  // parameter local (a), three user locals (x, y, z), StorageLive plus an
  // Initialize Assign per binding in source order, then Return of z.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 4);
    const auto parameterA = mirFunction.locals[0].id;
    const auto localX = mirFunction.locals[1].id;
    const auto localY = mirFunction.locals[2].id;
    const auto localZ = mirFunction.locals[3].id;
    ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(mirFunction.locals[1].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(mirFunction.locals[2].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(mirFunction.locals[3].kind == mir::MirLocalKind::UserLocal);
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    ZC_REQUIRE(mirBlock.statements.size() == 6);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[0].storageLocal() == localX);
    const auto& xAssign = mirBlock.statements[1].assignmentValue();
    ZC_EXPECT(xAssign.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(xAssign.destination.local() == localX);
    ZC_REQUIRE(xAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(xAssign.value.useValue().operand.kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(xAssign.value.useValue().operand.place().local() == parameterA);
    ZC_EXPECT(mirBlock.statements[2].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[2].storageLocal() == localY);
    const auto& yAssign = mirBlock.statements[3].assignmentValue();
    ZC_EXPECT(yAssign.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(yAssign.destination.local() == localY);
    ZC_REQUIRE(yAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(yAssign.value.useValue().operand.kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(yAssign.value.useValue().operand.place().local() == localX);
    ZC_EXPECT(mirBlock.statements[4].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[4].storageLocal() == localZ);
    const auto& zAssign = mirBlock.statements[5].assignmentValue();
    ZC_EXPECT(zAssign.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(zAssign.destination.local() == localZ);
    ZC_REQUIRE(zAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(zAssign.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == localZ);
    }
  }
}

ZC_TEST("HIR pipeline lowers a sequential local body returning a parameter") {
  HirPipelineFixture fixture(
      "fn entry(a: i32) -> i32 { let x: i32 = 1; let y: i32 = x; return a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];

  // The recursive sequential arm returns the parameter place after two user
  // locals: parameter a at localId(1), x at localId(2), y at localId(3), the
  // literal and earlier-local initializers keep the same per-binding pairs.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 3);
    const auto parameterA = mirFunction.locals[0].id;
    const auto localX = mirFunction.locals[1].id;
    const auto localY = mirFunction.locals[2].id;
    ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    ZC_REQUIRE(mirBlock.statements.size() == 4);
    ZC_EXPECT(mirBlock.statements[0].storageLocal() == localX);
    const auto& xAssign = mirBlock.statements[1].assignmentValue();
    ZC_REQUIRE(xAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(xAssign.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    ZC_EXPECT(mirBlock.statements[2].storageLocal() == localY);
    const auto& yAssign = mirBlock.statements[3].assignmentValue();
    ZC_REQUIRE(yAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(yAssign.value.useValue().operand.kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(yAssign.value.useValue().operand.place().local() == localX);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.kind() == mir::MirOperandKind::Copy);
      ZC_EXPECT(returnValue.place().local() == parameterA);
    }
  }
}

ZC_TEST("HIR pipeline lowers a binary-initializer sequential local body") {
  HirPipelineFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { let x: i32 = a + b; let y: i32 = x * b; return y; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // Two binding locals, each with a primitive-binary initializer. The binary
  // operations are x = a + b (two parameter operands) and y = x * b (an
  // earlier-local operand plus a parameter operand); the return of y is a local
  // reference.
  ZC_REQUIRE(module.locals().size() == 2);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 2);
  // Operand references: a, b (for x), b (for y) => three parameter references;
  // x (for y's left operand) and the return of y => two local references.
  ZC_REQUIRE(module.parameterReferences().size() == 3);
  ZC_REQUIRE(module.localReferences().size() == 2);
  ZC_REQUIRE(module.expressions().size() == 0);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  // Variable-width fixed-id layout (each binary binding is width 4): F+0
  // function, F+1 block; binding0 x: local=3, init=4, leftOp=5, rightOp=6;
  // binding1 y: local=7, init=8, leftOp=9, rightOp=10; return=11, value=12.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_REQUIRE(block.statements.size() == 3);
  const auto& xLocal = module.locals()[0];
  const auto& yLocal = module.locals()[1];
  ZC_EXPECT(xLocal.node.ordinal() == 3);
  ZC_EXPECT(yLocal.node.ordinal() == 7);
  ZC_EXPECT(xLocal.local.ordinal() == 1);
  ZC_EXPECT(yLocal.local.ordinal() == 2);
  ZC_EXPECT(block.statements[0] == xLocal.node);
  ZC_EXPECT(block.statements[1] == yLocal.node);
  ZC_EXPECT(block.statements[2] == returned.node);
  ZC_EXPECT(returned.node.ordinal() == 11);
  ZC_EXPECT(returned.value.ordinal() == 12);
  // Each binary op node coincides with its binding initializer node and its
  // result type is the operand type (i32, never bool).
  zc::Maybe<const HirPrimitiveBinaryExpression&> add;
  zc::Maybe<const HirPrimitiveBinaryExpression&> mul;
  for (const auto& operation : module.primitiveBinaryOperations()) {
    if (operation.operation == checker::PrimitiveOperation::Add) add = operation;
    if (operation.operation == checker::PrimitiveOperation::Mul) mul = operation;
  }
  ZC_REQUIRE(add != zc::none);
  ZC_REQUIRE(mul != zc::none);
  ZC_IF_SOME(addValue, add) {
    ZC_EXPECT(addValue.node == xLocal.initializer);
    ZC_EXPECT(addValue.type == function.resultType);
    ZC_EXPECT(addValue.type == addValue.operandType);
    ZC_EXPECT(addValue.left.ordinal() == 5);
    ZC_EXPECT(addValue.right.ordinal() == 6);
  }
  ZC_IF_SOME(mulValue, mul) {
    ZC_EXPECT(mulValue.node == yLocal.initializer);
    ZC_EXPECT(mulValue.type == mulValue.operandType);
    ZC_EXPECT(mulValue.left.ordinal() == 9);
    ZC_EXPECT(mulValue.right.ordinal() == 10);
  }
  // y's left operand (node 9) is a local reference to x; the return value (node
  // 12) is a local reference to y.
  zc::Maybe<const HirLocalReferenceExpression&> mulLeft;
  zc::Maybe<const HirLocalReferenceExpression&> returnReference;
  for (const auto& reference : module.localReferences()) {
    if (reference.node.ordinal() == 9) mulLeft = reference;
    if (reference.node == returned.value) returnReference = reference;
  }
  ZC_REQUIRE(mulLeft != zc::none);
  ZC_REQUIRE(returnReference != zc::none);
  ZC_IF_SOME(reference, mulLeft) { ZC_EXPECT(reference.local == xLocal.local); }
  ZC_IF_SOME(reference, returnReference) { ZC_EXPECT(reference.local == yLocal.local); }

  // The body lowers to a single block: for each binding StorageLive + Assign of
  // an Arithmetic rvalue, then Return of y.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    // Two parameters (locals 0,1) plus two user locals (locals 2,3).
    ZC_REQUIRE(mirFunction.locals.size() == 4);
    const auto parameterA = mirFunction.locals[0].id;
    const auto parameterB = mirFunction.locals[1].id;
    const auto localX = mirFunction.locals[2].id;
    const auto localY = mirFunction.locals[3].id;
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    // StorageLive + Assign per binding => four statements.
    ZC_REQUIRE(mirBlock.statements.size() == 4);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[1].kind() == mir::MirStatementKind::Assign);
    ZC_EXPECT(mirBlock.statements[2].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[3].kind() == mir::MirStatementKind::Assign);
    const auto& xAssign = mirBlock.statements[1].assignmentValue();
    const auto& yAssign = mirBlock.statements[3].assignmentValue();
    // x = a + b: Arithmetic Add of the two parameter locals into user local x.
    ZC_REQUIRE(xAssign.value.kind() == mir::MirRvalueKind::Arithmetic);
    ZC_EXPECT(xAssign.value.arithmeticValue().op == mir::MirArithmeticOperator::Add);
    ZC_EXPECT(xAssign.destination.local() == localX);
    ZC_EXPECT(xAssign.value.arithmeticValue().left.place().local() == parameterA);
    ZC_EXPECT(xAssign.value.arithmeticValue().right.place().local() == parameterB);
    // y = x * b: Arithmetic Mul of user local x and parameter b into y.
    ZC_REQUIRE(yAssign.value.kind() == mir::MirRvalueKind::Arithmetic);
    ZC_EXPECT(yAssign.value.arithmeticValue().op == mir::MirArithmeticOperator::Mul);
    ZC_EXPECT(yAssign.destination.local() == localY);
    ZC_EXPECT(yAssign.value.arithmeticValue().left.place().local() == localX);
    ZC_EXPECT(yAssign.value.arithmeticValue().right.place().local() == parameterB);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == localY);
    }
  }
}

ZC_TEST("HIR pipeline lowers a single binary-initializer local body") {
  // A single `let` whose initializer is a primitive comparison routes through the
  // sequential binary rail (N=1): the bool result local is returned directly.
  HirPipelineFixture fixture("fn f(a: i32, b: i32) -> bool { let x: bool = a == b; return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // One binding local with a primitive-binary initializer.
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  // The comparison's two operands are the parameters a and b; the return of x is
  // a single local reference.
  ZC_REQUIRE(module.parameterReferences().size() == 2);
  ZC_REQUIRE(module.localReferences().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 0);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  // Fixed-id layout for one binary binding (width 4): F+0 function, F+1 block;
  // local=3, init(binary)=4, leftOp=5, rightOp=6; return=7, value=8.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_REQUIRE(block.statements.size() == 2);
  const auto& xLocal = module.locals()[0];
  ZC_EXPECT(xLocal.node.ordinal() == 3);
  ZC_EXPECT(xLocal.local.ordinal() == 1);
  ZC_EXPECT(block.statements[0] == xLocal.node);
  ZC_EXPECT(block.statements[1] == returned.node);
  ZC_EXPECT(returned.node.ordinal() == 7);
  ZC_EXPECT(returned.value.ordinal() == 8);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& comparison = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Eq);
  ZC_EXPECT(comparison.node == xLocal.initializer);
  // The comparison result type is bool (the local type), distinct from the i32
  // operand type.
  ZC_EXPECT(comparison.type == function.resultType);
  ZC_EXPECT(comparison.type != comparison.operandType);
  ZC_EXPECT(comparison.left.ordinal() == 5);
  ZC_EXPECT(comparison.right.ordinal() == 6);
  zc::Maybe<const HirLocalReferenceExpression&> returnReference;
  for (const auto& reference : module.localReferences()) {
    if (reference.node == returned.value) returnReference = reference;
  }
  ZC_REQUIRE(returnReference != zc::none);
  ZC_IF_SOME(reference, returnReference) { ZC_EXPECT(reference.local == xLocal.local); }

  // The body lowers to a single block: StorageLive + Assign of a Comparison
  // rvalue, then Return of x.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    // Two parameters (locals 0,1) plus one bool user local (local 2).
    ZC_REQUIRE(mirFunction.locals.size() == 3);
    const auto parameterA = mirFunction.locals[0].id;
    const auto parameterB = mirFunction.locals[1].id;
    const auto localX = mirFunction.locals[2].id;
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    // StorageLive + Assign for the single binding.
    ZC_REQUIRE(mirBlock.statements.size() == 2);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[1].kind() == mir::MirStatementKind::Assign);
    const auto& xAssign = mirBlock.statements[1].assignmentValue();
    // x = a == b: Comparison Eq of the two parameter locals into bool local x.
    ZC_REQUIRE(xAssign.value.kind() == mir::MirRvalueKind::Comparison);
    ZC_EXPECT(xAssign.value.comparisonValue().op == mir::MirComparisonOperator::Eq);
    ZC_EXPECT(xAssign.destination.local() == localX);
    ZC_EXPECT(xAssign.value.comparisonValue().left.place().local() == parameterA);
    ZC_EXPECT(xAssign.value.comparisonValue().right.place().local() == parameterB);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == localX);
    }
  }
}

ZC_TEST("HIR pipeline lowers a nested-operand binary sequential local body") {
  HirPipelineFixture fixture(
      "fn f(a: i32, b: i32, c: i32) -> i32 { let z: i32 = a + b * c; let w: i32 = z; return w; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 2);
  // Two primitive binary operations: the outer `a + (b*c)` and the nested `b*c`.
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 2);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  // Variable-width fixed-id layout: F+0 function, F+1 block; binding0 z is a
  // binary with one nested operand => width 6: local=3, init=4, leftOp=5,
  // rightOp=6, nestedLeafLeft=7, nestedLeafRight=8; binding1 w is width 2:
  // local=9, init=10; return=11, value=12.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_REQUIRE(block.statements.size() == 3);
  const auto& zLocal = module.locals()[0];
  const auto& wLocal = module.locals()[1];
  ZC_EXPECT(zLocal.node.ordinal() == 3);
  ZC_EXPECT(wLocal.node.ordinal() == 9);
  ZC_EXPECT(returned.node.ordinal() == 11);
  ZC_EXPECT(returned.value.ordinal() == 12);
  // The outer Add's initializer node is z's init (node 4); its right operand is
  // the nested Mul node (node 6), whose leaves are nodes 7 and 8.
  zc::Maybe<const HirPrimitiveBinaryExpression&> add;
  zc::Maybe<const HirPrimitiveBinaryExpression&> mul;
  for (const auto& operation : module.primitiveBinaryOperations()) {
    if (operation.operation == checker::PrimitiveOperation::Add) add = operation;
    if (operation.operation == checker::PrimitiveOperation::Mul) mul = operation;
  }
  ZC_REQUIRE(add != zc::none);
  ZC_REQUIRE(mul != zc::none);
  ZC_IF_SOME(addValue, add) {
    ZC_EXPECT(addValue.node == zLocal.initializer);
    ZC_EXPECT(addValue.type == addValue.operandType);
    ZC_EXPECT(addValue.left.ordinal() == 5);
    ZC_EXPECT(addValue.right.ordinal() == 6);
  }
  ZC_IF_SOME(mulValue, mul) {
    ZC_EXPECT(mulValue.node.ordinal() == 6);
    ZC_EXPECT(mulValue.type == mulValue.operandType);
    ZC_EXPECT(mulValue.left.ordinal() == 7);
    ZC_EXPECT(mulValue.right.ordinal() == 8);
  }

  // The nested operand lowers to a synthesized Temporary local holding b*c, then
  // the outer local z = a + temp; a copy of z for w; and return w.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 6);
    const auto parameterA = mirFunction.locals[0].id;
    const auto parameterB = mirFunction.locals[1].id;
    const auto parameterC = mirFunction.locals[2].id;
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    zc::Maybe<const mir::MirAssignmentStatement&> multiply;
    zc::Maybe<const mir::MirAssignmentStatement&> addition;
    zc::Maybe<const mir::MirAssignmentStatement&> copy;
    for (const auto& statement : mirBlock.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() == mir::MirRvalueKind::Use) {
        ZC_EXPECT(copy == zc::none);
        copy = assignment;
      } else {
        ZC_REQUIRE(assignment.value.kind() == mir::MirRvalueKind::Arithmetic);
        switch (assignment.value.arithmeticValue().op) {
          case mir::MirArithmeticOperator::Mul:
            ZC_EXPECT(multiply == zc::none && addition == zc::none);
            multiply = assignment;
            break;
          case mir::MirArithmeticOperator::Add:
            ZC_EXPECT(multiply != zc::none && addition == zc::none);
            addition = assignment;
            break;
          default:
            ZC_FAIL_REQUIRE("unexpected nested binary operation");
        }
      }
    }
    const auto& inner = ZC_REQUIRE_NONNULL(multiply);
    const auto& outer = ZC_REQUIRE_NONNULL(addition);
    const auto& copied = ZC_REQUIRE_NONNULL(copy);
    const auto& innerValue = inner.value.arithmeticValue();
    const auto& outerValue = outer.value.arithmeticValue();
    ZC_REQUIRE(innerValue.left.kind() == mir::MirOperandKind::Copy);
    ZC_REQUIRE(innerValue.right.kind() == mir::MirOperandKind::Copy);
    ZC_REQUIRE(outerValue.left.kind() == mir::MirOperandKind::Copy);
    ZC_REQUIRE(outerValue.right.kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(innerValue.left.place().local() == parameterB);
    ZC_EXPECT(innerValue.right.place().local() == parameterC);
    ZC_EXPECT(outerValue.left.place().local() == parameterA);
    ZC_EXPECT(outerValue.right.place().local() == inner.destination.local());
    ZC_REQUIRE(copied.value.useValue().operand.kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(copied.value.useValue().operand.place().local() == outer.destination.local());
    ZC_EXPECT(mirFunction.locals[inner.destination.local().ordinal() - 1].kind ==
              mir::MirLocalKind::Temporary);
    for (const auto id : {outer.destination.local(), copied.destination.local()}) {
      ZC_EXPECT(mirFunction.locals[id.ordinal() - 1].kind == mir::MirLocalKind::UserLocal);
    }
    checkReturnedPlace(mirBlock, copied.destination);
  }
}

ZC_TEST("HIR pipeline lowers a parameter-reference mutable local write") {
  HirPipelineFixture fixture("fn f(a: i32) -> i32 { mut x: i32 = 0; x = a; return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  // The initializer `0` is one scalar literal; the write value `a` is a
  // parameter reference (not a literal); the return of x is one local reference.
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  const auto& initializer = module.expressions()[0];
  const auto& writeParameter = module.parameterReferences()[0];
  const auto& returnReference = module.localReferences()[0];
  // Fixed-id layout: F+0 function, F+1 block, F+2 local, F+3 initializer,
  // F+4 write, F+5 write value, F+6 return, F+7 return value.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(initializer.node.ordinal() == 4);
  ZC_EXPECT(write.node.ordinal() == 5);
  ZC_EXPECT(writeParameter.node.ordinal() == 6);
  ZC_EXPECT(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == write.node);
  ZC_EXPECT(local.initializer == initializer.node);
  // The write value node id is the parameter reference, not a literal.
  ZC_EXPECT(write.value == writeParameter.node);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(writeParameter.type == local.type);
  ZC_EXPECT(writeParameter.category == HirValueCategory::Place);
  ZC_EXPECT(returnReference.local == local.local);

  // Built MIR: the parameter is localId(1), the user local localId(2); the write
  // lowers to a place-use of the parameter local into the user local.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 2);
    ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(mirFunction.locals[1].kind == mir::MirLocalKind::UserLocal);
    const auto parameter = mirFunction.locals[0].id;
    const auto userLocal = mirFunction.locals[1].id;
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    // StorageLive(x), Assign(x = 0, Initialize), Assign(x = param, Overwrite).
    ZC_REQUIRE(mirBlock.statements.size() == 3);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[0].storageLocal() == userLocal);
    const auto& initAssign = mirBlock.statements[1].assignmentValue();
    ZC_EXPECT(initAssign.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(initAssign.destination.local() == userLocal);
    ZC_EXPECT(initAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(initAssign.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    const auto& overwriteAssign = mirBlock.statements[2].assignmentValue();
    ZC_EXPECT(overwriteAssign.initialization == mir::MirInitializationKind::Overwrite);
    ZC_EXPECT(overwriteAssign.destination.local() == userLocal);
    ZC_EXPECT(overwriteAssign.value.kind() == mir::MirRvalueKind::Use);
    // The overwrite value is a place-use of the parameter local (no projections).
    ZC_EXPECT(overwriteAssign.value.useValue().operand.kind() != mir::MirOperandKind::Constant);
    ZC_EXPECT(overwriteAssign.value.useValue().operand.place().local() == parameter);
    ZC_EXPECT(overwriteAssign.value.useValue().operand.place().projections().size() == 0);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == userLocal);
    }
  }
}

ZC_TEST("HIR pipeline lowers a scalar-literal mutable local write unchanged") {
  // Regression guard: an all-scalar-literal mut-local write keeps its exact
  // node-id layout and MIR shape after the reference-write value discriminator
  // was introduced. This body has no parameter and both write values are
  // literals, so no parameter reference is materialized.
  HirPipelineFixture fixture("fn g() -> i32 { mut x: i32 = 0; x = 1; return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  // Two literals: the initializer `0` and the write value `1`. No parameter ref.
  ZC_REQUIRE(module.expressions().size() == 2);
  ZC_REQUIRE(module.parameterReferences().size() == 0);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(write.node.ordinal() == 5);
  ZC_EXPECT(write.value.ordinal() == 6);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  // The write value node is a scalar literal expression (unchanged behavior).
  bool writeValueIsLiteral = false;
  for (const auto& expression : module.expressions()) {
    if (expression.node == write.value) writeValueIsLiteral = true;
  }
  ZC_EXPECT(writeValueIsLiteral);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    // No parameter: the single user local is localId(1), exactly as before.
    ZC_REQUIRE(mirFunction.locals.size() == 1);
    ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::UserLocal);
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    ZC_REQUIRE(mirBlock.statements.size() == 3);
    const auto& overwriteAssign = mirBlock.statements[2].assignmentValue();
    ZC_EXPECT(overwriteAssign.initialization == mir::MirInitializationKind::Overwrite);
    // The literal write value stays a constant operand (unchanged behavior).
    ZC_EXPECT(overwriteAssign.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
  }
}

ZC_TEST("HIR conditional writes initialize the same local on each path") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 { let v: i32; if (1 < 2) { v = 41; } else { v = 7; } return v; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  const auto& root = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(root.statements.size() == 3);
  const auto& binding = ZC_REQUIRE_NONNULL(module.locals(root.statements[0]));
  const auto& branch = ZC_REQUIRE_NONNULL(module.ifStatements(root.statements[1]));
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  for (const auto arm : {branch.thenBlock, branch.elseBlock}) {
    const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(onlyBlockStatement(module, arm)));
    ZC_EXPECT(write.local == binding.local);
    ZC_EXPECT(write.kind == HirLocalWriteKind::Initialize);
  }
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(root.statements[2]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == binding.local);
  const auto& lowered =
      fixture.compilerSession().getOwnershipCheckedMirModules()[0].builtMir().functions()[0];
  size_t initializationCount = 0;
  for (const auto& block : lowered.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.local() == lowered.locals[0].id) {
        ZC_EXPECT(assignment.initialization == mir::MirInitializationKind::Initialize);
        ++initializationCount;
      }
    }
  }
  ZC_EXPECT(initializationCount == 2);
}

ZC_TEST("HIR let late init arm lowers one Initialize at exact node strides") {
  HirPipelineFixture fixture("fn entry() -> i32 { let v: i32; v = 41; return v; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 0);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  const auto& literal = module.expressions()[0];
  const auto& returnReference = module.localReferences()[0];
  // Fixed-id layout (no initializer leaf): F+0 function, F+1 block, F+2 local,
  // F+3 write, F+4 write value, F+5 return, F+6 return value.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(local.initializer == zc::none);
  ZC_EXPECT(write.node.ordinal() == 4);
  ZC_EXPECT(write.value.ordinal() == 5);
  ZC_EXPECT(module.returns()[0].node.ordinal() == 6);
  ZC_EXPECT(returnReference.node.ordinal() == 7);
  ZC_EXPECT(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == write.node);
  ZC_EXPECT(block.statements[2] == module.returns()[0].node);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Initialize);
  ZC_EXPECT(write.field == zc::none);
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(write.value == literal.node);
  ZC_EXPECT(returnReference.local == local.local);

  // Built MIR: one user local, one block of StorageLive and one Initialize
  // Assign of the constant, then a Return copy of the user local.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 1);
    ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::UserLocal);
    const auto userLocal = mirFunction.locals[0].id;
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    ZC_REQUIRE(mirBlock.statements.size() == 2);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[0].storageLocal() == userLocal);
    const auto& initAssign = mirBlock.statements[1].assignmentValue();
    ZC_EXPECT(initAssign.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(initAssign.destination.local() == userLocal);
    ZC_EXPECT(initAssign.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == userLocal);
    }
  }
}

ZC_TEST("HIR pipeline lowers a binary mutable local write") {
  HirPipelineFixture fixture(
      "fn f(a: i32, b: i32) -> i32 { mut x: i32 = 0; x = a + b; return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.blocks().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  // The initializer `0` is one scalar literal; the write value `a + b` is a
  // primitive binary (its two operands are parameter references); the return of
  // x is one local reference.
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 2);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  const auto& initializer = module.expressions()[0];
  const auto& writeBinary = module.primitiveBinaryOperations()[0];
  // Fixed-id layout (F=1): function 1, block 2, local 3, initializer 4, write 5,
  // write value (the binary node) 6, return 7, return value 8; the binary's two
  // operands are trailing ids 9 (left) and 10 (right).
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(initializer.node.ordinal() == 4);
  ZC_EXPECT(write.node.ordinal() == 5);
  ZC_EXPECT(writeBinary.node.ordinal() == 6);
  ZC_EXPECT(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == write.node);
  ZC_EXPECT(local.initializer == initializer.node);
  // The write value node id is the primitive binary, not a literal or a bare
  // parameter reference.
  ZC_EXPECT(write.value == writeBinary.node);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(writeBinary.type == local.type);
  ZC_EXPECT(writeBinary.operandType == local.type);
  ZC_EXPECT(writeBinary.category == HirValueCategory::Value);
  ZC_EXPECT(writeBinary.operation == checker::PrimitiveOperation::Add);
  // Both operands are parameter references at the trailing node ids.
  bool sawLeft = false;
  bool sawRight = false;
  for (const auto& reference : module.parameterReferences()) {
    if (reference.node == writeBinary.left) sawLeft = reference.type == local.type;
    if (reference.node == writeBinary.right) sawRight = reference.type == local.type;
  }
  ZC_EXPECT(sawLeft);
  ZC_EXPECT(sawRight);

  // Built MIR: parameters are localId(1) and localId(2), the user local
  // localId(3); the write lowers to an Arithmetic Add of the two parameter
  // place-uses into the user local.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 3);
    ZC_EXPECT(mirFunction.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(mirFunction.locals[1].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(mirFunction.locals[2].kind == mir::MirLocalKind::UserLocal);
    const auto parameterA = mirFunction.locals[0].id;
    const auto parameterB = mirFunction.locals[1].id;
    const auto userLocal = mirFunction.locals[2].id;
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    // StorageLive(x), Assign(x = 0, Initialize), Assign(x = a + b, Overwrite).
    ZC_REQUIRE(mirBlock.statements.size() == 3);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirBlock.statements[0].storageLocal() == userLocal);
    const auto& initAssign = mirBlock.statements[1].assignmentValue();
    ZC_EXPECT(initAssign.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(initAssign.destination.local() == userLocal);
    ZC_EXPECT(initAssign.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(initAssign.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    const auto& overwriteAssign = mirBlock.statements[2].assignmentValue();
    ZC_EXPECT(overwriteAssign.initialization == mir::MirInitializationKind::Overwrite);
    ZC_EXPECT(overwriteAssign.destination.local() == userLocal);
    // The overwrite value is an Arithmetic Add of the two parameter place-uses.
    ZC_REQUIRE(overwriteAssign.value.kind() == mir::MirRvalueKind::Arithmetic);
    ZC_EXPECT(overwriteAssign.value.arithmeticValue().op == mir::MirArithmeticOperator::Add);
    ZC_EXPECT(overwriteAssign.value.arithmeticValue().left.place().local() == parameterA);
    ZC_EXPECT(overwriteAssign.value.arithmeticValue().right.place().local() == parameterB);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == userLocal);
    }
  }
}

ZC_TEST("HIR pipeline lowers a return-position prefix increment") {
  HirPipelineFixture fixture("fn g() -> i32 { mut x = 41; return ++x; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& returned = module.returns()[0];
  const auto& sequence = ZC_REQUIRE_NONNULL(module.scopeExpressions(returned.value));
  ZC_REQUIRE(sequence.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(sequence.statements[0]));
  const auto& value = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
  const auto& result = ZC_REQUIRE_NONNULL(module.localReferences(sequence.value));
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == module.locals()[0].local);
  ZC_EXPECT(result.local == write.local);
  ZC_EXPECT(value.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(value.isIncrementDesugar);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(value.right)).value, 1);
}

ZC_TEST("HIR pipeline lowers a let-binding prefix increment") {
  HirPipelineFixture fixture("fn g() -> i32 { mut x = 41; let y = ++x; return y; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.locals().size() == 2);
  const auto& target = module.locals()[1];
  const auto& sequence =
      ZC_REQUIRE_NONNULL(module.scopeExpressions(ZC_REQUIRE_NONNULL(target.initializer)));
  const auto& returned = module.returns()[0];
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == target.local);
  ZC_REQUIRE(sequence.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(sequence.statements[0]));
  const auto& value = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
  const auto& result = ZC_REQUIRE_NONNULL(module.localReferences(sequence.value));
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == module.locals()[0].local);
  ZC_EXPECT(result.local == write.local);
  ZC_EXPECT(value.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(value.isIncrementDesugar);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(value.right)).value, 1);
}

ZC_TEST("HIR pipeline lowers a binary mutable local write with a literal operand") {
  // A binary write with one literal operand `x = a + 1`: the left operand is a
  // parameter reference and the right operand is a scalar literal, so the write
  // materializes one parameter reference and one extra literal expression.
  HirPipelineFixture fixture("fn f(a: i32) -> i32 { mut x: i32 = 0; x = a + 1; return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  // Two literals: the initializer `0` and the operand `1`; one parameter
  // reference for the operand `a`.
  ZC_REQUIRE(module.expressions().size() == 2);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  const auto& function = module.functions()[0];
  const auto& writeBinary = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(writeBinary.operation == checker::PrimitiveOperation::Add);
  bool leftIsParameter = false;
  for (const auto& reference : module.parameterReferences()) {
    if (reference.node == writeBinary.left) leftIsParameter = true;
  }
  bool rightIsLiteral = false;
  for (const auto& expression : module.expressions()) {
    if (expression.node == writeBinary.right) rightIsLiteral = true;
  }
  ZC_EXPECT(leftIsParameter);
  ZC_EXPECT(rightIsLiteral);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.locals.size() == 2);
    const auto parameterA = mirFunction.locals[0].id;
    const auto& mirBlock = mirFunction.blocks[0];
    ZC_REQUIRE(mirBlock.statements.size() == 3);
    const auto& overwriteAssign = mirBlock.statements[2].assignmentValue();
    ZC_REQUIRE(overwriteAssign.value.kind() == mir::MirRvalueKind::Arithmetic);
    // Left is a copy place-use of parameter a; right is a scalar-literal constant.
    ZC_EXPECT(overwriteAssign.value.arithmeticValue().left.place().local() == parameterA);
    ZC_EXPECT(overwriteAssign.value.arithmeticValue().right.kind() ==
              mir::MirOperandKind::Constant);
  }
}

ZC_TEST("HIR pipeline lowers a local nominal aggregate field projection") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localFieldProjections().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& function = module.functions()[0];
  const auto& local = module.locals()[0];
  const auto& aggregate = module.aggregates()[0];
  const auto& projection = module.localFieldProjections()[0];
  const auto& returned = module.returns()[0];
  ZC_EXPECT(local.initializer == aggregate.node);
  ZC_EXPECT(projection.local == local.local);
  ZC_EXPECT(projection.receiverType == local.type);
  ZC_EXPECT(projection.type == function.resultType);
  ZC_EXPECT(projection.category == HirValueCategory::Place);
  ZC_EXPECT(returned.value == projection.node);
  ZC_EXPECT(aggregate.category == HirValueCategory::Value);
  ZC_REQUIRE(aggregate.evaluatedElements.size() == 1);
  ZC_EXPECT(aggregate.evaluatedElements[0].type == function.resultType);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.expressions(aggregate.evaluatedElements[0].expression))
                .value.tag() == checker::signature::CanonicalConstValueTag::Integer);

  const auto ownershipInputs = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(ownershipInputs.size() == 1);
  const auto& inputs = ownershipInputs[0].facts();
  const auto& movePaths = inputs.movePaths();
  ZC_REQUIRE(movePaths.functions().size() == 1);
  const auto& paths = movePaths.functions()[0].facts;
  ZC_REQUIRE(paths.size() == 2);
  zc::Maybe<const ownership::facts::MovePathFact&> root;
  zc::Maybe<const ownership::facts::MovePathFact&> field;
  for (const auto& path : paths) {
    if (path.key.place.projections().size() == 0) root = path;
    if (path.key.place.projections().size() == 1) field = path;
  }
  ZC_REQUIRE(root != zc::none);
  ZC_REQUIRE(field != zc::none);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(field).key.place.projections()[0].kind() ==
            mir::MirProjectionKind::Field);
  ZC_REQUIRE(ZC_REQUIRE_NONNULL(field).parent != zc::none);
  ZC_IF_SOME(parent, ZC_REQUIRE_NONNULL(field).parent) {
    ZC_EXPECT(parent.place.local() == ZC_REQUIRE_NONNULL(root).key.place.local());
    ZC_EXPECT(parent.place.projections().size() == 0);
  }
  ZC_EXPECT(movePaths.conflicts(ZC_REQUIRE_NONNULL(root).key, ZC_REQUIRE_NONNULL(root).key));
  ZC_EXPECT(movePaths.conflicts(ZC_REQUIRE_NONNULL(root).key, ZC_REQUIRE_NONNULL(field).key));
  ZC_EXPECT(movePaths.conflicts(ZC_REQUIRE_NONNULL(field).key, ZC_REQUIRE_NONNULL(root).key));

  const auto& initialization = inputs.initialization();
  ZC_REQUIRE(initialization.functions().size() == 1);
  const auto& initializationFacts = initialization.functions()[0].facts;
  ZC_REQUIRE(initializationFacts.size() == 14);
  size_t rootStates = 0;
  size_t fieldStates = 0;
  for (const auto& fact : initializationFacts) {
    if (fact.key.place.projections().size() == 0) ++rootStates;
    if (fact.key.place.projections().size() == 1) ++fieldStates;
  }
  ZC_EXPECT(rootStates == 7);
  ZC_EXPECT(fieldStates == 7);
}

ZC_TEST("HIR field-write arm lowers one aggregate field overwrite") {
  HirPipelineFixture fixture(
      "struct Cell { public mut a: i32, }\n"
      "fn entry() -> i32 { mut cell = Cell { a: 1 }; cell.a = 7; return cell.a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& storage = module.locals()[0];
  const auto& aggregate =
      ZC_REQUIRE_NONNULL(module.aggregates(ZC_REQUIRE_NONNULL(storage.initializer)));
  ZC_REQUIRE(aggregate.evaluatedElements.size() == 1);
  const auto field = aggregate.evaluatedElements[0].field;
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(aggregate.evaluatedElements[0].expression)).value, 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  uint8_t expected = 7;
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
    ZC_EXPECT(write.local == storage.local);
    ZC_EXPECT(write.field == field);
    checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(write.value)).value, expected);
    expected += 2;
  }
  const auto& projection =
      ZC_REQUIRE_NONNULL(module.localFieldProjections(module.returns()[0].value));
  ZC_EXPECT(projection.field == field);
  ZC_EXPECT(projection.local == storage.local);
}

ZC_TEST("HIR field-write arm lowers repeated overwrites of one aggregate field") {
  HirPipelineFixture fixture(
      "struct Cell { public mut a: i32, }\n"
      "fn entry() -> i32 { mut cell = Cell { a: 1 }; cell.a = 7; cell.a = 9; return cell.a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& storage = module.locals()[0];
  const auto& aggregate =
      ZC_REQUIRE_NONNULL(module.aggregates(ZC_REQUIRE_NONNULL(storage.initializer)));
  ZC_REQUIRE(aggregate.evaluatedElements.size() == 1);
  const auto field = aggregate.evaluatedElements[0].field;
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(aggregate.evaluatedElements[0].expression)).value, 1);
  ZC_REQUIRE(module.localWrites().size() == 2);
  int64_t expected = 7;
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
    ZC_EXPECT(write.local == storage.local);
    ZC_EXPECT(write.field == field);
    checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(write.value)).value, expected);
    expected += 2;
  }
  const auto& projection =
      ZC_REQUIRE_NONNULL(module.localFieldProjections(module.returns()[0].value));
  ZC_EXPECT(projection.field == field);
  ZC_EXPECT(projection.local == storage.local);
}

ZC_TEST("HIR field-write arm initializes one field of an uninitialized local") {
  // Uninitialized aggregate local whose field is initialized by a literal write
  // and then returned: `mut cell: Cell; cell.a = 7; return cell.a;`. Seven-node
  // stride (no aggregate initializer id); the write kind is Initialize.
  HirPipelineFixture fixture(
      "struct Cell { public mut a: i32, }\n"
      "fn entry() -> i32 { mut cell: Cell; cell.a = 7; return cell.a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 0);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  const auto& value = module.expressions()[0];
  const auto& projection = module.localFieldProjections()[0];
  // Exact seven-node stride: function, body, local, write, write value, return,
  // field projection.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(local.initializer == zc::none);
  ZC_EXPECT(write.node.ordinal() == 4);
  ZC_EXPECT(value.node.ordinal() == 5);
  ZC_EXPECT(module.returns()[0].node.ordinal() == 6);
  ZC_EXPECT(projection.node.ordinal() == 7);
  ZC_EXPECT(block.statements.size() == 3);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Initialize);
  ZC_REQUIRE(write.field != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(write.field) == projection.field);
  ZC_EXPECT(write.value == value.node);
  ZC_EXPECT(module.returns()[0].value == projection.node);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    // StorageLive(cell) then one field Initialize statement.
    ZC_REQUIRE(mirBlock.statements.size() == 2);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    const auto& initialize = mirBlock.statements[1].assignmentValue();
    ZC_EXPECT(initialize.initialization == mir::MirInitializationKind::Initialize);
    ZC_REQUIRE(initialize.destination.projections().size() == 1);
    ZC_EXPECT(initialize.destination.projections()[0].kind() == mir::MirProjectionKind::Field);
    ZC_EXPECT(initialize.destination.projections()[0].fieldValue().field == projection.field);
    ZC_EXPECT(initialize.destination.projections()[0].inputType() == local.type);
    ZC_EXPECT(initialize.destination.projections()[0].resultType() == function.resultType);
    ZC_EXPECT(initialize.value.kind() == mir::MirRvalueKind::Use);
    ZC_EXPECT(initialize.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_REQUIRE(returnValue.place().projections().size() == 1);
      ZC_EXPECT(returnValue.place().projections()[0].fieldValue().field == projection.field);
    }
  }
}

ZC_TEST("HIR field-write arm initializes multiple fields of an uninitialized local") {
  // Uninitialized aggregate local whose two distinct fields are each
  // initialized by a literal write, returning the first written field.
  HirPipelineFixture fixture(
      "struct Cell { public mut a: i32, public mut b: i32, }\n"
      "fn entry() -> i32 { mut cell: Cell; cell.a = 7; cell.b = 8; return cell.a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 0);
  ZC_REQUIRE(module.localWrites().size() == 2);
  ZC_REQUIRE(module.expressions().size() == 2);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& firstWrite = module.localWrites()[0];
  const auto& secondWrite = module.localWrites()[1];
  const auto& projection = module.localFieldProjections()[0];
  // Nine-node stride: function, body, local, then (write, value) twice, return,
  // projection.
  ZC_EXPECT(function.node.ordinal() == 1);
  ZC_EXPECT(block.node.ordinal() == 2);
  ZC_EXPECT(local.node.ordinal() == 3);
  ZC_EXPECT(firstWrite.node.ordinal() == 4);
  ZC_EXPECT(module.expressions()[0].node.ordinal() == 5);
  ZC_EXPECT(secondWrite.node.ordinal() == 6);
  ZC_EXPECT(module.expressions()[1].node.ordinal() == 7);
  ZC_EXPECT(module.returns()[0].node.ordinal() == 8);
  ZC_EXPECT(projection.node.ordinal() == 9);
  ZC_EXPECT(block.statements.size() == 4);
  ZC_EXPECT(firstWrite.kind == HirLocalWriteKind::Initialize);
  ZC_EXPECT(secondWrite.kind == HirLocalWriteKind::Initialize);
  ZC_REQUIRE(firstWrite.field != zc::none);
  ZC_REQUIRE(secondWrite.field != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(firstWrite.field) == projection.field);
  ZC_EXPECT(ZC_ASSERT_NONNULL(secondWrite.field) != projection.field);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    // StorageLive plus two distinct-field Initialize statements.
    ZC_REQUIRE(mirBlock.statements.size() == 3);
    ZC_EXPECT(mirBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    for (size_t index = 1; index < 3; ++index) {
      const auto& initialize = mirBlock.statements[index].assignmentValue();
      ZC_EXPECT(initialize.initialization == mir::MirInitializationKind::Initialize);
      ZC_REQUIRE(initialize.destination.projections().size() == 1);
      ZC_EXPECT(initialize.destination.projections()[0].kind() == mir::MirProjectionKind::Field);
      ZC_EXPECT(initialize.destination.projections()[0].inputType() == local.type);
      ZC_EXPECT(initialize.value.kind() == mir::MirRvalueKind::Use);
      ZC_EXPECT(initialize.value.useValue().operand.kind() == mir::MirOperandKind::Constant);
    }
    ZC_EXPECT(
        mirBlock.statements[1].assignmentValue().destination.projections()[0].fieldValue().field ==
        projection.field);
    ZC_EXPECT(
        mirBlock.statements[2].assignmentValue().destination.projections()[0].fieldValue().field !=
        projection.field);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_REQUIRE(returnValue.place().projections().size() == 1);
      ZC_EXPECT(returnValue.place().projections()[0].fieldValue().field == projection.field);
    }
  }
}

ZC_TEST("HIR pipeline lowers a mutable local receiver call") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, mutating fn read(this, amount: i32) -> i32; }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; return cell.read(1); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);

  const auto& local = module.locals()[0];
  const auto& receiver = module.localReferences()[0];
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(receiver.local == local.local);
  ZC_EXPECT(receiver.type == local.type);
  ZC_EXPECT(call.receiver == receiver.node);
  ZC_EXPECT(call.receiverSourceType == local.type);
  ZC_EXPECT(call.receiverMode == checker::checked::ReceiverMode::Mutable);
  ZC_REQUIRE(call.receiverAdjustments.size() == 1);
  ZC_EXPECT(call.receiverAdjustments[0] == checker::checked::ReceiverAdjustmentStep::BorrowMutable);
  ZC_REQUIRE(call.arguments.size() == 1);
}

ZC_TEST("HIR pipeline lowers a shared local receiver call with a bodied method") {
  // `let cell = Cell { value: 0 }; return cell.get();` against a shared
  // receiver method `fn get(this) -> i32 { return 7; }`. Unlike the mutable
  // bodyless-method call, the shared call borrows a shared reference into the
  // receiver temporary, leaves the temporary unactivated (NoActivation), and
  // both the caller and the bodied method lower to verified Built MIR.
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn get(this) -> i32 { return 7; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.get(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  ZC_REQUIRE(module.receiverCalls().size() == 1);

  const auto& local = module.locals()[0];
  const auto& receiver = module.localReferences()[0];
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(receiver.local == local.local);
  ZC_EXPECT(call.receiver == receiver.node);
  ZC_EXPECT(call.receiverSourceType == local.type);
  ZC_EXPECT(call.receiverMode == checker::checked::ReceiverMode::Shared);
  ZC_REQUIRE(call.receiverAdjustments.size() == 1);
  ZC_EXPECT(call.receiverAdjustments[0] == checker::checked::ReceiverAdjustmentStep::BorrowShared);
  ZC_REQUIRE(call.arguments.size() == 0);

  zc::Maybe<const HirFunctionDeclaration&> method;
  zc::Maybe<const HirFunctionDeclaration&> caller;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
    if (function.definition == call.callee) method = function;
    if (function.definition != call.callee) caller = function;
  }
  ZC_REQUIRE(method != zc::none);
  ZC_REQUIRE(caller != zc::none);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> callerFunction;
  zc::Maybe<const mir::MirFunction&> methodFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == ZC_ASSERT_NONNULL(caller).definition) callerFunction = function;
    if (function.owner == call.callee) methodFunction = function;
  }
  ZC_REQUIRE(callerFunction != zc::none);
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_IF_SOME(function, callerFunction) {
    // User local, shared-receiver borrow temporary, call result temporary.
    ZC_REQUIRE(function.locals.size() == 3);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Temporary);
    ZC_EXPECT(function.locals[2].kind == mir::MirLocalKind::Temporary);
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& entry = function.blocks[0];
    const auto& continuation = function.blocks[1];
    ZC_REQUIRE(entry.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = entry.terminator.callValue();
    ZC_EXPECT(mirCall.callee.isSourceFor(call.callee));
    ZC_EXPECT(mirCall.effect.kind() == mir::MirCallEffectKind::NoActivation);
    ZC_REQUIRE(mirCall.arguments.size() == 1);
    ZC_EXPECT(mirCall.arguments[0].kind() == mir::MirOperandKind::Copy);
    receiverBorrow(entry, mirCall, function.locals[0].id, mir::MirBorrowKind::Shared);
    ZC_EXPECT(mirCall.normalTarget == continuation.id);
    checkReturnedPlace(continuation, mirCall.destination);
  }
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return);
  }
}

ZC_TEST("HIR pipeline lowers a shared-receiver this field read") {
  // `fn get(this) -> i32 { return this.value; }` reads the one field through
  // the implicit shared receiver. The read materializes as a parameter-keyed
  // field projection (the receiver carries `&Cell`; its referent is the field
  // owner), and its Built MIR return is a place-use of the receiver parameter
  // through [Dereference, Field].
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn get(this) -> i32 { return this.value; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 7 }; return cell.get(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.parameterFieldProjections().size() == 1);
  const auto& projection = module.parameterFieldProjections()[0];
  ZC_EXPECT(projection.category == HirValueCategory::Place);

  zc::Maybe<const HirFunctionDeclaration&> method;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
  }
  ZC_REQUIRE(method != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 0);
  ZC_EXPECT(projection.parameter == ZC_ASSERT_NONNULL(methodDecl.receiver).key);
  ZC_EXPECT(projection.type == methodDecl.resultType);
  // Four-node stride: function, body, return, parameter field projection.
  ZC_EXPECT(projection.node.ordinal() == methodDecl.node.ordinal() + 3);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> methodFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) methodFunction = function;
  }
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].type == ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].statements.size() == 0);
    const auto& terminator = function.blocks[0].terminator;
    ZC_EXPECT(terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, terminator.returnValue().value) {
      ZC_EXPECT(operand.kind() != mir::MirOperandKind::Constant);
      ZC_EXPECT(operand.place().local() == function.locals[0].id);
      ZC_EXPECT(operand.place().resultType() == methodDecl.resultType);
      ZC_REQUIRE(operand.place().projections().size() == 2);
      ZC_EXPECT(operand.place().projections()[0].kind() == mir::MirProjectionKind::Dereference);
      ZC_EXPECT(operand.place().projections()[0].resultType() == projection.receiverType);
      ZC_EXPECT(operand.place().projections()[1].kind() == mir::MirProjectionKind::Field);
      ZC_EXPECT(operand.place().projections()[1].fieldValue().field == projection.field);
    }
  }
}

ZC_TEST("HIR pipeline lowers a mutating-receiver this field read") {
  // `mutating fn get(this) -> i32 { return this.value; }` only reads the one
  // field through the implicit receiver. A field copy is sound through a
  // mutable receiver, so it lowers exactly like the shared getter: the
  // parameter-keyed field projection loads the field, the Built MIR return is
  // a place-use of the receiver parameter through [Dereference, Field], and
  // the caller's single receiver borrow is a mutable borrow.
  HirPipelineFixture fixture(
      "struct Cell { value: i32, mutating fn get(this) -> i32 { return this.value; } }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 7 }; return cell.get(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.parameterFieldProjections().size() == 1);
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& projection = module.parameterFieldProjections()[0];
  ZC_EXPECT(projection.category == HirValueCategory::Place);

  zc::Maybe<const HirFunctionDeclaration&> method;
  zc::Maybe<const HirFunctionDeclaration&> caller;
  const auto& call = module.receiverCalls()[0];
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
    if (function.definition != call.callee) caller = function;
  }
  ZC_REQUIRE(method != zc::none);
  ZC_REQUIRE(caller != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 0);
  ZC_EXPECT(projection.parameter == ZC_ASSERT_NONNULL(methodDecl.receiver).key);
  ZC_EXPECT(projection.type == methodDecl.resultType);
  // Four-node stride: function, body, return, parameter field projection.
  ZC_EXPECT(projection.node.ordinal() == methodDecl.node.ordinal() + 3);

  // The callee receiver carries a mutable reference whose referent is the
  // field owner; the caller borrow that feeds it is mutable.
  auto semanticTypesMaybe = fixture.compilerSession().getSemanticTypeStore();
  ZC_REQUIRE(semanticTypesMaybe != zc::none);
  ZC_IF_SOME(semanticTypes, semanticTypesMaybe) {
    auto receiverLookup = semanticTypes.get(ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_REQUIRE(receiverLookup.is<type::SemanticTypeLookup>());
    const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(receiverData.is<type::semantic::ReferenceTypeData>());
    const auto& receiverReference = receiverData.get<type::semantic::ReferenceTypeData>();
    ZC_EXPECT(receiverReference.mutability == type::semantic::Mutability::Mutable);
    ZC_EXPECT(receiverReference.referent == projection.receiverType);
  }
  ZC_EXPECT(call.receiverMode == checker::checked::ReceiverMode::Mutable);
  ZC_REQUIRE(call.receiverAdjustments.size() == 1);
  ZC_EXPECT(call.receiverAdjustments[0] == checker::checked::ReceiverAdjustmentStep::BorrowMutable);
  ZC_REQUIRE(call.arguments.size() == 0);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> methodFunction;
  zc::Maybe<const mir::MirFunction&> callerFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) methodFunction = function;
    if (function.owner == ZC_ASSERT_NONNULL(caller).definition) callerFunction = function;
  }
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_REQUIRE(callerFunction != zc::none);
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].type == ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].statements.size() == 0);
    const auto& terminator = function.blocks[0].terminator;
    ZC_EXPECT(terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, terminator.returnValue().value) {
      ZC_EXPECT(operand.kind() != mir::MirOperandKind::Constant);
      ZC_EXPECT(operand.place().local() == function.locals[0].id);
      ZC_EXPECT(operand.place().resultType() == methodDecl.resultType);
      ZC_REQUIRE(operand.place().projections().size() == 2);
      ZC_EXPECT(operand.place().projections()[0].kind() == mir::MirProjectionKind::Dereference);
      ZC_EXPECT(operand.place().projections()[0].resultType() == projection.receiverType);
      ZC_EXPECT(operand.place().projections()[1].kind() == mir::MirProjectionKind::Field);
      ZC_EXPECT(operand.place().projections()[1].fieldValue().field == projection.field);
    }
  }
  ZC_IF_SOME(function, callerFunction) {
    // User local, mutable-receiver borrow temporary, call result temporary.
    ZC_REQUIRE(function.locals.size() == 3);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Temporary);
    ZC_EXPECT(function.locals[2].kind == mir::MirLocalKind::Temporary);
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& entry = function.blocks[0];
    ZC_REQUIRE(entry.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = entry.terminator.callValue();
    const auto& borrow =
        receiverBorrow(entry, mirCall, function.locals[0].id, mir::MirBorrowKind::Mutable);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(mirCall.effect.activatedMutableReceiver()) ==
              borrow.destination.local());
    ZC_EXPECT(mirCall.normalTarget == function.blocks[1].id);
    checkReturnedPlace(function.blocks[1], mirCall.destination);
  }
}

ZC_TEST("HIR pipeline lowers a shared-receiver method with a scalar local return") {
  // `fn answer(this) -> i32 { let x = 42; return x; }` binds one plain let
  // local from a scalar literal and returns it. The HIR tail is one
  // initialized local binding; Built MIR declares the implicit receiver as the
  // leading parameter local ordinal 1 and the user local at ordinal 2, with
  // StorageLive and an Initialize Assign of the constant.
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn answer(this) -> i32 { let x = 42; return x; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.answer(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);

  zc::Maybe<const HirFunctionDeclaration&> method;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
  }
  ZC_REQUIRE(method != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 0);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> methodFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) methodFunction = function;
  }
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 2);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].id == mir::MirLocalId::fromOrdinal(1));
    ZC_EXPECT(function.locals[0].type == ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(function.locals[1].id == mir::MirLocalId::fromOrdinal(2));
    ZC_EXPECT(function.locals[1].type == methodDecl.resultType);
    ZC_REQUIRE(function.blocks.size() == 1);
    const auto& block = function.blocks[0];
    ZC_REQUIRE(block.statements.size() == 2);
    ZC_EXPECT(block.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(block.statements[0].storageLocal() == function.locals[1].id);
    ZC_EXPECT(block.statements[1].kind() == mir::MirStatementKind::Assign);
    ZC_EXPECT(block.statements[1].assignmentValue().initialization ==
              mir::MirInitializationKind::Initialize);
    ZC_EXPECT(block.statements[1].assignmentValue().destination.local() == function.locals[1].id);
    ZC_EXPECT(block.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(block.terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, block.terminator.returnValue().value) {
      ZC_EXPECT(operand.kind() != mir::MirOperandKind::Constant);
      ZC_EXPECT(operand.place().local() == function.locals[1].id);
      ZC_EXPECT(operand.place().projections().size() == 0);
    }
  }
}

ZC_TEST("HIR lowers a scalar local in a mutating-receiver method") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, mutating fn answer(this) -> i32 { let x = 42; return x; } }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; return cell.answer(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& method = module.functions()[0];
  ZC_REQUIRE(method.receiver != zc::none);
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(method.body));
  ZC_REQUIRE(body.statements.size() == 2);
  ZC_EXPECT(module.locals(body.statements[0]) != zc::none);
}

ZC_TEST("HIR admits an identity cast in an impl method") {
  HirPipelineFixture fixture(
      "interface Read { fn read(this) -> i32; }\n"
      "struct Cell { value: i32, }\n"
      "impl Read for Cell { fn read(this) -> i32 { let local = this.value; return local as i32; } }"_zc);
  const auto& module = fixture.hirModule();
  const auto& method = module.functions()[0];
  ZC_REQUIRE(method.receiver != zc::none);
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(method.body));
  ZC_REQUIRE(block.statements.size() == 2);
  const auto& local = ZC_REQUIRE_NONNULL(module.locals(block.statements[0]));
  ZC_EXPECT(module.parameterFieldProjections(ZC_REQUIRE_NONNULL(local.initializer)) != zc::none);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(block.statements[1]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == local.local);
}

ZC_TEST("HIR pipeline lowers a shared-receiver method conditional return") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn choose(this, flag: bool) -> i32 {"
      " if (flag) { return 42; } else { return 0; } } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.choose(true); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& branch = module.ifStatements()[0];
  const auto& condition = ZC_REQUIRE_NONNULL(module.parameterReferences(branch.condition));
  for (const auto& function : module.functions()) {
    if (function.receiver == zc::none) continue;
    ZC_REQUIRE(function.parameters.size() == 1);
    ZC_EXPECT(condition.parameter == function.parameters[0].key);
    ZC_EXPECT(onlyBlockStatement(module, function.body) == branch.node);
  }
  const auto& selected =
      ZC_REQUIRE_NONNULL(module.returns(onlyBlockStatement(module, branch.thenBlock)));
  const auto& rejected =
      ZC_REQUIRE_NONNULL(module.returns(onlyBlockStatement(module, branch.elseBlock)));
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(selected.value)).value, 42);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(rejected.value)).value, 0);
}

ZC_TEST("HIR pipeline lowers a shared-receiver method parameter arithmetic return") {
  // `fn increment(this, x: i32) -> i32 { return x + 1; }` computes one
  // arithmetic rvalue over its ordinary parameter. Built MIR declares the
  // receiver parameter at ordinal 1, the i32 parameter at ordinal 2, and a
  // result place. Its single block assigns the Add rvalue and returns that
  // place.
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn increment(this, x: i32) -> i32 { return x + 1; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.increment(41); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);

  zc::Maybe<const HirFunctionDeclaration&> method;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
  }
  ZC_REQUIRE(method != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 1);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> methodFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) methodFunction = function;
  }
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 3);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].id == mir::MirLocalId::fromOrdinal(1));
    ZC_EXPECT(function.locals[0].type == ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[1].id == mir::MirLocalId::fromOrdinal(2));
    ZC_EXPECT(function.locals[1].type == methodDecl.parameters[0].type);
    ZC_REQUIRE(function.blocks.size() == 1);
    const auto& block = function.blocks[0];
    ZC_REQUIRE(block.statements.size() == 2);
    ZC_REQUIRE(block.statements[1].kind() == mir::MirStatementKind::Assign);
    const auto& assignment = block.statements[1].assignmentValue();
    ZC_REQUIRE(block.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(block.statements[0].storageLocal() == assignment.destination.local());
    ZC_EXPECT(assignment.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(assignment.destination.resultType() == methodDecl.resultType);
    ZC_REQUIRE(assignment.value.kind() == mir::MirRvalueKind::Arithmetic);
    const auto& arithmetic = assignment.value.arithmeticValue();
    ZC_EXPECT(arithmetic.op == mir::MirArithmeticOperator::Add);
    ZC_REQUIRE(arithmetic.left.kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(arithmetic.left.place().local() == function.locals[1].id);
    checkIntegerOperand(arithmetic.right, 1);
    checkReturnedPlace(block, assignment.destination);
  }
}

ZC_TEST("HIR pipeline lowers a shared-receiver method receiver-field arithmetic return") {
  // `fn plus(this) -> i32 { return this.value + 1; }` reads one field off the
  // implicit receiver through dereference and field projections. The method
  // returns the result of adding that field and the scalar literal.
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn plus(this) -> i32 { return this.value + 1; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 41 }; return cell.plus(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterFieldProjections().size() == 1);

  zc::Maybe<const HirFunctionDeclaration&> method;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
  }
  ZC_REQUIRE(method != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 0);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> methodFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) methodFunction = function;
  }
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 2);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].id == mir::MirLocalId::fromOrdinal(1));
    ZC_EXPECT(function.locals[0].type == ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_REQUIRE(function.blocks.size() == 1);
    const auto& block = function.blocks[0];
    ZC_REQUIRE(block.statements.size() == 2);
    ZC_REQUIRE(block.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_REQUIRE(block.statements[1].kind() == mir::MirStatementKind::Assign);
    const auto& assignment = block.statements[1].assignmentValue();
    ZC_EXPECT(assignment.initialization == mir::MirInitializationKind::Initialize);
    ZC_EXPECT(block.statements[0].storageLocal() == assignment.destination.local());
    ZC_EXPECT(assignment.destination.resultType() == methodDecl.resultType);
    ZC_REQUIRE(assignment.value.kind() == mir::MirRvalueKind::Arithmetic);
    const auto& arithmetic = assignment.value.arithmeticValue();
    ZC_EXPECT(arithmetic.op == mir::MirArithmeticOperator::Add);
    ZC_REQUIRE(arithmetic.left.kind() == mir::MirOperandKind::Copy);
    const auto& receiver = arithmetic.left.place();
    ZC_EXPECT(receiver.local() == function.locals[0].id);
    const auto projections = receiver.projections();
    ZC_REQUIRE(projections.size() == 2);
    ZC_EXPECT(projections[0].kind() == mir::MirProjectionKind::Dereference);
    ZC_REQUIRE(projections[1].kind() == mir::MirProjectionKind::Field);
    const auto& field = module.parameterFieldProjections()[0];
    ZC_EXPECT(projections[0].inputType() == function.locals[0].type);
    ZC_EXPECT(projections[0].resultType() == projections[1].inputType());
    ZC_EXPECT(projections[1].fieldValue().field == field.field);
    ZC_EXPECT(receiver.resultType() == field.type);
    checkIntegerOperand(arithmetic.right, 1);
    checkReturnedPlace(block, assignment.destination);
  }
}

ZC_TEST("HIR pipeline lowers a mutating-receiver method receiver-field arithmetic") {
  // Receiver-field arithmetic on a mutating receiver lowers through the HIR
  // pipeline: the field read is admitted on a mutable place and the arithmetic
  // result is returned.
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  bool checked = HirPipelineFixture::prepareCheckedSession(
      session,
      "struct Cell { value: i32, mutating fn plus(this) -> i32 { return this.value + 1; } }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; return cell.plus(); }"_zc);
  ZC_EXPECT(checked);
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getVerifiedHirModules().size() > 0);
}

ZC_TEST("HIR lowers parameter arithmetic in a mutating-receiver method") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, mutating fn increment(this, x: i32) -> i32 { return x + 1; } }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; return cell.increment(41); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& addition = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(addition.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(module.parameterReferences(addition.left) != zc::none);
}

ZC_TEST("HIR pipeline lowers a shared-receiver method self-call return") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn base(this) -> i32 { return 42; },"
      " fn pick(this) -> i32 { return this.base(); } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.pick(); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.receiverCalls().size() == 2);
  for (const auto& function : module.functions()) {
    const auto& receiver = function.receiver;
    if (receiver == zc::none) continue;
    const auto& returned =
        ZC_REQUIRE_NONNULL(module.returns(onlyBlockStatement(module, function.body)));
    ZC_IF_SOME(call, module.receiverCalls(returned.value)) {
      const auto& reference = ZC_REQUIRE_NONNULL(module.parameterReferences(call.receiver));
      ZC_EXPECT(reference.parameter == ZC_REQUIRE_NONNULL(receiver).key);
      ZC_EXPECT(call.receiverMode == checker::checked::ReceiverMode::Shared);
      ZC_REQUIRE(call.receiverAdjustments.size() == 1);
      ZC_EXPECT(call.receiverAdjustments[0] ==
                checker::checked::ReceiverAdjustmentStep::ReborrowShared);
      ZC_EXPECT(call.arguments.empty());
      bool forwardsReceiver = false;
      const auto& moduleMir = fixture.compilerSession().getOwnershipCheckedMirModules()[0];
      for (const auto& lowered : moduleMir.builtMir().functions()) {
        if (lowered.owner != function.definition) continue;
        for (const auto& block : lowered.blocks) {
          if (block.terminator.kind() != mir::MirTerminatorKind::Call) continue;
          const auto& invocation = block.terminator.callValue();
          if (!invocation.callee.isSourceFor(call.callee)) continue;
          ZC_REQUIRE(invocation.arguments.size() == 1);
          ZC_EXPECT(invocation.arguments[0].place().local() == lowered.locals[0].id);
          forwardsReceiver = true;
        }
      }
      ZC_EXPECT(forwardsReceiver);
      return;
    }
  }
  ZC_FAIL_REQUIRE("expected a method to forward its checked receiver");
}

ZC_TEST("HIR lowers a statement-level conditional in a mutating-receiver method") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, mutating fn choose(this, flag: bool) -> i32 {"
      " if (flag) { return 42; } else { return 0; } } }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; return cell.choose(true); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& branch = module.ifStatements()[0];
  ZC_EXPECT(module.blocks(branch.thenBlock) != zc::none);
  ZC_EXPECT(module.blocks(branch.elseBlock) != zc::none);
}

ZC_TEST("HIR pipeline preserves an identity dyn-to-dyn return") {
  HirPipelineFixture fixture(
      "interface Drawable { fn draw(this); }\n"
      "fn make(d: dyn Drawable) -> dyn Drawable { return d; }\n"
      "fn entry() -> i32 { return 42; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.returns().size() == 2);
  const auto& function = module.functions()[0];
  const auto& parameter = module.parameterReferences()[0];
  const auto& returned = module.returns()[0];
  ZC_EXPECT(returned.value == parameter.node);
  ZC_EXPECT(returned.resultType == parameter.type);
  ZC_EXPECT(function.resultType == parameter.type);
  ZC_EXPECT(function.returnErasure == zc::none);
}

ZC_TEST("HIR pipeline lowers a shared-receiver method returning an explicit parameter") {
  // `fn echo(this, answer: i32) -> i32 { return answer; }` returns its one
  // ordinary parameter. The HIR tail is a generic parameter reference; Built
  // MIR declares the implicit receiver as the leading parameter local ordinal 1
  // and the explicit parameter at ordinal 2, then returns a place-use of local
  // 2 with no projections.
  HirPipelineFixture fixture(
      "struct Cell { value: i32, fn echo(this, answer: i32) -> i32 { return answer; } }\n"
      "fn entry() -> i32 { let cell = Cell { value: 7 }; return cell.echo(42); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_EXPECT(module.parameterFieldProjections().size() == 0);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  const auto& reference = module.parameterReferences()[0];

  zc::Maybe<const HirFunctionDeclaration&> method;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
  }
  ZC_REQUIRE(method != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 1);
  ZC_EXPECT(reference.parameter == methodDecl.parameters[0].key);
  ZC_EXPECT(reference.type == methodDecl.resultType);
  // Four-node stride: function, body, return, parameter reference.
  ZC_EXPECT(reference.node.ordinal() == methodDecl.node.ordinal() + 3);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> methodFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) methodFunction = function;
  }
  ZC_REQUIRE(methodFunction != zc::none);
  ZC_IF_SOME(function, methodFunction) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 2);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].type == ZC_ASSERT_NONNULL(methodDecl.receiver).type);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[1].type == methodDecl.parameters[0].type);
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].statements.size() == 0);
    const auto& terminator = function.blocks[0].terminator;
    ZC_EXPECT(terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, terminator.returnValue().value) {
      ZC_EXPECT(operand.kind() != mir::MirOperandKind::Constant);
      ZC_EXPECT(operand.place().local() == function.locals[1].id);
      ZC_EXPECT(operand.place().resultType() == methodDecl.resultType);
      ZC_EXPECT(operand.place().projections().size() == 0);
    }
  }
}

ZC_TEST("HIR pipeline lowers a bare direct call") {
  HirPipelineFixture fixture(
      "fn callee(a: i32, b: i32) -> i32 { return a; }\n"
      "fn caller(x: i32, y: i32) -> i32 { return callee(x, 7); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.blocks().size() == 2);
  ZC_REQUIRE(module.returns().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& callee = module.functions()[0];
  const auto& caller = module.functions()[1];
  const auto& callerBlock = module.blocks()[1];
  const auto& callerReturn = module.returns()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(caller.body == callerBlock.node);
  ZC_EXPECT(callerBlock.statements.size() == 1);
  ZC_EXPECT(callerBlock.statements[0] == callerReturn.node);
  ZC_EXPECT(callerReturn.value == call.node);
  ZC_EXPECT(call.callee == callee.definition);
  ZC_EXPECT(call.resultType == caller.resultType);
  ZC_REQUIRE(call.arguments.size() == 2);
  // The arguments refer to the caller's first parameter and a scalar literal.
  ZC_EXPECT(call.arguments[0].value == zc::none);
  const auto& argument = ZC_REQUIRE_NONNULL(
      module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)));
  ZC_EXPECT(argument.parameter == caller.parameters[0].key);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[1].expression)))
          .value,
      7);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> callerFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == caller.definition) callerFunction = function;
  }
  ZC_REQUIRE(callerFunction != zc::none);
  ZC_IF_SOME(function, callerFunction) {
    ZC_REQUIRE(function.locals.size() == 3);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Parameter);
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& entry = function.blocks[0];
    const auto& continuation = function.blocks[1];
    ZC_REQUIRE(entry.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = entry.terminator.callValue();
    ZC_REQUIRE(mirCall.arguments.size() == 2);
    ZC_REQUIRE(mirCall.arguments[0].kind() == mir::MirOperandKind::Copy);
    ZC_EXPECT(mirCall.arguments[0].place().local() == function.locals[0].id);
    checkIntegerOperand(mirCall.arguments[1], 7);
    ZC_EXPECT(mirCall.normalTarget == continuation.id);
    ZC_EXPECT(mirCall.destination.resultType() == caller.resultType);
    checkReturnedPlace(continuation, mirCall.destination);
  }

  // The caller's canonical MIR record exists and reframes to a stable digest
  // through the live codec; flipping one byte changes that digest. Cross-build
  // byte identity is enforced by the corpus --ir parity channel.
  zc::Maybe<zc::Array<uint8_t>> record;
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
  ZC_IF_SOME(mir, verified) {
    record = canonicalRecordForOwner(mir, caller.definition, fixture.compilerSession());
  }
  ZC_REQUIRE(record != zc::none);
  zc::Array<uint8_t> canonical = zc::mv(ZC_REQUIRE_NONNULL(record));
  const auto baseline = framedRecordDigest(canonical.asPtr());
  ZC_EXPECT(framedRecordDigest(canonical.asPtr()) == baseline);
  {
    auto mutated = zc::heapArray(canonical.asPtr());
    mutated[mutated.size() - 1] = uint8_t(mutated[mutated.size() - 1] + 1);
    ZC_EXPECT(framedRecordDigest(mutated.asPtr()) != baseline);
  }
}

ZC_TEST("HIR pipeline lowers a direct-call initializer with a literal argument") {
  HirPipelineFixture fixture(
      "fn callee(value: i32) -> i32 { return value; }\n"
      "fn entry() -> i32 { let value = callee(7); return value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& entry = module.functions()[1];
  const auto& block = module.blocks()[1];
  const auto& local = module.locals()[0];
  const auto& reference = module.localReferences()[0];
  const auto& returned = module.returns()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(block.statements.size() == 2);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == returned.node);
  ZC_EXPECT(local.initializer == call.node);
  ZC_EXPECT(returned.value == reference.node);
  ZC_EXPECT(local.local == reference.local);
  ZC_REQUIRE(call.arguments.size() == 1);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[0].expression)))
          .value,
      7);
  ZC_EXPECT(call.arguments[0].parameter == zc::none);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> entryFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == entry.definition) entryFunction = function;
  }
  ZC_REQUIRE(entryFunction != zc::none);
  ZC_IF_SOME(function, entryFunction) {
    // No parameter; the single user local is the call destination, so this
    // place-returning shape declares no FunctionResult local.
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::UserLocal);
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& entryBlock = function.blocks[0];
    const auto& continuation = function.blocks[1];
    ZC_REQUIRE(entryBlock.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = entryBlock.terminator.callValue();
    ZC_REQUIRE(mirCall.arguments.size() == 1);
    ZC_EXPECT(mirCall.arguments[0].kind() == mir::MirOperandKind::Constant);
    ZC_EXPECT(mirCall.destination.local() == function.locals[0].id);
    ZC_EXPECT(mirCall.normalTarget == continuation.id);
    // The entry block only carries StorageLive before the call terminator.
    ZC_REQUIRE(entryBlock.statements.size() == 1);
    ZC_EXPECT(entryBlock.statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_REQUIRE(continuation.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, continuation.terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == function.locals[0].id);
    }
  }

  // The caller's canonical MIR record reframes deterministically and is
  // sensitive to a byte flip; cross-build byte identity is enforced by the
  // corpus --ir parity channel.
  zc::Maybe<zc::Array<uint8_t>> record;
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
  ZC_IF_SOME(mir, verified) {
    record = canonicalRecordForOwner(mir, entry.definition, fixture.compilerSession());
  }
  ZC_REQUIRE(record != zc::none);
  zc::Array<uint8_t> canonical = zc::mv(ZC_REQUIRE_NONNULL(record));
  const auto baseline = framedRecordDigest(canonical.asPtr());
  ZC_EXPECT(framedRecordDigest(canonical.asPtr()) == baseline);
  {
    auto mutated = zc::heapArray(canonical.asPtr());
    mutated[mutated.size() - 1] = uint8_t(mutated[mutated.size() - 1] + 1);
    ZC_EXPECT(framedRecordDigest(mutated.asPtr()) != baseline);
  }
}

ZC_TEST("HIR pipeline lowers a three-function caller-callee-leaf call chain") {
  // Family 5 repeated-call/continuation coverage: the 3-function caller +
  // callee + leaf shape. The caller uses a local-initializer call and the callee
  // is itself a caller of a standalone leaf. Each call keeps its own exact
  // node-id region and its canonical MIR record is byte-stable.
  HirPipelineFixture fixture(
      "fn leaf() -> i32 { return 9; }\n"
      "fn callee() -> i32 { let y = leaf(); return y; }\n"
      "fn caller() -> i32 { let x = callee(); return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.calls().size() == 2);
  ZC_REQUIRE(module.locals().size() == 2);
  const auto& leaf = module.functions()[0];
  const auto& callee = module.functions()[1];
  const auto& caller = module.functions()[2];
  // Each initializer call wires its local binding to the call node exactly once.
  ZC_EXPECT(module.calls()[0].callee == leaf.definition);
  ZC_EXPECT(module.calls()[1].callee == callee.definition);
  ZC_EXPECT(module.locals()[0].initializer == module.calls()[0].node);
  ZC_EXPECT(module.locals()[1].initializer == module.calls()[1].node);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  ZC_REQUIRE(builtMir[0].builtMir().functions().size() == 3);
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == caller.definition || function.owner == callee.definition) {
      // Each calling function emits the entry-plus-continuation two-block CFG.
      ZC_EXPECT(function.blocks.size() == 2);
      ZC_EXPECT(function.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call);
      ZC_EXPECT(function.blocks[1].terminator.kind() == mir::MirTerminatorKind::Return);
    }
  }
  // Each calling function's canonical record reframes deterministically and is
  // sensitive to a byte flip; cross-build byte identity is enforced by the
  // corpus --ir parity channel.
  const auto expectByteStable = [&](identity::DefId owner) {
    zc::Maybe<zc::Array<uint8_t>> record;
    zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
    ZC_IF_SOME(mir, verified) {
      record = canonicalRecordForOwner(mir, owner, fixture.compilerSession());
    }
    ZC_REQUIRE(record != zc::none);
    zc::Array<uint8_t> canonical = zc::mv(ZC_REQUIRE_NONNULL(record));
    const auto baseline = framedRecordDigest(canonical.asPtr());
    ZC_EXPECT(framedRecordDigest(canonical.asPtr()) == baseline);
    auto mutated = zc::heapArray(canonical.asPtr());
    mutated[mutated.size() - 1] = uint8_t(mutated[mutated.size() - 1] + 1);
    ZC_EXPECT(framedRecordDigest(mutated.asPtr()) != baseline);
  };
  expectByteStable(callee.definition);
  expectByteStable(caller.definition);
}

ZC_TEST("HIR pipeline lowers a mutable-receiver call") {
  HirPipelineFixture fixture(
      "struct Cell { value: i32, mutating fn read(this, amount: i32) -> i32; }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; return cell.read(1); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& entry = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& aggregate = module.aggregates()[0];
  const auto& receiver = module.localReferences()[0];
  const auto& returned = module.returns()[0];
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(block.statements.size() == 2);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == returned.node);
  ZC_EXPECT(local.initializer == aggregate.node);
  ZC_EXPECT(returned.value == call.node);
  ZC_EXPECT(call.receiver == receiver.node);
  ZC_EXPECT(receiver.local == local.local);
  ZC_EXPECT(call.receiverMode == checker::checked::ReceiverMode::Mutable);
  ZC_REQUIRE(call.receiverAdjustments.size() == 1);
  ZC_EXPECT(call.receiverAdjustments[0] == checker::checked::ReceiverAdjustmentStep::BorrowMutable);
  ZC_REQUIRE(call.arguments.size() == 1);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[0].expression)))
          .value,
      1);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> entryFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == entry.definition) entryFunction = function;
  }
  ZC_REQUIRE(entryFunction != zc::none);
  ZC_IF_SOME(function, entryFunction) {
    // UserLocal, receiver borrow Temporary, call-result Temporary.
    ZC_REQUIRE(function.locals.size() == 3);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Temporary);
    ZC_EXPECT(function.locals[2].kind == mir::MirLocalKind::Temporary);
    ZC_REQUIRE(function.blocks.size() == 2);
    const auto& entryBlock = function.blocks[0];
    const auto& continuation = function.blocks[1];
    ZC_REQUIRE(entryBlock.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = entryBlock.terminator.callValue();
    ZC_EXPECT(mirCall.callee.isSourceFor(call.callee));
    ZC_EXPECT(mirCall.effect.kind() == mir::MirCallEffectKind::ActivateMutableReceiver);
    ZC_REQUIRE(mirCall.arguments.size() == 2);
    const auto& borrow =
        receiverBorrow(entryBlock, mirCall, function.locals[0].id, mir::MirBorrowKind::Mutable);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(mirCall.effect.activatedMutableReceiver()) ==
              borrow.destination.local());
    ZC_EXPECT(mirCall.arguments[1].kind() == mir::MirOperandKind::Constant);
    ZC_EXPECT(mirCall.normalTarget == continuation.id);
    checkReturnedPlace(continuation, mirCall.destination);
  }

  // The receiver-call canonical MIR record reframes deterministically and is
  // sensitive to a byte flip; cross-build byte identity is enforced by the
  // corpus --ir parity channel.
  zc::Maybe<zc::Array<uint8_t>> record;
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
  ZC_IF_SOME(mir, verified) {
    record = canonicalRecordForOwner(mir, entry.definition, fixture.compilerSession());
  }
  ZC_REQUIRE(record != zc::none);
  zc::Array<uint8_t> canonical = zc::mv(ZC_REQUIRE_NONNULL(record));
  const auto baseline = framedRecordDigest(canonical.asPtr());
  ZC_EXPECT(framedRecordDigest(canonical.asPtr()) == baseline);
  {
    auto mutated = zc::heapArray(canonical.asPtr());
    mutated[mutated.size() - 1] = uint8_t(mutated[mutated.size() - 1] + 1);
    ZC_EXPECT(framedRecordDigest(mutated.asPtr()) != baseline);
  }
}

ZC_TEST("HIR pipeline is deterministic across equivalent semantic contexts") {
  constexpr zc::StringPtr source = "let first = 0;\nconst second = 1;"_zc;
  HirPipelineFixture firstFixture(source);
  HirPipelineFixture secondFixture(source);
  const auto& first = firstFixture.hirModule();
  const auto& second = secondFixture.hirModule();
  ZC_REQUIRE(first.declarations().size() == 2);
  ZC_REQUIRE(second.declarations().size() == 2);
  ZC_EXPECT(first.declarations()[0].node.ordinal() == 1);
  ZC_EXPECT(first.declarations()[1].node.ordinal() == 4);
  auto firstDump = first.dump();
  auto secondDump = second.dump();
  ZC_REQUIRE(firstDump != zc::none);
  ZC_REQUIRE(secondDump != zc::none);
  ZC_IF_SOME(firstText, firstDump) {
    ZC_IF_SOME(secondText, secondDump) { ZC_EXPECT(firstText == secondText); }
  }
}

ZC_TEST("Checked-module assembly ignores interfaces outside the exact imported view") {
  HirPipelineFixture fixture(""_zc);
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& bound = driver::core_library_test::soleUserBoundModule(ZC_REQUIRE_NONNULL(authority));
  const auto& checkerBound = checkerBoundModule(ZC_REQUIRE_NONNULL(authority), bound.module());
  ZC_REQUIRE(fixture.hirModule().visibleImportedInterfaces().size() == 1);
  ZC_IF_SOME(prelude, checkerBound.preludeSurface()) {
    ZC_EXPECT(fixture.hirModule().visibleImportedInterfaces()[0].module == prelude.module);
  }
}

ZC_TEST("HIR pipeline lowers an unsafe block wrapping a parameter reborrow") {
  HirPipelineFixture fixture("fn entry() -> i32 { return unsafe { 1 }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.unsafeBlocks().size() == 1);
}

ZC_TEST("HIR pipeline lowers an unsafe block wrapping a direct parameter reborrow") {
  HirPipelineFixture fixture("fn entry(p: &i32) -> &i32 { return unsafe { &*p }; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& statement = module.returns()[0];
  const auto& borrow = ZC_REQUIRE_NONNULL(
      module.borrows(ZC_REQUIRE_NONNULL(module.unsafeBlocks(statement.value)).body));
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(borrow.place));
  ZC_EXPECT(borrow.type == function.resultType);
  ZC_EXPECT(borrow.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(referent.sourceType == function.parameters[0].type);
  ZC_EXPECT(!referent.isRawPointer);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(referent.operand)).parameter ==
            function.parameters[0].key);
}

ZC_TEST("HIR pipeline lowers an unsafe block wrapping a local-alias reborrow") {
  HirPipelineFixture fixture("fn entry(p: &i32) -> &i32 { let y = p; return unsafe { &*y }; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& statement = module.returns()[0];
  const auto& borrow = ZC_REQUIRE_NONNULL(
      module.borrows(ZC_REQUIRE_NONNULL(module.unsafeBlocks(statement.value)).body));
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(borrow.place));
  ZC_EXPECT(borrow.type == function.resultType);
  ZC_EXPECT(borrow.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(referent.sourceType == function.parameters[0].type);
  ZC_EXPECT(!referent.isRawPointer);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(referent.operand)).local ==
            module.locals()[0].local);
}

ZC_TEST("HIR pipeline lowers a benign unsafe block wrapping a trailing local return") {
  // A multi-statement body whose only unsafe content is the outermost block
  // around a benign trailing return routes through the recursive MIR builder,
  // which preserves the unsafe marker and emits balanced Enter/Exit scope
  // boundaries instead of dropping the marker or lowering a dereference.
  HirPipelineFixture fixture("fn entry() -> i32 { let local = 42; return unsafe { local }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.unsafeBlocks().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned = module.returns()[0];
  const auto& region = ZC_REQUIRE_NONNULL(module.unsafeBlocks(returned.value));
  ZC_EXPECT(module.localReferences(region.body) != zc::none);
  uint32_t enters = 0;
  uint32_t exits = 0;
  const auto builtModules = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtModules.size() == 1);
  for (const auto& mirFunction : builtModules[0].builtMir().functions()) {
    if (mirFunction.owner != function.definition) continue;
    for (const auto& block : mirFunction.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::UnsafeScopeBoundary) continue;
        if (statement.unsafeScopeBoundaryValue().kind == mir::MirUnsafeScopeBoundaryKind::Enter) {
          ++enters;
        } else {
          ++exits;
        }
      }
    }
  }
  ZC_EXPECT(enters == 1);
  ZC_EXPECT(exits == 1);
}

ZC_TEST("HIR borrow arm lowers a bare parameter reborrow") {
  HirPipelineFixture fixture("fn entry(p: &i32) -> &i32 { return &*p; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& statement = module.returns()[0];
  const auto& borrow = ZC_REQUIRE_NONNULL(module.borrows(statement.value));
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(borrow.place));
  ZC_EXPECT(borrow.type == function.resultType);
  ZC_EXPECT(borrow.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(referent.sourceType == function.parameters[0].type);
  ZC_EXPECT(!referent.isRawPointer);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(referent.operand)).parameter ==
            function.parameters[0].key);
}

ZC_TEST("HIR borrow arm lowers an unsafe parameter reborrow") {
  HirPipelineFixture fixture("fn entry(p: &mut i32) -> &mut i32 { return unsafe { &mut *p }; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& statement = module.returns()[0];
  const auto& borrow = ZC_REQUIRE_NONNULL(
      module.borrows(ZC_REQUIRE_NONNULL(module.unsafeBlocks(statement.value)).body));
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(borrow.place));
  ZC_EXPECT(borrow.type == function.resultType);
  ZC_EXPECT(borrow.mutability == type::semantic::Mutability::Mutable);
  ZC_EXPECT(referent.sourceType == function.parameters[0].type);
  ZC_EXPECT(!referent.isRawPointer);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(referent.operand)).parameter ==
            function.parameters[0].key);
  const auto& lowered =
      fixture.compilerSession().getOwnershipCheckedMirModules()[0].builtMir().functions()[0];
  bool borrowing = false;
  bool insideScope = false;
  for (const auto& block : lowered.blocks) {
    for (const auto& step : block.statements) {
      if (step.kind() == mir::MirStatementKind::UnsafeScopeBoundary) {
        insideScope =
            step.unsafeScopeBoundaryValue().kind == mir::MirUnsafeScopeBoundaryKind::Enter;
      }
      if (step.kind() != mir::MirStatementKind::BorrowCreation) continue;
      const auto& creation = step.borrowCreationValue();
      ZC_EXPECT(insideScope);
      ZC_EXPECT(creation.kind == mir::MirBorrowKind::Mutable);
      ZC_EXPECT(creation.source.local() == lowered.locals[0].id);
      ZC_REQUIRE(creation.source.projections().size() == 1);
      ZC_EXPECT(creation.source.projections()[0].kind() == mir::MirProjectionKind::Dereference);
      borrowing = true;
    }
  }
  ZC_EXPECT(borrowing);
  ZC_EXPECT(!insideScope);
}

ZC_TEST("HIR keeps the literal inside the returned unsafe expression") {
  HirPipelineFixture fixture("fn entry() -> i32 { return unsafe { 1 }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned =
      ZC_REQUIRE_NONNULL(module.returns(onlyBlockStatement(module, function.body)));
  const auto& region = ZC_REQUIRE_NONNULL(module.unsafeBlocks(returned.value));
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(region.body)).value, 1);
}

ZC_TEST("HIR borrow arm lowers an unsafe local-alias reborrow") {
  HirPipelineFixture fixture("fn entry(p: &i32) -> &i32 { let y = p; return unsafe { &*y }; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& statement = module.returns()[0];
  const auto& borrow = ZC_REQUIRE_NONNULL(
      module.borrows(ZC_REQUIRE_NONNULL(module.unsafeBlocks(statement.value)).body));
  const auto& referent = ZC_REQUIRE_NONNULL(module.dereferences(borrow.place));
  ZC_EXPECT(borrow.type == function.resultType);
  ZC_EXPECT(borrow.mutability == type::semantic::Mutability::Const);
  ZC_EXPECT(referent.sourceType == function.parameters[0].type);
  ZC_EXPECT(!referent.isRawPointer);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(referent.operand)).local ==
            module.locals()[0].local);
}

ZC_TEST("HIR pipeline lowers an admitted while loop") {
  HirPipelineFixture fixture(
      "fn spin(cond: bool) -> i32 { mut x: i32 = 0; while (cond) { x = 1; } return x; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  const auto& root = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(root.statements.size() == 3);
  const auto& local = ZC_REQUIRE_NONNULL(module.locals(root.statements[0]));
  const auto& loop = ZC_REQUIRE_NONNULL(module.loops(root.statements[1]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(loop.condition)).parameter ==
            function.parameters[0].key);
  ZC_REQUIRE(loop.body.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
  ZC_REQUIRE(scope.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(scope.statements[0]));
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(write.value)).value, 1);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(root.statements[2]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == local.local);
  const auto& lowered =
      fixture.compilerSession().getOwnershipCheckedMirModules()[0].builtMir().functions()[0];
  bool loopsBack = false;
  for (const auto& header : lowered.blocks) {
    if (header.terminator.kind() != mir::MirTerminatorKind::SwitchInt) continue;
    for (const auto& predecessor : lowered.blocks) {
      if (predecessor.id.ordinal() > header.id.ordinal() &&
          predecessor.terminator.kind() == mir::MirTerminatorKind::Goto &&
          predecessor.terminator.gotoValue().target == header.id) {
        loopsBack = true;
      }
    }
  }
  ZC_EXPECT(loopsBack);
}

ZC_TEST("HIR pipeline lowers a while loop whose body writes a mutable local") {
  HirPipelineFixture fixture(
      "fn f(a: i32, cond: bool) -> i32 { mut x: i32 = 0; while (cond) { x = a; } return x; }"_zc);
  const auto& module = fixture.hirModule();
  const auto& function = module.functions()[0];
  const auto& root = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(root.statements.size() == 3);
  const auto& local = ZC_REQUIRE_NONNULL(module.locals(root.statements[0]));
  const auto& loop = ZC_REQUIRE_NONNULL(module.loops(root.statements[1]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(loop.condition)).parameter ==
            function.parameters[1].key);
  ZC_REQUIRE(loop.body.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
  ZC_REQUIRE(scope.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(scope.statements[0]));
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(write.value)).parameter ==
            function.parameters[0].key);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(root.statements[2]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == local.local);
  const auto& lowered =
      fixture.compilerSession().getOwnershipCheckedMirModules()[0].builtMir().functions()[0];
  bool loopsBack = false;
  for (const auto& header : lowered.blocks) {
    if (header.terminator.kind() != mir::MirTerminatorKind::SwitchInt) continue;
    for (const auto& predecessor : lowered.blocks) {
      if (predecessor.id.ordinal() > header.id.ordinal() &&
          predecessor.terminator.kind() == mir::MirTerminatorKind::Goto &&
          predecessor.terminator.gotoValue().target == header.id) {
        loopsBack = true;
      }
    }
  }
  ZC_EXPECT(loopsBack);
}

const HirReturnStatement& armReturn(const VerifiedHirModule& module, HirNodeId arm) {
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(arm));
  ZC_REQUIRE(!block.statements.empty());
  return ZC_REQUIRE_NONNULL(module.returns(block.statements.back()));
}

const mir::MirFunction& recursiveTestMir(HirPipelineFixture& fixture, identity::DefId owner) {
  const auto modules = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(modules.size() == 1);
  for (const auto& function : modules[0].builtMir().functions()) {
    if (function.owner == owner) return function;
  }
  ZC_FAIL_REQUIRE("Missing Built MIR function");
}

const mir::MirBasicBlock& recursiveTestMirBlock(const mir::MirFunction& function,
                                                mir::MirBlockId id) {
  for (const auto& block : function.blocks) {
    if (block.id == id) return block;
  }
  ZC_FAIL_REQUIRE("Missing Built MIR block");
}

const mir::MirOperand& recursiveTestReturn(const mir::MirBasicBlock& block) {
  ZC_REQUIRE(block.terminator.kind() == mir::MirTerminatorKind::Return);
  return ZC_REQUIRE_NONNULL(block.terminator.returnValue().value);
}

const mir::MirSwitchIntTerminator& recursiveTestSwitch(const mir::MirFunction& function) {
  for (const auto& block : function.blocks) {
    if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) {
      return block.terminator.switchIntValue();
    }
  }
  ZC_FAIL_REQUIRE("Missing Built MIR branch");
}

void checkRawParameterRead(const mir::MirFunction& function, identity::SemanticTypeId resultType) {
  ZC_REQUIRE(!function.locals.empty());
  bool sawRead = false;
  for (const auto& block : function.blocks) {
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& value = statement.assignmentValue().value;
      if (value.kind() != mir::MirRvalueKind::Use) continue;
      const auto& source = value.useValue().operand;
      if (source.kind() == mir::MirOperandKind::Constant) continue;
      const auto& place = source.place();
      if (place.local() != function.locals[0].id || place.projections().size() != 1) continue;
      ZC_EXPECT(place.projections()[0].kind() == mir::MirProjectionKind::Dereference);
      ZC_EXPECT(place.resultType() == resultType);
      sawRead = true;
    }
  }
  ZC_EXPECT(sawRead);
}

ZC_TEST("HIR retains the computed operand of a loop condition") {
  HirPipelineFixture fixture(
      "fn count(bound: i32) -> i32 {"
      "  mut value: i32 = 0;"
      "  while ((value + 1) < bound) { value = value + 1; }"
      "  return value;"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.loops().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& function = module.functions()[0];
  const auto& loop = module.loops()[0];
  const auto& local = module.locals()[0];
  const auto& condition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(loop.condition));
  ZC_EXPECT(condition.operation == checker::PrimitiveOperation::Lt);
  ZC_EXPECT(condition.type == loop.type);
  ZC_EXPECT(condition.operandType == local.type);
  ZC_EXPECT(condition.operandType != condition.type);
  const auto& sum = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(condition.left));
  ZC_EXPECT(sum.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(sum.type == condition.operandType);
  ZC_EXPECT(sum.operandType == local.type);
  const auto& reference = ZC_REQUIRE_NONNULL(module.localReferences(sum.left));
  ZC_EXPECT(reference.local == local.local);
  ZC_EXPECT(reference.type == local.type);
  const auto& increment = ZC_REQUIRE_NONNULL(module.expressions(sum.right));
  ZC_EXPECT(increment.type == local.type);
  const auto& amount = ZC_REQUIRE_NONNULL(increment.value.integerValue());
  ZC_REQUIRE(amount.magnitude.size() == 1);
  ZC_EXPECT(amount.magnitude.asPtr()[0] == 1);
  ZC_REQUIRE(function.parameters.size() == 1);
  const auto& bound = ZC_REQUIRE_NONNULL(module.parameterReferences(condition.right));
  ZC_EXPECT(bound.parameter == function.parameters[0].key);
  ZC_EXPECT(bound.type == condition.operandType);
  ZC_EXPECT(module.sourceFiles().contains(sum.sourceSpan));
  ZC_REQUIRE(loop.body.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
  ZC_REQUIRE(scope.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(scope.statements[0]));
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(write.value != sum.node);
}

ZC_TEST("HIR pipeline lowers a two-arm scalar-literal conditional") {
  HirPipelineFixture fixture(
      "fn pick(c: bool) -> i32 { if (c) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& condition = ZC_REQUIRE_NONNULL(module.parameterReferences(branch.condition));
  ZC_EXPECT(condition.parameter == function.parameters[0].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  ZC_EXPECT(branchTerminator.discriminant.place().local() == mirFunction.locals[0].id);
  checkIntegerOperand(recursiveTestReturn(thenBlock), 1);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 2);
}

ZC_TEST("HIR pipeline lowers a two-arm parameter conditional") {
  HirPipelineFixture fixture(
      "fn choose(c: bool, a: i32, b: i32) -> i32 { if (c) { return a; } else { return b; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& condition = ZC_REQUIRE_NONNULL(module.parameterReferences(branch.condition));
  ZC_EXPECT(condition.parameter == function.parameters[0].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  const auto& thenRef = ZC_REQUIRE_NONNULL(module.parameterReferences(thenReturn.value));
  const auto& elseRef = ZC_REQUIRE_NONNULL(module.parameterReferences(elseReturn.value));
  ZC_EXPECT(thenRef.parameter == function.parameters[1].key);
  ZC_EXPECT(elseRef.parameter == function.parameters[2].key);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  ZC_EXPECT(branchTerminator.discriminant.place().local() == mirFunction.locals[0].id);
  ZC_EXPECT(recursiveTestReturn(thenBlock).place().local() == mirFunction.locals[1].id);
  ZC_EXPECT(recursiveTestReturn(elseBlock).place().local() == mirFunction.locals[2].id);
}

ZC_TEST("HIR pipeline lowers an equality-comparison conditional condition") {
  HirPipelineFixture fixture(
      "fn eq(a: i32, b: i32) -> i32 { if (a == b) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Eq);
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(comparison.operandType == left.type);
  const auto& right = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.right));
  ZC_EXPECT(right.parameter == function.parameters[1].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  checkIntegerOperand(recursiveTestReturn(thenBlock), 1);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 2);
  bool checkedComparison = false;
  for (const auto& block : mirFunction.blocks) {
    if (block.terminator.kind() != mir::MirTerminatorKind::SwitchInt) continue;
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != mir::MirRvalueKind::Comparison) continue;
      const auto& value = assignment.value.comparisonValue();
      ZC_EXPECT(value.op == mir::MirComparisonOperator::Eq);
      ZC_EXPECT(value.left.place().local() == mirFunction.locals[0].id);
      ZC_EXPECT(value.right.place().local() == mirFunction.locals[1].id);
      ZC_EXPECT(assignment.destination.local() == branchTerminator.discriminant.place().local());
      checkedComparison = true;
    }
  }
  ZC_EXPECT(checkedComparison);
}

ZC_TEST("HIR pipeline lowers a less-than relational conditional condition") {
  HirPipelineFixture fixture(
      "fn lt(a: i32, b: i32) -> i32 { if (a < b) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(comparison.operandType == left.type);
  const auto& right = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.right));
  ZC_EXPECT(right.parameter == function.parameters[1].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  checkIntegerOperand(recursiveTestReturn(thenBlock), 1);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 2);
  bool checkedComparison = false;
  for (const auto& block : mirFunction.blocks) {
    if (block.terminator.kind() != mir::MirTerminatorKind::SwitchInt) continue;
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != mir::MirRvalueKind::Comparison) continue;
      const auto& value = assignment.value.comparisonValue();
      ZC_EXPECT(value.op == mir::MirComparisonOperator::Lt);
      ZC_EXPECT(value.left.place().local() == mirFunction.locals[0].id);
      ZC_EXPECT(value.right.place().local() == mirFunction.locals[1].id);
      ZC_EXPECT(assignment.destination.local() == branchTerminator.discriminant.place().local());
      checkedComparison = true;
    }
  }
  ZC_EXPECT(checkedComparison);
}

ZC_TEST("HIR pipeline lowers a bool-literal conditional condition") {
  HirPipelineFixture fixture("fn pick() -> i32 { if (true) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& literal = ZC_REQUIRE_NONNULL(module.expressions(branch.condition));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(literal.value.booleanValue()));
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  checkIntegerOperand(recursiveTestReturn(thenBlock), 1);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 2);
}

ZC_TEST("HIR lowers an early return and preserves the fallthrough return") {
  HirPipelineFixture fixture("fn pick() -> i32 { if (1 < 2) { return 41; } return 7; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_EXPECT(!branch.elseBlock.isValid());
  const auto& early = armReturn(module, branch.thenBlock);
  const auto& fallthrough = ZC_REQUIRE_NONNULL(module.returns(body.statements.back()));
  ZC_EXPECT(early.resultType == fallthrough.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(fallthrough.value)).value, 7);
  const auto& condition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(condition.operation == checker::PrimitiveOperation::Lt);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(early.value)).value, 41);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  checkIntegerOperand(recursiveTestReturn(thenBlock), 41);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 7);
}

ZC_TEST("HIR pipeline lowers a leading-local early-return conditional") {
  HirPipelineFixture fixture(
      "fn pick() -> i32 { let a = 41; if (a > 0) { return a; } return 7; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_EXPECT(!branch.elseBlock.isValid());
  const auto& early = armReturn(module, branch.thenBlock);
  const auto& fallthrough = ZC_REQUIRE_NONNULL(module.returns(body.statements.back()));
  ZC_EXPECT(early.resultType == fallthrough.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(fallthrough.value)).value, 7);
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& local = module.locals()[0];
  const auto& earlyRef = ZC_REQUIRE_NONNULL(module.localReferences(early.value));
  const auto& condition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(condition.operation == checker::PrimitiveOperation::Gt);
  ZC_EXPECT(earlyRef.local == local.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(condition.left)).local == local.local);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  ZC_EXPECT(recursiveTestReturn(thenBlock).place().resultType() == local.type);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 7);
}

ZC_TEST("HIR conditional owns two parameter return blocks and a canonical Built MIR record") {
  HirPipelineFixture fixture(
      "fn choose(c: bool, a: i32, b: i32) -> i32 { if (c) { return a; } else { return b; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& condition = ZC_REQUIRE_NONNULL(module.parameterReferences(branch.condition));
  ZC_EXPECT(condition.parameter == function.parameters[0].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  const auto& thenRef = ZC_REQUIRE_NONNULL(module.parameterReferences(thenReturn.value));
  const auto& elseRef = ZC_REQUIRE_NONNULL(module.parameterReferences(elseReturn.value));
  ZC_EXPECT(thenRef.parameter == function.parameters[1].key);
  ZC_EXPECT(elseRef.parameter == function.parameters[2].key);
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(body.statements.size() == 1);
  ZC_EXPECT(body.statements[0] == branch.node);
  const auto mir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(mir.size() == 1);
  ZC_EXPECT(canonicalRecordForOwner(mir[0].builtMir(), function.definition,
                                    fixture.compilerSession()) != zc::none);
}

ZC_TEST("HIR parameter condition links two lexical literal returns") {
  HirPipelineFixture fixture(
      "fn pick(c: bool) -> i32 { if (c) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& condition = ZC_REQUIRE_NONNULL(module.parameterReferences(branch.condition));
  ZC_EXPECT(condition.parameter == function.parameters[0].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
}

ZC_TEST("HIR comparison condition links two lexical returns and a canonical Built MIR record") {
  HirPipelineFixture fixture(
      "fn eq(a: i32, b: i32) -> i32 { if (a == b) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Eq);
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(comparison.operandType == left.type);
  const auto& right = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.right));
  ZC_EXPECT(right.parameter == function.parameters[1].key);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
  const auto mir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(mir.size() == 1);
  ZC_EXPECT(canonicalRecordForOwner(mir[0].builtMir(), function.definition,
                                    fixture.compilerSession()) != zc::none);
}

ZC_TEST("HIR condition retains the parameter and literal comparison operands") {
  HirPipelineFixture fixture(
      "fn lt(a: i32) -> i32 { if (a < 5) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(comparison.operandType == left.type);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(comparison.right)).value, 5);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
}

ZC_TEST("HIR and Built MIR retain arithmetic within the selected return arm") {
  HirPipelineFixture fixture(
      "fn abs(x: i32) -> i32 { if (x < 0) { return 0 - x; } else { return x; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(comparison.operandType == left.type);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(comparison.right)).value, 0);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  const auto& difference = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(thenReturn.value));
  ZC_EXPECT(difference.operation == checker::PrimitiveOperation::Sub);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(difference.left)).value, 0);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(difference.right)).parameter ==
            function.parameters[0].key);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(elseReturn.value)).parameter ==
            function.parameters[0].key);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  bool subtracts = false;
  for (const auto& statement : thenBlock.statements) {
    if (statement.kind() != mir::MirStatementKind::Assign) continue;
    const auto& value = statement.assignmentValue().value;
    if (value.kind() != mir::MirRvalueKind::Arithmetic) continue;
    const auto& arithmetic = value.arithmeticValue();
    ZC_EXPECT(arithmetic.op == mir::MirArithmeticOperator::Sub);
    checkIntegerOperand(arithmetic.left, 0);
    ZC_EXPECT(arithmetic.right.place().local() == mirFunction.locals[0].id);
    subtracts = true;
  }
  ZC_EXPECT(subtracts);
  ZC_EXPECT(recursiveTestReturn(elseBlock).place().local() == mirFunction.locals[0].id);
}

ZC_TEST("HIR loop body owns a lexical write and publishes a canonical Built MIR record") {
  HirPipelineFixture fixture(
      "fn f(a: i32, cond: bool) -> i32 { mut x: i32 = 0; while (cond) { x = a; } return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.loops().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& loop = module.loops()[0];
  ZC_EXPECT(function.body == block.node);
  ZC_REQUIRE(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == loop.node);
  ZC_EXPECT(block.statements[2] == returnStatement.node);
  ZC_REQUIRE(loop.body.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
  ZC_REQUIRE(scope.statements.size() == 1);
  ZC_EXPECT(scope.statements[0] == write.node);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
  ZC_IF_SOME(mir, verified) {
    zc::Maybe<zc::Array<uint8_t>> record =
        canonicalRecordForOwner(mir, function.definition, fixture.compilerSession());
    ZC_EXPECT(record != zc::none);
  }
}

ZC_TEST("HIR links a field overwrite to its initializer and return projection") {
  HirPipelineFixture fixture(
      "struct Cell { mut value: i32, }\n"
      "fn entry() -> i32 { mut cell = Cell { value: 0 }; cell.value = 1; return cell.value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.localFieldProjections().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 2);
  ZC_EXPECT(module.localReferences().size() == 0);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& aggregate = module.aggregates()[0];
  const auto& write = module.localWrites()[0];
  const auto& writeLiteral = ZC_REQUIRE_NONNULL(module.expressions(write.value));
  checkIntegerValue(writeLiteral.value, 1);
  ZC_REQUIRE(aggregate.evaluatedElements.size() == 1);
  const auto& projection = module.localFieldProjections()[0];
  const auto& returnStatement = module.returns()[0];
  ZC_EXPECT(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == write.node);
  ZC_EXPECT(block.statements[2] == returnStatement.node);
  ZC_EXPECT(local.initializer == aggregate.node);
  ZC_EXPECT(write.field != zc::none);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(write.value == writeLiteral.node);
  ZC_EXPECT(projection.local == local.local);
  ZC_EXPECT(projection.field == ZC_ASSERT_NONNULL(write.field));
  ZC_EXPECT(returnStatement.value == projection.node);

  // Built MIR: the field overwrite lowers to a field-projection Overwrite
  // assignment and the return reads the same field place.
  const auto overwriteMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(overwriteMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> overwriteFunction;
  for (const auto& mirFunction : overwriteMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) overwriteFunction = mirFunction;
  }
  ZC_REQUIRE(overwriteFunction != zc::none);
  ZC_IF_SOME(mirFunction, overwriteFunction) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    const auto& overwrite = mirBlock.statements.back().assignmentValue();
    ZC_EXPECT(overwrite.initialization == mir::MirInitializationKind::Overwrite);
    ZC_REQUIRE(overwrite.destination.projections().size() == 1);
    ZC_EXPECT(overwrite.destination.projections()[0].kind() == mir::MirProjectionKind::Field);
    ZC_REQUIRE(mirBlock.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirBlock.terminator.returnValue().value) {
      ZC_REQUIRE(returnValue.place().projections().size() == 1);
      ZC_EXPECT(returnValue.place().projections()[0].kind() == mir::MirProjectionKind::Field);
    }
  }
}

ZC_TEST("HIR retains ordered overwrites of distinct fields") {
  HirPipelineFixture fixture(
      "struct Pair { mut left: i32, mut right: bool, }\n"
      "fn entry() -> i32 { mut pair = Pair { left: 0, right: false }; pair.left = 1; "
      "pair.right = true; return pair.left; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.localWrites().size() == 2);
  ZC_REQUIRE(module.localFieldProjections().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 4);
  const auto& local = module.locals()[0];
  const auto& firstWrite = module.localWrites()[0];
  const auto& secondWrite = module.localWrites()[1];
  const auto& projection = module.localFieldProjections()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(body.statements.size() == 4);
  ZC_EXPECT(body.statements[0] == local.node);
  ZC_EXPECT(body.statements[1] == firstWrite.node);
  ZC_EXPECT(body.statements[2] == secondWrite.node);
  ZC_EXPECT(body.statements[3] == returnStatement.node);
  ZC_EXPECT(firstWrite.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(secondWrite.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(firstWrite.field != secondWrite.field);
  ZC_EXPECT(projection.field == ZC_ASSERT_NONNULL(firstWrite.field));

  // Built MIR: aggregate init plus two distinct-field Overwrite assignments.
  const auto multiMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(multiMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> multiFunction;
  for (const auto& mirFunction : multiMir[0].builtMir().functions()) {
    if (mirFunction.owner == module.functions()[0].definition) multiFunction = mirFunction;
  }
  ZC_REQUIRE(multiFunction != zc::none);
  ZC_IF_SOME(mirFunction, multiFunction) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    size_t fieldOverwrites = 0;
    for (const auto& statement : mirBlock.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.projections().size() == 1 &&
          assignment.initialization == mir::MirInitializationKind::Overwrite)
        ++fieldOverwrites;
    }
    ZC_EXPECT(fieldOverwrites == 2);
  }
}

ZC_TEST("HIR initializes a field of an uninitialized local") {
  HirPipelineFixture fixture(
      "struct Cell { mut value: i32, }\n"
      "fn entry() -> i32 { mut cell: Cell; cell.value = 0; return cell.value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 0);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.localFieldProjections().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& local = module.locals()[0];
  const auto& write = module.localWrites()[0];
  const auto& writeLiteral = module.expressions()[0];
  const auto& projection = module.localFieldProjections()[0];
  const auto& returnStatement = module.returns()[0];
  ZC_EXPECT(local.initializer == zc::none);
  ZC_EXPECT(function.body == block.node);
  ZC_EXPECT(write.value == writeLiteral.node);
  ZC_EXPECT(block.statements.size() == 3);
  ZC_EXPECT(block.statements[0] == local.node);
  ZC_EXPECT(block.statements[1] == write.node);
  ZC_EXPECT(block.statements[2] == returnStatement.node);
  ZC_EXPECT(write.field != zc::none);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Initialize);
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(projection.local == local.local);
  ZC_EXPECT(projection.field == ZC_ASSERT_NONNULL(write.field));
  ZC_EXPECT(returnStatement.value == projection.node);

  // Built MIR: the write initializes the field place and the return reads it.
  const auto initMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(initMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> initFunction;
  for (const auto& mirFunction : initMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) initFunction = mirFunction;
  }
  ZC_REQUIRE(initFunction != zc::none);
  ZC_IF_SOME(mirFunction, initFunction) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& mirBlock = mirFunction.blocks[0];
    ZC_REQUIRE(mirBlock.statements.size() == 2);
    const auto& initialization = mirBlock.statements[1].assignmentValue();
    ZC_EXPECT(initialization.initialization == mir::MirInitializationKind::Initialize);
    ZC_REQUIRE(initialization.destination.projections().size() == 1);
    ZC_EXPECT(initialization.destination.projections()[0].kind() == mir::MirProjectionKind::Field);
  }
}

ZC_TEST("HIR distinguishes the first field write from the subsequent overwrite") {
  HirPipelineFixture fixture(
      "struct Cell { mut value: i32, }\n"
      "fn entry() -> i32 { mut cell: Cell; cell.value = 0; cell.value = 1; return cell.value; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.localWrites().size() == 2);
  const auto& local = module.locals()[0];
  const auto& firstWrite = module.localWrites()[0];
  const auto& secondWrite = module.localWrites()[1];
  const auto& projection = module.localFieldProjections()[0];
  const auto& returnStatement = module.returns()[0];
  ZC_EXPECT(firstWrite.kind == HirLocalWriteKind::Initialize);
  ZC_EXPECT(secondWrite.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(firstWrite.local == local.local);
  ZC_EXPECT(firstWrite.field == secondWrite.field);
  ZC_EXPECT(projection.field == ZC_REQUIRE_NONNULL(secondWrite.field));
  ZC_EXPECT(returnStatement.value == projection.node);
}

ZC_TEST("Built MIR comparison rvalue byte oracle is stable and mutation sensitive") {
  HirPipelineFixture fixture(
      "fn eq(a: i32, b: i32) -> i32 { if (a == b) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();

  // Locate the one canonical function record that carries the Comparison rvalue.
  // The record is produced by the live canonical encoder; no bytes are fabricated.
  zc::Maybe<zc::Array<uint8_t>> comparisonRecord;
  ZC_IF_SOME(mir, verified) {
    comparisonRecord = canonicalRecordForOwner(mir, function.definition, fixture.compilerSession());
  }
  ZC_REQUIRE(comparisonRecord != zc::none);

  // Frame the live record and derive its digest from the live encoder. The
  // Comparison rvalue encodes tag 0x03, operator 0x01 (Eq), then two Copy
  // operands (0x01) and the bool result type; find that exact byte window.
  auto framedDigest = [](zc::ArrayPtr<const uint8_t> record) -> zc::String {
    uint8_t moduleKey[32];
    for (auto& value : moduleKey) value = uint8_t{0};
    ZC_IF_SOME(fingerprint, identity::Sha256Digest::fromBytes(zc::arrayPtr(moduleKey))) {
      const uint8_t moduleId[] = {0xa1};
      zc::Vector<zc::Array<uint8_t>> records;
      records.add(zc::heapArray(record));
      auto encoded = mir::MirRevisionCodec::encodeBuiltFramed(
          fingerprint, zc::arrayPtr(moduleId), fingerprint, fingerprint, fingerprint,
          records.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
      ZC_REQUIRE(encoded != zc::none);
      auto digest = identity::sha256(ZC_REQUIRE_NONNULL(encoded).asPtr());
      ZC_REQUIRE(digest != zc::none);
      return zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
    }
    ZC_FAIL_REQUIRE("invalid digest fixture");
  };

  zc::Array<uint8_t> record = zc::mv(ZC_REQUIRE_NONNULL(comparisonRecord));
  zc::Maybe<size_t> comparisonOffset;
  for (size_t i = 0; i + 2 < record.size(); ++i) {
    if (record[i] == 0x03 && record[i + 1] == 0x01 && record[i + 2] == 0x01) {
      ZC_REQUIRE(comparisonOffset == zc::none);
      comparisonOffset = i;
    }
  }
  ZC_REQUIRE(comparisonOffset != zc::none);
  const size_t comparisonKind = ZC_REQUIRE_NONNULL(comparisonOffset);
  const size_t operatorByte = comparisonKind + 1;
  const size_t leftOperandKind = comparisonKind + 2;
  ZC_REQUIRE(record[comparisonKind] == 0x03);
  ZC_REQUIRE(record[operatorByte] == 0x01);
  ZC_REQUIRE(record[leftOperandKind] == 0x01);

  const auto baseline = framedDigest(record.asPtr());

  // Mutating the comparison operator changes the derived digest.
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[operatorByte] = 0x02;
    ZC_EXPECT(framedDigest(mutated.asPtr()) != baseline);
  }
  // Mutating the left operand kind (Copy -> Move) changes the derived digest.
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[leftOperandKind] = 0x02;
    ZC_EXPECT(framedDigest(mutated.asPtr()) != baseline);
  }
  // Re-framing the unmutated record reproduces the same digest exactly.
  ZC_EXPECT(framedDigest(record.asPtr()) == baseline);
}

ZC_TEST(
    "Built MIR less-than comparison rvalue emits the Lt operator byte through the live encoder") {
  HirPipelineFixture fixture(
      "fn lt(a: i32, b: i32) -> i32 { if (a < b) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();

  // Pull the live canonical function record for the `a < b` function; no bytes
  // are fabricated.
  zc::Maybe<zc::Array<uint8_t>> comparisonRecord;
  ZC_IF_SOME(mir, verified) {
    comparisonRecord = canonicalRecordForOwner(mir, function.definition, fixture.compilerSession());
  }
  ZC_REQUIRE(comparisonRecord != zc::none);

  auto framedDigest = [](zc::ArrayPtr<const uint8_t> record) -> zc::String {
    uint8_t moduleKey[32];
    for (auto& value : moduleKey) value = uint8_t{0};
    ZC_IF_SOME(fingerprint, identity::Sha256Digest::fromBytes(zc::arrayPtr(moduleKey))) {
      const uint8_t moduleId[] = {0xa1};
      zc::Vector<zc::Array<uint8_t>> records;
      records.add(zc::heapArray(record));
      auto encoded = mir::MirRevisionCodec::encodeBuiltFramed(
          fingerprint, zc::arrayPtr(moduleId), fingerprint, fingerprint, fingerprint,
          records.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
      ZC_REQUIRE(encoded != zc::none);
      auto digest = identity::sha256(ZC_REQUIRE_NONNULL(encoded).asPtr());
      ZC_REQUIRE(digest != zc::none);
      return zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
    }
    ZC_FAIL_REQUIRE("invalid digest fixture");
  };

  // The Comparison rvalue encodes tag 0x03, operator 0x03 (Lt), then two Copy
  // operands (0x01); find that exact byte window in the live record.
  zc::Array<uint8_t> record = zc::mv(ZC_REQUIRE_NONNULL(comparisonRecord));
  zc::Maybe<size_t> comparisonOffset;
  for (size_t i = 0; i + 2 < record.size(); ++i) {
    if (record[i] == 0x03 && record[i + 1] == 0x03 && record[i + 2] == 0x01) {
      ZC_REQUIRE(comparisonOffset == zc::none);
      comparisonOffset = i;
    }
  }
  ZC_REQUIRE(comparisonOffset != zc::none);
  const size_t comparisonKind = ZC_REQUIRE_NONNULL(comparisonOffset);
  const size_t operatorByte = comparisonKind + 1;
  // The operator byte is the new Lt tag emitted by the live encoder.
  ZC_REQUIRE(record[operatorByte] == 0x03);

  const auto baseline = framedDigest(record.asPtr());
  // Mutating the Lt operator byte to any other operator changes the digest, and
  // re-framing the unmutated record reproduces it exactly.
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[operatorByte] = 0x01;
    ZC_EXPECT(framedDigest(mutated.asPtr()) != baseline);
  }
  ZC_EXPECT(framedDigest(record.asPtr()) == baseline);
}

ZC_TEST("HIR pipeline lowers a parameter-and-literal relational conditional condition") {
  HirPipelineFixture fixture(
      "fn lt(a: i32) -> i32 { if (a < 5) { return 1; } else { return 2; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& branch = module.ifStatements()[0];
  const auto& comparison = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  const auto& left = ZC_REQUIRE_NONNULL(module.parameterReferences(comparison.left));
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(comparison.operandType == left.type);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(comparison.right)).value, 5);
  const auto& thenReturn = armReturn(module, branch.thenBlock);
  const auto& elseReturn = armReturn(module, branch.elseBlock);
  ZC_EXPECT(thenReturn.resultType == function.resultType);
  ZC_EXPECT(elseReturn.resultType == function.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 2);
  const auto& mirFunction = recursiveTestMir(fixture, function.definition);
  const auto& branchTerminator = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(branchTerminator.arms.size() == 1);
  const auto& thenBlock = recursiveTestMirBlock(mirFunction, branchTerminator.arms[0].target);
  const auto& elseBlock = recursiveTestMirBlock(mirFunction, branchTerminator.defaultTarget);
  checkIntegerOperand(recursiveTestReturn(thenBlock), 1);
  checkIntegerOperand(recursiveTestReturn(elseBlock), 2);
  bool checkedComparison = false;
  for (const auto& block : mirFunction.blocks) {
    if (block.terminator.kind() != mir::MirTerminatorKind::SwitchInt) continue;
    for (const auto& statement : block.statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() != mir::MirRvalueKind::Comparison) continue;
      const auto& value = assignment.value.comparisonValue();
      ZC_EXPECT(value.op == mir::MirComparisonOperator::Lt);
      ZC_EXPECT(value.left.place().local() == mirFunction.locals[0].id);
      checkIntegerOperand(value.right, 5);
      ZC_EXPECT(assignment.destination.local() == branchTerminator.discriminant.place().local());
      checkedComparison = true;
    }
  }
  ZC_EXPECT(checkedComparison);
}

ZC_TEST("HIR pipeline lowers a return-position relational comparison") {
  HirPipelineFixture fixture("fn lt(a: i32, b: i32) -> bool { return a < b; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // The comparison result is returned directly: no conditional is produced, only
  // the comparison node plus its two operand parameter references.
  ZC_REQUIRE(module.conditionals().size() == 0);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 2);
  ZC_REQUIRE(module.expressions().size() == 0);
  const auto& function = module.functions()[0];
  const auto& equality = module.primitiveBinaryOperations()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& left = module.parameterReferences()[0];
  const auto& right = module.parameterReferences()[1];
  // The return statement feeds the comparison node directly (no conditional).
  ZC_EXPECT(returnStatement.value == equality.node);
  ZC_EXPECT(equality.left == left.node);
  ZC_EXPECT(equality.right == right.node);
  ZC_EXPECT(equality.operation == checker::PrimitiveOperation::Lt);
  ZC_EXPECT(left.parameter == function.parameters[0].key);
  ZC_EXPECT(right.parameter == function.parameters[1].key);
  ZC_EXPECT(equality.operandType == function.parameters[0].type);
  ZC_EXPECT(equality.type == function.resultType);

  // The body lowers to a single block: StorageLive(result), Assign(result =
  // a < b), then Return(placeUse(result)). No branching.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lt;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lt = mirFunction;
  }
  ZC_REQUIRE(lt != zc::none);
  ZC_IF_SOME(mirFunction, lt) {
    // Two parameter locals (a, b) plus the bool function result. No temporary is
    // needed because the comparison writes the result local directly.
    ZC_REQUIRE(mirFunction.locals.size() == 3);
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    ZC_REQUIRE(mirFunction.blocks[0].statements.size() == 2);
    ZC_EXPECT(mirFunction.blocks[0].statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirFunction.blocks[0].statements[1].kind() == mir::MirStatementKind::Assign);
    const auto& compareAssign = mirFunction.blocks[0].statements[1].assignmentValue();
    ZC_REQUIRE(compareAssign.value.kind() == mir::MirRvalueKind::Comparison);
    const auto& comparison = compareAssign.value.comparisonValue();
    ZC_EXPECT(comparison.op == mir::MirComparisonOperator::Lt);
    ZC_EXPECT(comparison.left.place().local() == mirFunction.locals[0].id);
    ZC_EXPECT(comparison.right.place().local() == mirFunction.locals[1].id);
    // The assignment initializes the function-result local (the third local).
    ZC_EXPECT(compareAssign.destination.local() == mirFunction.locals[2].id);
    // The single block returns the result local directly.
    ZC_REQUIRE(mirFunction.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirFunction.blocks[0].terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == mirFunction.locals[2].id);
    }
  }
}

ZC_TEST("HIR pipeline lowers all six relational operators in return position") {
  struct Case final {
    zc::StringPtr source;
    checker::PrimitiveOperation operation;
    mir::MirComparisonOperator mirOperator;
  };
  const Case cases[] = {{"fn f(a: i32, b: i32) -> bool { return a == b; }"_zc,
                         checker::PrimitiveOperation::Eq, mir::MirComparisonOperator::Eq},
                        {"fn f(a: i32, b: i32) -> bool { return a != b; }"_zc,
                         checker::PrimitiveOperation::Ne, mir::MirComparisonOperator::Ne},
                        {"fn f(a: i32, b: i32) -> bool { return a < b; }"_zc,
                         checker::PrimitiveOperation::Lt, mir::MirComparisonOperator::Lt},
                        {"fn f(a: i32, b: i32) -> bool { return a <= b; }"_zc,
                         checker::PrimitiveOperation::Le, mir::MirComparisonOperator::Le},
                        {"fn f(a: i32, b: i32) -> bool { return a > b; }"_zc,
                         checker::PrimitiveOperation::Gt, mir::MirComparisonOperator::Gt},
                        {"fn f(a: i32, b: i32) -> bool { return a >= b; }"_zc,
                         checker::PrimitiveOperation::Ge, mir::MirComparisonOperator::Ge}};
  for (const auto& testCase : cases) {
    HirPipelineFixture fixture(testCase.source);
    const auto& module = fixture.hirModule();
    ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
    ZC_REQUIRE(module.conditionals().size() == 0);
    ZC_EXPECT(module.primitiveBinaryOperations()[0].operation == testCase.operation);
    const auto& function = module.functions()[0];
    const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
    ZC_REQUIRE(builtMir.size() == 1);
    zc::Maybe<const mir::MirFunction&> lowered;
    for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
      if (mirFunction.owner == function.definition) lowered = mirFunction;
    }
    ZC_REQUIRE(lowered != zc::none);
    ZC_IF_SOME(mirFunction, lowered) {
      const auto& compareAssign = mirFunction.blocks[0].statements[1].assignmentValue();
      ZC_REQUIRE(compareAssign.value.kind() == mir::MirRvalueKind::Comparison);
      ZC_EXPECT(compareAssign.value.comparisonValue().op == testCase.mirOperator);
    }
  }
}

ZC_TEST("HIR pipeline lowers a return-position arithmetic operation") {
  HirPipelineFixture fixture("fn add(a: i32, b: i32) -> i32 { return a + b; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // The arithmetic result is returned directly: one primitive-binary node plus
  // its two operand parameter references; no conditional.
  ZC_REQUIRE(module.conditionals().size() == 0);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 2);
  ZC_REQUIRE(module.expressions().size() == 0);
  const auto& function = module.functions()[0];
  const auto& arithmetic = module.primitiveBinaryOperations()[0];
  const auto& returnStatement = module.returns()[0];
  ZC_EXPECT(returnStatement.value == arithmetic.node);
  ZC_EXPECT(arithmetic.operation == checker::PrimitiveOperation::Add);
  // The result type is the operand type, not bool.
  ZC_EXPECT(arithmetic.operandType == function.parameters[0].type);
  ZC_EXPECT(arithmetic.type == function.resultType);
  ZC_EXPECT(arithmetic.type == arithmetic.operandType);

  // The body lowers to a single block: StorageLive(result), Assign(result =
  // a + b), then Return(placeUse(result)). The assignment carries an Arithmetic
  // rvalue whose result type is the operand type.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> add;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) add = mirFunction;
  }
  ZC_REQUIRE(add != zc::none);
  ZC_IF_SOME(mirFunction, add) {
    ZC_REQUIRE(mirFunction.locals.size() == 3);
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    ZC_REQUIRE(mirFunction.blocks[0].statements.size() == 2);
    ZC_EXPECT(mirFunction.blocks[0].statements[0].kind() == mir::MirStatementKind::StorageLive);
    ZC_EXPECT(mirFunction.blocks[0].statements[1].kind() == mir::MirStatementKind::Assign);
    const auto& addAssign = mirFunction.blocks[0].statements[1].assignmentValue();
    ZC_REQUIRE(addAssign.value.kind() == mir::MirRvalueKind::Arithmetic);
    const auto& arithmeticValue = addAssign.value.arithmeticValue();
    ZC_EXPECT(arithmeticValue.op == mir::MirArithmeticOperator::Add);
    ZC_EXPECT(arithmeticValue.left.place().local() == mirFunction.locals[0].id);
    ZC_EXPECT(arithmeticValue.right.place().local() == mirFunction.locals[1].id);
    // The result type equals the operand type (i32), never bool.
    ZC_EXPECT(arithmeticValue.resultType == function.resultType);
    ZC_EXPECT(addAssign.destination.local() == mirFunction.locals[2].id);
    ZC_REQUIRE(mirFunction.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_IF_SOME(returnValue, mirFunction.blocks[0].terminator.returnValue().value) {
      ZC_EXPECT(returnValue.place().local() == mirFunction.locals[2].id);
    }
  }
}

ZC_TEST("HIR pipeline lowers all twelve arithmetic and bitwise operators in return position") {
  struct Case final {
    zc::StringPtr source;
    checker::PrimitiveOperation operation;
    mir::MirArithmeticOperator mirOperator;
  };
  const Case cases[] = {{"fn f(a: i32, b: i32) -> i32 { return a + b; }"_zc,
                         checker::PrimitiveOperation::Add, mir::MirArithmeticOperator::Add},
                        {"fn f(a: i32, b: i32) -> i32 { return a - b; }"_zc,
                         checker::PrimitiveOperation::Sub, mir::MirArithmeticOperator::Sub},
                        {"fn f(a: i32, b: i32) -> i32 { return a * b; }"_zc,
                         checker::PrimitiveOperation::Mul, mir::MirArithmeticOperator::Mul},
                        {"fn f(a: i32, b: i32) -> i32 { return a / b; }"_zc,
                         checker::PrimitiveOperation::Div, mir::MirArithmeticOperator::Div},
                        {"fn f(a: i32, b: i32) -> i32 { return a % b; }"_zc,
                         checker::PrimitiveOperation::Rem, mir::MirArithmeticOperator::Rem},
                        {"fn f(a: i32, b: i32) -> i32 { return a ** b; }"_zc,
                         checker::PrimitiveOperation::Pow, mir::MirArithmeticOperator::Pow},
                        {"fn f(a: i32, b: i32) -> i32 { return a << b; }"_zc,
                         checker::PrimitiveOperation::Shl, mir::MirArithmeticOperator::Shl},
                        {"fn f(a: i32, b: i32) -> i32 { return a >> b; }"_zc,
                         checker::PrimitiveOperation::Shr, mir::MirArithmeticOperator::Shr},
                        {"fn f(a: i32, b: i32) -> i32 { return a >>> b; }"_zc,
                         checker::PrimitiveOperation::UShr, mir::MirArithmeticOperator::UShr},
                        {"fn f(a: i32, b: i32) -> i32 { return a & b; }"_zc,
                         checker::PrimitiveOperation::BitAnd, mir::MirArithmeticOperator::BitAnd},
                        {"fn f(a: i32, b: i32) -> i32 { return a | b; }"_zc,
                         checker::PrimitiveOperation::BitOr, mir::MirArithmeticOperator::BitOr},
                        {"fn f(a: i32, b: i32) -> i32 { return a ^ b; }"_zc,
                         checker::PrimitiveOperation::BitXor, mir::MirArithmeticOperator::BitXor}};
  for (const auto& testCase : cases) {
    HirPipelineFixture fixture(testCase.source);
    const auto& module = fixture.hirModule();
    ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
    ZC_REQUIRE(module.conditionals().size() == 0);
    ZC_EXPECT(module.primitiveBinaryOperations()[0].operation == testCase.operation);
    const auto& function = module.functions()[0];
    const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
    ZC_REQUIRE(builtMir.size() == 1);
    zc::Maybe<const mir::MirFunction&> lowered;
    for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
      if (mirFunction.owner == function.definition) lowered = mirFunction;
    }
    ZC_REQUIRE(lowered != zc::none);
    ZC_IF_SOME(mirFunction, lowered) {
      const auto& addAssign = mirFunction.blocks[0].statements[1].assignmentValue();
      ZC_REQUIRE(addAssign.value.kind() == mir::MirRvalueKind::Arithmetic);
      ZC_EXPECT(addAssign.value.arithmeticValue().op == testCase.mirOperator);
    }
  }
}

ZC_TEST("Built MIR arithmetic rvalue byte oracle is stable and mutation sensitive") {
  HirPipelineFixture fixture("fn add(a: i32, b: i32) -> i32 { return a + b; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();

  // Pull the live canonical function record for the `a + b` function; no bytes
  // are fabricated. The Arithmetic rvalue encodes tag 0x04, operator 0x01 (Add),
  // then two Copy operands (0x01) and the operand result type.
  zc::Maybe<zc::Array<uint8_t>> arithmeticRecord;
  ZC_IF_SOME(mir, verified) {
    arithmeticRecord = canonicalRecordForOwner(mir, function.definition, fixture.compilerSession());
  }
  ZC_REQUIRE(arithmeticRecord != zc::none);

  auto framedDigest = [](zc::ArrayPtr<const uint8_t> record) -> zc::String {
    uint8_t moduleKey[32];
    for (auto& value : moduleKey) value = uint8_t{0};
    ZC_IF_SOME(fingerprint, identity::Sha256Digest::fromBytes(zc::arrayPtr(moduleKey))) {
      const uint8_t moduleId[] = {0xa1};
      zc::Vector<zc::Array<uint8_t>> records;
      records.add(zc::heapArray(record));
      auto encoded = mir::MirRevisionCodec::encodeBuiltFramed(
          fingerprint, zc::arrayPtr(moduleId), fingerprint, fingerprint, fingerprint,
          records.asPtr(), zc::ArrayPtr<const zc::Array<uint8_t>>());
      ZC_REQUIRE(encoded != zc::none);
      auto digest = identity::sha256(ZC_REQUIRE_NONNULL(encoded).asPtr());
      ZC_REQUIRE(digest != zc::none);
      return zc::encodeHex(ZC_REQUIRE_NONNULL(digest).bytes());
    }
    ZC_FAIL_REQUIRE("invalid digest fixture");
  };

  zc::Array<uint8_t> record = zc::mv(ZC_REQUIRE_NONNULL(arithmeticRecord));
  zc::Maybe<size_t> arithmeticOffset;
  for (size_t i = 0; i + 2 < record.size(); ++i) {
    if (record[i] == 0x04 && record[i + 1] == 0x01 && record[i + 2] == 0x01) {
      ZC_REQUIRE(arithmeticOffset == zc::none);
      arithmeticOffset = i;
    }
  }
  ZC_REQUIRE(arithmeticOffset != zc::none);
  const size_t arithmeticKind = ZC_REQUIRE_NONNULL(arithmeticOffset);
  const size_t operatorByte = arithmeticKind + 1;
  const size_t leftOperandKind = arithmeticKind + 2;
  ZC_REQUIRE(record[arithmeticKind] == 0x04);
  // The operator byte is the Add tag emitted by the live encoder.
  ZC_REQUIRE(record[operatorByte] == 0x01);
  ZC_REQUIRE(record[leftOperandKind] == 0x01);

  const auto baseline = framedDigest(record.asPtr());
  // Mutating the arithmetic operator byte to any other operator changes the
  // digest, and re-framing the unmutated record reproduces it exactly.
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[operatorByte] = 0x02;
    ZC_EXPECT(framedDigest(mutated.asPtr()) != baseline);
  }
  // Mutating the rvalue kind byte (Arithmetic -> Comparison) changes the digest.
  {
    auto mutated = zc::heapArray(record.asPtr());
    mutated[arithmeticKind] = 0x03;
    ZC_EXPECT(framedDigest(mutated.asPtr()) != baseline);
  }
  ZC_EXPECT(framedDigest(record.asPtr()) == baseline);
}

ZC_TEST("HIR pipeline lowers a scalar-return inherent method to a receiver MIR local") {
  // The flat scalar-return method body (`fn get(this) -> i32 { return 7; }`)
  // is the first inherent method shape to reach Built MIR. The method lowers as
  // a function whose source definition kind is Method and whose single leading
  // local is the implicit `this` receiver parameter; the admitted scalar body
  // never reads it and the entry block returns the scalar constant directly.
  HirPipelineFixture fixture(
      "struct Cell {\n"
      "  value: i32,\n"
      "  fn get(this) -> i32 { return 7; }\n"
      "}\n"
      "fn entry() -> i32 { return 0; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  zc::Maybe<const HirFunctionDeclaration&> method;
  for (const auto& function : module.functions()) {
    if (function.receiver != zc::none) method = function;
  }
  ZC_REQUIRE(method != zc::none);
  const auto& methodDecl = ZC_ASSERT_NONNULL(method);
  ZC_REQUIRE(methodDecl.parameters.size() == 0);
  ZC_REQUIRE(methodDecl.receiver != zc::none);

  const auto builtMirModules = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMirModules.size() == 1);
  zc::Maybe<const mir::MirFunction&> mirMethod;
  for (const auto& function : builtMirModules[0].builtMir().functions()) {
    if (function.owner == methodDecl.definition) mirMethod = function;
  }
  ZC_REQUIRE(mirMethod != zc::none);
  ZC_IF_SOME(function, mirMethod) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_EXPECT(function.kind == mir::MirFunctionKind::Function);
    ZC_EXPECT(function.resultType == methodDecl.resultType);
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].id.ordinal() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_IF_SOME(receiver, methodDecl.receiver) {
      ZC_EXPECT(function.locals[0].type == receiver.type);
    }
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].statements.size() == 0);
    const auto& terminator = function.blocks[0].terminator;
    ZC_EXPECT(terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, terminator.returnValue().value) {
      ZC_EXPECT(operand.kind() == mir::MirOperandKind::Constant);
      ZC_EXPECT(operand.constantValue().type == methodDecl.resultType);
      ZC_EXPECT(operand.constantValue().value.tag() ==
                checker::signature::CanonicalConstValueTag::Integer);
    }
  }
}

ZC_TEST("HIR pipeline lowers a discarded unit receiver call and a parameter-RHS void field write") {
  // The void vertical: a mutating unit method writes `this.value` from its
  // ordinary parameter and ends without a return; the caller discards the
  // mutable receiver-call statement and then reads the field through a trailing
  // shared receiver call. The discarded call node lives directly in the block
  // statement list, the write value is a pooled parameter reference, and the
  // void method owns no HirReturnStatement. MIR gives the setter a value-less
  // Return and the caller three blocks with two distinct borrows of one owner.
  HirPipelineFixture fixture(
      "struct Cell {\n"
      "  value: i32,\n"
      "  mutating fn set(this, x: i32) { this.value = x; }\n"
      "  fn get(this) -> i32 { return this.value; }\n"
      "}\n"
      "fn entry() -> i32 {\n"
      "  mut cell = Cell { value: 0 };\n"
      "  cell.set(42);\n"
      "  return cell.get();\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.blocks().size() == 3);
  // get and entry each own a return; the void set owns none.
  ZC_REQUIRE(module.returns().size() == 2);
  ZC_REQUIRE(module.parameterFieldWrites().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.receiverCalls().size() == 2);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 2);

  zc::Maybe<const HirFunctionDeclaration&> entryDecl;
  zc::Maybe<const HirFunctionDeclaration&> setDecl;
  zc::Maybe<const HirFunctionDeclaration&> getDecl;
  for (const auto& function : module.functions()) {
    if (function.receiver == zc::none) {
      entryDecl = function;
    } else if (function.parameters.size() == 1) {
      setDecl = function;
    } else {
      getDecl = function;
    }
  }
  ZC_REQUIRE(entryDecl != zc::none);
  ZC_REQUIRE(setDecl != zc::none);
  ZC_REQUIRE(getDecl != zc::none);
  const auto& entry = ZC_ASSERT_NONNULL(entryDecl);
  const auto& set = ZC_ASSERT_NONNULL(setDecl);
  const auto& get = ZC_ASSERT_NONNULL(getDecl);
  ZC_EXPECT(set.resultType != get.resultType);
  ZC_EXPECT(get.resultType == entry.resultType);

  const auto blockFor = [&](const HirFunctionDeclaration& declaration) -> const HirBlockStatement& {
    for (const auto& block : module.blocks()) {
      if (block.node == declaration.body) return block;
    }
    ZC_FAIL_REQUIRE("missing body block");
  };
  const auto& setBlock = blockFor(set);
  const auto& entryBlock = blockFor(entry);

  // Setter block is the single parameter-RHS field write; its value node names
  // the pooled x parameter reference.
  ZC_REQUIRE(setBlock.statements.size() == 1);
  const auto& write = module.parameterFieldWrites()[0];
  const auto& parameterReference = module.parameterReferences()[0];
  ZC_EXPECT(setBlock.statements[0] == write.node);
  ZC_EXPECT(write.value == parameterReference.node);
  ZC_EXPECT(write.type == parameterReference.type);
  ZC_IF_SOME(receiver, set.receiver) { ZC_EXPECT(write.parameter == receiver.key); }
  ZC_EXPECT(parameterReference.parameter == set.parameters[0].key);

  // Entry block is [local, discarded-set-call, trailing-return]; the discarded
  // call node is referenced only from the statement list.
  const auto& local = module.locals()[0];
  ZC_REQUIRE(entryBlock.statements.size() == 3);
  ZC_EXPECT(entryBlock.statements[0] == local.node);
  const HirNodeId setCallNode = entryBlock.statements[1];
  const HirNodeId entryReturnNode = entryBlock.statements[2];
  zc::Maybe<const HirReturnStatement&> entryReturn;
  for (const auto& statement : module.returns()) {
    if (statement.node == entryReturnNode) entryReturn = statement;
  }
  ZC_REQUIRE(entryReturn != zc::none);
  const HirNodeId getCallNode = ZC_ASSERT_NONNULL(entryReturn).value;

  zc::Maybe<const HirReceiverCallExpression&> setCall;
  zc::Maybe<const HirReceiverCallExpression&> getCall;
  for (const auto& call : module.receiverCalls()) {
    if (call.node == setCallNode) {
      setCall = call;
    } else if (call.node == getCallNode) {
      getCall = call;
    }
  }
  ZC_REQUIRE(setCall != zc::none);
  ZC_REQUIRE(getCall != zc::none);
  const auto& setReceiverCall = ZC_ASSERT_NONNULL(setCall);
  const auto& getReceiverCall = ZC_ASSERT_NONNULL(getCall);
  // The discarded call is a mutable, unit-resulting one-argument call; the
  // trailing call is a shared, zero-argument i32 call.
  ZC_EXPECT(setReceiverCall.resultType == set.resultType);
  ZC_EXPECT(setReceiverCall.receiverMode == checker::checked::ReceiverMode::Mutable);
  ZC_REQUIRE(setReceiverCall.receiverAdjustments.size() == 1);
  ZC_EXPECT(setReceiverCall.receiverAdjustments[0] ==
            checker::checked::ReceiverAdjustmentStep::BorrowMutable);
  ZC_REQUIRE(setReceiverCall.arguments.size() == 1);
  const auto argumentNode = ZC_REQUIRE_NONNULL(setReceiverCall.arguments[0].expression);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(argumentNode)).value, 42);
  ZC_EXPECT(getReceiverCall.resultType == get.resultType);
  ZC_EXPECT(getReceiverCall.receiverMode == checker::checked::ReceiverMode::Shared);
  ZC_REQUIRE(getReceiverCall.receiverAdjustments.size() == 1);
  ZC_EXPECT(getReceiverCall.receiverAdjustments[0] ==
            checker::checked::ReceiverAdjustmentStep::BorrowShared);
  ZC_EXPECT(getReceiverCall.arguments.size() == 0);
  // Each call borrows the same owner local through its own distinct reference.
  ZC_REQUIRE(module.localReferences().size() == 2);
  ZC_EXPECT(setReceiverCall.receiver == module.localReferences()[0].node);
  ZC_EXPECT(getReceiverCall.receiver == module.localReferences()[1].node);
  ZC_EXPECT(module.localReferences()[0].local == local.local);
  ZC_EXPECT(module.localReferences()[1].local == local.local);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  ZC_REQUIRE(builtMir.size() == 1);
  const auto mirFunctionFor = [&](identity::DefId owner) -> zc::Maybe<const mir::MirFunction&> {
    for (const auto& function : builtMir[0].builtMir().functions()) {
      if (function.owner == owner) return function;
    }
    return zc::none;
  };
  zc::Maybe<const mir::MirFunction&> mirSet = mirFunctionFor(set.definition);
  zc::Maybe<const mir::MirFunction&> mirGet = mirFunctionFor(get.definition);
  zc::Maybe<const mir::MirFunction&> mirEntry = mirFunctionFor(entry.definition);
  ZC_REQUIRE(mirSet != zc::none);
  ZC_REQUIRE(mirGet != zc::none);
  ZC_REQUIRE(mirEntry != zc::none);

  // Setter: two leading parameter locals, one projected Overwrite Assign copying
  // the x parameter, and a value-less Unit Return.
  ZC_IF_SOME(function, mirSet) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_EXPECT(function.resultType == set.resultType);
    ZC_REQUIRE(function.locals.size() == 2);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Parameter);
    ZC_REQUIRE(function.blocks.size() == 1);
    const auto& block = function.blocks[0];
    ZC_REQUIRE(block.statements.size() == 1);
    ZC_EXPECT(block.statements[0].kind() == mir::MirStatementKind::Assign);
    const auto& assignment = block.statements[0].assignmentValue();
    ZC_EXPECT(assignment.initialization == mir::MirInitializationKind::Overwrite);
    ZC_EXPECT(assignment.destination.local() == function.locals[0].id);
    ZC_REQUIRE(assignment.destination.projections().size() == 2);
    ZC_EXPECT(assignment.destination.projections()[0].kind() ==
              mir::MirProjectionKind::Dereference);
    ZC_EXPECT(assignment.destination.projections()[1].kind() == mir::MirProjectionKind::Field);
    ZC_EXPECT(assignment.value.kind() == mir::MirRvalueKind::Use);
    const auto& rhsOperand = assignment.value.useValue().operand;
    ZC_EXPECT(rhsOperand.kind() != mir::MirOperandKind::Constant);
    ZC_EXPECT(rhsOperand.place().local() == function.locals[1].id);
    ZC_EXPECT(rhsOperand.place().projections().size() == 0);
    ZC_EXPECT(block.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_EXPECT(block.terminator.returnValue().value == zc::none);
  }

  // Caller: five locals and three dense blocks; two distinct borrows of the same
  // owner, the unread Unit destination of set, and a valued i32 Return of get.
  ZC_IF_SOME(function, mirEntry) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Function);
    ZC_REQUIRE(function.locals.size() == 5);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::UserLocal);
    for (size_t index = 1; index < function.locals.size(); ++index) {
      ZC_EXPECT(function.locals[index].kind == mir::MirLocalKind::Temporary);
    }
    ZC_REQUIRE(function.blocks.size() == 3);
    const auto& first = function.blocks[0];
    const auto& second = function.blocks[1];
    const auto& third = function.blocks[2];

    ZC_REQUIRE(first.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& setMirCall = first.terminator.callValue();
    ZC_EXPECT(setMirCall.callee.isSourceFor(set.definition));
    ZC_EXPECT(setMirCall.effect.kind() == mir::MirCallEffectKind::ActivateMutableReceiver);
    ZC_REQUIRE(setMirCall.arguments.size() == 2);
    const auto& mutableBorrow =
        receiverBorrow(first, setMirCall, function.locals[0].id, mir::MirBorrowKind::Mutable);
    ZC_EXPECT(ZC_REQUIRE_NONNULL(setMirCall.effect.activatedMutableReceiver()) ==
              mutableBorrow.destination.local());
    ZC_EXPECT(setMirCall.arguments[1].kind() == mir::MirOperandKind::Constant);
    ZC_EXPECT(setMirCall.destination.resultType() == set.resultType);
    ZC_EXPECT(setMirCall.destination.projections().size() == 0);
    ZC_EXPECT(setMirCall.normalTarget == second.id);

    ZC_REQUIRE(second.terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& getMirCall = second.terminator.callValue();
    ZC_EXPECT(getMirCall.callee.isSourceFor(get.definition));
    ZC_EXPECT(getMirCall.effect.kind() == mir::MirCallEffectKind::NoActivation);
    ZC_REQUIRE(getMirCall.arguments.size() == 1);
    const auto& sharedBorrow =
        receiverBorrow(second, getMirCall, function.locals[0].id, mir::MirBorrowKind::Shared);
    ZC_EXPECT(sharedBorrow.destination.local() != mutableBorrow.destination.local());
    ZC_EXPECT(getMirCall.destination.resultType() == get.resultType);
    ZC_EXPECT(getMirCall.destination.projections().size() == 0);
    ZC_EXPECT(getMirCall.normalTarget == third.id);
    checkReturnedPlace(third, getMirCall.destination);
  }

  // Getter keeps the existing projected field-read return shape.
  ZC_IF_SOME(function, mirGet) {
    ZC_EXPECT(function.sourceDefinitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_REQUIRE(function.blocks.size() == 1);
    const auto& block = function.blocks[0];
    ZC_EXPECT(block.terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(block.terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, block.terminator.returnValue().value) {
      ZC_EXPECT(operand.kind() != mir::MirOperandKind::Constant);
      ZC_EXPECT(operand.place().local() == function.locals[0].id);
      ZC_EXPECT(operand.place().projections().size() == 2);
    }
  }

  // The two new owners reframe deterministically and are byte-mutation sensitive.
  zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
  ZC_REQUIRE(verified != zc::none);
  ZC_IF_SOME(mir, verified) {
    for (identity::DefId owner : {set.definition, entry.definition}) {
      auto record = canonicalRecordForOwner(mir, owner, fixture.compilerSession());
      ZC_REQUIRE(record != zc::none);
      auto canonical = zc::mv(ZC_REQUIRE_NONNULL(record));
      const auto baseline = framedRecordDigest(canonical.asPtr());
      ZC_EXPECT(framedRecordDigest(canonical.asPtr()) == baseline);
      auto mutated = zc::heapArray(canonical.asPtr());
      mutated[mutated.size() - 1] = uint8_t(mutated[mutated.size() - 1] + 1);
      ZC_EXPECT(framedRecordDigest(mutated.asPtr()) != baseline);
    }
  }
}

ZC_TEST("HIR pipeline reads either named sibling field of a two-field local aggregate") {
  {
    HirPipelineFixture fixture(
        "struct Point { x: i32, y: i32, }\n"
        "fn entry() -> i32 { let p: Point = Point { x: 40, y: 2 }; return p.x; }"_zc);
    ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
    const auto& module = fixture.hirModule();
    ZC_REQUIRE(module.aggregates().size() == 1);
    ZC_REQUIRE(module.localFieldProjections().size() == 1);
    ZC_REQUIRE(module.aggregates()[0].evaluatedElements.size() == 2);
    ZC_EXPECT(module.localFieldProjections()[0].field ==
              module.aggregates()[0].evaluatedElements[0].field);
    ZC_EXPECT(module.localFieldProjections()[0].type == module.functions()[0].resultType);
  }
  {
    HirPipelineFixture fixture(
        "struct Point { x: i32, y: i32, }\n"
        "fn entry() -> i32 { let p: Point = Point { x: 40, y: 2 }; return p.y; }"_zc);
    ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
    const auto& module = fixture.hirModule();
    ZC_REQUIRE(module.aggregates().size() == 1);
    ZC_REQUIRE(module.localFieldProjections().size() == 1);
    ZC_REQUIRE(module.aggregates()[0].evaluatedElements.size() == 2);
    ZC_EXPECT(module.localFieldProjections()[0].field ==
              module.aggregates()[0].evaluatedElements[1].field);
    ZC_EXPECT(module.localFieldProjections()[0].type == module.functions()[0].resultType);
  }
}

ZC_TEST("HIR pipeline lowers a by-value aggregate call and its parameter field callee") {
  HirPipelineFixture fixture(
      "struct Point { x: i32, y: i32, }\n"
      "fn first(p: Point) -> i32 { return p.x; }\n"
      "fn entry() -> i32 { let p: Point = Point { x: 40, y: 2 }; return first(p); }"_zc);
  ZC_REQUIRE(!fixture.compilerSession().hasDiagnosticErrors());
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  ZC_REQUIRE(module.parameterFieldProjections().size() == 1);

  zc::Maybe<const HirFunctionDeclaration&> callee;
  zc::Maybe<const HirFunctionDeclaration&> caller;
  for (const auto& function : module.functions()) {
    if (function.parameters.size() == 1) {
      callee = function;
    } else {
      caller = function;
    }
  }
  ZC_REQUIRE(callee != zc::none);
  ZC_REQUIRE(caller != zc::none);
  const auto& calleeDecl = ZC_ASSERT_NONNULL(callee);
  const auto& callerDecl = ZC_ASSERT_NONNULL(caller);
  ZC_EXPECT(calleeDecl.receiver == zc::none);
  ZC_EXPECT(calleeDecl.parameters[0].type == module.aggregates()[0].type);

  // The call passes the one aggregate-initialized owner local by value.
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == calleeDecl.definition);
  ZC_EXPECT(call.resultType == callerDecl.resultType);
  ZC_REQUIRE(call.arguments.size() == 1);
  ZC_EXPECT(call.arguments[0].value == zc::none);
  ZC_EXPECT(call.arguments[0].parameter == zc::none);
  const auto& argument =
      ZC_REQUIRE_NONNULL(module.localReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)));
  ZC_EXPECT(argument.local == module.locals()[0].local);
  ZC_EXPECT(call.arguments[0].type == module.locals()[0].type);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> calleeFunction;
  zc::Maybe<const mir::MirFunction&> callerFunction;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner == calleeDecl.definition) calleeFunction = function;
    if (function.owner == callerDecl.definition) callerFunction = function;
  }
  ZC_REQUIRE(calleeFunction != zc::none);
  ZC_REQUIRE(callerFunction != zc::none);
  // Callee: one struct parameter, single block returning one projected field.
  ZC_IF_SOME(function, calleeFunction) {
    ZC_REQUIRE(function.locals.size() == 1);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::Parameter);
    ZC_EXPECT(function.locals[0].type == calleeDecl.parameters[0].type);
    ZC_REQUIRE(function.blocks.size() == 1);
    ZC_EXPECT(function.blocks[0].statements.size() == 0);
    const auto& terminator = function.blocks[0].terminator;
    ZC_EXPECT(terminator.kind() == mir::MirTerminatorKind::Return);
    ZC_REQUIRE(terminator.returnValue().value != zc::none);
    ZC_IF_SOME(operand, terminator.returnValue().value) {
      ZC_EXPECT(operand.place().local() == function.locals[0].id);
      ZC_REQUIRE(operand.place().projections().size() == 1);
      ZC_EXPECT(operand.place().projections()[0].kind() == mir::MirProjectionKind::Field);
    }
  }
  // Caller: aggregate UserLocal and result Temporary; entry calls with the
  // whole aggregate place and continues to a result return.
  ZC_IF_SOME(function, callerFunction) {
    ZC_REQUIRE(function.locals.size() == 2);
    ZC_EXPECT(function.locals[0].kind == mir::MirLocalKind::UserLocal);
    ZC_EXPECT(function.locals[1].kind == mir::MirLocalKind::Temporary);
    ZC_REQUIRE(function.blocks.size() == 2);
    ZC_EXPECT(function.blocks[0].terminator.kind() == mir::MirTerminatorKind::Call);
    const auto& mirCall = function.blocks[0].terminator.callValue();
    ZC_EXPECT(mirCall.callee.isSourceFor(calleeDecl.definition));
    ZC_REQUIRE(mirCall.arguments.size() == 1);
    ZC_EXPECT(mirCall.arguments[0].kind() != mir::MirOperandKind::Constant);
    ZC_EXPECT(mirCall.arguments[0].place().local() == function.locals[0].id);
    ZC_EXPECT(mirCall.arguments[0].place().projections().size() == 0);
    ZC_EXPECT(function.blocks[1].terminator.kind() == mir::MirTerminatorKind::Return);
  }
}

// Finds the destructor function in a module that also declares an `entry`
// helper. The destructor body block carries no return statement node, while
// the entry block does, so the function whose body block has no return is the
// destructor.
const HirFunctionDeclaration& destructorFunction(const VerifiedHirModule& module) {
  for (const auto& function : module.functions()) {
    for (const auto& block : module.blocks()) {
      if (block.node != function.body) continue;
      bool hasReturn = false;
      for (const auto& ret : module.returns()) {
        for (const auto statement : block.statements) {
          if (statement == ret.node) hasReturn = true;
        }
      }
      if (!hasReturn) return function;
    }
  }
  ZC_FAIL_REQUIRE("no destructor function found");
}

ZC_TEST("HIR pipeline lowers a return-position unary negation") {
  HirPipelineFixture fixture("fn negate(a: i32) -> i32 { return -a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // Neg desugars to 0 - a: one primitive-binary node, one parameter reference
  // for the real operand, one synthetic zero literal.
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  ZC_REQUIRE(module.conditionals().size() == 0);
  const auto& function = module.functions()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& parameter = module.parameterReferences()[0];
  const auto& synthetic = module.expressions()[0];
  ZC_EXPECT(returnStatement.value == binary.node);
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Sub);
  ZC_EXPECT(binary.isUnaryDesugar);
  ZC_EXPECT(binary.left == synthetic.node);
  ZC_EXPECT(binary.right == parameter.node);
  ZC_EXPECT(parameter.parameter == function.parameters[0].key);
  ZC_EXPECT(synthetic.value.tag() == checker::signature::CanonicalConstValueTag::Integer);
  ZC_EXPECT(binary.operandType == function.parameters[0].type);
  ZC_EXPECT(binary.type == function.resultType);
}

ZC_TEST("HIR pipeline lowers a return-position unary logical-not") {
  HirPipelineFixture fixture("fn negate(a: bool) -> bool { return !a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  const auto& parameter = module.parameterReferences()[0];
  const auto& synthetic = module.expressions()[0];
  // LogicalNot desugars to a == false: synthetic false on the right.
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Eq);
  ZC_EXPECT(binary.isUnaryDesugar);
  ZC_EXPECT(binary.left == parameter.node);
  ZC_EXPECT(binary.right == synthetic.node);
  ZC_EXPECT(parameter.parameter == function.parameters[0].key);
  ZC_EXPECT(synthetic.value.tag() == checker::signature::CanonicalConstValueTag::Bool);
  ZC_EXPECT(binary.type == function.resultType);
}

ZC_TEST("HIR pipeline lowers a return-position unary bitwise-not") {
  HirPipelineFixture fixture("fn bitnot(a: i32) -> i32 { return ~a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.parameterReferences().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& binary = module.primitiveBinaryOperations()[0];
  const auto& parameter = module.parameterReferences()[0];
  const auto& synthetic = module.expressions()[0];
  // BitNot desugars to a ^ -1: synthetic -1 on the right.
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::BitXor);
  ZC_EXPECT(binary.isUnaryDesugar);
  ZC_EXPECT(binary.left == parameter.node);
  ZC_EXPECT(binary.right == synthetic.node);
  ZC_EXPECT(synthetic.value.tag() == checker::signature::CanonicalConstValueTag::Integer);
}

ZC_TEST("HIR pipeline lowers a return-position binary over a declared local") {
  HirPipelineFixture fixture("fn add() -> i32 { let x: i32 = 40; return x + 2; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // Both operands are real source nodes, so the carrier supplies no synthetic
  // literal: one primitive-binary node, one local reference for `x`, one
  // literal for the operand `2`, and one literal for the binding initializer.
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 2);
  ZC_REQUIRE(module.parameterReferences().size() == 0);
  ZC_REQUIRE(module.conditionals().size() == 0);
  const auto& function = module.functions()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& reference = module.localReferences()[0];
  ZC_EXPECT(returnStatement.value == binary.node);
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(!binary.isUnaryDesugar);
  // The local is the left operand and the literal the right one, as written.
  ZC_EXPECT(binary.left == reference.node);
  ZC_EXPECT(reference.type == binary.operandType);
  ZC_EXPECT(binary.operandType == function.resultType);
  ZC_EXPECT(binary.type == function.resultType);
}

ZC_TEST("HIR pipeline keeps the literal operand on the left when written there") {
  HirPipelineFixture fixture("fn add() -> i32 { let x: i32 = 40; return 2 + x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  ZC_REQUIRE(module.localReferences().size() == 1);
  const auto& binary = module.primitiveBinaryOperations()[0];
  const auto& reference = module.localReferences()[0];
  // Operand order follows the source spelling, so the local is on the right.
  ZC_EXPECT(binary.right == reference.node);
  ZC_EXPECT(binary.left != reference.node);
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Add);
  ZC_EXPECT(!binary.isUnaryDesugar);
}

ZC_TEST("HIR lowers a return-position comparison of a parameter and a local") {
  HirPipelineFixture fixture("fn below(a: i32) -> bool { let x: i32 = 2; return a < x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& comparison = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(comparison.operation == checker::PrimitiveOperation::Lt);
  ZC_EXPECT(module.parameterReferences(comparison.left) != zc::none);
  ZC_EXPECT(module.localReferences(comparison.right) != zc::none);
}

ZC_TEST("HIR pipeline lowers a two-local return-position binary") {
  // `return a + b` over two declared locals is the trailing-binary form of the
  // sequential local return: it reuses the binary-binding contract, so the
  // function's return value is the binary node itself.
  HirPipelineFixture fixture(
      "fn sum() -> i32 { let a: i32 = 40; let b: i32 = 2; return a + b; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(returnStatement.value == binary.node);
  ZC_EXPECT(binary.type == function.resultType);
  ZC_EXPECT(binary.category == HirValueCategory::Value);
  // Both operands are references to the declared locals.
  ZC_REQUIRE(module.localReferences().size() == 2);
}

ZC_TEST("HIR pipeline lowers a two-local return-position comparison") {
  // The trailing-binary rail carries the relational operators too, so a
  // comparison over the declared locals reaches the same binary carrier as the
  // arithmetic spelling. Its result type is the function's bool result, which
  // differs from the operand type the two local references carry.
  HirPipelineFixture fixture(
      "fn less() -> bool { let a: i32 = 1; let b: i32 = 2; return a < b; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(returnStatement.value == binary.node);
  ZC_EXPECT(binary.type == function.resultType);
  ZC_EXPECT(binary.operandType != binary.type);
  ZC_EXPECT(binary.category == HirValueCategory::Value);
  ZC_REQUIRE(module.localReferences().size() == 2);
}

ZC_TEST("HIR lowers a trailing binary over two literals") {
  HirPipelineFixture fixture("fn fold() -> i32 { let a: i32 = 1; return 40 + 2; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& addition = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(module.expressions(addition.left) != zc::none);
  ZC_EXPECT(module.expressions(addition.right) != zc::none);
}

ZC_TEST("HIR pipeline lowers an unannotated literal binary binding") {
  HirPipelineFixture fixture("fn compute() -> i32 { let sum = 40 + 2; return sum; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 2);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& local = module.locals()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(local.initializer == binary.node);
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Add);
  for (const auto operand : {binary.left, binary.right}) {
    ZC_EXPECT(ZC_REQUIRE_NONNULL(module.expressions(operand)).value.integerValue() != zc::none);
  }
}

ZC_TEST("HIR pipeline lowers a literal unary binding and return") {
  HirPipelineFixture fixture("fn compute() -> i32 { let negated = -1; return negated; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 2);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& local = module.locals()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(local.initializer == binary.node);
  ZC_EXPECT(binary.isUnaryDesugar);
  ZC_EXPECT(binary.operation == checker::PrimitiveOperation::Sub);
  const auto& zero = ZC_REQUIRE_NONNULL(module.expressions(binary.left));
  const auto& one = ZC_REQUIRE_NONNULL(module.expressions(binary.right));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(zero.value.integerValue()).magnitude.size() == 0);
  const auto magnitude = ZC_REQUIRE_NONNULL(one.value.integerValue()).magnitude.asPtr();
  ZC_REQUIRE(magnitude.size() == 1);
  ZC_EXPECT(magnitude[0] == 1);
}

ZC_TEST("HIR pipeline lowers an identity integer cast copying a parameter") {
  // `a as i32` with an i32 `a` is an identity conversion: the cast binding
  // pools a parameter copy instead of a cast operation.
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  bool checked = HirPipelineFixture::prepareCheckedSession(
      session, "fn entry(a: i32) -> i32 { let b = a as i32; return b; }"_zc);
  ZC_EXPECT(checked);
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getIncidents().empty());
}

ZC_TEST("HIR pipeline drains a widening integer cast binding as ZOM4099") {
  // `a as i32` with an i64 `a` is a widening conversion the LIR slice has no
  // operation for; it drains as the capability code rather than an incident.
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  bool checked = HirPipelineFixture::prepareCheckedSession(
      session, "fn entry(a: i64) -> i32 { let b = a as i32; return b; }"_zc);
  ZC_EXPECT(!checked);
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getIncidents().empty());
}

ZC_TEST("HIR pipeline lowers an integer cast directly in return position") {
  HirPipelineFixture fixture("fn entry() -> i64 { return 1 as i64; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned = armReturn(module, function.body);
  const auto& value = ZC_REQUIRE_NONNULL(module.expressions(returned.value));
  ZC_EXPECT(value.type == function.resultType);
  checkIntegerValue(value.value, 1);
  const auto& lowered = recursiveTestMir(fixture, function.definition);
  checkIntegerOperand(recursiveTestReturn(lowered.blocks.back()), 1);
}

ZC_TEST("HIR uses the logical-not initializer in the subsequent condition") {
  HirPipelineFixture fixture("fn f() -> i32 { let b = !false; if (b) { return 1; } return 0; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& local = module.locals()[0];
  const auto& negate =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(ZC_REQUIRE_NONNULL(local.initializer)));
  ZC_EXPECT(negate.operation == PrimitiveOperation::Eq);
  ZC_EXPECT(!ZC_REQUIRE_NONNULL(
      ZC_REQUIRE_NONNULL(module.expressions(negate.left)).value.booleanValue()));
  ZC_EXPECT(!ZC_REQUIRE_NONNULL(
      ZC_REQUIRE_NONNULL(module.expressions(negate.right)).value.booleanValue()));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(module.ifStatements()[0].condition)).local ==
            local.local);
  ZC_EXPECT(recursiveTestMir(fixture, module.functions()[0].definition).blocks.size() >= 3);
}

ZC_TEST("HIR resolves a returned parameter beside a local declaration") {
  HirPipelineFixture fixture("fn f(a: i32) -> i32 { let x = 1; return a; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_EXPECT(module.parameterReferences(module.returns()[0].value) != zc::none);
}

ZC_TEST("HIR pipeline lowers a two-field struct-literal arithmetic return") {
  HirPipelineFixture fixture(
      "struct P { x: i32, y: i32 }\n"
      "fn f() -> i32 { let p = P { x: 20, y: 21 }; return p.x + p.y; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localFieldProjections().size() == 2);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  ZC_REQUIRE(block.statements.size() == 2);
  // The return takes the binary node directly; the two projections are its
  // operands and read distinct fields of the same local.
  ZC_EXPECT(returned.value == binary.node);
  ZC_EXPECT(binary.type == binary.operandType);
  const auto& leftProjection = module.localFieldProjections()[0];
  const auto& rightProjection = module.localFieldProjections()[1];
  ZC_EXPECT(leftProjection.local == rightProjection.local);
  ZC_EXPECT(leftProjection.field != rightProjection.field);
  ZC_EXPECT(leftProjection.type == rightProjection.type);
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
}

ZC_TEST("HIR pipeline lowers a return-position nested-operand binary") {
  HirPipelineFixture fixture(
      "fn f() -> i32 { let a = 20; let b = 11; let c = 11; return a + b + c; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 3);
  // Two primitive binary operations: the outer `(a + b) + c` and the nested
  // `a + b`.
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 2);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  ZC_REQUIRE(block.statements.size() == 4);
  const auto& outer = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(returned.value));
  const auto& nested = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(outer.left));
  ZC_EXPECT(outer.operation == PrimitiveOperation::Add);
  ZC_EXPECT(nested.operation == PrimitiveOperation::Add);
  ZC_EXPECT(outer.type == outer.operandType);
  ZC_EXPECT(nested.type == nested.operandType);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(nested.left)).local ==
            module.locals()[0].local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(nested.right)).local ==
            module.locals()[1].local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(outer.right)).local ==
            module.locals()[2].local);
  // The nested operand lowers to a Temporary holding a + b, and the outer binary
  // reads that temporary.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    bool sawNestedTemporary = false;
    for (const auto& local : mirFunction.locals) {
      if (local.kind == mir::MirLocalKind::Temporary) sawNestedTemporary = true;
    }
    ZC_EXPECT(sawNestedTemporary);
  }
}

ZC_TEST("HIR pipeline lowers a leading binding followed by a trailing write") {
  // `let z = 1; mut s = 0; s = 41; return s;` keeps a binding that is never
  // read, then writes the returned local. The write must reach the HIR: the
  // returned local would otherwise keep its initializer's value.
  // Fixed-id layout: F+0 function, F+1 block; binding `z` (local, literal) at 2
  // and 3; binding `s` (local, literal) at 4 and 5; the write's value literal at
  // 6; the write statement at 7; return at 8 and its value at 9.
  HirPipelineFixture fixture("fn f() -> i32 { let z = 1; mut s = 0; s = 41; return s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 2);
  ZC_REQUIRE(module.localWrites().size() == 1);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  // Two bindings, one write, one return.
  ZC_REQUIRE(block.statements.size() == 4);
  const auto& write = module.localWrites()[0];
  ZC_EXPECT(write.node.ordinal() == 7);
  ZC_EXPECT(write.value.ordinal() == 8);
  // The write overwrites the second local.
  ZC_EXPECT(write.local.ordinal() == 2);
  ZC_EXPECT(write.kind == hir::HirLocalWriteKind::Overwrite);
  ZC_EXPECT(module.returns()[0].node.ordinal() == 9);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  // The assignment must reach MIR; without it the program returns 0.
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    bool sawOverwrite = false;
    for (const auto& statement : mirFunction.blocks[0].statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.value.kind() == mir::MirRvalueKind::Use &&
          assignment.value.useValue().operand.kind() == mir::MirOperandKind::Constant) {
        sawOverwrite = true;
      }
    }
    ZC_EXPECT(sawOverwrite);
  }
}

ZC_TEST("HIR pipeline lowers a trailing write copying an earlier binding") {
  // A write whose value names an earlier binding (`s = i`) reads the source
  // local's slot through a local-reference value and overwrites the target.
  HirPipelineFixture fixture("fn f() -> i32 { let i = 41; mut s = 0; s = i; return s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 2);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.localReferences().size() >= 2);
  const auto& write = module.localWrites()[0];
  // The write overwrites the second local.
  ZC_EXPECT(write.local.ordinal() == 2);
  ZC_EXPECT(write.kind == hir::HirLocalWriteKind::Overwrite);
  // The write value is a local reference to the first binding.
  zc::Maybe<const hir::HirLocalReferenceExpression&> valueReference;
  for (const auto& reference : module.localReferences()) {
    if (reference.node != write.value) continue;
    valueReference = reference;
  }
  ZC_REQUIRE(valueReference != zc::none);
  ZC_IF_SOME(reference, valueReference) {
    ZC_EXPECT(reference.local.ordinal() == 1);
    ZC_EXPECT(reference.category == hir::HirValueCategory::Place);
  }

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  const auto& function = module.functions()[0];
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    // The overwrite must read the first binding's slot; without it the program
    // returns the initializer's value 0.
    bool sawLocalCopyOverwrite = false;
    for (const auto& statement : mirFunction.blocks[0].statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.destination.local().ordinal() == 2 &&
          assignment.initialization == mir::MirInitializationKind::Overwrite &&
          assignment.value.kind() == mir::MirRvalueKind::Use) {
        const auto& operand = assignment.value.useValue().operand;
        if (operand.kind() == mir::MirOperandKind::Copy ||
            operand.kind() == mir::MirOperandKind::Move) {
          sawLocalCopyOverwrite = operand.place().local().ordinal() == 1;
        }
      }
    }
    ZC_EXPECT(sawLocalCopyOverwrite);
  }
}

ZC_TEST("HIR pipeline lowers dead leading bindings beside a scalar literal return") {
  // `let b = 7; let c = 8; return 2;` never reads either binding. The
  // returned literal is independent of the leading bindings, so the
  // sequential rail keeps the dead locals but pools the return as its own
  // scalar literal expression and the native run exits with the returned
  // constant. The single-binding spelling shares the same route.
  HirPipelineFixture fixture("fn f() -> i32 { let b = 7; let c = 8; return 2; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 2);
  const auto& returned = module.returns()[0];
  zc::Maybe<const hir::HirScalarLiteralExpression&> returnLiteral;
  for (const auto& expression : module.expressions()) {
    if (expression.node != returned.value) continue;
    returnLiteral = expression;
  }
  ZC_REQUIRE(returnLiteral != zc::none);
  ZC_IF_SOME(literal, returnLiteral) {
    ZC_EXPECT(literal.type == module.functions()[0].resultType);
    ZC_EXPECT(literal.category == hir::HirValueCategory::Value);
  }
  // No return place reference: the returned value node is the literal alone.
  for (const auto& reference : module.localReferences()) {
    ZC_EXPECT(reference.node != returned.value);
  }
  for (const auto& reference : module.parameterReferences()) {
    ZC_EXPECT(reference.node != returned.value);
  }

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  const auto& function = module.functions()[0];
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    const auto& terminator = mirFunction.blocks[0].terminator;
    ZC_REQUIRE(terminator.kind() == mir::MirTerminatorKind::Return);
    const auto& operand = ZC_ASSERT_NONNULL(terminator.returnValue().value);
    ZC_REQUIRE(operand.kind() == mir::MirOperandKind::Constant);
    const auto integer = operand.constantValue().value.integerValue();
    ZC_REQUIRE(integer != zc::none);
    ZC_IF_SOME(value, integer) {
      ZC_EXPECT(value.sign == checker::signature::IntegerSign::NonNegative);
      ZC_REQUIRE(value.magnitude.size() == 1);
      ZC_EXPECT(value.magnitude[0] == 2);
    }
  }

  // The one-binding spelling must route the same rail rather than falling
  // back to a single-local shape that cannot carry a literal return.
  HirPipelineFixture single("fn g() -> i32 { let b = 7; return 2; }"_zc);
  ZC_REQUIRE(single.hirModule().locals().size() == 1);
  ZC_REQUIRE(single.hirModule().expressions().size() == 2);
}

ZC_TEST("HIR pipeline lowers a flat binary return over a trailing local write") {
  // `mut s = 1; s = 2; return 3 + s;` pairs a trailing overwrite with a flat
  // primitive-binary return. The sequential rail lowers the write in source
  // order and evaluates the binary over the written local; the native run
  // exits with the post-write arithmetic result.
  HirPipelineFixture fixture("fn f() -> i32 { mut s = 1; s = 2; return 3 + s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& returned = module.returns()[0];
  const auto& binary = module.primitiveBinaryOperations()[0];
  ZC_EXPECT(binary.node == returned.value);
  ZC_EXPECT(binary.type == module.functions()[0].resultType);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  const auto& function = module.functions()[0];
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    bool sawOverwrite = false;
    bool sawArithmetic = false;
    for (const auto& statement : mirFunction.blocks[0].statements) {
      if (statement.kind() != mir::MirStatementKind::Assign) continue;
      const auto& assignment = statement.assignmentValue();
      if (assignment.initialization == mir::MirInitializationKind::Overwrite) {
        sawOverwrite = true;
      }
      if (assignment.value.kind() == mir::MirRvalueKind::Arithmetic) { sawArithmetic = true; }
    }
    ZC_EXPECT(sawOverwrite);
    ZC_EXPECT(sawArithmetic);
    const auto& terminator = mirFunction.blocks[0].terminator;
    ZC_REQUIRE(terminator.kind() == mir::MirTerminatorKind::Return);
    // The terminator reads the arithmetic temporary, not the written local
    // directly: the binary result is what the function returns.
    const auto& operand = ZC_ASSERT_NONNULL(terminator.returnValue().value);
    ZC_EXPECT(operand.kind() != mir::MirOperandKind::Constant);
  }
}

ZC_TEST("HIR pipeline lowers a parameter return inside a sole nested block") {
  HirPipelineFixture fixture("fn f(a: i32) -> i32 { { let b = 1; return a; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(body.statements.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(body.statements[0]));
  ZC_REQUIRE(scope.statements.size() == 2);
  ZC_EXPECT(module.locals(scope.statements[0]) != zc::none);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(scope.statements[1]));
  const auto& lowered = recursiveTestMir(fixture, function.definition);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(returned.value)).parameter ==
            function.parameters[0].key);
  ZC_EXPECT(recursiveTestReturn(lowered.blocks.back()).place().local() == lowered.locals[0].id);
}

ZC_TEST("HIR pipeline lowers a parameter return after a trailing write") {
  // `fn f(z: i32) -> i32 { mut s = 0; s = 2; return z; }` overwrites one
  // local and then returns an unrelated parameter. The write stays on the
  // written local; the return pools a parameter reference. The flat
  // write-free `let x = 1; return a;` spelling still drains.
  HirPipelineFixture fixture("fn f(z: i32) -> i32 { mut s = 0; s = 2; return z; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned = module.returns()[0];
  zc::Maybe<const HirParameterReferenceExpression&> returnedParameter;
  for (const auto& reference : module.parameterReferences()) {
    if (reference.node != returned.value) continue;
    returnedParameter = reference;
  }
  ZC_EXPECT(returnedParameter != zc::none);
  ZC_IF_SOME(parameter, returnedParameter) { ZC_EXPECT(parameter.type == function.resultType); }

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    bool sawOverwrite = false;
    for (const auto& statement : mirFunction.blocks[0].statements) {
      if (statement.kind() == mir::MirStatementKind::Assign &&
          statement.assignmentValue().initialization == mir::MirInitializationKind::Overwrite) {
        sawOverwrite = true;
      }
    }
    ZC_EXPECT(sawOverwrite);
    ZC_EXPECT(mirFunction.blocks[0].terminator.kind() == mir::MirTerminatorKind::Return);
  }
}

ZC_TEST("HIR pipeline lowers a parameter leaf in a trailing binary over a write") {
  // `fn f(z: i32) -> i32 { mut s = 1; s = 2; return z + s; }` pairs a trailing
  // overwrite with a flat binary whose one leaf is a parameter and the other
  // is the written local. The trailing binary leaf contract accepts a
  // parameter reference, mirroring the binding-initializer binary rail.
  HirPipelineFixture fixture("fn f(z: i32) -> i32 { mut s = 1; s = 2; return z + s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  bool hasParameterLeaf = false;
  for (const auto& reference : module.parameterReferences()) {
    if (reference.node == module.primitiveBinaryOperations()[0].left ||
        reference.node == module.primitiveBinaryOperations()[0].right) {
      hasParameterLeaf = true;
    }
  }
  ZC_EXPECT(hasParameterLeaf);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == module.functions()[0].definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    bool sawArithmetic = false;
    for (const auto& statement : mirFunction.blocks[0].statements) {
      if (statement.kind() == mir::MirStatementKind::Assign &&
          statement.assignmentValue().value.kind() == mir::MirRvalueKind::Arithmetic) {
        sawArithmetic = true;
      }
    }
    ZC_EXPECT(sawArithmetic);
  }
}

ZC_TEST("HIR pipeline lowers a return inside a sole nested block") {
  HirPipelineFixture fixture("fn f() -> i32 { { let b = 1; return 41; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(body.statements.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(body.statements[0]));
  ZC_REQUIRE(scope.statements.size() == 2);
  ZC_EXPECT(module.locals(scope.statements[0]) != zc::none);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(scope.statements[1]));
  const auto& lowered = recursiveTestMir(fixture, function.definition);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(returned.value)).value, 41);
  checkIntegerOperand(recursiveTestReturn(lowered.blocks.back()), 41);
}

ZC_TEST("HIR retains a nested block beside a local declaration") {
  HirPipelineFixture fixture("fn entry() -> i32 { let a = 1; { return 41; } }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.scopeStatements().size() == 1);
  const auto& scope = module.scopeStatements()[0];
  ZC_REQUIRE(scope.statements.size() == 1);
  ZC_EXPECT(module.returns(scope.statements[0]) != zc::none);
}

ZC_TEST("HIR lowers a nested binary return after a local write") {
  HirPipelineFixture fixture("fn entry() -> i32 { mut s = 1; s = 2; return 1 + 2 + s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.localWrites().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& sum = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(module.returns()[0].value));
  ZC_EXPECT(module.primitiveBinaryOperations(sum.left) != zc::none);
  const auto& reference = ZC_REQUIRE_NONNULL(module.localReferences(sum.right));
  ZC_EXPECT(reference.local == module.localWrites()[0].local);
}

ZC_TEST("HIR pipeline lowers a benign unsafe block wrapping a trailing literal return") {
  HirPipelineFixture fixture("fn entry() -> i32 { let b = 7; return unsafe { 2 }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(body.statements.size() == 2);
  ZC_EXPECT(module.locals(body.statements[0]) != zc::none);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[1]));
  const auto& region = ZC_REQUIRE_NONNULL(module.unsafeBlocks(returned.value));
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(region.body)).value, 2);
}

ZC_TEST("HIR pipeline accounts trailing write ordinals across two functions") {
  // A two-binding sequential body with a trailing write allocates two nodes per
  // write (statement + value). The verifier's per-function ordinal cursor must
  // advance by that span, or the next function's first node is mistaken for the
  // write-bearing function's return and rejected at HIR verification.
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  bool checked = HirPipelineFixture::prepareCheckedSession(
      session,
      "fn writer() -> i32 { let z = 1; mut s = 0; s = 41; return s; }\n"
      "fn entry() -> i32 { return 7; }"_zc);
  ZC_EXPECT(checked);
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getIncidents().empty());
}

ZC_TEST("HIR pipeline lowers a binding followed by nested-operand arithmetic") {
  HirPipelineFixture fixture("fn f() -> i32 { let a = 20; return a + 2 + 1; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  // The outer `(a + 2) + 1` and the nested `a + 2`.
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 2);
  const auto& function = module.functions()[0];
  const auto& block = module.blocks()[0];
  const auto& returned = module.returns()[0];
  ZC_REQUIRE(block.statements.size() == 2);
  const auto& outer = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(returned.value));
  const auto& nested = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(outer.left));
  ZC_EXPECT(outer.operation == PrimitiveOperation::Add);
  ZC_EXPECT(nested.operation == PrimitiveOperation::Add);
  ZC_EXPECT(outer.type == outer.operandType);
  ZC_EXPECT(nested.type == nested.operandType);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(nested.left)).local ==
            module.locals()[0].local);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(nested.right)).value, 2);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(outer.right)).value, 1);
  // The nested operand lowers to a Temporary, and the outer binary reads it.
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirFunction&> lowered;
  for (const auto& mirFunction : builtMir[0].builtMir().functions()) {
    if (mirFunction.owner == function.definition) lowered = mirFunction;
  }
  ZC_REQUIRE(lowered != zc::none);
  ZC_IF_SOME(mirFunction, lowered) {
    ZC_REQUIRE(mirFunction.blocks.size() == 1);
    bool sawNestedTemporary = false;
    for (const auto& local : mirFunction.locals) {
      if (local.kind == mir::MirLocalKind::Temporary) sawNestedTemporary = true;
    }
    ZC_EXPECT(sawNestedTemporary);
  }
}

ZC_TEST("HIR pipeline lowers a direct enum construction return") {
  HirPipelineFixture fixture(
      "enum Result { Ok(i32), Err(i32) }\n"
      "fn fetch() -> Result { return Result::Ok(41); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned = armReturn(module, function.body);
  const auto& variant = ZC_REQUIRE_NONNULL(module.enumConstructions(returned.value));
  ZC_EXPECT(variant.type == function.resultType);
  ZC_EXPECT(variant.variant.isValid());
  checkIntegerValue(variant.tag, 0);
  ZC_REQUIRE(variant.elements.size() == 1);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(variant.elements[0].expression)).value,
                    41);
}

ZC_TEST("HIR pipeline lowers a two-arm boolean match return") {
  HirPipelineFixture fixture(
      "fn matchBool(b: bool) -> i32 {\n"
      "  match (b) { when true => return 41; when false => return 7; }\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& match = module.matchStatements()[0];
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(match.scrutinee)).parameter ==
            function.parameters[0].key);
  ZC_REQUIRE(match.arms.size() == 2);
  const auto& first = match.arms[0];
  const auto& thenReturn = armReturn(module, first.body);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 41);
  const auto& elseReturn = armReturn(module, match.arms[1].body);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 7);
  ZC_EXPECT(first.pattern.kind == HirMatchPatternKind::Literal);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(ZC_REQUIRE_NONNULL(first.pattern.value).booleanValue()));
  ZC_EXPECT(!ZC_REQUIRE_NONNULL(ZC_REQUIRE_NONNULL(match.arms[1].pattern.value).booleanValue()));
}

ZC_TEST("HIR pipeline lowers a boolean match with a default arm") {
  HirPipelineFixture fixture(
      "fn matchDefault(b: bool) -> i32 {\n"
      "  match (b) { when true => return 41; default => return 7; }\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& match = module.matchStatements()[0];
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(match.scrutinee)).parameter ==
            function.parameters[0].key);
  ZC_REQUIRE(match.arms.size() == 1);
  const auto& first = match.arms[0];
  const auto& thenReturn = armReturn(module, first.body);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 41);
  const auto& elseReturn = armReturn(module, match.defaultArm);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 7);
  ZC_EXPECT(first.pattern.kind == HirMatchPatternKind::Literal);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(ZC_REQUIRE_NONNULL(first.pattern.value).booleanValue()));
}

ZC_TEST("HIR pipeline lowers a two-variant enum match return") {
  HirPipelineFixture fixture(
      "enum Color { Red, Green }\n"
      "fn matchEnum(c: Color) -> i32 {\n"
      "  match (c) { when Color::Red => return 41; when Color::Green => return 7; }\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.matchStatements().size() == 1);
  const auto& function = module.functions()[0];
  const auto& match = module.matchStatements()[0];
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(match.scrutinee)).parameter ==
            function.parameters[0].key);
  ZC_REQUIRE(match.arms.size() == 2);
  const auto& first = match.arms[0];
  const auto& thenReturn = armReturn(module, first.body);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(thenReturn.value)).value, 41);
  const auto& elseReturn = armReturn(module, match.arms[1].body);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(elseReturn.value)).value, 7);
  ZC_EXPECT(first.pattern.kind == HirMatchPatternKind::Enum);
  ZC_EXPECT(first.pattern.variant != match.arms[1].pattern.variant);
  checkIntegerValue(ZC_REQUIRE_NONNULL(first.pattern.value), 0);
  checkIntegerValue(ZC_REQUIRE_NONNULL(match.arms[1].pattern.value), 1);
}

ZC_TEST("HIR pipeline lowers a folded float-to-int cast return") {
  HirPipelineFixture fixture("fn entry() -> i32 { return 1.5 as i32; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // The cast is folded to an integer constant at compile time, so the return
  // feeds one scalar literal expression.
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& literal = module.expressions()[0];
  const auto& returnStatement = module.returns()[0];
  ZC_EXPECT(returnStatement.value == literal.node);
  ZC_EXPECT(literal.type == function.resultType);
  ZC_EXPECT(literal.value.tag() == checker::signature::CanonicalConstValueTag::Integer);
}

ZC_TEST("HIR pipeline lowers a folded string concatenation return") {
  HirPipelineFixture fixture("fn entry() -> str { return \"hello\" + \" world\"; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // The concatenation is folded to a string constant at compile time.
  ZC_REQUIRE(module.expressions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& literal = module.expressions()[0];
  const auto& returnStatement = module.returns()[0];
  ZC_EXPECT(returnStatement.value == literal.node);
  ZC_EXPECT(literal.type == function.resultType);
  ZC_EXPECT(literal.value.tag() == checker::signature::CanonicalConstValueTag::String);
}

ZC_TEST("HIR pipeline loads a fixed array element from local storage") {
  HirPipelineFixture fixture("fn entry() -> i32 { let a: [i32; 3] = [1, 2, 3]; return a[0]; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.expressions().size() == 2);
  const auto& function = module.functions()[0];
  const auto& local = module.locals()[0];
  const auto& returnStatement = module.returns()[0];
  const auto& initializer =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(local.initializer)));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(initializer.value.elements()).size() == 3);
  ZC_EXPECT(local.initializerSpan != zc::none);
  const auto& projection = ZC_REQUIRE_NONNULL(module.localIndexProjections(returnStatement.value));
  ZC_EXPECT(projection.local == local.local);
  ZC_EXPECT(projection.arrayType == local.type);
  ZC_EXPECT(projection.type == function.resultType);
  const auto& index = ZC_REQUIRE_NONNULL(module.expressions(projection.index));
  ZC_EXPECT(index.value.tag() == checker::signature::CanonicalConstValueTag::Integer);
}

ZC_TEST("HIR pipeline lowers an array length fold return") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 { let a: [i32; 3] = [1, 2, 3]; return a.length; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& function = module.functions()[0];
  const auto& local = module.locals()[0];
  const auto& returned = armReturn(module, function.body);
  const auto& literal = ZC_REQUIRE_NONNULL(module.expressions(returned.value));
  ZC_EXPECT(local.initializer != zc::none);
  ZC_EXPECT(local.initializerSpan != zc::none);
  ZC_EXPECT(literal.type == function.resultType);
  checkIntegerValue(literal.value, 3);
}

ZC_TEST("HIR pipeline lowers a string length fold return") {
  HirPipelineFixture fixture("fn entry() -> i32 { let s = \"hello\"; return s.length; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& function = module.functions()[0];
  const auto& local = module.locals()[0];
  const auto& returned = armReturn(module, function.body);
  const auto& literal = ZC_REQUIRE_NONNULL(module.expressions(returned.value));
  ZC_EXPECT(local.initializer != zc::none);
  ZC_EXPECT(local.initializerSpan != zc::none);
  ZC_EXPECT(literal.type == function.resultType);
  checkIntegerValue(literal.value, 5);
}

ZC_TEST("HIR pipeline lowers a raw-pointer dereference return") {
  HirPipelineFixture fixture("fn entry(ptr: *const i32) -> i32 { return unsafe { *ptr }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& returned = armReturn(module, function.body);
  const auto& region = ZC_REQUIRE_NONNULL(module.unsafeBlocks(returned.value));
  const auto& pointer = ZC_REQUIRE_NONNULL(module.parameterReferences(region.body));
  ZC_EXPECT(pointer.parameter == function.parameters[0].key);
  ZC_EXPECT(region.type == function.resultType);
  checkRawParameterRead(recursiveTestMir(fixture, function.definition), function.resultType);
}

ZC_TEST("HIR pipeline lowers a raw-pointer write-read body") {
  HirPipelineFixture fixture(
      "fn entry(ptr: *mut i32) -> i32 {\n"
      "  unsafe { *ptr = 41; };\n"
      "  return unsafe { *ptr };\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(function.body));
  ZC_REQUIRE(body.statements.size() == 2);
  const auto& region = ZC_REQUIRE_NONNULL(module.unsafeStatements(body.statements[0]));
  ZC_REQUIRE(region.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.dereferenceWrites(region.statements[0]));
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(write.value)).value, 41);
  const auto& pointer = ZC_REQUIRE_NONNULL(module.parameterReferences(write.target));
  ZC_EXPECT(pointer.parameter == function.parameters[0].key);
  const auto& returned = armReturn(module, function.body);
  const auto& readRegion = ZC_REQUIRE_NONNULL(module.unsafeBlocks(returned.value));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.parameterReferences(readRegion.body)).parameter ==
            pointer.parameter);
  checkRawParameterRead(recursiveTestMir(fixture, function.definition), function.resultType);
}

ZC_TEST("HIR pipeline lowers an error-propagate call return") {
  HirPipelineFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn answer() -> i32 raises str { return fetch()?!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& fetch = module.functions()[0];
  const auto& answer = module.functions()[1];
  const auto& call = module.calls()[0];
  // Both raising callables carry the canonical `i32 | str` error union, and
  // the call produces that same carrier. The `?!` operator extracts the
  // success component, which the return construction wraps as tag zero.
  ZC_EXPECT(call.callee == fetch.definition);
  ZC_EXPECT(call.resultType == answer.resultType);
  ZC_EXPECT(answer.resultType == fetch.resultType);
  ZC_REQUIRE(answer.successType != zc::none);
  ZC_REQUIRE(answer.raisesType != zc::none);
  ZC_REQUIRE(module.errorOperators().size() == 1);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::Propagate);
  ZC_EXPECT(operation.operand == call.node);
  ZC_EXPECT(operation.operandType == call.resultType);
  ZC_EXPECT(operation.type == ZC_ASSERT_NONNULL(answer.successType));
  const auto& returned = module.returns()[1];
  const auto& construction = ZC_REQUIRE_NONNULL(module.errorUnionConstructions(returned.value));
  ZC_EXPECT(construction.value == operation.node);
  ZC_EXPECT(construction.type == answer.resultType);
  ZC_EXPECT(construction.successType == ZC_ASSERT_NONNULL(answer.successType));
  ZC_EXPECT(construction.valueType == operation.type);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawDiscriminant = false;
  bool sawBranch = false;
  bool sawConstruction = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != answer.definition) continue;
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) sawBranch = true;
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() == mir::MirRvalueKind::Discriminant) sawDiscriminant = true;
        if (rvalue.kind() == mir::MirRvalueKind::ErrorUnion) sawConstruction = true;
      }
    }
  }
  ZC_EXPECT(sawDiscriminant);
  ZC_EXPECT(sawBranch);
  ZC_EXPECT(sawConstruction);
}

ZC_TEST("HIR pipeline lowers a forced-unwrap call return") {
  HirPipelineFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn entry() -> i32 raises bool { return fetch()!!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& fetch = module.functions()[0];
  const auto& entry = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == fetch.definition);
  ZC_EXPECT(entry.successType != zc::none);
  ZC_EXPECT(entry.raisesType != zc::none);
  ZC_REQUIRE(module.errorOperators().size() == 1);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::ForcedUnwrap);
  ZC_EXPECT(operation.operand == call.node);
  ZC_EXPECT(operation.operandType == call.resultType);
  ZC_EXPECT(operation.type == ZC_ASSERT_NONNULL(entry.successType));
  const auto& returned = module.returns()[1];
  const auto& construction = ZC_REQUIRE_NONNULL(module.errorUnionConstructions(returned.value));
  ZC_EXPECT(construction.value == operation.node);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  zc::Maybe<const mir::MirDiscriminantRvalue&> tag;
  zc::Maybe<const mir::MirExtractFieldRvalue&> payload;
  bool sawTrap = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != entry.definition) continue;
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::Unreachable) sawTrap = true;
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() == mir::MirRvalueKind::Discriminant) {
          ZC_REQUIRE(tag == zc::none);
          tag = rvalue.discriminantValue();
        } else if (rvalue.kind() == mir::MirRvalueKind::ExtractField) {
          ZC_REQUIRE(payload == zc::none);
          payload = rvalue.extractFieldValue();
        }
      }
    }
  }
  ZC_REQUIRE(tag != zc::none);
  ZC_REQUIRE(payload != zc::none);
  ZC_EXPECT(sawTrap);
  ZC_EXPECT(ZC_ASSERT_NONNULL(tag).resultType == operation.tagType);
  const auto& payloadRead = ZC_ASSERT_NONNULL(payload);
  ZC_REQUIRE(payloadRead.source.kind() == mir::MirOperandKind::Move);
  ZC_EXPECT(payloadRead.fieldIndex == 1);
  ZC_EXPECT(payloadRead.source.place().local() == ZC_ASSERT_NONNULL(tag).source.local());
}

ZC_TEST("HIR pipeline lowers a forced-unwrap call return with one argument") {
  HirPipelineFixture fixture(
      "enum Probe { Bad(i32) }\n"
      "fn accept(ok: i32) -> i32 raises Probe { return ok; }\n"
      "fn entry() -> i32 raises Probe { return accept(41)!!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& accept = module.functions()[0];
  const auto& entry = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_REQUIRE(call.arguments.size() == 1);
  // The callee declares one parameter, so the direct call carries exactly one
  // argument; the forced-unwrap trap CFG is retained on the caller.
  ZC_EXPECT(accept.parameters.size() == 1);
  ZC_EXPECT(call.callee == accept.definition);
  const auto& argument =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[0].expression)));
  checkIntegerValue(argument.value, 41);
  ZC_REQUIRE(entry.successType != zc::none);
  ZC_REQUIRE(module.errorOperators().size() == 1);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::ForcedUnwrap);
  ZC_EXPECT(operation.operand == call.node);
  ZC_EXPECT(operation.type == ZC_ASSERT_NONNULL(entry.successType));
  const auto& construction =
      ZC_REQUIRE_NONNULL(module.errorUnionConstructions(module.returns()[1].value));
  ZC_EXPECT(construction.value == operation.node);
  ZC_EXPECT(construction.type == entry.resultType);
}

ZC_TEST("HIR error unwrap forwards its caller parameter") {
  HirPipelineFixture fixture(
      "fn fetch(value: i32) -> i32 raises str { return value; }\n"
      "fn entry(value: i32) -> i32 raises bool { return fetch(value)!!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& fetch = module.functions()[0];
  const auto& entry = module.functions()[1];
  ZC_REQUIRE(entry.parameters.size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == fetch.definition);
  ZC_REQUIRE(call.arguments.size() == 1);
  const auto& argument = ZC_REQUIRE_NONNULL(
      module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)));
  ZC_EXPECT(argument.parameter == entry.parameters[0].key);
  ZC_REQUIRE(module.errorOperators().size() == 1);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::ForcedUnwrap);
  ZC_EXPECT(operation.operand == call.node);
  const auto& construction =
      ZC_REQUIRE_NONNULL(module.errorUnionConstructions(armReturn(module, entry.body).value));
  ZC_EXPECT(construction.value == operation.node);
}

ZC_TEST("HIR pipeline lowers a multi-statement raising body with a bound union local") {
  HirPipelineFixture fixture(
      "fn fetch() -> i32 raises str { return 42; }\n"
      "fn load() -> i32 raises str {\n"
      "  let fetched = fetch();\n"
      "  let value = fetched?!;\n"
      "  return value + 1;\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& fetch = module.functions()[0];
  const auto& load = module.functions()[1];
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == fetch.definition);
  // The bound call result keeps the canonical error-union type.
  ZC_REQUIRE(module.locals().size() == 2);
  ZC_EXPECT(module.locals()[0].type == call.resultType);
  ZC_EXPECT(module.locals()[1].type == ZC_ASSERT_NONNULL(load.successType));

  ZC_REQUIRE(module.errorOperators().size() == 1);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::Propagate);
  ZC_EXPECT(operation.operandType == call.resultType);
  const auto& referenced = ZC_REQUIRE_NONNULL(module.localReferences(operation.operand));
  ZC_EXPECT(referenced.local == module.locals()[0].local);
  ZC_EXPECT(operation.type == ZC_ASSERT_NONNULL(load.successType));

  ZC_REQUIRE(module.returns().size() == 2);
  const auto& returned = module.returns()[1];
  const auto& construction = ZC_REQUIRE_NONNULL(module.errorUnionConstructions(returned.value));
  ZC_EXPECT(construction.type == load.resultType);
  ZC_EXPECT(construction.valueType == ZC_ASSERT_NONNULL(load.successType));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(construction.value)).operation ==
            PrimitiveOperation::Add);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawDiscriminant = false;
  bool sawBranch = false;
  bool sawResidualReturn = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != load.definition) continue;
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt) sawBranch = true;
      if (block.terminator.kind() == mir::MirTerminatorKind::Return &&
          block.terminator.returnValue().value != zc::none) {
        sawResidualReturn = true;
      }
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        if (statement.assignmentValue().value.kind() == mir::MirRvalueKind::Discriminant) {
          sawDiscriminant = true;
        }
      }
    }
  }
  ZC_EXPECT(sawDiscriminant);
  ZC_EXPECT(sawBranch);
  ZC_EXPECT(sawResidualReturn);
}

ZC_TEST("HIR raises callable returns an explicit residual error value") {
  HirPipelineFixture fixture(
      "error Bad { code: i32 }\n"
      "fn load() -> i32 raises Bad { return Bad { code: 1 }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& load = module.functions()[0];
  ZC_REQUIRE(load.successType != zc::none);
  ZC_REQUIRE(load.raisesType != zc::none);
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& construction =
      ZC_REQUIRE_NONNULL(module.errorUnionConstructions(module.returns()[0].value));
  ZC_EXPECT(construction.type == load.resultType);
  ZC_EXPECT(construction.valueType == ZC_ASSERT_NONNULL(load.raisesType));
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_EXPECT(module.aggregates()[0].node == construction.value);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawResidualConstruction = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != load.definition) continue;
    for (const auto& block : function.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() == mir::MirRvalueKind::ErrorUnion && rvalue.errorUnionValue().tag == 1) {
          sawResidualConstruction = true;
        }
      }
    }
  }
  ZC_EXPECT(sawResidualConstruction);
}

ZC_TEST("HIR raises callable widens a subset error union on return") {
  HirPipelineFixture fixture(
      "fn fetch(ok: bool) -> i32 raises bool { return 1; }\n"
      "fn load() -> i32 raises bool | str { return fetch(true); }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& fetch = module.functions()[0];
  const auto& load = module.functions()[1];
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.resultType == fetch.resultType);
  ZC_EXPECT(call.resultType != load.resultType);
  ZC_REQUIRE(module.returns().size() == 2);
  const auto& construction =
      ZC_REQUIRE_NONNULL(module.errorUnionConstructions(module.returns()[1].value));
  ZC_EXPECT(construction.valueType == call.resultType);
  ZC_EXPECT(construction.type == load.resultType);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawDiscriminant = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != load.definition) continue;
    for (const auto& block : function.blocks) {
      for (const auto& statement : block.statements) {
        if (statement.kind() != mir::MirStatementKind::Assign) continue;
        if (statement.assignmentValue().value.kind() == mir::MirRvalueKind::Discriminant) {
          sawDiscriminant = true;
        }
      }
    }
  }
  ZC_EXPECT(sawDiscriminant);
}

ZC_TEST("HIR pipeline retags subset residual unions through propagate") {
  // Every two-residual subset of the enclosing three-residual effect is
  // propagated once. The canonical residual order is independent of the
  // source order, so covering all three pairs guarantees that at least two
  // loads remap a tag rather than passing the source tag through.
  HirPipelineFixture fixture(
      "error E1 { code: i32 }\n"
      "error E2 { code: i32 }\n"
      "error E3 { code: i32 }\n"
      "fn step12() -> i32 raises E1 | E2 { return 1; }\n"
      "fn step13() -> i32 raises E1 | E3 { return 1; }\n"
      "fn step23() -> i32 raises E2 | E3 { return 1; }\n"
      "fn load12() -> i32 raises E1 | E2 | E3 { return step12()?!; }\n"
      "fn load13() -> i32 raises E1 | E2 | E3 { return step13()?!; }\n"
      "fn load23() -> i32 raises E1 | E2 | E3 { return step23()?!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 6);
  ZC_REQUIRE(module.calls().size() == 3);
  ZC_REQUIRE(module.errorOperators().size() == 3);
  for (size_t index = 0; index < 3; ++index) {
    const auto& step = module.functions()[index];
    const auto& load = module.functions()[index + 3];
    ZC_REQUIRE(step.successType != zc::none);
    ZC_REQUIRE(step.raisesType != zc::none);
    ZC_REQUIRE(load.successType != zc::none);
    ZC_REQUIRE(load.raisesType != zc::none);
    ZC_EXPECT(step.resultType != load.resultType);
    ZC_EXPECT(module.calls()[index].resultType == step.resultType);
    const auto& operation = module.errorOperators()[index];
    ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::Propagate);
    ZC_EXPECT(operation.operandType == step.resultType);
    ZC_EXPECT(operation.residualType == ZC_ASSERT_NONNULL(step.raisesType));
    ZC_EXPECT(operation.type == ZC_ASSERT_NONNULL(load.successType));
    const auto& construction =
        ZC_REQUIRE_NONNULL(module.errorUnionConstructions(module.returns()[index + 3].value));
    ZC_EXPECT(construction.type == load.resultType);
    ZC_EXPECT(construction.valueType == operation.type);
  }

  const auto types = fixture.compilerSession().getSemanticTypeStore();
  ZC_REQUIRE(types != zc::none);
  const auto outerShape = type::semantic::flattenErrorUnionShape(
      ZC_ASSERT_NONNULL(types), ZC_ASSERT_NONNULL(module.functions()[3].successType),
      ZC_ASSERT_NONNULL(module.functions()[3].raisesType));
  ZC_REQUIRE(outerShape != zc::none);
  ZC_REQUIRE(ZC_ASSERT_NONNULL(outerShape).residuals.size() == 3);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  size_t retaggedLoads = 0;
  for (size_t index = 0; index < 3; ++index) {
    const auto& step = module.functions()[index];
    const auto& load = module.functions()[index + 3];
    const auto innerShape = type::semantic::flattenErrorUnionShape(
        ZC_ASSERT_NONNULL(types), ZC_ASSERT_NONNULL(step.successType),
        ZC_ASSERT_NONNULL(step.raisesType));
    ZC_REQUIRE(innerShape != zc::none);
    ZC_REQUIRE(ZC_ASSERT_NONNULL(innerShape).residuals.size() == 2);

    bool sawSuccessTag = false;
    bool sawResidualSwitch = false;
    zc::Vector<uint8_t> destinationTags;
    for (const auto& function : builtMir[0].builtMir().functions()) {
      if (function.owner != load.definition) continue;
      for (const auto& block : function.blocks) {
        if (block.terminator.kind() == mir::MirTerminatorKind::SwitchInt &&
            block.terminator.switchIntValue().arms.size() == 2) {
          sawResidualSwitch = true;
        }
        for (const auto& statement : block.statements) {
          if (statement.kind() != mir::MirStatementKind::Assign) continue;
          const auto& rvalue = statement.assignmentValue().value;
          if (rvalue.kind() != mir::MirRvalueKind::ErrorUnion) continue;
          const auto& carrier = rvalue.errorUnionValue();
          ZC_EXPECT(carrier.unionType == load.resultType);
          if (carrier.tag == 0) {
            sawSuccessTag = true;
            continue;
          }
          destinationTags.add(carrier.tag);
        }
      }
    }
    ZC_EXPECT(sawSuccessTag);
    ZC_EXPECT(sawResidualSwitch);
    ZC_REQUIRE(destinationTags.size() == 2);
    bool retagged = false;
    for (const auto& residual : ZC_ASSERT_NONNULL(innerShape).residuals) {
      const auto outerTag = ZC_ASSERT_NONNULL(outerShape).tagFor(residual.type);
      ZC_REQUIRE(outerTag != zc::none);
      bool matched = false;
      for (const auto tag : destinationTags) {
        if (tag == static_cast<uint8_t>(ZC_ASSERT_NONNULL(outerTag))) matched = true;
      }
      ZC_EXPECT(matched);
      if (static_cast<uint8_t>(ZC_ASSERT_NONNULL(outerTag)) != residual.tag) retagged = true;
    }
    if (retagged) ++retaggedLoads;
  }
  ZC_EXPECT(retaggedLoads >= 2);
}

ZC_TEST("HIR pipeline keeps carrier pass-through inside scope and unsafe blocks") {
  HirPipelineFixture fixture(
      "fn fetch() -> i32 raises str { return 1; }\n"
      "fn load() -> i32 raises str { return unsafe { fetch() }; }\n"
      "fn scoped() -> i32 raises str { return scope { fetch() }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  ZC_REQUIRE(module.calls().size() == 2);
  ZC_REQUIRE(module.returns().size() == 3);
  // Only `fetch`'s success literal needs a tag-zero construction; the two
  // carrier-typed block expressions are returned as-is.
  ZC_EXPECT(module.errorUnionConstructions().size() == 1);
  const auto& unsafeBlock = ZC_REQUIRE_NONNULL(module.unsafeBlocks(module.returns()[1].value));
  ZC_EXPECT(unsafeBlock.body == module.calls()[0].node);
  const auto& scopeBlock = ZC_REQUIRE_NONNULL(module.scopeExpressions(module.returns()[2].value));
  ZC_EXPECT(scopeBlock.value == module.calls()[1].node);
}

ZC_TEST("HIR pipeline lowers a raising function-value call") {
  HirPipelineFixture fixture(
      "fn fetch(value: i32) -> i32 raises str { return value; }\n"
      "fn apply(reader: fn(i32) -> i32 raises str, value: i32) -> i32 raises str {\n"
      "  return reader(value)?!;\n"
      "}\n"
      "fn start() -> i32 raises str { return apply(fetch, 41)?!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  const auto& fetch = module.functions()[0];
  const auto& apply = module.functions()[1];
  const auto& start = module.functions()[2];
  ZC_EXPECT(fetch.resultType == apply.resultType);
  ZC_EXPECT(apply.resultType == start.resultType);
  ZC_REQUIRE(module.functionValueCalls().size() == 1);
  const auto& invocation = module.functionValueCalls()[0];
  ZC_REQUIRE(module.errorOperators().size() == 2);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::Propagate);
  ZC_EXPECT(operation.operand == invocation.node);
  ZC_EXPECT(operation.operandType == apply.resultType);
  ZC_EXPECT(operation.type == ZC_ASSERT_NONNULL(apply.successType));
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  ZC_EXPECT(call.callee == apply.definition);
  ZC_REQUIRE(call.arguments.size() == 2);
  ZC_REQUIRE(module.functionAddresses().size() == 1);
  ZC_EXPECT(module.functionAddresses()[0].function == fetch.definition);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawIndirectCall = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != apply.definition) continue;
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::CodePointerCall) {
        sawIndirectCall = true;
        ZC_EXPECT(block.terminator.codePointerCallValue().destination.resultType() ==
                  fetch.resultType);
      }
    }
  }
  ZC_EXPECT(sawIndirectCall);
}

ZC_TEST("HIR pipeline captures a raising function value before effectful arguments") {
  HirPipelineFixture fixture(
      "fn fetch(value: i32) -> i32 raises str { return value; }\n"
      "fn apply(reader: fn(i32) -> i32 raises str, value: i32) -> i32 raises str {\n"
      "  return reader(fetch(1)?!)?!;\n"
      "}\n"
      "fn start() -> i32 raises str { return apply(fetch, 41)?!; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 3);
  const auto& apply = module.functions()[1];
  ZC_REQUIRE(module.functionValueCalls().size() == 1);
  ZC_REQUIRE(module.errorOperators().size() == 3);
  ZC_REQUIRE(module.calls().size() == 2);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawCodePointerCall = false;
  bool sawCapturedCallee = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    if (function.owner != apply.definition) continue;
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() != mir::MirTerminatorKind::CodePointerCall) continue;
      sawCodePointerCall = true;
      const auto& call = block.terminator.codePointerCallValue();
      // The effectful argument forces the function value into a temporary
      // before the argument is evaluated, so the callee is a copied place.
      if (call.function.kind() != mir::MirOperandKind::Copy) continue;
      const auto calleeLocal = call.function.place().local();
      for (const auto& declaration : function.locals) {
        if (declaration.id == calleeLocal && declaration.kind == mir::MirLocalKind::Temporary) {
          sawCapturedCallee = true;
        }
      }
    }
  }
  ZC_EXPECT(sawCodePointerCall);
  ZC_EXPECT(sawCapturedCallee);
}

ZC_TEST("HIR pipeline lowers a named-type raising method call") {
  HirPipelineFixture fixture(
      "class Box {\n"
      "  value: i32,\n"
      "  fn read(this) -> i32 raises str { return this.value; }\n"
      "}\n"
      "fn load() -> i32 raises str {\n"
      "  let box = Box { value: 1 };\n"
      "  return box.read()?!;\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto carrier = module.functions()[0].resultType;
  for (const auto& function : module.functions()) {
    ZC_EXPECT(function.resultType == carrier);
    ZC_REQUIRE(function.successType != zc::none);
    ZC_REQUIRE(function.raisesType != zc::none);
  }
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(call.resultType == carrier);
  ZC_REQUIRE(module.errorOperators().size() == 1);
  const auto& operation = module.errorOperators()[0];
  ZC_EXPECT(operation.kind == checker::checked::ErrorOperatorKind::Propagate);
  ZC_EXPECT(operation.operand == call.node);
  ZC_EXPECT(operation.operandType == carrier);
  ZC_REQUIRE(module.errorUnionConstructions().size() == 2);

  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  bool sawReceiverCall = false;
  for (const auto& function : builtMir[0].builtMir().functions()) {
    for (const auto& block : function.blocks) {
      if (block.terminator.kind() == mir::MirTerminatorKind::Call) sawReceiverCall = true;
    }
  }
  ZC_EXPECT(sawReceiverCall);
}

ZC_TEST("HIR pipeline lowers a for-loop accumulator body") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 {\n"
      "  mut sum = 0;\n"
      "  for (let i = 0; i < 10; i = i + 1) { sum = sum + i; }\n"
      "  return sum;\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  ZC_REQUIRE(module.loops().size() == 1);
  ZC_REQUIRE(module.locals().size() == 2);
  const auto& loop = module.loops()[0];
  const auto& returnStatement = module.returns()[0];
  // The loop condition is a comparison node; the body carries the accumulator
  // write. The return feeds a local reference.
  ZC_EXPECT(loop.breakSpan == zc::none);
  ZC_EXPECT(loop.continueSpan == zc::none);
  ZC_REQUIRE(loop.body.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
  ZC_REQUIRE(scope.statements.size() == 1);
  ZC_REQUIRE(module.localWrites(scope.statements[0]) != zc::none);
  ZC_REQUIRE(module.localWrites(loop.update) != zc::none);
  ZC_EXPECT(loop.body[0] != loop.update);
  ZC_REQUIRE(module.localReferences().size() >= 1);
  bool returnIsLocal = false;
  for (const auto& reference : module.localReferences()) {
    if (returnStatement.value == reference.node) returnIsLocal = true;
  }
  ZC_EXPECT(returnIsLocal);
}

ZC_TEST("HIR pipeline lowers a do-while loop body") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 {\n"
      "  mut x = 0;\n"
      "  do { x = x + 1; } while (x < 41);\n"
      "  return x;\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.loops().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  const auto& loop = module.loops()[0];
  // The do-while reuses the loop pool; its condition is a comparison and its
  // body carries the increment write.
  ZC_EXPECT(loop.body.size() >= 1);
  ZC_EXPECT(loop.breakSpan == zc::none);
  // The condition is a primitive-binary comparison node.
  bool conditionIsBinary = false;
  for (const auto& binary : module.primitiveBinaryOperations()) {
    if (loop.condition == binary.node) conditionIsBinary = true;
  }
  ZC_EXPECT(conditionIsBinary);
}

ZC_TEST("HIR pipeline lowers a for-loop with a trailing break") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 {\n"
      "  mut sum = 0;\n"
      "  for (let i = 0; i < 10; i = i + 1) { sum = sum + i; break; }\n"
      "  return sum;\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.loops().size() == 1);
  const auto& loop = module.loops()[0];
  ZC_REQUIRE(loop.body.size() == 1);
  const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
  ZC_REQUIRE(scope.statements.size() == 2);
  ZC_REQUIRE(module.localWrites(scope.statements[0]) != zc::none);
  const auto& jump = ZC_REQUIRE_NONNULL(module.loopJumps(scope.statements[1]));
  ZC_EXPECT(jump.kind == HirLoopJumpKind::Break);
  ZC_EXPECT(jump.targetDepth == 0);
  ZC_EXPECT(loop.update.isValid());
}

ZC_TEST("HIR empty for-loop keeps its induction binding and update edge") {
  HirPipelineFixture fixture(
      "fn answer() -> i32 {"
      "  for (let i = 2; i <= 8; i = i + 2) {}"
      "  return 41;"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(body.statements.size() == 2);
  const auto& header = ZC_REQUIRE_NONNULL(module.scopeStatements(body.statements[0]));
  ZC_REQUIRE(header.statements.size() == 2);
  const auto& local = ZC_REQUIRE_NONNULL(module.locals(header.statements[0]));
  const auto& initial =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(local.initializer)));
  const auto& loop = ZC_REQUIRE_NONNULL(module.loops(header.statements[1]));
  const auto& condition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(loop.condition));
  const auto& update = ZC_REQUIRE_NONNULL(module.localWrites(loop.update));
  const auto& step = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(update.value));
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[1]));
  checkIntegerValue(initial.value, 2);
  ZC_EXPECT(condition.operation == PrimitiveOperation::Le);
  ZC_EXPECT(condition.operandType == local.type);
  ZC_EXPECT(condition.type == loop.type);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(condition.left)).local == local.local);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(condition.right)).value, 8);
  ZC_EXPECT(update.local == local.local);
  ZC_EXPECT(update.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(step.operation == PrimitiveOperation::Add);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(step.left)).local == local.local);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(step.right)).value, 2);
  ZC_REQUIRE(loop.body.size() == 1);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0])).statements.empty());
  ZC_EXPECT(loop.breakSpan == zc::none);
  ZC_EXPECT(loop.continueSpan == zc::none);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(returned.value)).value, 41);
}

ZC_TEST("HIR nested for-loops preserve each induction local and the labeled outer break") {
  HirPipelineFixture fixture(R"zom(
fn answer() -> i32 {
  mut sum = 1;
  mut count = 0;
  outer: for (let i = 0; i < 3; i = i + 1) {
    for (let j = 1; j <= 4; j = j + 2) {
      sum = sum + j;
      count = count + 1;
      break outer;
    }
  }
  return sum;
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.loops().size() == 2);
  ZC_REQUIRE(module.locals().size() == 4);
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(body.statements.size() == 4);
  const auto& sum = ZC_REQUIRE_NONNULL(module.locals(body.statements[0]));
  const auto& count = ZC_REQUIRE_NONNULL(module.locals(body.statements[1]));
  const auto& outerHeader = ZC_REQUIRE_NONNULL(module.scopeStatements(body.statements[2]));
  ZC_REQUIRE(outerHeader.statements.size() == 2);
  const auto& outerLocal = ZC_REQUIRE_NONNULL(module.locals(outerHeader.statements[0]));
  const auto& outer = ZC_REQUIRE_NONNULL(module.loops(outerHeader.statements[1]));
  ZC_REQUIRE(outer.body.size() == 1);
  const auto& outerScope = ZC_REQUIRE_NONNULL(module.scopeStatements(outer.body[0]));
  ZC_REQUIRE(outerScope.statements.size() == 1);
  const auto& innerHeader = ZC_REQUIRE_NONNULL(module.scopeStatements(outerScope.statements[0]));
  ZC_REQUIRE(innerHeader.statements.size() == 2);
  const auto& innerLocal = ZC_REQUIRE_NONNULL(module.locals(innerHeader.statements[0]));
  const auto& inner = ZC_REQUIRE_NONNULL(module.loops(innerHeader.statements[1]));
  ZC_REQUIRE(inner.body.size() == 1);
  const auto& innerScope = ZC_REQUIRE_NONNULL(module.scopeStatements(inner.body[0]));
  ZC_REQUIRE(innerScope.statements.size() == 3);
  const auto& outerCondition =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(outer.condition));
  const auto& innerCondition =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(inner.condition));
  const auto& outerUpdate = ZC_REQUIRE_NONNULL(module.localWrites(outer.update));
  const auto& innerUpdate = ZC_REQUIRE_NONNULL(module.localWrites(inner.update));
  ZC_EXPECT(outerCondition.operation == PrimitiveOperation::Lt);
  ZC_EXPECT(innerCondition.operation == PrimitiveOperation::Le);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(outerCondition.left)).local ==
            outerLocal.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(innerCondition.left)).local ==
            innerLocal.local);
  ZC_EXPECT(outerUpdate.local == outerLocal.local);
  ZC_EXPECT(innerUpdate.local == innerLocal.local);
  ZC_EXPECT(outerLocal.local != innerLocal.local);
  const auto& sumWrite = ZC_REQUIRE_NONNULL(module.localWrites(innerScope.statements[0]));
  const auto& countWrite = ZC_REQUIRE_NONNULL(module.localWrites(innerScope.statements[1]));
  const auto& sumValue = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(sumWrite.value));
  const auto& countValue = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(countWrite.value));
  ZC_EXPECT(sumWrite.local == sum.local);
  ZC_EXPECT(countWrite.local == count.local);
  ZC_EXPECT(sumValue.operation == PrimitiveOperation::Add);
  ZC_EXPECT(countValue.operation == PrimitiveOperation::Add);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(sumValue.left)).local == sum.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(sumValue.right)).local == innerLocal.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(countValue.left)).local == count.local);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(countValue.right)).value, 1);
  const auto& jump = ZC_REQUIRE_NONNULL(module.loopJumps(innerScope.statements[2]));
  ZC_EXPECT(jump.kind == HirLoopJumpKind::Break);
  ZC_EXPECT(jump.targetDepth == 1);
  ZC_EXPECT(module.sourceFiles().contains(jump.sourceSpan));
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[3]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == sum.local);
}

ZC_TEST("HIR accumulator loops distinguish a guarded exit from an update-route continue") {
  HirPipelineFixture fixture(R"zom(
fn guarded() -> i32 {
  mut sum = 0;
  for (let i = 0; i < 10; i = i + 1) {
    if (i == 5) { break; }
    sum = sum + 2;
  }
  return sum;
}

fn skip() -> i32 {
  mut sum = 3;
  for (let i = 0; i < 5; i = i + 1) {
    sum = sum + i;
    continue;
  }
  return sum;
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.loops().size() == 2);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& branch = module.ifStatements()[0];
  for (const auto& loop : module.loops()) {
    ZC_REQUIRE(loop.body.size() == 1);
    const auto& scope = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body[0]));
    ZC_REQUIRE(scope.statements.size() == 2);
    const auto& induction = ZC_REQUIRE_NONNULL(module.localWrites(loop.update));
    if (scope.statements[0] == branch.node) {
      const auto& block = ZC_REQUIRE_NONNULL(module.blocks(branch.thenBlock));
      const auto& jump = ZC_REQUIRE_NONNULL(module.loopJumps(block.statements[0]));
      ZC_EXPECT(jump.kind == HirLoopJumpKind::Break);
      ZC_EXPECT(jump.targetDepth == 0);
      const auto& guard = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
      ZC_EXPECT(guard.operation == PrimitiveOperation::Eq);
      ZC_EXPECT(guard.type == loop.type);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(guard.left)).local == induction.local);
      checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(guard.right)).value, 5);
      const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(scope.statements[1]));
      const auto& value = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
      ZC_EXPECT(value.operation == PrimitiveOperation::Add);
      ZC_EXPECT(write.local != induction.local);
      checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(value.right)).value, 2);
    } else {
      const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(scope.statements[0]));
      const auto& value = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
      const auto& jump = ZC_REQUIRE_NONNULL(module.loopJumps(scope.statements[1]));
      ZC_EXPECT(jump.kind == HirLoopJumpKind::Continue);
      ZC_EXPECT(jump.targetDepth == 0);
      ZC_EXPECT(value.operation == PrimitiveOperation::Add);
      ZC_EXPECT(write.local != induction.local);
      ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(value.right)).local == induction.local);
    }
  }
}

ZC_TEST("HIR for-in retains the ordered array and reads each bound element in the accumulator") {
  HirPipelineFixture fixture(
      "fn answer() -> i32 {"
      "  mut sum = 3;"
      "  for (let element in [4, 1, 8]) { sum = sum + element; }"
      "  return sum;"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& body = ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body));
  ZC_REQUIRE(body.statements.size() == 3);
  const auto& local = ZC_REQUIRE_NONNULL(module.locals(body.statements[0]));
  const auto& loop = ZC_REQUIRE_NONNULL(module.forInStatements(body.statements[1]));
  const auto& array = ZC_REQUIRE_NONNULL(module.expressions(loop.collection));
  const auto elements = ZC_REQUIRE_NONNULL(array.value.elements());
  ZC_REQUIRE(elements.size() == 3);
  const uint8_t values[] = {4, 1, 8};
  for (size_t index = 0; index < elements.size(); ++index) {
    checkIntegerValue(elements[index], values[index]);
  }
  const auto& loopBody = ZC_REQUIRE_NONNULL(module.scopeStatements(loop.body));
  ZC_REQUIRE(loopBody.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.localWrites(loopBody.statements[0]));
  const auto& addition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(write.value));
  ZC_EXPECT(addition.operation == PrimitiveOperation::Add);
  ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  ZC_EXPECT(write.local == local.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(addition.left)).local == local.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(addition.right)).local == loop.pattern.local);
  const auto& returned = ZC_REQUIRE_NONNULL(module.returns(body.statements[2]));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local == local.local);
}

ZC_TEST("HIR pipeline lowers logical operators in a let-binding initializer") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 {\n"
      "  let a = true;\n"
      "  let b = true;\n"
      "  let c = a && b;\n"
      "  if (c) { return 41; } else { return 0; }\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.locals().size() == 3);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  const auto& a = module.locals()[0];
  const auto& b = module.locals()[1];
  const auto& c = module.locals()[2];
  const auto& logic =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(ZC_REQUIRE_NONNULL(c.initializer)));
  ZC_EXPECT(logic.operation == PrimitiveOperation::LogicalAnd);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(logic.left)).local == a.local);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(logic.right)).local == b.local);
  const auto& branch = module.ifStatements()[0];
  ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(branch.condition)).local == c.local);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(armReturn(module, branch.thenBlock).value)).value, 41);
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(armReturn(module, branch.elseBlock).value)).value, 0);
}

ZC_TEST("HIR pipeline lowers a dyn field access through an existential local") {
  HirPipelineFixture fixture(
      "interface Animal { fn speak(this) -> i32; }\n"
      "struct Dog { tag: i32, }\n"
      "impl Animal for Dog { fn speak(this) -> i32 { return 41; } }\n"
      "struct Zoo { animal: dyn Animal, }\n"
      "fn entry() -> i32 {\n"
      "  let zoo = Zoo { animal: Dog { tag: 41 } };\n"
      "  let a: dyn Animal = zoo.animal;\n"
      "  return a.speak();\n"
      "}"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  // The trailing method call on the existential local dispatches indirectly
  // through the vtable, so it lands in the receiver-call pool with an
  // interface set.
  ZC_REQUIRE(module.receiverCalls().size() == 1);
  const auto& entry = module.functions()[1];
  const auto& call = module.receiverCalls()[0];
  ZC_EXPECT(call.resultType == entry.resultType);
  ZC_EXPECT(call.interface != zc::none);
  ZC_REQUIRE(module.aggregates().size() == 1);
  const auto& aggregate = module.aggregates()[0];
  ZC_REQUIRE(aggregate.elements.size() == 1);
  const auto& element = aggregate.elements[0];
  const auto& erasure = ZC_REQUIRE_NONNULL(element.erasure);
  ZC_EXPECT(erasure.targetType == element.type);
  ZC_REQUIRE(element.concreteElements.size() == 1);
  ZC_REQUIRE(module.fieldProjections().size() == 1);
  ZC_EXPECT(module.fieldProjections()[0].field == element.field);
  ZC_EXPECT(module.fieldProjections()[0].type == element.type);
}

ZC_TEST("HIR pipeline lowers an existential aggregate construction return") {
  HirPipelineFixture fixture(
      "interface Animal { fn speak(this) -> i32; }\n"
      "struct Dog { tag: i32, }\n"
      "impl Animal for Dog { fn speak(this) -> i32 { return 41; } }\n"
      "fn makeAnimal() -> dyn Animal { return Dog { tag: 0 }; }"_zc);
  const auto& module = fixture.hirModule();
  // Two function definitions: the impl's speak method and makeAnimal.
  ZC_REQUIRE(module.functions().size() == 2);
  ZC_REQUIRE(module.aggregates().size() == 1);
  // makeAnimal is the second function (the impl method is materialized first).
  const auto& makeAnimal = module.functions()[1];
  const auto& aggregate = module.aggregates()[0];
  // The concrete Dog construction is erased to the existential return type;
  // the erasure record is retained on the function declaration.
  ZC_EXPECT(makeAnimal.returnErasure != zc::none);
  ZC_EXPECT(aggregate.category == HirValueCategory::Value);
  ZC_REQUIRE(aggregate.elements.size() == 1);
  ZC_EXPECT(aggregate.elements[0].value.tag() ==
            checker::signature::CanonicalConstValueTag::Integer);
  // The return feeds the aggregate node; the aggregate type is the concrete
  // Dog type, not the existential dyn Animal type.
  ZC_EXPECT(module.returns()[1].value == aggregate.node);
}

ZC_TEST("HIR pipeline lowers a destructor empty body") {
  HirPipelineFixture fixture(
      "struct Resource { handle: i32, deinit() { } }\n"
      "fn entry() -> i32 { return 41; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& deinit = destructorFunction(module);
  // The empty-body destructor has no parameters, no receiver, no return, and
  // an empty body block.
  ZC_EXPECT(deinit.parameters.size() == 0);
  ZC_EXPECT(deinit.receiver == zc::none);
  ZC_EXPECT(deinit.unsafeBlock == zc::none);
  for (const auto& block : module.blocks()) {
    if (block.node == deinit.body) { ZC_EXPECT(block.statements.size() == 0); }
  }
}

ZC_TEST("HIR pipeline lowers a destructor void-let body") {
  HirPipelineFixture fixture(
      "struct Resource { handle: i32, deinit() { let x: i32 = 0; } }\n"
      "fn entry() -> i32 { return 41; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& deinit = destructorFunction(module);
  // The void-let body retains one scalar local binding and its literal
  // initializer; no return is materialized.
  ZC_EXPECT(deinit.parameters.size() == 0);
  ZC_EXPECT(deinit.receiver == zc::none);
  ZC_REQUIRE(module.locals().size() == 1);
  const auto& local = module.locals()[0];
  ZC_EXPECT(local.initializer != zc::none);
  for (const auto& block : module.blocks()) {
    if (block.node == deinit.body) {
      ZC_REQUIRE(block.statements.size() == 1);
      ZC_EXPECT(block.statements[0] == local.node);
    }
  }
}

ZC_TEST("HIR preserves the destructor field write and its receiver") {
  HirPipelineFixture fixture(
      "struct Resource { handle: i32, deinit() { this.handle = 0; } }\n"
      "fn entry() -> i32 { return 41; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 2);
  const auto& deinit = destructorFunction(module);
  const auto& block = ZC_REQUIRE_NONNULL(module.blocks(deinit.body));
  ZC_REQUIRE(block.statements.size() == 1);
  const auto& write = ZC_REQUIRE_NONNULL(module.parameterFieldWrites(block.statements[0]));
  const auto& receiver = ZC_REQUIRE_NONNULL(deinit.receiver);
  ZC_EXPECT(write.parameter == receiver.key);
  ZC_EXPECT(deinit.parameters.empty());
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(write.value)).value, 0);
}

ZC_TEST("HIR pipeline lowers a postfix-increment expression statement") {
  HirPipelineFixture fixture("fn entry() -> i32 { mut x = 41; x++; return x; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.returns().size() == 1);
  // Two local references: one for the postfix-increment read and one for the
  // return read.
  ZC_REQUIRE(module.localReferences().size() == 2);
  const auto& local = module.locals()[0];
  const auto& returnStatement = module.returns()[0];
  // The return feeds one of the local references (the incremented value).
  bool returnIsLocal = false;
  for (const auto& reference : module.localReferences()) {
    if (returnStatement.value == reference.node) {
      returnIsLocal = true;
      ZC_EXPECT(reference.local == local.local);
    }
  }
  ZC_EXPECT(returnIsLocal);
  ZC_EXPECT(local.initializer != zc::none);
}

ZC_TEST("HIR pipeline lowers a nested unsafe block return") {
  HirPipelineFixture fixture("fn entry() -> i32 { return unsafe { unsafe { 41 } }; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& returned = armReturn(module, module.functions()[0].body);
  ZC_REQUIRE(module.unsafeBlocks().size() == 2);
  const auto& outer = ZC_REQUIRE_NONNULL(module.unsafeBlocks(returned.value));
  const auto& inner = ZC_REQUIRE_NONNULL(module.unsafeBlocks(outer.body));
  ZC_EXPECT(outer.type == returned.resultType);
  ZC_EXPECT(inner.type == returned.resultType);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(inner.body)).value, 41);
}

ZC_TEST("HIR pipeline retains module visibility on a private free function") {
  HirPipelineFixture fixture("fn entry() -> i32 { return 1; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  const auto& function = module.functions()[0];
  // A module-scope function without `pub` has module visibility and internal
  // linkage.
  ZC_EXPECT(function.visibility.kind() == HirVisibilityKind::Module);
  ZC_EXPECT(function.visibility.visibleModule() != zc::none);
  ZC_EXPECT(function.linkage == HirLinkage::Internal);
}

ZC_TEST("HIR pipeline retains external visibility on a public method") {
  HirPipelineFixture fixture(
      "struct S { public fn f(this) -> i32 { return 1; } }\n"
      "fn entry() -> i32 { let s = S {}; return s.f(); }"_zc);
  const auto& module = fixture.hirModule();
  // Two functions: the public method f and the entry helper.
  ZC_REQUIRE(module.functions().size() == 2);
  // The method is materialized first and carries external visibility because
  // it is declared `public`.
  const auto& method = module.functions()[0];
  ZC_EXPECT(method.visibility.kind() == HirVisibilityKind::External);
  ZC_EXPECT(method.visibility.visibleModule() == zc::none);
}

ZC_TEST("HIR lowers an initialized-mut diamond with per-path Overwrite") {
  HirPipelineFixture fixture(
      "fn entry() -> i32 { mut s: i32 = 10; if (1 < 2) { s = 41; } else { s = 7; } return s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.ifStatements().size() == 1);
  ZC_REQUIRE(module.localWrites().size() == 2);
  const auto& local = module.locals()[0];
  const auto& branch = module.ifStatements()[0];
  checkIntegerValue(
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(local.initializer))).value, 10);
  ZC_EXPECT(local.initializerSpan != zc::none);
  const auto& thenBlock = ZC_REQUIRE_NONNULL(module.blocks(branch.thenBlock));
  const auto& elseBlock = ZC_REQUIRE_NONNULL(module.blocks(branch.elseBlock));
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
    ZC_EXPECT(write.local == local.local);
    ZC_EXPECT(write.field == zc::none);
  }
  ZC_EXPECT(thenBlock.statements[0] == module.localWrites()[0].node);
  ZC_EXPECT(elseBlock.statements[0] == module.localWrites()[1].node);
  const auto& mirFunction = recursiveTestMir(fixture, module.functions()[0].definition);
  const auto& mirBranch = recursiveTestSwitch(mirFunction);
  ZC_REQUIRE(mirBranch.arms.size() == 1);
  const mir::MirBlockId armIds[] = {mirBranch.arms[0].target, mirBranch.defaultTarget};
  for (const auto id : armIds) {
    const auto& block = recursiveTestMirBlock(mirFunction, id);
    ZC_REQUIRE(block.statements.size() == 1);
    ZC_EXPECT(block.statements[0].assignmentValue().initialization ==
              mir::MirInitializationKind::Overwrite);
  }
}

ZC_TEST("HIR lowers an initialized-mut diamond whose condition reads the target local") {
  // The comparison leaf reads the local being written. That is only sound
  // because the binding already holds a value when the test runs, so the leaf
  // lowers to a localReference against the diamond's user local.
  HirPipelineFixture fixture(
      "fn entry() -> i32 { mut s: i32 = 10; if (s < 20) { s = 41; } else { s = 7; } return s; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.ifStatements().size() == 1);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& local = module.locals()[0];
  const auto& comparison =
      ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(module.ifStatements()[0].condition));
  // One local reference is the condition leaf; the other is the returned value.
  ZC_REQUIRE(module.localReferences().size() == 2);
  bool conditionLeafIsTargetLocal = false;
  for (const auto& reference : module.localReferences()) {
    if (reference.node != comparison.left && reference.node != comparison.right) continue;
    conditionLeafIsTargetLocal = reference.local == local.local;
  }
  ZC_EXPECT(conditionLeafIsTargetLocal);
  for (const auto& write : module.localWrites()) {
    ZC_EXPECT(write.kind == HirLocalWriteKind::Overwrite);
  }
}

ZC_TEST("HIR pipeline drains a diamond whose late-init condition reads the target local") {
  // In the late-init form the target holds no value when the condition runs, so
  // reading it is a definite-assignment question this carrier does not model.
  // The body is well-formed source, so it must drain as the capability code
  // rather than reach the generic materializer and become an invariant.
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  bool checked = HirPipelineFixture::prepareCheckedSession(
      session,
      "fn entry() -> i32 { mut s: i32; if (s < 20) { s = 41; } else { s = 7; } return s; }"_zc);
  ZC_EXPECT(!checked);
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
}

// A generic nominal instantiation lowers to the same opaque HIR aggregate and
// field-projection pools as a closed nominal; the instantiation rides the
// semantic type ids and needs no generic-specific node. This is the HIR-layer
// acceptance contract for generic nominal body instantiation.
ZC_TEST("HIR pipeline lowers a generic nominal aggregate field projection") {
  HirPipelineFixture fixture(
      "class Task<T> { handle: i64, }\n"
      "fn entry() -> i64 { let task: Task<i64> = Task<i64> { handle: 7 }; "
      "return task.handle; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 1);
  ZC_REQUIRE(module.locals().size() == 1);
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.localFieldProjections().size() == 1);
  const auto& function = module.functions()[0];
  const auto& local = module.locals()[0];
  const auto& aggregate = module.aggregates()[0];
  const auto& projection = module.localFieldProjections()[0];
  ZC_EXPECT(local.initializer == aggregate.node);
  ZC_EXPECT(aggregate.type == local.type);
  ZC_EXPECT(projection.receiverType == local.type);
  ZC_EXPECT(projection.type == function.resultType);
  ZC_EXPECT(projection.category == HirValueCategory::Place);
  ZC_REQUIRE(aggregate.evaluatedElements.size() == 1);
  const auto& field = aggregate.evaluatedElements[0];
  ZC_EXPECT(field.type == function.resultType);
  ZC_EXPECT(field.field == projection.field);
  checkIntegerValue(ZC_REQUIRE_NONNULL(module.expressions(field.expression)).value, 7);
  // The full pipeline stays green, so the i64 carrier widening reaches native.
  ZC_REQUIRE(fixture.compilerSession().getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("HIR lowers a struct with an f64 field") {
  HirPipelineFixture fixture(
      "struct BoxF { handle: f64, }\n"
      "fn entry() -> f64 { let box = BoxF { handle: 7.0 }; return box.handle; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.aggregates()[0].evaluatedElements.size() == 1);
  const auto& field = module.aggregates()[0].evaluatedElements[0];
  const auto& literal = ZC_REQUIRE_NONNULL(module.expressions(field.expression));
  ZC_EXPECT(literal.value.tag() == checker::signature::CanonicalConstValueTag::Float);
}

ZC_TEST("HIR lowers a struct field initialized from a local") {
  HirPipelineFixture fixture(
      "struct Box64 { handle: i64, }\n"
      "fn entry() -> i64 { let value: i64 = 7; let box = Box64 { handle: value }; "
      "return box.handle; }"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.aggregates().size() == 1);
  ZC_REQUIRE(module.aggregates()[0].evaluatedElements.size() == 1);
  const auto& field = module.aggregates()[0].evaluatedElements[0];
  ZC_EXPECT(module.localReferences(field.expression) != zc::none);
}

// A generic method call on an instantiated nominal keeps its method-capability
// drain; the generic nominal value flows, but generic method receivers remain
// outside this slice.
ZC_TEST("HIR pipeline drains a generic method call on an instantiated nominal") {
  identity::SemanticContextFactory contextFactory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;
  driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
  bool checked = HirPipelineFixture::prepareCheckedSession(
      session,
      "class Task<T> { handle: i64, fn get(this) -> i64 { return this.handle; } }\n"
      "fn entry() -> i64 { let task: Task<i64> = Task<i64> { handle: 7 }; "
      "return task.get(); }"_zc);
  ZC_EXPECT(!checked);
  ZC_EXPECT(session.hasDiagnosticErrors());
  ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
}

driver::CoreSourceInput taskHirCoreSource() {
  constexpr auto source = R"zom(
module task;
import marker::{Copy};

export class Task<T> {
  private handle: i64,
  public fn join(#[zom::param::move] this) -> i64 { return __zom_task_join(this.handle); }
}

impl !Copy for Task<i64>;

#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(entry: fn(i64) -> i64, argument: i64) -> Task<i64>;
#[zom::intrinsic(role = task_join)]
fn __zom_task_join(handle: i64) -> i64;
)zom"_zc;
  return driver::CoreSourceInput{zc::heapString("core.task"_zc), zc::heapString("core/task.zom"_zc),
                                 zc::heapArray<zc::byte>(source.asBytes())};
}

ZC_TEST("HIR task spawn and join retain argument carriers and handle locals") {
  HirPipelineFixture fixture(
      R"zom(
import core::task::{Task};

fn compute(x: i64) -> i64 { return x + x; }

fn seeded() -> i64 {
  let seed: i64 = 21;
  let work = spawn compute(seed);
  let result = work.join();
  return result;
}

fn parameterized(seed: i64) -> i64 {
  let work = spawn compute(seed);
  let result = work.join();
  return result;
}

fn wrapped() -> i64 {
  {
    let work = spawn compute(21);
    let result = work.join();
    return result;
  }
}

class Runner {
  public fn run() -> i64 {
    let work = spawn compute(21);
    let result = work.join();
    return result;
  }
}
)zom"_zc,
      taskHirCoreSource());
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.taskSpawns().size() == 4);
  ZC_REQUIRE(module.taskJoins().size() == 4);
  const auto dumped = module.dump();
  const auto& dump = ZC_REQUIRE_NONNULL(dumped);
  const auto entry = module.taskSpawns()[0].entryCallee;
  size_t literalArguments = 0;
  size_t localArguments = 0;
  size_t parameterArguments = 0;
  for (const auto& spawn : module.taskSpawns()) {
    ZC_EXPECT(spawn.entryCallee == entry);
    literalArguments += module.expressions(spawn.argument) != zc::none;
    localArguments += module.localReferences(spawn.argument) != zc::none;
    parameterArguments += module.parameterReferences(spawn.argument) != zc::none;
    ZC_EXPECT(dump.contains(zc::str("task-spawn h"_zc, spawn.node.ordinal(), " callee="_zc)));
    ZC_EXPECT(dump.contains(zc::str(" arg=h"_zc, spawn.argument.ordinal(), " result="_zc)));
  }
  ZC_EXPECT(literalArguments == 2);
  ZC_EXPECT(localArguments == 1);
  ZC_EXPECT(parameterArguments == 1);
  for (const auto& join : module.taskJoins()) {
    ZC_EXPECT(module.localReferences(join.handle) != zc::none);
    ZC_EXPECT(dump.contains(zc::str("task-join h"_zc, join.node.ordinal(), " callee="_zc)));
    ZC_EXPECT(dump.contains(zc::str(" handle=h"_zc, join.handle.ordinal(), " result="_zc)));
  }
}

ZC_TEST("HIR fails closed when task statements do not preserve the handle and answer chain") {
  constexpr auto prefix = R"zom(
import core::task::{Task};
fn compute(x: i64) -> i64 { return x + x; }
)zom"_zc;
  constexpr zc::StringPtr bodies[] = {
      R"zom(fn run() -> i64 {
  let first = spawn compute(21);
  let firstAnswer = first.join();
  let second = spawn compute(22);
  let secondAnswer = second.join();
  return secondAnswer;
})zom"_zc,
      R"zom(fn run() -> i64 {
  let handle = spawn compute(21);
  handle.join();
  return 41;
})zom"_zc,
      R"zom(fn run() -> i64 {
  let handle = spawn compute(21);
  let answer = handle.join();
  return 41;
})zom"_zc,
      R"zom(fn run() {
  let handle = spawn compute(21);
  let answer = handle.join();
  1;
})zom"_zc,
      R"zom(fn run() -> i64 {
  let handle = spawn compute(21);
  let answer = handle.join();
  let copy = answer;
  return copy;
})zom"_zc,
      R"zom(fn run() -> i64 {
  compute(2);
  let handle = spawn compute(21);
  let answer = handle.join();
  return answer;
})zom"_zc,
      R"zom(fn run(seed: i64) -> i64 {
  let data = seed;
  let handle = spawn compute(data);
  let answer = handle.join();
  return answer;
})zom"_zc,
      R"zom(fn run() -> i64 {
  let unused: i64 = 21;
  let handle = spawn compute(21);
  let answer = handle.join();
  return answer;
})zom"_zc,
      R"zom(fn run() -> i64 {
  let seed: i64 = 21, extra: i64 = 2;
  let handle = spawn compute(seed);
  let answer = handle.join();
  return answer;
})zom"_zc,
  };
  for (auto body : bodies) {
    identity::SemanticContextFactory contextFactory;
    basic::LangOptions languageOptions;
    basic::CompilerOptions compilerOptions;
    driver::CompilerSession session(contextFactory, languageOptions, compilerOptions);
    const auto source = zc::str(prefix, body);
    ZC_EXPECT(!HirPipelineFixture::prepareCheckedSession(session, source, taskHirCoreSource()));
    ZC_EXPECT(session.getIncidents().empty());
    ZC_EXPECT(session.getVerifiedHirModules().size() == 0);
    ZC_REQUIRE(session.finalizeDiagnostics());
    const auto facts = ZC_REQUIRE_NONNULL(session.getDiagnostics()).authoritative().diagnostics();
    ZC_REQUIRE(facts.size() == 1);
    ZC_EXPECT(facts[0].code() == diagnostics::DiagID::FunctionBodySemanticsUnavailable);
    ZC_EXPECT(facts[0].primary().range().byteStart == prefix.size());
  }
}

ZC_TEST("HIR verified match chains retain discriminants and destructured enum operands") {
  HirPipelineFixture fixture(R"zom(
enum Color { Red, Green, Blue }
enum Either { Left(i32), Right(i32) }
enum Triple { First(i32), Second(i32), Third(i32) }

fn byNumber(value: i32) -> i32 {
  match (value) { when 1 => return 41; when 2 => return 7; default => return 0; }
}

fn byColor(value: Color) -> i32 {
  match (value) {
    when Color::Red => return 41;
    when Color::Green => return 7;
    when Color::Blue => return 0;
  }
}

fn byEither(value: Either) -> i32 {
  match (value) { when Either::Left(n) => return n; when Either::Right(n) => return n; }
}

fn byTriple(value: Triple) -> i32 {
  match (value) {
    when Triple::First(n) => return n;
    when Triple::Second(n) => return n;
    when Triple::Third(n) => return n;
  }
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.functions().size() == 4);
  ZC_REQUIRE(module.matchStatements().size() == 4);
  size_t payloadBindings = 0;
  size_t tagTests = 0;
  for (const auto& match : module.matchStatements()) {
    ZC_EXPECT(module.parameterReferences(match.scrutinee) != zc::none);
    for (const auto& arm : match.arms) {
      ZC_EXPECT(arm.pattern.value != zc::none);
      if (arm.pattern.kind == HirMatchPatternKind::Enum) {
        ZC_EXPECT(arm.pattern.variant.isValid());
        ++tagTests;
      } else {
        ZC_EXPECT(arm.pattern.kind == HirMatchPatternKind::Literal);
      }
      for (const auto& payload : arm.pattern.children) {
        ZC_EXPECT(payload.kind == HirMatchPatternKind::Binding);
        const auto& returned = armReturn(module, arm.body);
        ZC_EXPECT(ZC_REQUIRE_NONNULL(module.localReferences(returned.value)).local ==
                  payload.local);
        ++payloadBindings;
      }
    }
  }
  ZC_EXPECT(tagTests == 8);
  ZC_EXPECT(payloadBindings == 5);
}

ZC_TEST("HIR conditional returns retain checked calls, unary guards, and arm operations") {
  HirPipelineFixture fixture(R"zom(
fn predicate(a: bool, b: bool) -> bool { return a && b; }

fn withCall(flag: bool) -> i32 {
  if (predicate(flag, true)) { return 41; } else { return 7; }
}

fn withMatchGuard(b: bool, x: i32) -> i32 {
  match (b) { when true if (x > 0) => return 41; default => return 7; }
}

fn withNot(b: bool) -> i32 {
  if (!b) { return 41; } else { return 7; }
}

fn withLiteralNot() -> i32 {
  if (!false) { return 41; } else { return 7; }
}

fn withBinaryArm(x: i32) -> i32 {
  if (x < 0) { return 0 - x; } else { return x; }
}

struct Cell {
  value: i32,
  fn choose(this, flag: bool) -> i32 {
    if (flag) { return 41; } else { return 7; }
  }
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.ifStatements().size() == 5);
  ZC_REQUIRE(module.matchStatements().size() == 1);
  ZC_REQUIRE(module.calls().size() == 1);
  const auto& call = module.calls()[0];
  ZC_REQUIRE(call.arguments.size() == 2);
  ZC_EXPECT(module.parameterReferences(ZC_REQUIRE_NONNULL(call.arguments[0].expression)) !=
            zc::none);
  const auto& flag =
      ZC_REQUIRE_NONNULL(module.expressions(ZC_REQUIRE_NONNULL(call.arguments[1].expression)));
  ZC_EXPECT(ZC_REQUIRE_NONNULL(flag.value.booleanValue()));
  const auto& match = module.matchStatements()[0];
  ZC_REQUIRE(match.arms.size() == 1);
  const auto& guard = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(match.arms[0].guard));
  ZC_EXPECT(guard.operation == PrimitiveOperation::Gt);
  size_t callConditions = 0;
  size_t unaryConditions = 0;
  size_t arithmeticArms = 0;
  const auto dump = module.dump();
  const auto& text = ZC_REQUIRE_NONNULL(dump);
  for (const auto& branch : module.ifStatements()) {
    callConditions += branch.condition == call.node;
    ZC_IF_SOME(operation, module.primitiveBinaryOperations(branch.condition)) {
      if (operation.operation == PrimitiveOperation::Eq) ++unaryConditions;
    }
    ZC_IF_SOME(operation,
               module.primitiveBinaryOperations(armReturn(module, branch.thenBlock).value)) {
      if (operation.operation == PrimitiveOperation::Sub) ++arithmeticArms;
    }
    ZC_EXPECT(text.contains(zc::str("if-statement h"_zc, branch.node.ordinal(), " condition=h"_zc,
                                    branch.condition.ordinal())));
  }
  ZC_EXPECT(callConditions == 1);
  ZC_EXPECT(unaryConditions == 2);
  ZC_EXPECT(arithmeticArms == 1);
}

ZC_TEST("HIR leading-local conditionals retain computed operands and arm bindings") {
  HirPipelineFixture fixture(R"zom(
fn computedParameter(x: i32) -> i32 {
  if (x + 1 < 3) { return 41; } else { return 7; }
}

fn computedLocals() -> i32 {
  let a: f32 = 1.5;
  let b: f32 = 2.5;
  if (a + b < 10.0) { return 41; } else { return 7; }
}

fn localGuard(x: i32) -> i32 {
  let initial: i32 = x;
  let offset: i32 = initial + 1;
  let flag = !false;
  if (!flag) { return initial + x; } else { return offset - 1; }
}

fn matchHoisted(b: bool) -> i32 {
  match (b) {
    when true => { let n = 40; let result = n; return result + 1; }
    when false => { let n = 42; let result = n; return result - 1; }
  }
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.ifStatements().size() == 3);
  ZC_REQUIRE(module.matchStatements().size() == 1);
  ZC_EXPECT(module.locals().size() == 9);
  size_t computedConditions = 0;
  size_t binaryArms = 0;
  for (const auto& branch : module.ifStatements()) {
    const auto& condition = ZC_REQUIRE_NONNULL(module.primitiveBinaryOperations(branch.condition));
    computedConditions += module.primitiveBinaryOperations(condition.left) != zc::none;
    binaryArms +=
        module.primitiveBinaryOperations(armReturn(module, branch.thenBlock).value) != zc::none;
    binaryArms +=
        module.primitiveBinaryOperations(armReturn(module, branch.elseBlock).value) != zc::none;
  }
  const auto& match = module.matchStatements()[0];
  ZC_REQUIRE(match.arms.size() == 2);
  for (const auto& arm : match.arms) {
    const auto& block = ZC_REQUIRE_NONNULL(module.blocks(arm.body));
    ZC_REQUIRE(block.statements.size() == 3);
    ZC_EXPECT(module.locals(block.statements[0]) != zc::none);
    ZC_EXPECT(module.locals(block.statements[1]) != zc::none);
    binaryArms += module.primitiveBinaryOperations(armReturn(module, arm.body).value) != zc::none;
  }
  ZC_EXPECT(computedConditions == 2);
  ZC_EXPECT(binaryArms == 4);
}

ZC_TEST("HIR primitive returns lower literal unary operations and a receiver comparison") {
  HirPipelineFixture fixture(R"zom(
fn invert() -> bool { return !false; }
fn negate() -> i32 { return -42; }
fn complement() -> i32 { return ~41; }
fn retain() -> i32 { return +41; }

struct Cell {
  value: i32,
  fn below(this, candidate: i32) -> bool { return candidate < 41; }
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.functions().size() == 5);
  size_t comparisonReturns = 0;
  for (const auto& operation : module.primitiveBinaryOperations()) {
    if (operation.operation == checker::PrimitiveOperation::Lt) ++comparisonReturns;
  }
  ZC_EXPECT(comparisonReturns == 1);
}

ZC_TEST("HIR pipeline substitutes a module const read without storage") {
  HirPipelineFixture fixture(
      "const base: i32 = 40;\n"
      "fn entry() -> i32 { return base; }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 1);
  const auto& declaration = module.declarations()[0];
  ZC_EXPECT(declaration.definitionKind == identity::DefinitionKind::Constant);
  ZC_EXPECT(module.globalReferences().size() == 0);
  ZC_REQUIRE(module.expressions().size() == 2);
  const auto& returned = ZC_REQUIRE_NONNULL(
      module.returns(ZC_REQUIRE_NONNULL(module.blocks(module.functions()[0].body)).statements[0]));
  const auto& substituted = ZC_REQUIRE_NONNULL(module.expressions(returned.value));
  ZC_EXPECT(substituted.type == declaration.inferredType);
  checkIntegerValue(substituted.value, 40);
  auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
}

ZC_TEST("HIR pipeline folds module const field and index projections") {
  HirPipelineFixture fixture(R"zom(
struct Pair { value: i32, flag: bool }
const base: i32 = 40;
const pair: Pair = Pair { value: base, flag: true };
const values: [i32; 2] = [7, 8];
fn entry() -> i32 { return pair.value + values[1]; }
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_EXPECT(module.fieldProjections().size() == 0);
  ZC_EXPECT(module.indexProjections().size() == 0);
  ZC_REQUIRE(module.primitiveBinaryOperations().size() == 1);
  const auto& addition = module.primitiveBinaryOperations()[0];
  const auto& left = ZC_REQUIRE_NONNULL(module.expressions(addition.left));
  const auto& right = ZC_REQUIRE_NONNULL(module.expressions(addition.right));
  checkIntegerValue(left.value, 40);
  checkIntegerValue(right.value, 8);
}

ZC_TEST("HIR pipeline retains read-only references to immutable module lets") {
  HirPipelineFixture fixture(R"zom(
struct Pair { value: i32, flag: bool }
let slot: i32 = 2;
let pair: Pair = Pair { value: 3, flag: true };
fn entry() -> i32 {
  return slot + pair.value;
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.globalReferences().size() >= 2);
  for (const auto& reference : module.globalReferences()) {
    ZC_EXPECT(reference.category == HirValueCategory::Place);
    ZC_EXPECT(reference.type.isValid());
  }
  ZC_REQUIRE(module.fieldProjections().size() == 1);
  ZC_EXPECT(module.lookupHirNodeKind(module.fieldProjections()[0].object)
                .orDefault(HirNodeKind::Invalid) == HirNodeKind::GlobalReference);
  auto dump = module.dump();
  ZC_REQUIRE(dump != zc::none);
  ZC_IF_SOME(text, dump) { ZC_EXPECT(text.contains("global-ref h"_zc)); }
}

ZC_TEST("HIR pipeline lowers shared borrows of immutable module lets to global addresses") {
  HirPipelineFixture fixture(R"zom(
struct Pair { value: i32, flag: bool }
let pair: Pair = Pair { value: 3, flag: true };
fn entry() -> i32 {
  let reference: &i32 = &pair.value;
  return *reference;
}
)zom"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.borrows().size() == 1);
  const auto& borrow = module.borrows()[0];
  ZC_EXPECT(borrow.mutability == type::semantic::Mutability::Const);
  ZC_REQUIRE(module.fieldProjections().size() == 1);
  ZC_EXPECT(module.lookupHirNodeKind(module.fieldProjections()[0].object)
                .orDefault(HirNodeKind::Invalid) == HirNodeKind::GlobalReference);
  const auto builtMir = fixture.compilerSession().getOwnershipCheckedMirModules();
  ZC_REQUIRE(builtMir.size() == 1);
  const zc::Maybe<const mir::VerifiedBuiltMir&> verified = builtMir[0].builtMir();
  ZC_REQUIRE(verified != zc::none);
  bool foundAddress = false;
  ZC_IF_SOME(mir, verified) {
    ZC_REQUIRE(mir.globals().size() == 1);
    ZC_EXPECT(mir.globals()[0].definitionKind == identity::DefinitionKind::Static);
    ZC_EXPECT(mir.globals()[0].mutability == type::semantic::Mutability::Const);
    for (const auto& function : mir.functions()) {
      for (const auto& block : function.blocks) {
        for (const auto& statement : block.statements) {
          if (statement.kind() != mir::MirStatementKind::Assign) continue;
          const auto& value = statement.assignmentValue().value;
          if (value.kind() != mir::MirRvalueKind::GlobalAddr) continue;
          const auto& address = value.globalAddrValue();
          ZC_EXPECT(address.global == mir.globals()[0].definition);
          ZC_REQUIRE(address.projections.size() == 1);
          ZC_EXPECT(address.projections[0].kind() == mir::MirProjectionKind::Field);
          foundAddress = true;
        }
      }
    }
  }
  ZC_EXPECT(foundAddress);
}

ZC_TEST("HIR pipeline attaches a dynamic runtime initializer to a mutable module binding") {
  HirPipelineFixture fixture("mut slot: i32 = 2;\nfn entry() -> i32 { return slot; }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 1);
  const auto& declaration = module.declarations()[0];
  ZC_EXPECT(declaration.definitionKind == identity::DefinitionKind::Static);
  ZC_EXPECT(declaration.mutability == type::semantic::Mutability::Mutable);
  ZC_EXPECT(declaration.constantValue != zc::none);
  const auto runtime = module.runtimeInitializers(declaration.initializer);
  ZC_REQUIRE(runtime != zc::none);
  const auto& initializer = ZC_ASSERT_NONNULL(runtime);
  ZC_REQUIRE(initializer.operations.size() == 2);
  ZC_EXPECT(initializer.root == 0);
  ZC_EXPECT(initializer.operations[0].kind ==
            checker::constant_evaluation::RuntimeInitializerOpKind::Literal);
  ZC_EXPECT(initializer.operations[0].constant != zc::none);
  ZC_EXPECT(initializer.operations[1].kind ==
            checker::constant_evaluation::RuntimeInitializerOpKind::GlobalStore);
  ZC_EXPECT(initializer.operations[1].definition == declaration.definition);
  ZC_EXPECT(initializer.dependencies.empty());
}

ZC_TEST("HIR runtime initializer verifier rejects malformed module references") {
  HirPipelineFixture fixture(
      "const frozen: i32 = 4;\n"
      "let plain: i32 = 5;\n"
      "mut seed: i32 = 1;\n"
      "mut wide: i64 = 7;\n"
      "mut derived: i32 = seed + 2;\n"
      "mut later: i32 = 3;\n"
      "const trailing: i32 = 9;\n"
      "fn helper() -> i32 { return 0; }\n"_zc);
  const auto& module = fixture.hirModule();
  ZC_REQUIRE(module.declarations().size() == 7);
  const HirValueDeclaration* sourceDerived = nullptr;
  for (const auto& declaration : module.declarations()) {
    if (declaration.sourceOrdinal == 4) sourceDerived = &declaration;
  }
  ZC_REQUIRE(sourceDerived != nullptr);
  auto sourceRuntime = module.runtimeInitializers(sourceDerived->initializer);
  ZC_REQUIRE(sourceRuntime != zc::none);
  const auto& sourceInitializer = ZC_ASSERT_NONNULL(sourceRuntime);

  detail::HirNodeBuilder builder;
  for (const auto& source : module.declarations()) {
    const auto declarationNode = builder.allocateNode(ast::NodeId{});
    const auto patternNode = builder.allocateNode(ast::NodeId{});
    const auto initializerNode = builder.allocateNode(ast::NodeId{});
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
    ZC_IF_SOME(value, source.constantValue) { constant = value.clone(); }
    zc::Vector<HirConstantDependency> dependencies;
    for (const auto& dependency : source.dependencies) {
      dependencies.add(HirConstantDependency{dependency.definition, dependency.digest});
    }
    builder.table.add(HirValueDeclaration{
        declarationNode, source.definition, source.definitionKind, source.declaredType,
        source.inferredType, source.mutability, source.visibility.clone(), source.linkage,
        source.sourceSpan, patternNode, initializerNode, zc::mv(constant), zc::mv(dependencies),
        source.sourceOrdinal});
  }
  auto& declarations = test::HirCandidateTestAccess::declarations(builder);
  ZC_REQUIRE(declarations.size() == 7);
  const auto declarationAt = [&](uint32_t ordinal) -> HirValueDeclaration& {
    for (auto& declaration : declarations) {
      if (declaration.sourceOrdinal == ordinal) return declaration;
    }
    ZC_FAIL_REQUIRE("missing test HIR declaration");
  };
  const auto frozenDefinition = declarationAt(0).definition;
  const auto frozenInitializer = declarationAt(0).initializer;
  const auto plainDefinition = declarationAt(1).definition;
  const auto wideDefinition = declarationAt(3).definition;
  const auto derivedDefinition = declarationAt(4).definition;
  const auto laterDefinition = declarationAt(5).definition;
  const auto trailingDefinition = declarationAt(6).definition;
  ZC_REQUIRE(module.functions().size() == 1);
  const auto helperDefinition = module.functions()[0].definition;

  const auto& types = ZC_REQUIRE_NONNULL(fixture.compilerSession().getSemanticTypeStore());
  detail::HirStructure structure{types,
                                 builder.table,
                                 zc::heapArray<detail::HirNodeStructure>(builder.table.size() + 1),
                                 {},
                                 {},
                                 {},
                                 {},
                                 {},
                                 {}};
  for (const auto& declaration : declarations) {
    structure.definitions.upsert(declaration.definition, module.module());
  }
  for (const auto& function : module.functions()) {
    structure.definitions.upsert(function.definition, module.module());
  }
  zc::HashMap<identity::DefId, size_t> declarationIndex;
  for (size_t index = 0; index < declarations.size(); ++index) {
    declarationIndex.insert(declarations[index].definition, index);
  }
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& identities = ZC_ASSERT_NONNULL(authority);
  identity::DefId externalInterface;
  identity::ModuleId externalModule;
  for (const auto& visible : identities.modules()) {
    if (visible.module() == module.module()) continue;
    for (const auto& candidate : visible.definitions().identities().definitions()) {
      if (candidate.record().kind() == identity::DefinitionKind::Interface) {
        externalInterface = candidate.handle();
        externalModule = visible.module();
        break;
      }
    }
    if (externalInterface != identity::DefId{}) break;
  }
  ZC_REQUIRE(externalInterface != identity::DefId{});
  structure.definitions.upsert(externalInterface, externalModule);
  const auto cloneRuntime = [&]() {
    HirRuntimeInitializerExpression copy;
    copy.node = declarationAt(4).initializer;
    copy.type = sourceInitializer.type;
    copy.root = sourceInitializer.root;
    copy.sourceSpan = sourceInitializer.sourceSpan;
    for (const auto& operation : sourceInitializer.operations) {
      checker::constant_evaluation::RuntimeInitializerNode converted;
      converted.kind = operation.kind;
      converted.type = operation.type;
      converted.definition = operation.definition;
      converted.operation = operation.operation;
      converted.operandA = operation.operandA;
      converted.operandB = operation.operandB;
      for (const auto operand : operation.operands) converted.operands.add(operand);
      for (const auto field : operation.fields) converted.fields.add(field);
      ZC_IF_SOME(constant, operation.constant) { converted.constant = constant.clone(); }
      copy.operations.add(zc::mv(converted));
    }
    for (const auto& dependency : sourceInitializer.dependencies) {
      copy.dependencies.add(dependency);
    }
    return copy;
  };
  auto baseline = cloneRuntime();
  ZC_EXPECT(detail::verifyRuntimeInitializerRecord(baseline, structure, builder.table,
                                                   declarationIndex, module.module(), identities));
  auto forwardConstant = cloneRuntime();
  forwardConstant.dependencies.add(trailingDefinition);
  ZC_EXPECT(detail::verifyRuntimeInitializerRecord(forwardConstant, structure, builder.table,
                                                   declarationIndex, module.module(), identities));
  const auto expectRejected = [&](auto&& mutate) {
    auto candidate = cloneRuntime();
    mutate(candidate);
    ZC_EXPECT(!detail::verifyRuntimeInitializerRecord(
        candidate, structure, builder.table, declarationIndex, module.module(), identities));
  };
  const auto loadOperation = [](HirRuntimeInitializerExpression& runtime)
      -> checker::constant_evaluation::RuntimeInitializerNode& {
    for (auto& operation : runtime.operations) {
      if (operation.kind == checker::constant_evaluation::RuntimeInitializerOpKind::GlobalLoad) {
        return operation;
      }
    }
    ZC_FAIL_REQUIRE("missing test HIR global-load operation");
  };
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = derivedDefinition; });
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = identity::DefId{}; });
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = helperDefinition; });
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = frozenDefinition; });
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = plainDefinition; });
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = wideDefinition; });
  expectRejected([&](auto& runtime) { loadOperation(runtime).definition = laterDefinition; });
  expectRejected([&](auto& runtime) { runtime.dependencies.add(laterDefinition); });
  expectRejected([&](auto& runtime) { runtime.dependencies.add(helperDefinition); });
  expectRejected([&](auto& runtime) { runtime.dependencies.add(derivedDefinition); });
  expectRejected([&](auto& runtime) { runtime.dependencies.add(externalInterface); });
  expectRejected([&](auto& runtime) {
    runtime.operations[runtime.operations.size() - 1].definition = laterDefinition;
  });
  {
    auto& owner = declarationAt(4);
    const auto saved = owner.definitionKind;
    owner.definitionKind = identity::DefinitionKind::Constant;
    expectRejected([](auto&) {});
    owner.definitionKind = saved;
    const auto savedMutability = owner.mutability;
    owner.mutability = type::semantic::Mutability::Const;
    expectRejected([](auto&) {});
    owner.mutability = savedMutability;
    const auto savedInitializer = owner.initializer;
    owner.initializer = frozenInitializer;
    expectRejected([](auto&) {});
    owner.initializer = savedInitializer;
  }
}

}  // namespace

ZC_TEST("HIR runtime initializer verifier rejects aggregate target kinds") {
  HirPipelineFixture fixture(
      "struct Pair { value: i32 }\n"
      "enum Choice { Small, Large(i32) }\n"
      "mut seed: i32 = 1;\n"
      "mut pair: Pair = Pair { value: seed };\n"
      "mut choice: Choice = Choice::Large(seed);\n"
      "fn helper() -> i32 { return 0; }\n"_zc);
  const auto& module = fixture.hirModule();
  const auto& types = ZC_REQUIRE_NONNULL(fixture.compilerSession().getSemanticTypeStore());
  auto authority = fixture.compilerSession().materializeCheckerIdentityAuthority();
  ZC_REQUIRE(authority != zc::none);
  const auto& identities = ZC_ASSERT_NONNULL(authority);
  const HirValueDeclaration* structOwner = nullptr;
  const HirValueDeclaration* enumOwner = nullptr;
  for (const auto& declaration : module.declarations()) {
    auto runtime = module.runtimeInitializers(declaration.initializer);
    if (runtime == zc::none) continue;
    for (const auto& operation : ZC_ASSERT_NONNULL(runtime).operations) {
      if (operation.kind ==
          checker::constant_evaluation::RuntimeInitializerOpKind::StructAggregate) {
        structOwner = &declaration;
      }
      if (operation.kind == checker::constant_evaluation::RuntimeInitializerOpKind::EnumVariant) {
        enumOwner = &declaration;
      }
    }
  }
  ZC_REQUIRE(structOwner != nullptr);
  ZC_REQUIRE(enumOwner != nullptr);
  ZC_REQUIRE(module.functions().size() == 1);
  const auto helperDefinition = module.functions()[0].definition;
  identity::DefId seedDefinition;
  for (const auto& declaration : module.declarations()) {
    if (declaration.sourceOrdinal == 0 &&
        declaration.definitionKind == identity::DefinitionKind::Static) {
      seedDefinition = declaration.definition;
    }
  }
  ZC_REQUIRE(seedDefinition != identity::DefId{});

  detail::HirNodeBuilder builder;
  for (const auto& source : module.declarations()) {
    const auto declarationNode = builder.allocateNode(ast::NodeId{});
    const auto patternNode = builder.allocateNode(ast::NodeId{});
    const auto initializerNode = builder.allocateNode(ast::NodeId{});
    zc::Maybe<checker::checked::CanonicalConstValue> constant;
    ZC_IF_SOME(value, source.constantValue) { constant = value.clone(); }
    zc::Vector<HirConstantDependency> dependencies;
    for (const auto& dependency : source.dependencies) {
      dependencies.add(HirConstantDependency{dependency.definition, dependency.digest});
    }
    builder.table.add(HirValueDeclaration{
        declarationNode, source.definition, source.definitionKind, source.declaredType,
        source.inferredType, source.mutability, source.visibility.clone(), source.linkage,
        source.sourceSpan, patternNode, initializerNode, zc::mv(constant), zc::mv(dependencies),
        source.sourceOrdinal});
  }
  detail::HirStructure structure{types,
                                 builder.table,
                                 zc::heapArray<detail::HirNodeStructure>(builder.table.size() + 1),
                                 {},
                                 {},
                                 {},
                                 {},
                                 {},
                                 {}};
  for (const auto& visible : identities.modules()) {
    for (const auto& candidate : visible.definitions().identities().definitions()) {
      structure.definitions.upsert(candidate.handle(), visible.module());
    }
    for (const auto& candidate : visible.definitions().closureDefinitions()) {
      structure.definitions.upsert(candidate.definition, visible.module());
    }
  }
  zc::HashMap<identity::DefId, size_t> declarationIndex;
  for (size_t index = 0; index < builder.table.declarations().size(); ++index) {
    declarationIndex.insert(builder.table.declarations()[index].definition, index);
  }
  identity::DefId externalInterface;
  for (const auto& visible : identities.modules()) {
    if (visible.module() == module.module()) continue;
    for (const auto& candidate : visible.definitions().identities().definitions()) {
      if (candidate.record().kind() == identity::DefinitionKind::Interface) {
        externalInterface = candidate.handle();
        break;
      }
    }
    if (externalInterface != identity::DefId{}) break;
  }
  ZC_REQUIRE(externalInterface != identity::DefId{});

  const auto cloneRuntime = [&](const HirValueDeclaration& owner) {
    auto runtime = module.runtimeInitializers(owner.initializer);
    ZC_REQUIRE(runtime != zc::none);
    const auto& source = ZC_ASSERT_NONNULL(runtime);
    HirRuntimeInitializerExpression copy;
    copy.node = owner.initializer;
    copy.type = source.type;
    copy.root = source.root;
    copy.sourceSpan = source.sourceSpan;
    for (const auto& operation : source.operations) {
      checker::constant_evaluation::RuntimeInitializerNode converted;
      converted.kind = operation.kind;
      converted.type = operation.type;
      converted.definition = operation.definition;
      converted.operation = operation.operation;
      converted.operandA = operation.operandA;
      converted.operandB = operation.operandB;
      for (const auto operand : operation.operands) converted.operands.add(operand);
      for (const auto field : operation.fields) converted.fields.add(field);
      ZC_IF_SOME(constant, operation.constant) { converted.constant = constant.clone(); }
      copy.operations.add(zc::mv(converted));
    }
    for (const auto& dependency : source.dependencies) copy.dependencies.add(dependency);
    return copy;
  };
  const auto expectRejected = [&](const HirValueDeclaration& owner,
                                  checker::constant_evaluation::RuntimeInitializerOpKind kind,
                                  identity::DefId target) {
    auto candidate = cloneRuntime(owner);
    bool mutated = false;
    for (auto& operation : candidate.operations) {
      if (operation.kind != kind) continue;
      operation.definition = target;
      mutated = true;
      break;
    }
    ZC_REQUIRE(mutated);
    ZC_EXPECT(!detail::verifyRuntimeInitializerRecord(
        candidate, structure, builder.table, declarationIndex, module.module(), identities));
  };
  auto baselineStruct = cloneRuntime(*structOwner);
  ZC_EXPECT(detail::verifyRuntimeInitializerRecord(baselineStruct, structure, builder.table,
                                                   declarationIndex, module.module(), identities));
  auto baselineEnum = cloneRuntime(*enumOwner);
  ZC_EXPECT(detail::verifyRuntimeInitializerRecord(baselineEnum, structure, builder.table,
                                                   declarationIndex, module.module(), identities));
  const auto structKind = checker::constant_evaluation::RuntimeInitializerOpKind::StructAggregate;
  const auto enumKind = checker::constant_evaluation::RuntimeInitializerOpKind::EnumVariant;
  expectRejected(*structOwner, structKind, externalInterface);
  expectRejected(*structOwner, structKind, helperDefinition);
  expectRejected(*structOwner, structKind, seedDefinition);
  expectRejected(*enumOwner, enumKind, externalInterface);
  expectRejected(*enumOwner, enumKind, helperDefinition);
  expectRejected(*enumOwner, enumKind, seedDefinition);
}

}  // namespace zomlang::compiler::hir
