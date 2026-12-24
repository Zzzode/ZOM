#!/usr/bin/env python3

import argparse
import re
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
COMPILER_ROOT = ROOT / "compiler"
DOCS_ROOT = ROOT / "docs"
IR_ROOT = Path("compiler/ir")
ARTIFACT_ROOT = Path("compiler/artifact")
TARGET_ROOT = Path("compiler/target")
IRGEN_ROOT = Path("compiler/irgen")
MIR_ROOT = Path("compiler/mir")
TARGET_HEADER = TARGET_ROOT / "target-registry.h"
TARGET_SOURCE = TARGET_ROOT / "target-registry.cc"
FAILURE_HEADER = IR_ROOT / "diagnostics/ir-failure.h"
FAILURE_SOURCE = IR_ROOT / "diagnostics/ir-failure.cc"
IDENTITY_HEADER = IR_ROOT / "ir-identity.h"
IDENTITY_SOURCE = IR_ROOT / "ir-identity.cc"
IR_CMAKE = IR_ROOT / "CMakeLists.txt"
ARTIFACT_CMAKE = ARTIFACT_ROOT / "CMakeLists.txt"
TARGET_CMAKE = TARGET_ROOT / "CMakeLists.txt"
LINK_PLAN_HEADER = ARTIFACT_ROOT / "link/link-plan-codec.h"
LINK_PLAN_SOURCE = ARTIFACT_ROOT / "link/link-plan-codec.cc"
EXECUTABLE_INSPECTOR_HEADER = ARTIFACT_ROOT / "publication/executable-inspector.h"
EXECUTABLE_INSPECTOR_SOURCE = ARTIFACT_ROOT / "publication/executable-inspector.cc"
EXECUTABLE_PUBLICATION_HEADER = ARTIFACT_ROOT / "publication/executable-publication.h"
EXECUTABLE_PUBLICATION_SOURCE = ARTIFACT_ROOT / "publication/executable-publication.cc"
# RFC 0043 D3b: the snapshot capability, its token seam, and its test peer are a
# test-only internal surface. Only the implementation file may include it from
# the compiler tree; every other production translation unit is forbidden (the
# invoke-linker-test lives under tests/, outside this scan, so it is exempt).
INVOKE_LINKER_INTERNAL_HEADER = ARTIFACT_ROOT / "link/invoke-linker-internal.h"
INVOKE_LINKER_INTERNAL_INCLUDE = 'compiler/artifact/link/invoke-linker-internal.h'
INVOKE_LINKER_INTERNAL_ALLOWED = (ARTIFACT_ROOT / "link/invoke-linker.cc",)
EXECUTABLE_PUBLICATION_INTERNAL_HEADER = ARTIFACT_ROOT / "publication/executable-publication-internal.h"
EXECUTABLE_PUBLICATION_INTERNAL_INCLUDE = 'compiler/artifact/publication/executable-publication-internal.h'
EXECUTABLE_PUBLICATION_INTERNAL_ALLOWED = (ARTIFACT_ROOT / "publication/executable-publication.cc",)
LINK_PUBLICATION_INTERNAL_HEADER = ARTIFACT_ROOT / "link/link-publication-internal.h"
LINK_PUBLICATION_INTERNAL_INCLUDE = 'compiler/artifact/link/link-publication-internal.h'
LINK_PUBLICATION_INTERNAL_ALLOWED = (
    ARTIFACT_ROOT / "publication/executable-publication.cc",
    ARTIFACT_ROOT / "link/invoke-linker.cc",
    ARTIFACT_ROOT / "link/snapshot-tree.cc",
)
HIR_HEADER = Path("compiler/hir/hir-module.h")
HIR_NODE_TABLE = HIR_HEADER.with_name("hir-node-table.h")
IR_SOURCE_TABLE = IR_ROOT / "source-file-table.h"
LIR_HEADER = Path("compiler/lir/lir-module.h")
MIR_HEADER = MIR_ROOT / "built-mir.h"
MIR_SOURCE = MIR_ROOT / "built-mir.cc"
MIR_FUNCTION_BUILDER = MIR_ROOT / "build/recursive-mir-builder.cc"
LIR_LOWERING_HEADER = Path("compiler/lir/mir-to-lir.h")
LIR_LOWERING_SOURCE = LIR_LOWERING_HEADER.with_suffix(".cc")
MIR_CMAKE = MIR_ROOT / "CMakeLists.txt"
MONO_CMAKE = Path("compiler/mono/CMakeLists.txt")
COMPILER_CMAKE = Path("compiler/CMakeLists.txt")
SESSION_HEADER = Path("compiler/driver/session/compiler-session.h")
SESSION_SOURCE = Path("compiler/driver/session/compiler-session.cc")
SESSION_IMPL = SESSION_SOURCE.with_name("session-impl.h")
FRONTEND_PIPELINE = SESSION_SOURCE.with_name("frontend-pipeline.cc")
BACKEND_PIPELINE = SESSION_SOURCE.with_name("backend-pipeline.cc")
CLI_SOURCE = Path("tools/zomc/zomc.cc")
CLI_DIR = CLI_SOURCE.parent
CLI_NATIVE_SOURCE = CLI_DIR / "zomc-native.cc"
CLI_HEADER = CLI_DIR / "zomc-internal.h"
ZOMC_CMAKE = CLI_DIR / "CMakeLists.txt"
RUNTIME_CMAKE = Path("runtime/CMakeLists.txt")
RUNTIME_ARCHIVE_INSTALL = 'install(FILES "$<TARGET_FILE:runtime>" DESTINATION "${runtime_install_dir}")'
RUNTIME_ENTRY = Path("runtime/entry.c")
RUNTIME_TEST_DIR = Path("tests/unittests/runtime")
RUNTIME_TEST_CMAKE = RUNTIME_TEST_DIR / "CMakeLists.txt"
COVERAGE_VALIDATOR = Path("scripts/check-coverage-lcov.py")
REMOVED_RUNTIME_DROP_FILES = (
    Path("runtime/drop.h"),
    Path("runtime/drop.c"),
    RUNTIME_TEST_DIR / "drop-test.cc",
)
REMOVED_RUNTIME_DROP_SYMBOL = re.compile(r"(^|[^A-Za-z0-9_])__zom_" r"drop([^A-Za-z0-9_]|$)")
TESTS_CMAKE = Path("tests/CMakeLists.txt")
COMPILER_OPTIONS = Path("compiler/basic/compiler-opts.h")

REQUIRED_TARGET_MARKERS = (
    "namespace zomlang::compiler::target",
    "class CanonicalTargetSpec final",
    "class VerifiedTargetSelection final",
    "class TargetRegistrySnapshot final",
)

REQUIRED_FAILURE_MARKERS = (
    "enum class IrFailureKind",
    "enum class IrFailurePhase",
    "class IrFailureOwner final",
    "class IrFailureSite final",
    "class IrFailureDetail final",
    "class IrVerificationFailure final",
    "class IrFailureFactory final",
    "class IrOperationResult final",
    "class FeatureBoundaryVerificationResult final",
    "SortedNonEmptyFailureSequence",
    "isLegalIrFailureShape",
)

REQUIRED_IDENTITY_MARKERS = (
    "class InstanceId final",
    "class MirBlockId final",
    "class LirBlockId final",
)

FORBIDDEN_FAILURE_API_PATTERNS = (
    r"\bLoweringFailure\b",
    r"\bRawLoweringError\b",
    r"\bzc::String(?:Ptr)?\b",
    r"\bstd::(?:basic_)?string(?:_view)?\b",
    r"\bconst\s+char\s*\*",
    r"\bdiagnostics::DiagID\b",
    r"compiler/diagnostics/",
    r"compiler/ast/",
    r"compiler/binder/",
    r"compiler/parser/",
    r"\bNodeId\b",
)

RETIRED_PROTOTYPE_MARKERS = (
    "OutputType::IR",
    "emitIR(",
    "IrSingleSourceRequired",
    "IrCheckedInputMissing",
    "IrDumpInvariantViolation",
)

FORBIDDEN_ALTERNATE_MIR_DOMAIN_MARKER = "zom.mir-revision."
FORBIDDEN_VERSIONED_MIR_SYMBOL = re.compile(
    r"\b(?:BuiltMir|MirRevision|computeBuilt)V[0-9]+\b"
)
FORBIDDEN_VERSIONED_MIR_TEXT = re.compile(
    r"\b(?:Built MIR v[0-9]+|MIR[- ]v[0-9]+|zom\.mir(?:-revision)?\.v[0-9]+)\b",
    re.IGNORECASE,
)

FORBIDDEN_TARGET_DEPENDENCIES = (
    "compiler/ast/",
    "compiler/binder/",
    "compiler/checker/",
    "compiler/parser/",
    "NodeId",
    "BindingMetadata",
)

REQUIRED_BUILT_MIR_MARKERS = (
    "class MirRevisionId final",
    "class MirRevisionCodec final",
    "class BuiltMirCandidate final",
    "class VerifiedBuiltMir final",
    "class BuiltMirBuilder final",
    "class BuiltMirVerifier final",
)

REQUIRED_SESSION_MIR_MARKERS = {
    SESSION_IMPL: ("zc::Vector<ownership::CheckedMir> ownershipCheckedMirModules",),
    SESSION_HEADER: ("getOwnershipCheckedMirModules",),
    BACKEND_PIPELINE: ("mir::BuiltMirBuilder::build", "mir::BuiltMirVerifier::verify"),
    FRONTEND_PIPELINE: ("impl->backend.products = zc::mv(stagedBackend);",),
}

FORBIDDEN_BUILT_MIR_DEPENDENCIES = (
    "compiler/irgen/",
    "compiler/target/target-registry.h",
    "TargetDataLayout",
    "CanonicalTargetSpec",
    "VerifiedTargetSelection",
)

FORBIDDEN_BUILT_MIR_DUPLICATE_BORROW_MARKERS = (
    "MirBorrowRvalue",
    "MirRvalue::borrow",
    "MirRvalueKind::Borrow",
)


def relative(path: Path) -> Path:
    return path.relative_to(ROOT)

def cli_sources(files: dict[Path, str]) -> dict[Path, str]:
    return {
        path: files[path]
        for path in sorted(files)
        if path.parent == CLI_DIR and path.suffix in {".cc", ".h"}
    }

def load_runtime_production_sources(root: Path, files: dict[Path, str]) -> None:
    for suffix in ("*.c", "*.h"):
        for path in sorted((root / "runtime").rglob(suffix)):
            files[path.relative_to(root)] = path.read_text(encoding="utf-8")


def load_files() -> dict[Path, str]:
    files: dict[Path, str] = {}
    for suffix in ("*.h", "*.cc"):
        for path in COMPILER_ROOT.rglob(suffix):
            files[relative(path)] = path.read_text(encoding="utf-8")
    for path in DOCS_ROOT.rglob("*.md"):
        files[relative(path)] = path.read_text(encoding="utf-8")
    for path in (ROOT / CLI_DIR).iterdir():
        if path.is_file() and path.suffix in {".cc", ".h"}:
            files[relative(path)] = path.read_text(encoding="utf-8")
    files[Path("AGENTS.md")] = (ROOT / "AGENTS.md").read_text(encoding="utf-8")
    load_runtime_production_sources(ROOT, files)
    for suffix in ("*.h", "*.cc", "*.c"):
        for path in sorted((ROOT / RUNTIME_TEST_DIR).rglob(suffix)):
            files[relative(path)] = path.read_text(encoding="utf-8")
    for path in (
        COMPILER_CMAKE,
        IR_CMAKE,
        ARTIFACT_CMAKE,
        TARGET_CMAKE,
        MIR_CMAKE,
        MONO_CMAKE,
        ZOMC_CMAKE,
        RUNTIME_CMAKE,
        RUNTIME_ENTRY,
        RUNTIME_TEST_CMAKE,
        COVERAGE_VALIDATOR,
        TESTS_CMAKE,
        COMPILER_OPTIONS,
    ):
        files[path] = (ROOT / path).read_text(encoding="utf-8")
    return files


def check_invoke_linker_internal_boundary(files: dict[Path, str], errors: list[str]) -> None:
    """The D3b snapshot internal header may be included only by its implementation
    file within the compiler tree. Any other compiler translation unit that
    includes it re-exposes the snapshot capability and token seam that the public
    surface deliberately hides, so it is rejected."""
    for path in sorted(files):
        if path.suffix not in {".h", ".cc"}:
            continue
        if path in INVOKE_LINKER_INTERNAL_ALLOWED or path == INVOKE_LINKER_INTERNAL_HEADER:
            continue
        if INVOKE_LINKER_INTERNAL_INCLUDE in files[path]:
            errors.append(
                f"{path}: including {INVOKE_LINKER_INTERNAL_INCLUDE} is forbidden; the D3b "
                "snapshot capability is a test-only internal surface (only "
                "compiler/artifact/link/invoke-linker.cc may include it)"
            )


def check_publication_internal_boundaries(files: dict[Path, str], errors: list[str]) -> None:
    """D1 and its candidate attorney stay confined to their owning artifact sources."""
    boundaries = (
        (
            EXECUTABLE_PUBLICATION_INTERNAL_HEADER,
            EXECUTABLE_PUBLICATION_INTERNAL_INCLUDE,
            EXECUTABLE_PUBLICATION_INTERNAL_ALLOWED,
            "D1 publication entry point",
        ),
        (
            LINK_PUBLICATION_INTERNAL_HEADER,
            LINK_PUBLICATION_INTERNAL_INCLUDE,
            LINK_PUBLICATION_INTERNAL_ALLOWED,
            "D1 link-publication attorney",
        ),
    )
    for header, include, allowed, description in boundaries:
        for path in sorted(files):
            if path.suffix not in {".h", ".cc"}:
                continue
            if path in allowed or path == header:
                continue
            if include in files[path]:
                errors.append(
                    f"{path}: including {include} is forbidden; the {description} is an "
                    "internal surface"
                )


def check_executable_publication_contract(files: dict[Path, str], errors: list[str]) -> None:
    link_header = files.get(LINK_PLAN_HEADER, "")
    link_source = files.get(LINK_PLAN_SOURCE, "")
    inspector_header = files.get(EXECUTABLE_INSPECTOR_HEADER, "")
    inspector_source = files.get(EXECUTABLE_INSPECTOR_SOURCE, "")
    publication_header = files.get(EXECUTABLE_PUBLICATION_HEADER, "")
    publication_source = files.get(EXECUTABLE_PUBLICATION_SOURCE, "")
    for marker in (
        "enum class ExecutableMachine : uint8_t",
        "class ExecutableInspectionProfile final",
        "const ExecutableInspectionProfile& inspectionProfile() const noexcept",
        "ExecutableInspectionProfile inspectionProfile;",
    ):
        if marker not in link_header:
            errors.append(f"{LINK_PLAN_HEADER}: missing D5 inspection-profile marker {marker}")
    for marker in (
        "appendUint8(preimage, static_cast<uint8_t>(inspection.objectFormat()))",
        "appendUint8(preimage, static_cast<uint8_t>(inspection.machine()))",
        "appendUint32(preimage, inspection.pointerWidthBits())",
        "inspection.requiredRuntimeSymbols()",
    ):
        if marker not in link_source:
            errors.append(f"{LINK_PLAN_SOURCE}: missing LinkPlanId inspection binding {marker}")
    for marker in (
        "enum class ExecutableInspectionFailure : uint8_t",
        "class ExecutableImageInspector final",
    ):
        if marker not in inspector_header:
            errors.append(f"{EXECUTABLE_INSPECTOR_HEADER}: missing D5 inspector marker {marker}")
    for marker in (
        "zc::Maybe<ExecutableInspectionFailure> inspectElf(",
        "zc::Maybe<ExecutableInspectionFailure> inspectMachO(",
        "MissingRequiredSymbol",
    ):
        if marker not in inspector_source:
            errors.append(f"{EXECUTABLE_INSPECTOR_SOURCE}: missing bounded inspector marker {marker}")
    if "PublicationOutcome linkAndPublish(" not in publication_header:
        errors.append(f"{EXECUTABLE_PUBLICATION_HEADER}: missing consuming D5 entry point")
    for marker in ("linkExecutable(zc::mv(plan), filesystem)",
                   "ExecutableImageInspector::inspect(",
                   "ExecutableManifestVerifier::verify(",
                   "publishLinkedOutput(zc::mv(candidate)"):
        if marker not in publication_source:
            errors.append(f"{EXECUTABLE_PUBLICATION_SOURCE}: missing D5 consuming chain {marker}")
    for source_name in ("link-plan-codec.cc", "executable-inspector.cc", "executable-publication.cc"):
        if source_name not in files.get(ARTIFACT_CMAKE, ""):
            errors.append(f"{ARTIFACT_CMAKE}: missing D5 source {source_name}")
    cli = "\n".join(cli_sources(files).values())
    for marker in (
        "CompilationAction::Run",
        "CompilerMain::runNativeExecutable()",
        "artifact::linkAndPublish(",
        "artifact::runCompatibility(",
        "zc::SubprocessCommand command(",
    ):
        if marker not in cli:
            errors.append(f"{CLI_DIR}: missing native-run cutover marker {marker}")
    cli_cmake = files.get(ZOMC_CMAKE, "")
    for marker in ("ZOM_RUNTIME_ASSET_DIRECTORY", "zom-runtime-assets"):
        if marker not in cli_cmake:
            errors.append(f"{ZOMC_CMAKE}: missing native-run build marker {marker}")
    for marker in ("ZOM_RUNTIME_ENTRY_OBJECT", "ZOM_HOST_LINKER", "ZOM_RUNTIME_TASK_OBJECT"):
        if marker in cli_cmake:
            errors.append(f"{ZOMC_CMAKE}: absolute runtime or linker build path {marker}")
    runtime_cmake = files.get(RUNTIME_CMAKE, "")
    for marker in (
        "add_library(runtime STATIC",
        "entry.c",
        RUNTIME_ARCHIVE_INSTALL,
        'install(FILES "${runtime_entry_object}" DESTINATION "${runtime_install_dir}")',
    ):
        if marker not in runtime_cmake:
            errors.append(f"{RUNTIME_CMAKE}: missing runtime asset marker {marker}")
    if "target_link_libraries(runtime" in runtime_cmake:
        errors.append(f"{RUNTIME_CMAKE}: runtime must have no link target dependencies")
    for marker in ("int main(int argc, char** argv, char** envp)", "_zom.module_init",
                   "zom.module_init", "__zom_runtime_exit"):
        if marker not in files.get(RUNTIME_ENTRY, ""):
            errors.append(f"{RUNTIME_ENTRY}: missing runtime-entry marker {marker}")
    for marker in ("NAME native-execution-cli", "NAME native-backend-cli"):
        if marker not in files.get(TESTS_CMAKE, ""):
            errors.append(f"{TESTS_CMAKE}: missing native execution CLI gate {marker}")


def check_runtime_drop_closure(files: dict[Path, str], errors: list[str]) -> None:
    for path in REMOVED_RUNTIME_DROP_FILES:
        if path in files:
            errors.append(f"{path}: removed runtime drop file must remain absent")
    runtime_cmake = files.get(RUNTIME_CMAKE, "")
    if re.search(r"(?<![A-Za-z0-9_.-])drop\.c\b", runtime_cmake):
        errors.append(f"{RUNTIME_CMAKE}: removed runtime drop source must remain absent")
    runtime_test_cmake = files.get(RUNTIME_TEST_CMAKE, "")
    if re.search(r"(?<![A-Za-z0-9_.-])drop\.c\b", runtime_test_cmake):
        errors.append(f"{RUNTIME_TEST_CMAKE}: removed runtime drop source must remain absent")
    if re.search(r"(?<![A-Za-z0-9_-])drop-test\b", runtime_test_cmake):
        errors.append(f"{RUNTIME_TEST_CMAKE}: removed runtime drop test must remain absent")
    coverage_validator = files.get(COVERAGE_VALIDATOR, "")
    if "runtime/drop.c" in coverage_validator:
        errors.append(
            f"{COVERAGE_VALIDATOR}: removed runtime drop source must not be coverage-required"
        )
    self_path = Path(__file__).resolve().relative_to(ROOT)
    for path, text in sorted(files.items()):
        if path.parts[0] not in {"compiler", "tools", "runtime", "scripts", "tests"}:
            continue
        if path.suffix not in {".h", ".cc", ".c"} and path not in {
            RUNTIME_CMAKE,
            RUNTIME_TEST_CMAKE,
            COVERAGE_VALIDATOR,
        }:
            continue
        if path == self_path:
            continue
        if REMOVED_RUNTIME_DROP_SYMBOL.search(text):
            errors.append(f"{path}: removed runtime drop symbol must not be referenced")


def check_removed_prototype(files: dict[Path, str], errors: list[str]) -> None:
    for path in sorted(files):
        if path == IRGEN_ROOT or IRGEN_ROOT in path.parents:
            errors.append(f"{path}: compiler/irgen direct-replacement target must not exist")
        if path.suffix not in {".h", ".cc"}:
            continue
        text = files[path]
        if "compiler/irgen/" in text or re.search(r"\birgen::", text):
            errors.append(f"{path}: compiler/irgen dependency is forbidden")


def check_canonical_mir_domain(files: dict[Path, str], errors: list[str]) -> None:
    for path, text in sorted(files.items()):
        if FORBIDDEN_ALTERNATE_MIR_DOMAIN_MARKER in text:
            errors.append(f"{path}: alternate MIR revision domain is forbidden")
        if FORBIDDEN_VERSIONED_MIR_SYMBOL.search(text) or FORBIDDEN_VERSIONED_MIR_TEXT.search(text):
            errors.append(f"{path}: versioned MIR symbol is forbidden")


def check_target_registry(files: dict[Path, str], errors: list[str]) -> None:
    header = files.get(TARGET_HEADER, "")
    source = files.get(TARGET_SOURCE, "")
    for marker in REQUIRED_TARGET_MARKERS:
        if marker not in header:
            errors.append(f"{TARGET_HEADER}: missing canonical target marker {marker}")
    if '#include "compiler/target/target-registry.h"' not in source:
        errors.append(f"{TARGET_SOURCE}: target registry must include its canonical owner header")
    for marker in FORBIDDEN_TARGET_DEPENDENCIES:
        if marker in header or marker in source:
            errors.append(f"{TARGET_ROOT}: target registry depends on forbidden semantic marker {marker}")


def check_ir_storage(files: dict[Path, str], errors: list[str]) -> None:
    required = {
        HIR_HEADER: ("lookupHirNodeKind(HirNodeId", "const ir::SourceFileTable& sourceFiles()"),
        HIR_NODE_TABLE: ("static_assert(sizeof(HirNodeIndex) == 8);",),
        IR_SOURCE_TABLE: ("static_assert(sizeof(CompactSpan) == 12);",),
        MIR_HEADER: ("const ir::SourceFileTable& sourceFiles()", "static_assert(sizeof(MirPlace)"),
        LIR_HEADER: ("static_assert(sizeof(Terminator)",),
    }
    for path, markers in required.items():
        for marker in markers:
            if marker not in files.get(path, ""):
                errors.append(f"{path}: missing compact IR storage contract {marker}")
    for path in (HIR_HEADER, MIR_HEADER):
        if "identity::SourceSpan sourceSpan" in files.get(path, ""):
            errors.append(f"{path}: an IR node embeds a canonical source key")


def check_compositional_lowering(files: dict[Path, str], errors: list[str]) -> None:
    builder = files.get(MIR_FUNCTION_BUILDER, "")
    publication = files.get(MIR_SOURCE, "")
    if "buildRecursiveFunction(hirModule, declaration" not in publication:
        errors.append(f"{MIR_SOURCE}: Built MIR must invoke the recursive function builder")
    for marker in ("FunctionBuilder::statement(", "FunctionBuilder::into("):
        if marker not in builder:
            errors.append(f"{MIR_FUNCTION_BUILDER}: missing construct lowering {marker}")
    for path, source in files.items():
        if path.suffix not in {".h", ".cc"} or MIR_ROOT not in path.parents:
            continue
        if "kStrategyTable" in source or path.name in {"mir-builder.cc", "mir-builder.h"}:
            errors.append(f"{path}: whole-function MIR strategies are forbidden")

    public_entries = re.findall(
        r"\bstatic\s+\w+\s+(lower\w+)\s*\(", files.get(LIR_LOWERING_HEADER, "")
    )
    definitions = re.findall(
        r"\bMirToLirLowering::(lower\w+)\s*\(", files.get(LIR_LOWERING_SOURCE, "")
    )
    if public_entries != ["lowerModule"] or definitions != ["lowerModule"]:
        errors.append(f"{LIR_LOWERING_HEADER}: LIR must have one public lowering entry, lowerModule")


def check_built_mir(files: dict[Path, str], errors: list[str]) -> None:
    header = files.get(MIR_HEADER, "")
    source = files.get(MIR_SOURCE, "")
    cmake = files.get(MIR_CMAKE, "")
    for marker in REQUIRED_BUILT_MIR_MARKERS:
        if marker not in header:
            errors.append(f"{MIR_HEADER}: missing direct Built MIR marker {marker}")
    verifier = source.partition("BuiltMirVerifier::verify(")[2]
    if "verifyMirStructure(function, semanticTypes)" not in verifier:
        errors.append(f"{MIR_SOURCE}: Built MIR must check structure before publication")
    for marker in ("decodeInstanceIdentity(", "encodeFunction(", "MirRevisionCodec::computeBuilt("):
        if marker in verifier:
            errors.append(f"{MIR_SOURCE}: Built MIR verifier must not invoke codec {marker}")
    if "canonicalFunctionRecords()" in header:
        errors.append(f"{MIR_HEADER}: Built MIR must encode dump records on demand")
    if 'constexpr char domain[] = "zom.mir-revision"' not in source:
        errors.append(f"{MIR_SOURCE}: missing canonical MIR revision domain")
    if '#include "compiler/mir/built-mir.h"' not in source:
        errors.append(f"{MIR_SOURCE}: implementation must include its canonical owner header")
    if "built-mir.cc" not in cmake:
        errors.append(f"{MIR_CMAKE}: missing direct Built MIR implementation")
    for marker in FORBIDDEN_BUILT_MIR_DEPENDENCIES:
        if marker in header or marker in source:
            errors.append(f"{MIR_ROOT}: Built MIR depends on forbidden target/prototype marker {marker}")
    for marker in FORBIDDEN_BUILT_MIR_DUPLICATE_BORROW_MARKERS:
        if marker in header or marker in source:
            errors.append(
                f"{MIR_ROOT}: Built MIR duplicate borrow issuance marker is forbidden: {marker}"
            )
    for path, markers in REQUIRED_SESSION_MIR_MARKERS.items():
        for marker in markers:
            if marker not in files.get(path, ""):
                errors.append(f"{path}: missing atomic Built MIR session marker {marker}")


def check_failure_contract(files: dict[Path, str], errors: list[str]) -> None:
    header = files.get(FAILURE_HEADER, "")
    source = files.get(FAILURE_SOURCE, "")
    identity = files.get(IDENTITY_HEADER, "")
    for marker in REQUIRED_FAILURE_MARKERS:
        if marker not in header:
            errors.append(f"{FAILURE_HEADER}: missing RFC 0010 failure marker {marker}")
    for marker in REQUIRED_IDENTITY_MARKERS:
        if marker not in identity:
            errors.append(f"{IDENTITY_HEADER}: missing canonical IR identity marker {marker}")
    if '#include "compiler/ir/diagnostics/ir-failure.h"' not in source:
        errors.append(f"{FAILURE_SOURCE}: failure implementation must include its owner header")
    if '#include "compiler/ir/ir-identity.h"' not in files.get(IDENTITY_SOURCE, ""):
        errors.append(f"{IDENTITY_SOURCE}: identity implementation must include its owner header")
    for path, text in ((FAILURE_HEADER, header), (FAILURE_SOURCE, source)):
        for pattern in FORBIDDEN_FAILURE_API_PATTERNS:
            if re.search(pattern, text):
                errors.append(f"{path}: forbidden raw failure API pattern {pattern}")

    cmake = files.get(IR_CMAKE, "")
    for source_name in (
        "ir-failure.cc",
        "ir-identity.cc",
    ):
        if source_name not in cmake:
            errors.append(f"{IR_CMAKE}: missing canonical IR source {source_name}")
    if not re.search(
        r"\badd_library\s*\(\s*target_registry\s+STATIC\s+[^)]*\btarget-registry\.cc\b",
        files.get(TARGET_CMAKE, ""),
    ):
        errors.append(f"{TARGET_CMAKE}: target_registry must compile target-registry.cc")


def check_wiring(files: dict[Path, str], errors: list[str]) -> None:
    cmake = files.get(COMPILER_CMAKE, "")
    for target, target_path in (("ir", IR_CMAKE), ("mir", MIR_CMAKE), ("mono", MONO_CMAKE)):
        if f"add_subdirectory({target})" not in cmake:
            errors.append(f"{COMPILER_CMAKE}: missing {target} subdirectory")
        if not re.search(
            rf"\badd_library\s*\(\s*{target}\s+STATIC\b", files.get(target_path, "")
        ):
            errors.append(f"{target_path}: missing standalone static library {target}")
    for marker in ("add_subdirectory(irgen)", "$<TARGET_OBJECTS:irgen>"):
        if marker in cmake:
            errors.append(f"{COMPILER_CMAKE}: removed irgen wiring marker is forbidden: {marker}")


def check_cli_surface(files: dict[Path, str], errors: list[str]) -> None:
    sources = cli_sources(files)
    for path, text in (*sources.items(), (COMPILER_OPTIONS, files.get(COMPILER_OPTIONS, ""))):
        for marker in RETIRED_PROTOTYPE_MARKERS:
            if marker in text:
                errors.append(f"{path}: retired IR prototype marker is forbidden: {marker}")
    for path, text in sources.items():
        if re.search(r'\btype\s*==\s*"ir"', text) or "ast, dispatch, ir, binary" in text:
            errors.append(f"{path}: non-producing --emit=ir surface is forbidden")


def analyze(files: dict[Path, str]) -> list[str]:
    errors: list[str] = []
    check_removed_prototype(files, errors)
    check_invoke_linker_internal_boundary(files, errors)
    check_publication_internal_boundaries(files, errors)
    check_executable_publication_contract(files, errors)
    check_runtime_drop_closure(files, errors)
    check_canonical_mir_domain(files, errors)
    check_target_registry(files, errors)
    check_built_mir(files, errors)
    check_compositional_lowering(files, errors)
    check_ir_storage(files, errors)
    check_failure_contract(files, errors)
    check_wiring(files, errors)
    check_cli_surface(files, errors)
    return sorted(set(errors))


def run_check() -> int:
    errors = analyze(load_files())
    if errors:
        print("IR architecture check failed:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1
    print("IR architecture check passed (canonical target owner and no mixed prototype rail).")
    return 0


def expect_rejection(
    baseline: dict[Path, str], name: str, mutate, expected_fragment: str
) -> list[str]:
    fixture = dict(baseline)
    mutate(fixture)
    errors = analyze(fixture)
    if any(expected_fragment in error for error in errors):
        return []
    return [f"negative fixture {name!r} was not rejected for {expected_fragment!r}"]


def append_source(files: dict[Path, str], path: Path, source: str) -> None:
    files[path] = files.get(path, "") + source


def remove_once(files: dict[Path, str], path: Path, marker: str) -> None:
    files[path] = files[path].replace(marker, "", 1)


def run_self_test() -> int:
    baseline = load_files()
    errors = analyze(baseline)
    if errors:
        print("IR architecture self-test baseline failed:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1

    failures: list[str] = []
    for required in (Path("runtime/entry.c"), Path("runtime/panic.c")):
        if required not in baseline:
            print(
                f"IR architecture self-test did not load runtime source: {required}",
                file=sys.stderr,
            )
            return 1
    failures += expect_rejection(
        baseline,
        "Compact span size lock removed",
        lambda files: remove_once(files, IR_SOURCE_TABLE, "static_assert(sizeof(CompactSpan) == 12);"),
        "missing compact IR storage contract",
    )
    failures += expect_rejection(
        baseline,
        "Canonical span embedded in a MIR record",
        lambda files: append_source(files, MIR_HEADER, "\nidentity::SourceSpan sourceSpan;\n"),
        "an IR node embeds a canonical source key",
    )
    failures += expect_rejection(
        baseline,
        "irgen source restored",
        lambda files: files.__setitem__(IRGEN_ROOT / "ir.cc", "void prototype();\n"),
        "direct-replacement target must not exist",
    )
    failures += expect_rejection(
        baseline,
        "alternate MIR revision domain added",
        lambda files: files.__setitem__(
            MIR_ROOT / "injected-alternate.cc",
            'const char* domain = "zom.mir-revision.alternate";\n',
        ),
        "alternate MIR revision domain is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "versioned MIR documentation added",
        lambda files: append_source(
            files, Path("docs/design/architecture.md"), "\nBuilt MIR v" + "7\n"
        ),
        "versioned MIR symbol is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "whole-function MIR strategy restored",
        lambda files: append_source(files, MIR_FUNCTION_BUILDER, "\nvoid* kStrategyTable;\n"),
        "whole-function MIR strategies are forbidden",
    )
    failures += expect_rejection(
        baseline,
        "secondary LIR entry point",
        lambda files: append_source(
            files, LIR_LOWERING_SOURCE, "\nResult MirToLirLowering::lowerOnlyLoops() {}\n"
        ),
        "LIR must have one public lowering entry",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR verifier removed",
        lambda files: remove_once(files, MIR_HEADER, "class BuiltMirVerifier final"),
        "missing direct Built MIR marker",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR structure check removed",
        lambda files: remove_once(files, MIR_SOURCE, "verifyMirStructure(function, semanticTypes)"),
        "Built MIR must check structure",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR verifier round trip restored",
        lambda files: append_source(files, MIR_SOURCE, "\ndecodeInstanceIdentity(frame);\n"),
        "Built MIR verifier must not invoke codec",
    )
    failures += expect_rejection(
        baseline,
        "canonical MIR domain removed",
        lambda files: remove_once(files, MIR_SOURCE, 'constexpr char domain[] = "zom.mir-revision"'),
        "missing canonical MIR revision domain",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR target dependency injected",
        lambda files: append_source(
            files, MIR_SOURCE, '\n#include "compiler/target/target-registry.h"\n'
        ),
        "Built MIR depends on forbidden target/prototype marker",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR duplicate borrow rvalue restored",
        lambda files: append_source(files, MIR_HEADER, "\nstruct MirBorrowRvalue;\n"),
        "Built MIR duplicate borrow issuance marker is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR session publication removed",
        lambda files: remove_once(
            files, FRONTEND_PIPELINE, "impl->backend.products = zc::mv(stagedBackend);"
        ),
        "missing atomic Built MIR session marker",
    )
    failures += expect_rejection(
        baseline,
        "Built MIR CMake wiring removed",
        lambda files: remove_once(files, COMPILER_CMAKE, "add_subdirectory(mir)"),
        "missing mir subdirectory",
    )
    failures += expect_rejection(
        baseline,
        "mono CMake wiring removed",
        lambda files: remove_once(files, MONO_CMAKE, "add_library(mono STATIC"),
        "missing standalone static library mono",
    )
    failures += expect_rejection(
        baseline,
        "target registry build owner removed",
        lambda files: remove_once(files, TARGET_CMAKE, "target-registry.cc"),
        "target_registry must compile target-registry.cc",
    )
    failures += expect_rejection(
        baseline,
        "target owner removed",
        lambda files: remove_once(files, TARGET_HEADER, "class TargetRegistrySnapshot final"),
        "missing canonical target marker",
    )
    failures += expect_rejection(
        baseline,
        "irgen CMake restored",
        lambda files: append_source(files, COMPILER_CMAKE, "\nadd_subdirectory(irgen)\n"),
        "removed irgen wiring marker is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "IR CLI restored",
        lambda files: append_source(files, CLI_SOURCE, '\nif (type == "ir") emitIR();\n'),
        "retired IR prototype marker is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "IR CLI restored in a split header",
        lambda files: append_source(files, CLI_HEADER, '\nif (type == "ir") emitIR();\n'),
        f"{CLI_HEADER}: non-producing --emit=ir surface is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "link publication internals included by a split CLI source",
        lambda files: append_source(
            files, CLI_NATIVE_SOURCE, f'\n#include "{LINK_PUBLICATION_INTERNAL_INCLUDE}"\n'
        ),
        f"{CLI_NATIVE_SOURCE}: including {LINK_PUBLICATION_INTERNAL_INCLUDE} is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "irgen include restored",
        lambda files: append_source(
            files,
            Path("compiler/driver/injected.cc"),
            '#include "compiler/irgen/ir.h"\n',
        ),
        "compiler/irgen dependency is forbidden",
    )
    failures += expect_rejection(
        baseline,
        "target registry imports checker",
        lambda files: append_source(
            files,
            TARGET_SOURCE,
            '\n#include "compiler/checker/facts/signature-facts.h"\n',
        ),
        "target registry depends on forbidden semantic marker",
    )
    failures += expect_rejection(
        baseline,
        "failure kind removed",
        lambda files: remove_once(files, FAILURE_HEADER, "enum class IrFailureKind"),
        "missing RFC 0010 failure marker",
    )
    failures += expect_rejection(
        baseline,
        "raw lowering failure restored",
        lambda files: append_source(files, FAILURE_HEADER, "\nstruct LoweringFailure {};\n"),
        "forbidden raw failure API pattern",
    )
    failures += expect_rejection(
        baseline,
        "string failure payload restored",
        lambda files: append_source(files, FAILURE_HEADER, "\nzc::String failureMessage;\n"),
        "forbidden raw failure API pattern",
    )
    failures += expect_rejection(
        baseline,
        "AST node identity leaked into IR failures",
        lambda files: append_source(files, FAILURE_HEADER, "\nast::NodeId sourceIdentity;\n"),
        "forbidden raw failure API pattern",
    )
    failures += expect_rejection(
        baseline,
        "failure implementation unwired",
        lambda files: remove_once(files, IR_CMAKE, "ir-failure.cc"),
        "missing canonical IR source",
    )
    failures += expect_rejection(
        baseline,
        "invoke-linker internal header leaked into another artifact translation unit",
        lambda files: files.__setitem__(
            ARTIFACT_ROOT / "target/toolchain-discovery.cc",
            f'#include "{INVOKE_LINKER_INTERNAL_INCLUDE}"\n'
            + files[ARTIFACT_ROOT / "target/toolchain-discovery.cc"],
        ),
        "is a test-only internal surface",
    )
    failures += expect_rejection(
        baseline,
        "D1 publication entry point leaked into another artifact translation unit",
        lambda files: files.__setitem__(
            ARTIFACT_ROOT / "target/toolchain-discovery.cc",
            f'#include "{EXECUTABLE_PUBLICATION_INTERNAL_INCLUDE}"\n'
            + files[ARTIFACT_ROOT / "target/toolchain-discovery.cc"],
        ),
        "D1 publication entry point is an internal surface",
    )
    failures += expect_rejection(
        baseline,
        "D1 link-publication attorney leaked into another artifact translation unit",
        lambda files: files.__setitem__(
            ARTIFACT_ROOT / "target/toolchain-discovery.cc",
            f'#include "{LINK_PUBLICATION_INTERNAL_INCLUDE}"\n'
            + files[ARTIFACT_ROOT / "target/toolchain-discovery.cc"],
        ),
        "D1 link-publication attorney is an internal surface",
    )
    failures += expect_rejection(
        baseline,
        "D5 inspection profile removed from the link plan",
        lambda files: remove_once(files, LINK_PLAN_HEADER, "class ExecutableInspectionProfile final"),
        "missing D5 inspection-profile marker",
    )
    failures += expect_rejection(
        baseline,
        "D5 ELF inspector removed",
        lambda files: remove_once(
            files, EXECUTABLE_INSPECTOR_SOURCE,
            "zc::Maybe<ExecutableInspectionFailure> inspectElf("
        ),
        "missing bounded inspector marker",
    )
    failures += expect_rejection(
        baseline,
        "D5 consuming entry point unwired",
        lambda files: remove_once(files, EXECUTABLE_PUBLICATION_SOURCE,
                                  "linkExecutable(zc::mv(plan), filesystem)"),
        "missing D5 consuming chain",
    )
    failures += expect_rejection(
        baseline,
        "native run cutover removed",
        lambda files: remove_once(files, CLI_NATIVE_SOURCE, "artifact::linkAndPublish("),
        "missing native-run cutover marker",
    )
    failures += expect_rejection(
        baseline,
        "runtime entry object unwired",
        lambda files: remove_once(files, RUNTIME_CMAKE, "entry.c"),
        "missing runtime asset marker",
    )
    failures += expect_rejection(
        baseline,
        "byte-preserving runtime archive install removed",
        lambda files: remove_once(files, RUNTIME_CMAKE, RUNTIME_ARCHIVE_INSTALL),
        "missing runtime asset marker",
    )
    failures += expect_rejection(
        baseline,
        "runtime regains a link dependency",
        lambda files: files.__setitem__(
            RUNTIME_CMAKE, files[RUNTIME_CMAKE] + "\ntarget_link_libraries(runtime PUBLIC zc)\n"
        ),
        "runtime must have no link target dependencies",
    )
    with TemporaryDirectory(prefix="zom-ir-runtime-drop-") as directory:
        restored_root = Path(directory)
        restored_runtime = restored_root / "runtime"
        restored_runtime.mkdir()
        (restored_runtime / "drop.c").write_text(
            "void restored_drop_entry(void);\n", encoding="utf-8"
        )
        restored_files: dict[Path, str] = {}
        load_runtime_production_sources(restored_root, restored_files)
        restored_errors: list[str] = []
        check_runtime_drop_closure(restored_files, restored_errors)
        if Path("runtime/drop.c") not in restored_files or not any(
            "runtime/drop.c: removed runtime drop file must remain absent" in error
            for error in restored_errors
        ):
            failures.append(
                "restored runtime/drop.c was not rejected through the production runtime loader"
            )
    failures += expect_rejection(
        baseline,
        "removed runtime drop symbol reintroduced in loaded runtime panic source",
        lambda files: files.__setitem__(
            Path("runtime/panic.c"),
            files[Path("runtime/panic.c")]
            + '\nconst char* removed = "' + "__zom_" + "drop" + '";\n',
        ),
        "removed runtime drop symbol must not be referenced",
    )
    failures += expect_rejection(
        baseline,
        "removed runtime drop source added to runtime archive",
        lambda files: append_source(files, RUNTIME_CMAKE, "\n# drop.c\n"),
        "removed runtime drop source must remain absent",
    )
    failures += expect_rejection(
        baseline,
        "removed runtime drop source added to runtime test archive",
        lambda files: append_source(files, RUNTIME_TEST_CMAKE, "\n# drop.c\n"),
        "removed runtime drop source must remain absent",
    )
    failures += expect_rejection(
        baseline,
        "removed runtime drop test added",
        lambda files: append_source(files, RUNTIME_TEST_CMAKE, "\n# drop-test\n"),
        "removed runtime drop test must remain absent",
    )
    failures += expect_rejection(
        baseline,
        "removed runtime drop source restored to coverage requirements",
        lambda files: append_source(files, COVERAGE_VALIDATOR, '\n# "runtime/drop.c"\n'),
        "removed runtime drop source must not be coverage-required",
    )
    failures += expect_rejection(
        baseline,
        "removed runtime drop symbol retained in production code",
        lambda files: append_source(
            files,
            Path("compiler/artifact/link/hosted-link-plan.cc"),
            '\nconst char* removed = "' + "__zom_" + "drop" + '";\n',
        ),
        "removed runtime drop symbol must not be referenced",
    )
    failures += expect_rejection(
        baseline,
        "compiler regains a configured absolute linker path",
        lambda files: files.__setitem__(
            ZOMC_CMAKE, files[ZOMC_CMAKE] + "\nset(ZOM_HOST_LINKER /usr/bin/ld)\n"
        ),
        "absolute runtime or linker build path",
    )
    failures += expect_rejection(
        baseline,
        "native execution CLI gate removed",
        lambda files: remove_once(files, TESTS_CMAKE, "NAME native-execution-cli"),
        "missing native execution CLI gate",
    )

    if failures:
        print("IR architecture self-test failed:", file=sys.stderr)
        for failure in failures:
            print(f"  - {failure}", file=sys.stderr)
        return 1
    print("IR architecture negative fixtures passed.")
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
