#!/usr/bin/env python3

import argparse
import os
import re
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
COMPILER_ROOT = ROOT / "compiler"
TOOLS_ROOT = ROOT / "tools"
SESSION_HEADER = Path("compiler/driver/session/compiler-session.h")
SESSION_SOURCE = Path("compiler/driver/session/compiler-session.cc")
SESSION_IMPL = SESSION_SOURCE.with_name("session-impl.h")
FRONTEND_SOURCE = SESSION_SOURCE.with_name("frontend-pipeline.cc")
BACKEND_SOURCE = SESSION_SOURCE.with_name("backend-pipeline.cc")
WORKSPACE_SOURCE = SESSION_SOURCE.with_name("package-workspace.cc")
SESSION_IMPLEMENTATION = (
    SESSION_SOURCE, SESSION_IMPL, WORKSPACE_SOURCE, FRONTEND_SOURCE, BACKEND_SOURCE
)
DRIVER_ROOT = Path("compiler/driver")
INTERFACE_ROOT = Path("compiler/interface")
WORKSPACE_ROOT = Path("compiler/workspace")
CORE_ROOT = DRIVER_ROOT / "core"
CRATE_GRAPH_HEADER = Path("compiler/package/crate-graph.h")
CRATE_GRAPH_SOURCE = Path("compiler/package/crate-graph.cc")
MODULE_DISCOVERY_HEADER = Path("compiler/workspace/graph/module-discovery.h")
MODULE_DISCOVERY_SOURCE = Path("compiler/workspace/graph/module-discovery.cc")
INITIALIZATION_PLAN_SKELETON_HEADER = Path("compiler/workspace/graph/initialization-plan-skeleton.h")
INITIALIZATION_PLAN_SKELETON_SOURCE = Path("compiler/workspace/graph/initialization-plan-skeleton.cc")
MODULE_INITIALIZATION_CAPABILITY_HEADER = Path(
    "compiler/workspace/graph/module-initialization-capability.h"
)
MODULE_INITIALIZATION_CAPABILITY_SOURCE = Path(
    "compiler/workspace/graph/module-initialization-capability.cc"
)
INITIALIZATION_PLAN_ASSEMBLY_SOURCE = Path(
    "compiler/driver/session/initialization-plan-assembly.cc"
)
MODULE_GRAPH_STAGING_DIAGNOSTICS_SOURCE = Path(
    "compiler/driver/session/module-graph-staging-diagnostics.cc"
)
COHERENCE_BUILDER_HEADER = Path("compiler/interface/coherence-builder.h")
COHERENCE_BUILDER_SOURCE = Path("compiler/interface/coherence-builder.cc")
IMPORTED_VIEW_PROJECTOR_HEADER = Path(
    "compiler/interface/imported-signature-view-projector.h"
)
IMPORTED_VIEW_PROJECTOR_SOURCE = Path(
    "compiler/interface/imported-signature-view-projector.cc"
)
MODULE_INTERFACE_HEADER = Path("compiler/interface/module-interface.h")
MODULE_INTERFACE_SOURCE = Path("compiler/interface/module-interface.cc")
MODULE_INTERFACE_DIAGNOSTIC_PROJECTOR_HEADER = Path(
    "compiler/interface/module-interface-diagnostic-projector.h"
)
MODULE_INTERFACE_DIAGNOSTIC_PROJECTOR_SOURCE = Path(
    "compiler/interface/module-interface-diagnostic-projector.cc"
)
BORROW_EVIDENCE_HEADER = Path("compiler/interface/borrow-evidence.h")
BORROW_EVIDENCE_SOURCE = Path("compiler/interface/borrow-evidence.cc")
INTERFACE_SOURCE_HEADER = Path("compiler/interface/interface-source.h")
ACTIVE_DEFINITION_AUTHORITY_QUERY_HEADER = Path(
    "compiler/workspace/query/binding/active-definition-authority-query.h"
)
ACTIVE_DEFINITION_AUTHORITY_QUERY_SOURCE = Path(
    "compiler/workspace/query/binding/active-definition-authority-query.cc"
)
ACTIVE_DEFINITION_AUTHORITY_SESSION_HEADER = Path(
    "compiler/workspace/query/binding/active-definition-authority-session.h"
)
ACTIVE_DEFINITION_AUTHORITY_SESSION_SOURCE = Path(
    "compiler/workspace/query/binding/active-definition-authority-session.cc"
)
ACTIVE_IDENTITY_MEMBERSHIP_QUERY_HEADER = Path(
    "compiler/workspace/query/binding/active-identity-membership-query.h"
)
ACTIVE_IDENTITY_MEMBERSHIP_QUERY_SOURCE = Path(
    "compiler/workspace/query/binding/active-identity-membership-query.cc"
)
CONTEXTUAL_BINDING_KEY_HEADER = Path(
    "compiler/workspace/query/binding/contextual-binding-key.h"
)
CONTEXTUAL_BINDING_KEY_SOURCE = Path(
    "compiler/workspace/query/binding/contextual-binding-key.cc"
)
INCREMENTAL_BINDING_QUERY_ADAPTER_HEADER = Path(
    "compiler/workspace/query/binding/incremental-binding-query-adapter.h"
)
INCREMENTAL_BINDING_QUERY_ADAPTER_SOURCE = Path(
    "compiler/workspace/query/binding/incremental-binding-query-adapter.cc"
)
INCREMENTAL_PACKAGE_GRAPH_INPUT_HEADER = Path(
    "compiler/workspace/query/binding/incremental-package-graph-query-input.h"
)
INCREMENTAL_PACKAGE_GRAPH_INPUT_SOURCE = Path(
    "compiler/workspace/query/binding/incremental-package-graph-query-input.cc"
)
INCREMENTAL_MODULE_RESOLUTION_QUERY_HEADER = Path(
    "compiler/workspace/query/module-graph/incremental-module-resolution-query.h"
)
INCREMENTAL_MODULE_RESOLUTION_QUERY_SOURCE = Path(
    "compiler/workspace/query/module-graph/incremental-module-resolution-query.cc"
)
NAMED_IDENTITY_INVENTORY_QUERY_HEADER = Path(
    "compiler/workspace/query/binding/named-identity-inventory-query.h"
)
NAMED_IDENTITY_INVENTORY_QUERY_SOURCE = Path(
    "compiler/workspace/query/binding/named-identity-inventory-query.cc"
)
NAMED_ITEM_QUERY_HEADER = Path("compiler/workspace/query/binding/named-item-query.h")
NAMED_ITEM_QUERY_SOURCE = Path("compiler/workspace/query/binding/named-item-query.cc")
OWNER_BODY_QUERY_HEADER = Path("compiler/workspace/query/binding/workspace-owner-body-query.h")
OWNER_BODY_QUERY_SOURCE = Path("compiler/workspace/query/binding/workspace-owner-body-query.cc")
CORE_FILES = frozenset(
    {
        Path("compiler/driver/core/diagnostic-projector.h"),
        Path("compiler/driver/core/diagnostic-projector.cc"),
    }
)
MARKER_AUTHORITY_FILES = {
    Path("compiler/checker/core/marker-authority.h"),
    Path("compiler/checker/core/marker-authority.cc"),
}
MODULE_GRAPH_QUERY_INPUT_HEADER = Path(
    "compiler/workspace/query/module-graph/module-graph-query-input.h"
)
MODULE_GRAPH_QUERY_INPUT_SOURCE = Path(
    "compiler/workspace/query/module-graph/module-graph-query-input.cc"
)
MODULE_GRAPH_QUERY_INPUT_PARTS = {
    MODULE_GRAPH_QUERY_INPUT_SOURCE.with_name(name)
    for name in (
        "module-graph-query-input-authority.cc",
        "module-graph-query-input-codec.cc",
        "module-graph-query-input-transaction.cc",
        "module-graph-query-input-internal.h",
    )
}
MODULE_DEPENDENCY_PROVENANCE_QUERY_HEADER = Path(
    "compiler/workspace/query/module-graph/module-dependency-provenance-query.h"
)
MODULE_DEPENDENCY_PROVENANCE_QUERY_SOURCE = Path(
    "compiler/workspace/query/module-graph/module-dependency-provenance-query.cc"
)
MODULE_GRAPH_QUERY_HEADER = Path("compiler/workspace/query/module-graph/module-graph-query.h")
MODULE_GRAPH_QUERY_SOURCE = Path("compiler/workspace/query/module-graph/module-graph-query.cc")
MATERIALIZED_MODULE_GRAPH_QUERY_HEADER = Path(
    "compiler/workspace/query/module-graph/materialized-module-graph-query.h"
)
MATERIALIZED_MODULE_GRAPH_QUERY_SOURCE = Path(
    "compiler/workspace/query/module-graph/materialized-module-graph-query.cc"
)
MODULE_SKELETON_QUERY_SOURCE = Path(
    "compiler/workspace/query/module-graph/module-skeleton-query.cc"
)
MODULE_GRAPH_CYCLE_REJECTION_HEADER = Path(
    "compiler/workspace/query/module-graph/module-graph-cycle-rejection.h"
)
MODULE_GRAPH_CYCLE_REJECTION_SOURCE = Path(
    "compiler/workspace/query/module-graph/module-graph-cycle-rejection.cc"
)
QUERY_DATABASE_HEADER = Path("compiler/query/query-database.h")
QUERY_DATABASE_SOURCE = Path("compiler/query/query-database.cc")
DRIVER_CMAKE = Path("compiler/driver/CMakeLists.txt")
PACKAGE_CMAKE = Path("compiler/package/CMakeLists.txt")
INTERFACE_CMAKE = INTERFACE_ROOT / "CMakeLists.txt"
WORKSPACE_CMAKE = WORKSPACE_ROOT / "CMakeLists.txt"
CLI_SOURCE = Path("tools/zomc/zomc.cc")
CLI_ROOT = CLI_SOURCE.parent
CLI_INTERNAL = CLI_ROOT / "zomc-internal.h"
CLI_NATIVE = CLI_ROOT / "zomc-native.cc"
THREAD_POOL_HEADER = Path("compiler/basic/thread-pool.h")
THREAD_POOL_SOURCE = Path("compiler/basic/thread-pool.cc")
BRAND_SOURCE = Path("compiler/identity/brand.cc")
BRAND_HEADER = Path("compiler/identity/brand.h")
REGISTRY_SET_SOURCE = Path(
    "compiler/identity/semantic-identity-registry-set.cc"
)
BINDING_INPUT_SOURCE = Path("compiler/binder/binding-input.cc")
# The session-agnostic package-input verification authority. Build-plan derivation
# (VerifiedPreparatoryCrateGraph::buildPlan) moved here from CompilerSession so the
# CLI and the IDE workspace service share one verify-and-build entry point; the
# required-presence check below keeps that ownership anchored to this file.
VERIFIED_PACKAGE_INPUTS_SOURCE = Path("compiler/package/verified-package-inputs.cc")
PACKAGE_GRAPH_PROJECTION_SOURCE = DRIVER_ROOT / "session/package-graph-query-projection.cc"

MATERIALIZATION_FILES = {
    WORKSPACE_ROOT / "materialization" / f"{name}.{extension}"
    for name in (
        "materialized-module-skeleton-query",
        "materialized-owner-body-query",
        "verified-bound-module-query",
    )
    for extension in ("h", "cc")
}

EXPECTED_SESSION_FILES = {
    DRIVER_CMAKE,
    INTERFACE_CMAKE,
    WORKSPACE_CMAKE,
    PACKAGE_GRAPH_PROJECTION_SOURCE,
    *MATERIALIZATION_FILES,
    SESSION_HEADER,
    *SESSION_IMPLEMENTATION,
    INITIALIZATION_PLAN_ASSEMBLY_SOURCE,
    MODULE_GRAPH_STAGING_DIAGNOSTICS_SOURCE,
    INITIALIZATION_PLAN_SKELETON_HEADER,
    INITIALIZATION_PLAN_SKELETON_SOURCE,
    MODULE_INITIALIZATION_CAPABILITY_HEADER,
    MODULE_INITIALIZATION_CAPABILITY_SOURCE,
    CRATE_GRAPH_HEADER,
    CRATE_GRAPH_SOURCE,
    MODULE_DISCOVERY_HEADER,
    MODULE_DISCOVERY_SOURCE,
    COHERENCE_BUILDER_HEADER,
    COHERENCE_BUILDER_SOURCE,
    IMPORTED_VIEW_PROJECTOR_HEADER,
    IMPORTED_VIEW_PROJECTOR_SOURCE,
    MODULE_INTERFACE_HEADER,
    MODULE_INTERFACE_SOURCE,
    MODULE_INTERFACE_DIAGNOSTIC_PROJECTOR_HEADER,
    MODULE_INTERFACE_DIAGNOSTIC_PROJECTOR_SOURCE,
    BORROW_EVIDENCE_HEADER,
    BORROW_EVIDENCE_SOURCE,
    INTERFACE_SOURCE_HEADER,
    ACTIVE_DEFINITION_AUTHORITY_QUERY_HEADER,
    ACTIVE_DEFINITION_AUTHORITY_QUERY_SOURCE,
    ACTIVE_DEFINITION_AUTHORITY_SESSION_HEADER,
    ACTIVE_DEFINITION_AUTHORITY_SESSION_SOURCE,
    ACTIVE_IDENTITY_MEMBERSHIP_QUERY_HEADER,
    ACTIVE_IDENTITY_MEMBERSHIP_QUERY_SOURCE,
    CONTEXTUAL_BINDING_KEY_HEADER,
    CONTEXTUAL_BINDING_KEY_SOURCE,
    INCREMENTAL_BINDING_QUERY_ADAPTER_HEADER,
    INCREMENTAL_BINDING_QUERY_ADAPTER_SOURCE,
    INCREMENTAL_PACKAGE_GRAPH_INPUT_HEADER,
    INCREMENTAL_PACKAGE_GRAPH_INPUT_SOURCE,
    INCREMENTAL_MODULE_RESOLUTION_QUERY_HEADER,
    INCREMENTAL_MODULE_RESOLUTION_QUERY_SOURCE,
    NAMED_IDENTITY_INVENTORY_QUERY_HEADER,
    NAMED_IDENTITY_INVENTORY_QUERY_SOURCE,
    NAMED_ITEM_QUERY_HEADER,
    NAMED_ITEM_QUERY_SOURCE,
    OWNER_BODY_QUERY_HEADER,
    OWNER_BODY_QUERY_SOURCE,
    *CORE_FILES,
    *MARKER_AUTHORITY_FILES,
    MODULE_GRAPH_QUERY_INPUT_HEADER,
    MODULE_GRAPH_QUERY_INPUT_SOURCE,
    *MODULE_GRAPH_QUERY_INPUT_PARTS,
    MODULE_DEPENDENCY_PROVENANCE_QUERY_HEADER,
    MODULE_DEPENDENCY_PROVENANCE_QUERY_SOURCE,
    MODULE_GRAPH_QUERY_HEADER,
    MODULE_GRAPH_QUERY_SOURCE,
    MATERIALIZED_MODULE_GRAPH_QUERY_HEADER,
    MATERIALIZED_MODULE_GRAPH_QUERY_SOURCE,
    MODULE_SKELETON_QUERY_SOURCE,
    MODULE_GRAPH_CYCLE_REJECTION_HEADER,
    MODULE_GRAPH_CYCLE_REJECTION_SOURCE,
}

SESSION_TARGET_SOURCES = {
    (DRIVER_CMAKE, "driver"): {
        *(path for path in SESSION_IMPLEMENTATION if path.suffix == ".cc"),
        INITIALIZATION_PLAN_ASSEMBLY_SOURCE,
        MODULE_GRAPH_STAGING_DIAGNOSTICS_SOURCE,
        PACKAGE_GRAPH_PROJECTION_SOURCE,
        CORE_ROOT / "diagnostic-projector.cc",
    },
    (INTERFACE_CMAKE, "driver_interface"): {
        path for path in EXPECTED_SESSION_FILES
        if path.suffix == ".cc" and INTERFACE_ROOT in path.parents
    },
    (WORKSPACE_CMAKE, "driver_module_graph"): {
        MODULE_DISCOVERY_SOURCE,
        INITIALIZATION_PLAN_SKELETON_SOURCE,
        MODULE_INITIALIZATION_CAPABILITY_SOURCE,
    } | {
        path for path in EXPECTED_SESSION_FILES
        if path.suffix == ".cc" and (WORKSPACE_ROOT / "query") in path.parents
    },
    (WORKSPACE_CMAKE, "binder_materialization"): {
        path for path in MATERIALIZATION_FILES if path.suffix == ".cc"
    },
}

SESSION_HEADER_MARKERS = (
    "class CompilerSession",
    "CompilerSession(identity::SemanticContextFactory& contextFactory,",
    "identity::SemanticContextBrand getSemanticContextBrand() const noexcept;",
    "addVerifiedPackageRoot(",
    "zc::Maybe<zc::Vector<ParsedModuleRecord>> materializeParsedModules() const;",
    "zc::Maybe<const package::VerifiedCrateGraph&> getVerifiedCrateGraph() const noexcept;",
    "getVerifiedPreparatoryCrateGraphs()\n      const noexcept;",
    "zc::Maybe<MaterializedModuleGraphLease> materializeModuleGraph() const;",
    "zc::Maybe<checker::CheckerIdentityAuthority> materializeCheckerIdentityAuthority()",
    "getVerifiedSignatureFacts() const noexcept;",
    "getImportedSignatureViews() const noexcept;",
    "getVerifiedModuleInterfaces()\n      const noexcept;",
    "getFrozenCoherenceView()\n      const noexcept;",
    "getCheckedFactsRepository() const noexcept;",
    "getCheckedEvidenceLeases()\n      const noexcept;",
    "getVerifiedDispatchFacts() const noexcept;",
    "getBorrowEvidenceRepository() const noexcept;",
    "getVerifiedHirModules() const noexcept;",
    "getIrIdentityInvariantFailures() const noexcept;",
)

SESSION_SOURCE_MARKERS = (
    "identity::SemanticContextBrand contextBrand;",
    "public workspace::module_graph_query::ModuleGraphIdentityMaterializationResources",
    "identity::IdentityInternerSet& identityInterners() const override",
    "return ZC_ASSERT_NONNULL(identityInternerSet);",
    "identity::IdentityInternResult<identity::DefId> internDefinition(",
    "identity::IdentityInternResult<identity::ImplId> internImplementation(",
    "identity::IdentityInternResult<identity::GenericParameterId> internGenericParameter(",
    "identity::IdentityInternResult<identity::CallableParameterId> internCallableParameter(",
    "zc::Maybe<identity::DefinitionIdentityEntry> definition(identity::DefId handle) const override",
    "zc::Maybe<identity::ImplementationIdentityEntry> implementation(",
    "zc::Maybe<identity::GenericParameterIdentityEntry> genericParameter(",
    "zc::Maybe<identity::CallableParameterIdentityEntry> callableParameter(",
    "mutable zc::Maybe<identity::IdentityInternerSet> identityInternerSet;",
    "basic::ThreadPool queryScheduler;",
    "query::QueryDatabase queryDatabase;",
    "queryDatabase(queryScheduler, query::productionQueryDescriptorInventory(), "
    "semanticContextCapabilityArena.addRef())",
    "zc::Own<basic::StringPool> stringPool;",
    "zc::Own<source::SourceManager> sourceManager;",
    "zc::Vector<ParsedModuleRecord> parsedModules;",
    "struct ModuleKeyBinding final",
    "zc::Vector<ModuleKeyBinding> moduleKeys;",
    "snapshot.snapshot().readVerifiedFile(sourcePath)",
    "registerVerifiedSource(",
    "parseSnapshot.getCapability<parser::ParseSourceQuery>",
    "parsed.diagnostics().provenance()",
    "struct PackageWorkspace final",
    "struct FrontendPipeline final",
    "struct BackendPipeline final",
    "CompilerSession::Impl::BackendPipeline::lower(",
    "impl->backend.lower(*impl, backendInput, stagedBackend)",
    "binder::ParsedModuleVerifier::verifyQueryResult(",
    "workspace::extractStructuralModuleDependencyRequests(parsed.lease().capability().tree())",
    "workspace::incremental_binding_query::StableIdentityAdmissionQuery",
    "stagedCompilationRoots = zc::none;",
    "const auto& roots = snapshot.contextRoots();",
    "const auto& roots = finalSnapshot.contextRoots();",
    "workspace::incremental_binding_query::ContextualIdentityAuthorityInputTransaction::prepare(",
    "binder::DefinitionInventory::collect(tree);",
    "while (true) {",
    "zc::Maybe<package::VerifiedCrateGraph> crateGraph;",
    "zc::Vector<package::VerifiedPreparatoryCrateGraph> preparatoryCrateGraphs;",
    "const auto& fingerprint = checkerAuthority.fingerprint();",
    "graph_query::VerifiedModuleGraphInputTransaction::prepare(",
    "authorityStagingSnapshot.get<graph_query::ModuleGraph>(",
    "authorityStagingSnapshot.get<graph_query::ModuleGraphScc>(",
    "snapshot.getCapability<workspace::module_graph_query::MaterializeModuleGraph>(roots)",
    "compilationSnapshot = zc::mv(admitted).takeSnapshot();",
    "package::VerifiedPreparatoryCrateGraph::build(request, node, resolution, plan, completed)",
    "executor.execute(node, graph.get<package::VerifiedPreparatoryCrateGraph>(), completed)",
    "zc::Maybe<identity::RegistryBrandIssuer> factStoreBrands;",
    "zc::Own<checker::checked::CheckedFactsRepository> checkedFactsRepository;",
    "zc::Own<interface::borrow_evidence::BorrowEvidenceRepository> borrowEvidenceRepository;",
    "zc::Vector<checker::signature::VerifiedSignatureFacts> signatureFacts;",
    "zc::Vector<checker::cross_module::ImportedSignatureView> importedSignatureViews;",
    "zc::Vector<interface::VerifiedModuleInterface> moduleInterfaces;",
    "zc::Maybe<checker::coherence::FrozenCoherenceView> coherenceView;",
    "zc::Vector<checker::checked::CheckedEvidenceLease> checkedEvidence;",
    "zc::Vector<checker::dispatch::VerifiedDispatchFacts> dispatchFacts;",
    "zc::Vector<hir::VerifiedHirModule> hirModules;",
    "zc::Vector<identity::IdentityInvariant> irIdentityInvariantFailures;",
    "checker::dispatch::DispatchSiteInventoryBuilder::build(boundView.boundModule(), inventory)",
    "checker::dispatch::DispatchFactsBuilder::build(",
    "checker::dispatch::DispatchFactsVerifier::verify(",
    "interface::borrow_evidence::BorrowEvidenceRepository::create(",
    "hir::CheckedModuleBuilder::build(",
    "hir::HirBuilder::build(",
    "hir::HirVerifier::verify(",
    "impl->frontend.dispatchFacts = zc::mv(ordinaryDispatchFacts);",
    "impl->frontend.borrowEvidenceRepository = zc::mv(stagedBorrowEvidenceRepository);",
    "impl->backend.products = zc::mv(stagedBackend);",
    "bool verifiedCheckedSources = false;",
)

ORDINARY_MODULE_PARTITION_MARKERS = (
    "zc::Vector<size_t> ordinaryBoundModuleIndices;",
    "ZC_ASSERT_NONNULL(crate).key().unit().kind() == identity::CompilationUnitKind::UserPackage",
    "ordinaryBoundModuleIndices.add(index);",
    "for (size_t ordinaryIndex = 0; ordinaryIndex < input.ordinaryModuleIndices.size();",
    "const auto boundIndex = input.ordinaryModuleIndices[ordinaryIndex];",
    "checkerBound, input.signatures[ordinaryIndex],",
    "input.interfaces[ordinaryIndex], input.importedSignatures[ordinaryIndex],",
    "input.interfaceSources, input.checkedEvidence[ordinaryIndex],",
    "input.checkedRepository, input.dispatchFacts[ordinaryIndex],",
    "mir::BuiltMirInput mirInput{staged.hirModules[ordinaryIndex], bodyInput, mirRecords};",
    "mirInput.initializationPlan = &ZC_ASSERT_NONNULL(initializationPlan);",
    "mir::BuiltMirBuilder::build(mirInput)",
    "mir::BuiltMirVerifier::verify(",
    "ownership::facts::InputVerifier::verify(",
    "mono::MonoInstanceSetVerifier::verify(",
    "staged.hirModules.size() != input.ordinaryModuleIndices.size()",
    "staged.ownershipCheckedMirModules.size() != input.ordinaryModuleIndices.size()",
    "staged.monoInstanceSets.size() != input.ordinaryModuleIndices.size()",
    "zc::Vector<mono::VerifiedMonoInstanceSet> monoInstanceSets;",
    "mono::MonoInstanceSetBuilder::build(monoInput)",
    "mono::MonoInstanceSetVerifier::verify(zc::mv(monoCandidate).takeVerified(), monoInput)",
    "staged.monoInstanceSets.add(zc::mv(verifiedMono).takeVerified());",
    "ownership::Finalizer::finalizeOwnership(",
    "impl->backend.products = zc::mv(stagedBackend);",
    "for (const auto index : ordinaryBoundModuleIndices)",
    "const auto factIndex = checkerFactIndexByModule[index];",
    "ordinarySignatureFacts.add(zc::mv(stagedSignatureFacts[factIndex]));",
    "ordinaryImportedSignatureViews.add(zc::mv(stagedImportedSignatureViews[factIndex]));",
    "ordinaryBodyRequirements.add(zc::mv(stagedBodyRequirements[factIndex]));",
    "ordinaryModuleInterfaces.add(zc::mv(stagedModuleInterfaces[factIndex]));",
    "ordinaryCheckedEvidence.add(zc::mv(stagedCheckedEvidence[factIndex]));",
    "ordinaryDispatchFacts.add(zc::mv(stagedDispatchFacts[factIndex]));",
    "impl->frontend.signatureFacts = zc::mv(ordinarySignatureFacts);",
    "impl->frontend.importedSignatureViews = zc::mv(ordinaryImportedSignatureViews);",
    "impl->frontend.moduleInterfaces = zc::mv(ordinaryModuleInterfaces);",
    "impl->frontend.checkedEvidence = zc::mv(ordinaryCheckedEvidence);",
    "impl->frontend.dispatchFacts = zc::mv(ordinaryDispatchFacts);",
)


def contains_format_independent_marker(text: str, marker: str) -> bool:
    """Match C++ contract markers without depending on formatter line wrapping."""
    normalized_text = re.sub(r"\s+", "", text)
    normalized_marker = re.sub(r"\s+", "", marker)
    return normalized_marker in normalized_text

CLI_MARKERS = (
    "identity::SemanticContextFactory contextFactory;",
    "zc::Own<driver::CompilerSession> session;",
    "zc::SpaceFor<driver::CompilerSession> sessionSpace;",
    "session = sessionSpace.construct(contextFactory, langOpts, compilerOpts);",
)


def relative(path: Path) -> Path:
    return path.relative_to(ROOT)


def production_sources() -> dict[Path, str]:
    result: dict[Path, str] = {}
    for base in (COMPILER_ROOT, TOOLS_ROOT):
        for suffix in ("*.h", "*.cc"):
            for path in base.rglob(suffix):
                relative_path = relative(path)
                result[relative_path] = path.read_text(encoding="utf-8")
    for path in (DRIVER_CMAKE, PACKAGE_CMAKE, INTERFACE_CMAKE, WORKSPACE_CMAKE):
        result[path] = (ROOT / path).read_text(encoding="utf-8")
    return result


def session_source(files: dict[Path, str]) -> str:
    return "\n".join(files.get(path, "") for path in SESSION_IMPLEMENTATION)


def replace_session_fragment(
    files: dict[Path, str], old: str, new: str, count: int = 0
) -> None:
    pattern = re.compile(r"\s*".join(re.escape(part) for part in old.split()))
    for path in SESSION_IMPLEMENTATION:
        text = files.get(path, "")
        if pattern.search(text):
            files[path] = pattern.sub(lambda _: new, text, count=count)
            return


def strip_cpp_comments_and_literals(text: str) -> str:
    output: list[str] = []
    index = 0
    state = "code"
    quote = ""
    while index < len(text):
        current = text[index]
        following = text[index + 1] if index + 1 < len(text) else ""

        if state == "code":
            if current == "/" and following == "/":
                output.extend("  ")
                index += 2
                state = "line-comment"
                continue
            if current == "/" and following == "*":
                output.extend("  ")
                index += 2
                state = "block-comment"
                continue
            if current in {'"', "'"}:
                output.append(" ")
                quote = current
                index += 1
                state = "literal"
                continue
            output.append(current)
            index += 1
            continue

        if state == "line-comment":
            if current == "\n":
                output.append("\n")
                state = "code"
            else:
                output.append(" ")
            index += 1
            continue

        if state == "block-comment":
            if current == "*" and following == "/":
                output.extend("  ")
                index += 2
                state = "code"
            else:
                output.append("\n" if current == "\n" else " ")
                index += 1
            continue

        if current == "\\" and following:
            output.extend("  ")
            index += 2
        elif current == quote:
            output.append(" ")
            index += 1
            state = "code"
        else:
            output.append("\n" if current == "\n" else " ")
            index += 1

    return "".join(output)


def check_driver_surface(
    files: dict[Path, str], stripped_sources: dict[Path, str], errors: list[str],
    scan_paths: set[Path] | None
) -> None:
    session_roots = {DRIVER_ROOT, INTERFACE_ROOT, WORKSPACE_ROOT}
    session_files = {
        path for path in files
        if session_roots.intersection(path.parents)
        or path in {CRATE_GRAPH_HEADER, CRATE_GRAPH_SOURCE}
        or path in MARKER_AUTHORITY_FILES
    }
    unexpected = sorted(session_files - EXPECTED_SESSION_FILES)
    missing = sorted(EXPECTED_SESSION_FILES - session_files)
    for path in unexpected:
        errors.append(f"{path}: unexpected compiler driver surface")
    for path in missing:
        errors.append(f"{path}: required CompilerSession surface is missing")

    for path, text in sorted(stripped_sources.items()):
        if scan_paths is not None and path not in scan_paths:
            continue
        if re.search(r"\bCompilerDriver\b", text):
            errors.append(f"{path}: forbidden CompilerDriver identifier remains")
        if "compiler/driver/driver.h" in files[path]:
            errors.append(f"{path}: forbidden driver.h include remains")
        if (session_roots.intersection(path.parents) or path in MARKER_AUTHORITY_FILES) and re.search(
            r"\b(?:ZC_IREQUIRE|ZC_FAIL(?:_ASSERT)?)\b", text
        ):
            errors.append(f"{path}: raw session invariant assertion is forbidden")

    header_text = strip_cpp_comments_and_literals(files.get(SESSION_HEADER, ""))
    class_surface = re.sub(r"\bfriend\s+class\s+CompilerSession\s*;", "", header_text)
    if len(re.findall(r"\bclass\s+CompilerSession\b", class_surface)) != 1:
        errors.append(f"{SESSION_HEADER}: must declare exactly one CompilerSession class")
    if re.search(r"\busing\s+\w+\s*=\s*(?:driver::)?CompilerSession\b", class_surface):
        errors.append(f"{SESSION_HEADER}: CompilerSession compatibility alias is forbidden")
    if re.search(r"\btypedef\b[^;]*\bCompilerSession\b", class_surface):
        errors.append(f"{SESSION_HEADER}: CompilerSession typedef wrapper is forbidden")
    for match in re.finditer(
        r"\b(?:class|struct)\s+([A-Za-z_]\w*)[^;{]*\{(.*?)\};", class_surface, re.S
    ):
        if match.group(1) != "CompilerSession" and re.search(
            r"\bCompilerSession\b", match.group(2)
        ):
            errors.append(f"{SESSION_HEADER}: CompilerSession wrapper class is forbidden")


def check_session_ownership(
    files: dict[Path, str], stripped_sources: dict[Path, str], errors: list[str],
    scan_paths: set[Path] | None
) -> None:
    header = files.get(SESSION_HEADER, "")
    source = session_source(files)
    for marker in SESSION_HEADER_MARKERS:
        if not contains_format_independent_marker(header, marker):
            errors.append(f"{SESSION_HEADER}: missing session contract marker: {marker}")
    for marker in SESSION_SOURCE_MARKERS:
        if not contains_format_independent_marker(source, marker):
            errors.append(f"{SESSION_SOURCE}: missing session ownership marker: {marker}")

    forbidden_source_authority = (
        "getFileSystemSourceBufferID(",
        "HashMap<source::BufferId, ast::Tree>",
        "basic::performParse(",
        "reconstructParseRejection(",
    )
    for forbidden in forbidden_source_authority:
        if forbidden in source:
            errors.append(f"{SESSION_SOURCE}: forbidden raw source authority remains: {forbidden}")
    for forbidden in (
        "NamedItemQueryBinding",
        "namedItemQueryBindings",
        "demandNamedItemQueries",
    ):
        if forbidden in source:
            errors.append(
                f"{SESSION_SOURCE}: unauthorized complete-context demand remains: {forbidden}"
            )
    for forbidden in ("addSourceFile(", "addPackageSourceFile(", "getASTs("):
        if forbidden in header:
            errors.append(f"{SESSION_HEADER}: forbidden raw source API remains: {forbidden}")
    if "StagedOwnershipMirForTesting" in header or "StagedOwnershipMirForTesting" in source:
        errors.append(f"{SESSION_HEADER}: failed ownership IR must not be retained for tests")
    if "getParsedModules(" in header:
        errors.append(f"{SESSION_HEADER}: obsolete retained parser-result API remains")
    for forbidden in (
        "FrozenInventoryBinding",
        "FrozenInventoryInputBinding",
        "frozenInventories",
        "frozenInventoryInputs",
        "ModuleBodyQueryBinding",
        "moduleBodyQueryBindings",
    ):
        if forbidden in source:
            errors.append(f"{SESSION_SOURCE}: obsolete session ledger remains: {forbidden}")

    if files.get(FRONTEND_SOURCE, "").count("while (true) {") != 1:
        errors.append(f"{SESSION_SOURCE}: must own exactly one discovery fixed-point scheduler")
    discovery_requests = re.findall(
        r"\bextractStructuralModuleDependencyRequests\s*\(\s*"
        r"parsed\s*\.\s*lease\s*\(\s*\)\s*\.\s*capability\s*\(\s*\)\s*"
        r"\.\s*tree\s*\(\s*\)\s*\)",
        session_source(stripped_sources),
    )
    if len(discovery_requests) != 1:
        errors.append(f"{SESSION_SOURCE}: discovery scheduler must have exactly one request site")
    if "binder::VerifiedModuleGraphBuilder::build(" in source:
        errors.append(f"{SESSION_SOURCE}: session-owned module graph publication is forbidden")
    if source.count("getCapability<workspace::module_graph_query::MaterializeModuleGraph>") != 3:
        errors.append(f"{SESSION_SOURCE}: verified materialized graph demand is missing")
    if "resolver.resolve(zc::mv(request))" in source:
        errors.append(f"{SESSION_SOURCE}: batch module resolution authority is forbidden")
    if "identity::ModuleId identity;" in source:
        errors.append(
            f"{SESSION_SOURCE}: session-owned persistent module handle cache is forbidden"
        )

    for path, text in stripped_sources.items():
        if path in {SESSION_SOURCE, BINDING_INPUT_SOURCE} or (
            scan_paths is not None and path not in scan_paths
        ):
            continue
        if "VerifiedModuleGraphBuilder::build(" in text:
            errors.append(f"{path}: global module graph publication bypasses CompilerSession")


def check_ordinary_module_partition(files: dict[Path, str], errors: list[str]) -> None:
    source = session_source(files)
    for marker in ORDINARY_MODULE_PARTITION_MARKERS:
        if not contains_format_independent_marker(source, marker):
            errors.append(f"{SESSION_SOURCE}: missing ordinary-module partition marker: {marker}")

    forbidden_publications = (
        "impl->frontend.signatureFacts = zc::mv(stagedSignatureFacts);",
        "impl->frontend.importedSignatureViews = zc::mv(stagedImportedSignatureViews);",
        "impl->frontend.moduleInterfaces = zc::mv(stagedModuleInterfaces);",
        "impl->frontend.checkedEvidence = zc::mv(stagedCheckedEvidence);",
        "impl->frontend.dispatchFacts = zc::mv(stagedDispatchFacts);",
    )
    for publication in forbidden_publications:
        if contains_format_independent_marker(source, publication):
            errors.append(
                f"{SESSION_SOURCE}: core module facts must not enter ordinary publication: "
                f"{publication}"
            )

    if (contains_format_independent_marker(source, "checkerBound, stagedSignatureFacts[") or
            contains_format_independent_marker(
                source, "checkerBound, input.signatures[factIndex],")):
        errors.append(
            f"{SESSION_SOURCE}: ordinary HIR lowering must use the stable ordinary-module container"
        )


def stripped_cpp_sources(files: dict[Path, str]) -> dict[Path, str]:
    return {
        path: strip_cpp_comments_and_literals(text)
        for path, text in files.items()
        if path.suffix in {".h", ".cc"}
    }


def check_single_scheduler(
    files: dict[Path, str], stripped_sources: dict[Path, str], errors: list[str],
    scan_paths: set[Path] | None
) -> None:
    infrastructure = {THREAD_POOL_HEADER, THREAD_POOL_SOURCE}
    thread_pool_declaration = re.compile(r"\b(?:basic::)?ThreadPool\s+[A-Za-z_]\w*\s*[;({]")
    raw_scheduler = re.compile(r"\b(?:std::jthread|std::async|pthread_create|dispatch_async)\b")

    for path, text in sorted(stripped_sources.items()):
        if path in infrastructure or (scan_paths is not None and path not in scan_paths):
            continue
        if (
            path != SESSION_IMPL
            and "ThreadPool" in text
            and thread_pool_declaration.search(text)
        ):
            errors.append(f"{path}: secondary ThreadPool scheduler is forbidden")
        if (
            path != SESSION_IMPL
            and "threadPool" in text
            and re.search(r"\bthreadPool\s*\.\s*enqueue\s*\(", text)
        ):
            errors.append(f"{path}: secondary frontend enqueue site is forbidden")
        if (
            any(marker in text for marker in ("jthread", "async", "pthread_create", "dispatch_async"))
            and raw_scheduler.search(text)
        ):
            errors.append(f"{path}: raw secondary scheduler primitive is forbidden")

    query_header = files.get(QUERY_DATABASE_HEADER, "")
    query_source = files.get(QUERY_DATABASE_SOURCE, "")
    for owner, marker in (
        (
            query_header,
            "QueryDatabase(basic::ThreadPool& scheduler, QueryDescriptorInventoryRef inventory);",
        ),
        (query_source, "basic::ThreadPool& scheduler;"),
        (
            query_source,
            "QueryDatabase::QueryDatabase(basic::ThreadPool& scheduler, "
            "QueryDescriptorInventoryRef descriptorInventory)",
        ),
    ):
        if not contains_format_independent_marker(owner, marker):
            errors.append(f"{QUERY_DATABASE_SOURCE}: missing borrowed scheduler marker: {marker}")
    if contains_format_independent_marker(query_source, "basic::ThreadPool parallelWork{4};"):
        errors.append(f"{QUERY_DATABASE_SOURCE}: query database must not own worker threads")


def check_cli_root(
    files: dict[Path, str], stripped_sources: dict[Path, str], errors: list[str],
    scan_paths: set[Path] | None
) -> None:
    state = files.get(CLI_INTERNAL, "")
    for path, marker in [
        *((CLI_INTERNAL, marker) for marker in CLI_MARKERS[:-1]),
        (CLI_SOURCE, CLI_MARKERS[-1]),
    ]:
        if marker not in files.get(path, ""):
            errors.append(f"{path}: missing process-root session marker: {marker}")

    native_entries = []
    for path, source in sorted(files.items()):
        if path.parent != CLI_ROOT or path.suffix not in {".cc", ".h"}:
            continue
        native_entries.extend(
            (path, entry)
            for entry in re.findall(r"\bMirToLirLowering::(lower\w+)\s*\(", source)
        )
        if re.search(r"\blir::(?:BasicBlock|Function|Module)\s*(?:[({]|\w+\s*[({])", source):
            errors.append(f"{path}: native emission must not construct LIR records")
    if native_entries != [(CLI_NATIVE, "lowerModule")]:
        errors.append(f"{CLI_NATIVE}: native emission must invoke lowerModule exactly once")

    factory_position = state.find("identity::SemanticContextFactory contextFactory;")
    session_position = state.find("zc::Own<driver::CompilerSession> session;")
    if factory_position < 0 or session_position < 0 or factory_position > session_position:
        errors.append(f"{CLI_INTERNAL}: context factory must outlive the CompilerSession")

    factory_declaration = re.compile(
        r"\b(?:identity::)?SemanticContextFactory\s+[A-Za-z_]\w*\s*(?:[;{]|\()"
    )
    for path, text in sorted(stripped_sources.items()):
        if path in {
            BRAND_HEADER,
            BRAND_SOURCE,
        } or (scan_paths is not None and path not in scan_paths):
            continue
        if path == CLI_INTERNAL:
            text = text.replace(CLI_MARKERS[0], "", 1)
        if "SemanticContextFactory" in text and factory_declaration.search(text):
            errors.append(f"{path}: secondary process-root SemanticContextFactory is forbidden")

    for path, text in sorted(stripped_sources.items()):
        if path in {
            SESSION_SOURCE,
            REGISTRY_SET_SOURCE,
        } or (scan_paths is not None and path not in scan_paths):
            continue
        if "SemanticIdentityRegistrySet::create(" in text:
            errors.append(f"{path}: identity registry family must be claimed by CompilerSession")


def static_library_sources(cmake: str, path: Path, target: str) -> set[Path]:
    cmake = re.sub(r"(?m)#.*$", "", cmake)
    library = re.search(rf"\badd_library\s*\(\s*{target}\s+STATIC\s+([^)]*)\)", cmake)
    if library is None:
        return set()
    return {
        Path(os.path.normpath(path.parent / source.removeprefix("${CMAKE_CURRENT_SOURCE_DIR}/")))
        for source in library[1].split()
    }


def check_build_wiring(files: dict[Path, str], errors: list[str]) -> None:
    cmake = files.get(DRIVER_CMAKE, "")
    for (target_cmake, target), expected in SESSION_TARGET_SOURCES.items():
        actual = static_library_sources(files.get(target_cmake, ""), target_cmake, target)
        for source in sorted(expected - actual):
            errors.append(f"{target_cmake}: {target} is missing source {source}")
        for source in sorted(actual - expected):
            errors.append(f"{DRIVER_CMAKE}: {target} has unexpected source {source}")
    package_sources = static_library_sources(
        files.get(PACKAGE_CMAKE, ""), PACKAGE_CMAKE, "driver_package"
    )
    if CRATE_GRAPH_SOURCE not in package_sources:
        errors.append(f"{PACKAGE_CMAKE}: driver_package is missing source {CRATE_GRAPH_SOURCE}")
    if re.search(r"\bdriver\.cc\b", cmake):
        errors.append(f"{DRIVER_CMAKE}: forbidden driver.cc build input remains")


def check_crate_graph_authority(
    files: dict[Path, str], errors: list[str], scan_paths: set[Path] | None
) -> None:
    header = files.get(CRATE_GRAPH_HEADER, "")
    source = files.get(CRATE_GRAPH_SOURCE, "")
    for marker in (
        "class VerifiedCrateGraph final",
        "class VerifiedPreparatoryCrateGraph final",
        "static CrateGraphBuildResult buildFinal(",
        "static PreparatoryCrateGraphBuildResult build(",
        "static BuildScriptPlanBuildResult buildPlan(",
        "zc::ArrayPtr<const identity::PackageDependencyEdgeKey> packageEdges() const noexcept;",
        "zc::ArrayPtr<const identity::CrateDependencyEdgeKey> edges() const noexcept;",
        "explicit VerifiedCrateGraph(zc::Own<Impl>&& impl) noexcept;",
    ):
        if marker not in header:
            errors.append(f"{CRATE_GRAPH_HEADER}: missing verified crate graph marker: {marker}")
    for marker in (
        "CrateGraphBuildResult VerifiedCrateGraph::buildFinal(",
        "PreparatoryCrateGraphBuildResult VerifiedPreparatoryCrateGraph::build(",
        "BuildScriptPlanBuildResult VerifiedPreparatoryCrateGraph::buildPlan(",
        "request.finalizeRoots(buildPlan)",
        "identity::CrateDependencyEdgeKey::from(",
        "hasCycle(crates.asPtr(), edges.asPtr())",
        "identity::ContextFingerprint::compute(",
    ):
        if marker not in source:
            errors.append(f"{CRATE_GRAPH_SOURCE}: missing crate expansion marker: {marker}")
    for path, text in files.items():
        if path in {
            CRATE_GRAPH_SOURCE,
            CRATE_GRAPH_HEADER,
            Path("compiler/package/package-compilation-request.h"),
            Path("compiler/package/package-compilation-request.cc"),
        } or (scan_paths is not None and path not in scan_paths):
            continue
        if "finalizeRoots(" in text and path.suffix in {".h", ".cc"}:
            errors.append(f"{path}: final crate identity bypasses VerifiedCrateGraph")
    if "collectCrate(root.crateKey().clone()" in session_source(files):
        errors.append(f"{SESSION_SOURCE}: root-only crate freeze bypasses VerifiedCrateGraph")
    session = session_source(files)
    if session.count("compilationSnapshot = zc::mv(admitted).takeSnapshot();") != 1:
        errors.append(
            f"{SESSION_SOURCE}: compilation snapshot must have exactly one verified publication"
        )
    if "noToolchainInputs" in session:
        errors.append(f"{SESSION_SOURCE}: empty toolchain semantic context bypass is forbidden")
    if (
        "registries, toolchainInputs.asPtr(), packages.edges(), crateEdges.asPtr()"
        in session
    ):
        errors.append(f"{SESSION_SOURCE}: resolution edges must not enter final semantic context")
    if session.count("executor.execute(") != 1:
        errors.append(f"{SESSION_SOURCE}: build scripts must have exactly one verified execute site")
    for path, text in files.items():
        if scan_paths is not None and path not in scan_paths:
            continue
        if "executeBuildScriptPlan" in text:
            errors.append(f"{path}: caller-supplied build-script plan is forbidden")


def check_verified_package_inputs_authority(
    files: dict[Path, str], errors: list[str], scan_paths: set[Path] | None
) -> None:
    # Build-plan derivation is the shared verify-and-build authority, not a session
    # duty: the marker must live in verified-package-inputs.cc and nowhere else, so
    # neither CompilerSession nor any other file re-runs VerifiedPreparatoryCrateGraph
    # ::buildPlan(request, graph) and forks a second authority.
    marker = "VerifiedPreparatoryCrateGraph::buildPlan(request, graph)"
    source = files.get(VERIFIED_PACKAGE_INPUTS_SOURCE, "")
    if marker not in source:
        errors.append(
            f"{VERIFIED_PACKAGE_INPUTS_SOURCE}: missing verify-and-build authority marker: {marker}"
        )
    for path, text in files.items():
        if path == VERIFIED_PACKAGE_INPUTS_SOURCE or path.suffix not in {".h", ".cc"} or (
            scan_paths is not None and path not in scan_paths
        ):
            continue
        if marker in text:
            errors.append(f"{path}: build-plan authority bypasses verified-package-inputs.cc")


def analyze(
    files: dict[Path, str], stripped_sources: dict[Path, str] | None = None,
    scan_paths: set[Path] | None = None
) -> list[str]:
    if stripped_sources is None:
        stripped_sources = stripped_cpp_sources(files)
    errors: list[str] = []
    check_driver_surface(files, stripped_sources, errors, scan_paths)
    check_session_ownership(files, stripped_sources, errors, scan_paths)
    check_ordinary_module_partition(files, errors)
    check_single_scheduler(files, stripped_sources, errors, scan_paths)
    check_cli_root(files, stripped_sources, errors, scan_paths)
    check_build_wiring(files, errors)
    check_crate_graph_authority(files, errors, scan_paths)
    check_verified_package_inputs_authority(files, errors, scan_paths)
    return errors


def run_check() -> int:
    errors = analyze(production_sources())
    if errors:
        print("CompilerSession architecture check failed:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1
    print("CompilerSession architecture check passed (one root, one context, one scheduler).")
    return 0


def expect_rejection(
    baseline: dict[Path, str], baseline_stripped_sources: dict[Path, str], name: str, mutate,
    expected_fragment: str
) -> list[str]:
    fixture = dict(baseline)
    mutate(fixture)
    fixture_stripped_sources = dict(baseline_stripped_sources)
    changed_paths = set[Path]()
    for path, text in fixture.items():
        if baseline.get(path) != text:
            changed_paths.add(path)
        if baseline.get(path) != text and path.suffix in {".h", ".cc"}:
            fixture_stripped_sources[path] = strip_cpp_comments_and_literals(text)
    errors = analyze(fixture, fixture_stripped_sources, changed_paths)
    if any(expected_fragment in error for error in errors):
        return []
    return [f"negative fixture {name!r} was not rejected for {expected_fragment!r}"]


def run_self_test() -> int:
    baseline = production_sources()
    baseline_stripped_sources = stripped_cpp_sources(baseline)
    errors = analyze(baseline, baseline_stripped_sources)
    if errors:
        print("CompilerSession architecture self-test baseline failed:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1

    failures: list[str] = []
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "native lowering fallback",
        lambda files: files.__setitem__(
            CLI_ROOT / "alternate-emitter.cc",
            "void escape() { lir::MirToLirLowering::lowerOther(); }\n",
        ),
        "native emission must invoke lowerModule exactly once",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "CLI-owned LIR records",
        lambda files: files.__setitem__(
            CLI_ROOT / "alternate-emitter.h", "void escape() { lir::BasicBlock block{}; }\n"
        ),
        "native emission must not construct LIR records",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "second CLI process-root factory",
        lambda files: files.__setitem__(
            CLI_INTERNAL, files[CLI_INTERNAL] + "\nidentity::SemanticContextFactory other;\n"
        ),
        "secondary process-root SemanticContextFactory is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "old driver",
        lambda files: files.__setitem__(
            Path("compiler/driver/driver.h"), "class CompilerDriver {};"
        ),
        "forbidden CompilerDriver identifier remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "compatibility alias",
        lambda files: files.__setitem__(
            SESSION_HEADER, files[SESSION_HEADER] + "\nusing Driver = CompilerSession;\n"
        ),
        "CompilerSession compatibility alias is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "wrapper surface",
        lambda files: files.__setitem__(
            SESSION_HEADER,
            files[SESSION_HEADER] + "\nclass SessionWrapper { CompilerSession session; };\n",
        ),
        "CompilerSession wrapper class is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "second scheduler",
        lambda files: files.__setitem__(
            Path("compiler/checker/parallel-checker.cc"),
            "void run() { basic::ThreadPool checkerPool; }",
        ),
        "secondary ThreadPool scheduler is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "query-owned scheduler",
        lambda files: files.__setitem__(
            QUERY_DATABASE_SOURCE,
            files[QUERY_DATABASE_SOURCE].replace(
                "basic::ThreadPool& scheduler;", "basic::ThreadPool scheduler{4};", 1
            ),
        ),
        "secondary ThreadPool scheduler is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing scheduler injection",
        lambda files: replace_session_fragment(files,
                "queryDatabase(queryScheduler,",
                "queryDatabase(querySchedulerRemoved,",
                1,
        ),
        "missing session ownership marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing canonical interner owner",
        lambda files: replace_session_fragment(files,
                "mutable zc::Maybe<identity::IdentityInternerSet> identityInternerSet;", ""
        ),
        "missing session ownership marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "session module handle cache",
        lambda files: replace_session_fragment(files,
                "identity::ModuleKey key;", "identity::ModuleId identity;", 1
        ),
        "session-owned persistent module handle cache is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing retained IR identity failures",
        lambda files: files.__setitem__(
            SESSION_HEADER,
            files[SESSION_HEADER].replace(
                "getIrIdentityInvariantFailures()", "getDroppedIrIdentityInvariantFailures()"
            ),
        ),
        "missing session contract marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "retained parser-result API",
        lambda files: files.__setitem__(
            SESSION_HEADER,
            files[SESSION_HEADER]
            + "\nzc::ArrayPtr<const ParsedModuleRecord> getParsedModules() const noexcept;\n",
        ),
        "obsolete retained parser-result API remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "module-body session ledger",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nzc::Vector<ModuleBodyQueryBinding> moduleBodyQueryBindings;\n",
        ),
        "obsolete session ledger remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "frozen inventory session ledger",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nzc::Vector<FrozenInventoryBinding> frozenInventories;\n",
        ),
        "obsolete session ledger remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "frozen inventory input session ledger",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nzc::Vector<FrozenInventoryInputBinding> frozenInventoryInputs;\n",
        ),
        "obsolete session ledger remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "second context factory",
        lambda files: files.__setitem__(
            Path("compiler/checker/checker-context.cc"),
            "void run() { identity::SemanticContextFactory checkerFactory; }",
        ),
        "secondary process-root SemanticContextFactory is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "raw session assertion",
        lambda files: files.__setitem__(
            SESSION_SOURCE, files[SESSION_SOURCE] + "\nZC_IREQUIRE(false, \"bad\");\n"
        ),
        "raw session invariant assertion is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing package graph projection wiring",
        lambda files: files.__setitem__(
            DRIVER_CMAKE,
            files[DRIVER_CMAKE].replace(
                PACKAGE_GRAPH_PROJECTION_SOURCE.relative_to(DRIVER_ROOT).as_posix(), "",
            ),
        ),
        f"driver is missing source {PACKAGE_GRAPH_PROJECTION_SOURCE}",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing module graph transaction source wiring",
        lambda files: files.__setitem__(
            WORKSPACE_CMAKE,
            files[WORKSPACE_CMAKE].replace(
                "query/module-graph/module-graph-query-input-transaction.cc", "",
            ),
        ),
        "driver_module_graph is missing source "
        "compiler/workspace/query/module-graph/module-graph-query-input-transaction.cc",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing crate graph wiring",
        lambda files: files.__setitem__(
            PACKAGE_CMAKE,
            files[PACKAGE_CMAKE].replace(
                "${CMAKE_CURRENT_SOURCE_DIR}/crate-graph.cc",
                "",
            ),
        ),
        "driver_package is missing source compiler/package/crate-graph.cc",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "root-only crate freeze",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE] + "\nvoid bypass() { collectCrate(root.crateKey().clone()); }\n",
        ),
        "root-only crate freeze bypasses VerifiedCrateGraph",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing semantic fingerprint",
        lambda files: files.__setitem__(
            CRATE_GRAPH_SOURCE,
            files[CRATE_GRAPH_SOURCE].replace(
                "identity::ContextFingerprint::compute(",
                "missingSemanticContextFingerprint(",
                1,
            ),
        ),
        "missing crate expansion marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "resolution edges in final context",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nvoid bypass() { registries, toolchainInputs.asPtr(), packages.edges(), crateEdges.asPtr(); }\n",
        ),
        "resolution edges must not enter final semantic context",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "empty toolchain semantic context",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nvoid bypass() { auto noToolchainInputs = makeEmptyInputs(); }\n",
        ),
        "empty toolchain semantic context bypass is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing preparatory crate graph",
        lambda files: replace_session_fragment(files,
                "package::VerifiedPreparatoryCrateGraph::build(request, node, resolution, plan, completed)",
                "bypassPreparatoryCrateGraph(request, node, resolution, plan, completed)",
                1,
        ),
        "missing session ownership marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "caller supplied build plan",
        lambda files: files.__setitem__(
            SESSION_HEADER,
            files[SESSION_HEADER]
            + "\nvoid executeBuildScriptPlan(package::VerifiedBuildScriptPlan&& plan);\n",
        ),
        "caller-supplied build-script plan is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "package path reread",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE] + "\nvoid reread() { getFileSystemSourceBufferID(path); }\n",
        ),
        "forbidden raw source authority remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "raw AST store",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nzc::HashMap<source::BufferId, ast::Tree> rawTrees;\n",
        ),
        "forbidden raw source authority remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "parse wrapper",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE] + "\nvoid parse() { basic::performParse(input); }\n",
        ),
        "forbidden raw source authority remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "duplicate discovery request across lines",
        lambda files: files.__setitem__(
            FRONTEND_SOURCE,
            files[FRONTEND_SOURCE]
            + "\nvoid bypass() { workspace::extractStructuralModuleDependencyRequests(\n"
            "  parsed.lease().capability().tree()); }\n",
        ),
        "discovery scheduler must have exactly one request site",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "session-owned module graph publication",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nvoid bypass() { binder::VerifiedModuleGraphBuilder::build(candidate); }\n",
        ),
        "session-owned module graph publication is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "module graph bypass",
        lambda files: files.__setitem__(
            Path("compiler/checker/module-graph.cc"),
            "void run() { VerifiedModuleGraphBuilder::build(candidate); }",
        ),
        "global module graph publication bypasses CompilerSession",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing stable module graph input staging",
        lambda files: replace_session_fragment(files,
                "graph_query::VerifiedModuleGraphInputTransaction::prepare(",
                "removedModuleGraphInputTransaction(",
                1,
        ),
        "missing session ownership marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing stable module graph demand",
        lambda files: replace_session_fragment(files,
                "snapshot.getCapability<workspace::module_graph_query::MaterializeModuleGraph>",
                "snapshot.getCapability<workspace::module_graph_query::RemovedModuleGraphQuery>",
                1,
        ),
        "verified materialized graph demand is missing",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "batch module resolution authority",
        lambda files: files.__setitem__(
            WORKSPACE_SOURCE,
            files[WORKSPACE_SOURCE]
            + "\nvoid resolve_batch() { auto resolved = resolver.resolve(zc::mv(request)); }\n",
        ),
        "batch module resolution authority is forbidden",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing atomic dispatch publication",
        lambda files: replace_session_fragment(files,
                "impl->frontend.dispatchFacts = zc::mv(ordinaryDispatchFacts);", ""
        ),
        "missing session ownership marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing ordinary module classification",
        lambda files: replace_session_fragment(
            files, "ordinaryBoundModuleIndices.add(index);", "", 1
        ),
        "missing ordinary-module partition marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "ordinary HIR uses a staging index for bound facts",
        lambda files: replace_session_fragment(files,
                "checkerBound, input.signatures[ordinaryIndex],",
                "checkerBound, input.signatures[factIndex],",
                1,
        ),
        "ordinary HIR lowering must use the stable ordinary-module container",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "core dispatch facts enter ordinary publication",
        lambda files: replace_session_fragment(files,
                "impl->frontend.dispatchFacts = zc::mv(ordinaryDispatchFacts);",
                "impl->frontend.dispatchFacts = zc::mv(stagedDispatchFacts);",
                1,
        ),
        "core module facts must not enter ordinary publication",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing atomic borrow evidence publication",
        lambda files: replace_session_fragment(files,
                "impl->frontend.borrowEvidenceRepository = zc::mv(stagedBorrowEvidenceRepository);", ""
        ),
        "missing session ownership marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "missing verify-and-build authority marker",
        lambda files: files.__setitem__(
            VERIFIED_PACKAGE_INPUTS_SOURCE,
            files[VERIFIED_PACKAGE_INPUTS_SOURCE].replace(
                "VerifiedPreparatoryCrateGraph::buildPlan(request, graph)",
                "bypassBuildPlan(request, graph)",
                1,
            ),
        ),
        "missing verify-and-build authority marker",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "build-plan authority bypasses the owner file",
        lambda files: files.__setitem__(
            SESSION_SOURCE,
            files[SESSION_SOURCE]
            + "\nvoid bypass() { package::VerifiedPreparatoryCrateGraph::buildPlan(request, graph); }\n",
        ),
        "build-plan authority bypasses verified-package-inputs.cc",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "RFC 0056 mono staged vector removed",
        lambda files: replace_session_fragment(files,
                "zc::Vector<mono::VerifiedMonoInstanceSet> monoInstanceSets;", "", 1
        ),
        "partition marker: zc::Vector<mono::VerifiedMonoInstanceSet> monoInstanceSets;",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "RFC 0056 mono count invariant removed",
        lambda files: replace_session_fragment(files,
                "staged.monoInstanceSets.size() != input.ordinaryModuleIndices.size()", "", 1
        ),
        "partition marker: staged.monoInstanceSets.size() != input.ordinaryModuleIndices.size()",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "RFC 0056 mono atomic publication removed",
        lambda files: replace_session_fragment(files,
                "impl->backend.products = zc::mv(stagedBackend);",
                "",
                1,
        ),
        "partition marker: impl->backend.products",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "RFC 0056 mono verify transaction removed",
        lambda files: replace_session_fragment(files,
                "mono::MonoInstanceSetBuilder::build(monoInput)",
                "",
                1,
        ),
        "partition marker: mono::MonoInstanceSetBuilder::build(monoInput)",
    )

    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "reparse for source diagnostic provenance",
        lambda files: files.__setitem__(
            FRONTEND_SOURCE,
            files[FRONTEND_SOURCE] + "\nvoid reparse() { reconstructParseRejection(); }\n",
        ),
        "forbidden raw source authority remains",
    )
    failures += expect_rejection(
        baseline, baseline_stripped_sources,
        "retained failed ownership IR",
        lambda files: files.__setitem__(
            SESSION_IMPL,
            files[SESSION_IMPL] + "\nstruct StagedOwnershipMirForTesting {};\n",
        ),
        "failed ownership IR must not be retained for tests",
    )

    if failures:
        print("CompilerSession architecture self-test failed:", file=sys.stderr)
        for failure in failures:
            print(f"  - {failure}", file=sys.stderr)
        return 1
    print("CompilerSession architecture negative fixtures passed (43/43).")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    return run_check() if args.check else run_self_test()


if __name__ == "__main__":
    raise SystemExit(main())
