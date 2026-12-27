#!/usr/bin/env python3

import re
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
LEXER_DIR = ROOT / "compiler" / "lexer"
SYNTAX_DIR = ROOT / "compiler" / "syntax"
PARSER_DIR = ROOT / "compiler" / "parser"
LEXER_TEST_DIR = ROOT / "tests" / "unittests" / "compiler" / "lexer"
CONFORMANCE_CORPUS = ROOT / "tests" / "conformance" / "corpus"
CONFORMANCE_GRAMMAR = (
    ROOT / "tests" / "conformance" / "expectations" / "grammar"
)
CONFORMANCE_AST = (
    ROOT / "tests" / "conformance" / "expectations" / "ast"
)
DESIGN_DIR = ROOT / "docs" / "design"
LEXICAL_SPEC = ROOT / "docs" / "spec" / "chapters" / "02-lexical-structure.md"
ZOM_LEXER_G4 = ROOT / "docs" / "spec" / "ZomLexer.g4"
KINDS_H = SYNTAX_DIR / "kinds.h"
TOKEN_CC = LEXER_DIR / "token.cc"
LEXER_FILES = {
    LEXER_DIR / "CMakeLists.txt",
    LEXER_DIR / "escape-sequences.h",
    LEXER_DIR / "escape-sequences.cc",
    LEXER_DIR / "lexer.h",
    LEXER_DIR / "lexer.cc",
    LEXER_DIR / "token.h",
    TOKEN_CC,
    # Numeric conversion helper used by Lexer::Impl::lexBigIntSuffix.
    LEXER_DIR / "bigint.h",
}
CURSOR_H = PARSER_DIR / "token-cursor.h"
CURSOR_CC = PARSER_DIR / "token-cursor.cc"
STREAM_FILES = LEXER_FILES | {CURSOR_H, CURSOR_CC}
UTILS_CC = SYNTAX_DIR / "utils.cc"
LEXER_INVENTORY_TEST = LEXER_TEST_DIR / "lexer-inventory-test.cc"
UNICODE_H = SYNTAX_DIR / "unicode-data.h"
UNICODE_CC = SYNTAX_DIR / "unicode-data.cc"
GENERATOR = ROOT / "scripts" / "codegen" / "gen-unicode-data.py"
EXPECTED_UCD_VERSION = "15.1.0"
EXPECTED_UCD_SOURCE = (
    "https://www.unicode.org/Public/15.1.0/ucd/DerivedCoreProperties.txt"
)
EXPECTED_START_RANGES = 660
EXPECTED_PART_RANGES = 769
BANNED_LEXER_APIS = [
    "LexerState",
    "restoreState",
    "getCurrentState",
    "reScanGreaterToken",
    "reScanTemplateToken",
]
PUBLIC_LEXER_API_BANNED_TERMS = BANNED_LEXER_APIS + [
    "LexerMode",
    "Snapshot",
    "snapshot",
]
PARSER_BANNED_LEXER_API_TERMS = BANNED_LEXER_APIS + [
    "LexerMode",
]
PARSER_RAW_SOURCE_ACCESS_TERMS = [
    "bufferStart",
    "bufferEnd",
    "curPtr",
    "fullStartPtr",
    "getEntireTextForBuffer",
    "tokenStartPtr",
]
TEMPLATE_MODE_IMPLEMENTATION_MARKERS = [
    "templateSubstitutionBraceDepths",
    "beginTemplateSubstitution",
    "finishTemplateSpan",
    "inTemplateSubstitution",
]
TEMPLATE_MODE_TEST_MARKERS = [
    "LexerLiteralTest.TemplateLiterals",
    "TemplateSubstitutionBraceDepth",
]
DESIGN_DOC_MARKERS = {
    DESIGN_DIR / "architecture.md": [
        "Lexer::lex(Token&)",
        "Lazy TokenStream",
        "TokenCursor",
        "zc::none",
    ],
    DESIGN_DIR / "compiler-contracts.md": [
        "Lexer::lex(Token&)",
        "lazy retained `TokenStream`",
        "TokenCursor",
        "Parser::parse()` returns `zc::none`",
    ],
}
DESIGN_DOC_BANNED_TERMS = [
    "Own<TokenStream>",
    "Token[] with SourceLoc",
    "Immutable post-lex",
    "pre-lexing the whole file",
    "lexAll",
]
EXPECTED_DYNAMIC_G4_RULES = {
    "IDENTIFIER",
    "BIGINT_LITERAL",
    "DECIMAL_LITERAL",
    "BINARY_LITERAL",
    "OCTAL_LITERAL",
    "HEX_LITERAL",
    "DOUBLE_STRING_LITERAL",
    "CHAR_LITERAL",
    "NO_SUBSTITUTION_TEMPLATE_LITERAL",
    "TEMPLATE_HEAD",
    "TEMPLATE_MIDDLE",
    "TEMPLATE_TAIL",
}
EXPECTED_DYNAMIC_LEXER_KIND_MARKERS = {
    "Identifier": ["return ast::SyntaxKind::Identifier;"],
    "StringLiteral": ["formToken(ast::SyntaxKind::StringLiteral"],
    "IntegerLiteral": ["ast::SyntaxKind::IntegerLiteral"],
    "BigIntLiteralToken": ["ast::SyntaxKind::BigIntLiteralToken"],
    "FloatLiteral": ["ast::SyntaxKind::FloatLiteral"],
    "CharacterLiteral": ["ast::SyntaxKind::CharacterLiteral"],
    "NoSubstitutionTemplateLiteral": ["ast::SyntaxKind::NoSubstitutionTemplateLiteral"],
    "TemplateHead": ["ast::SyntaxKind::TemplateHead"],
    "TemplateMiddle": ["ast::SyntaxKind::TemplateMiddle"],
    "TemplateTail": ["ast::SyntaxKind::TemplateTail"],
    "Unknown": ["formToken(ast::SyntaxKind::Unknown"],
    "EndOfFile": ["formToken(ast::SyntaxKind::EndOfFile"],
}
LEXICAL_GRAMMAR_EXCEPTIONS = {
    Path("identifiers/reserved-words"),
}


errors: list[str] = []


def rel(path: Path) -> str:
    return str(path.relative_to(ROOT))


def fail(message: str) -> None:
    errors.append(message)


def range_count(text: str, name: str) -> int:
    match = re.search(rf"static constexpr UnicodeRange {name}\[\] = \{{(.*?)\n\}};", text, re.S)
    if match is None:
        fail(f"{rel(UNICODE_CC)} is missing {name}")
        return 0
    return len(re.findall(r"\{0x[0-9A-Fa-f]+, 0x[0-9A-Fa-f]+\}", match.group(1)))


def require_contains(path: Path, text: str, needle: str) -> None:
    if needle not in text:
        fail(f"{rel(path)} is missing required lexer architecture marker: {needle}")


def decode_cpp_string_literal(text: str) -> str:
    result: list[str] = []
    index = 0
    while index < len(text):
        if text[index] != "\\":
            result.append(text[index])
            index += 1
            continue

        index += 1
        if index >= len(text):
            result.append("\\")
            break

        escaped = text[index]
        index += 1
        result.append(
            {
                "0": "\0",
                "b": "\b",
                "f": "\f",
                "n": "\n",
                "r": "\r",
                "t": "\t",
                "v": "\v",
                "\\": "\\",
                '"': '"',
                "'": "'",
            }.get(escaped, escaped)
        )
    return "".join(result)


def static_token_spellings(text: str) -> dict[str, str]:
    spellings: dict[str, str] = {}
    for match in re.finditer(
        r"case ast::SyntaxKind::([A-Za-z][A-Za-z0-9_]*):\s*"
        r"return\s+((?:\"(?:\\.|[^\"])*\"\s*)+)_zc;",
        text,
        re.S,
    ):
        kind = match.group(1)
        spelling_parts = re.findall(r'"((?:\\.|[^"])*)"', match.group(2))
        spellings[kind] = "".join(decode_cpp_string_literal(part) for part in spelling_parts)
    return spellings


def inventory_test_token_kinds(text: str) -> set[str]:
    return {
        match.group(1)
        for match in re.finditer(r"\bast::SyntaxKind::([A-Za-z][A-Za-z0-9_]*)\b", text)
    }


def path_stems(root: Path, suffix: str) -> set[Path]:
    return {path.relative_to(root).with_suffix("") for path in root.rglob(f"*{suffix}")}


def parser_source_paths() -> list[Path]:
    return sorted(path for glob in ("*.cc", "*.h") for path in PARSER_DIR.glob(glob))


def lexical_spec_keywords(text: str) -> set[str]:
    section = text[text.index("## Keywords") : text.index("## Literals")]
    keywords: set[str] = set()
    for block in re.findall(r"```\n(.*?)```", section, re.S):
        keywords.update(re.findall(r"\b[a-z][a-z0-9_]*\b", block))
    return keywords


def lexical_spec_symbols(text: str) -> set[str]:
    section = text[text.index("## Punctuators and Operators") :]
    symbols: set[str] = set()
    for block in re.findall(r"```\n(.*?)```", section, re.S):
        for line in block.splitlines():
            stripped = line.strip()
            if not stripped:
                continue
            left_side = re.split(r"\s{2,}", stripped, maxsplit=1)[0]
            symbols.update(left_side.split())
    return symbols


def check_equal_set(label: str, expected: set[str], actual: set[str], actual_path: Path) -> None:
    missing = sorted(expected - actual)
    extra = sorted(actual - expected)
    if missing:
        fail(f"{rel(actual_path)} is missing {label}: {', '.join(missing)}")
    if extra:
        fail(f"{rel(actual_path)} contains unsupported {label}: {', '.join(extra)}")


def check_token_inventory_alignment() -> None:
    lexical_spec = LEXICAL_SPEC.read_text(encoding="utf-8")
    lexer_g4 = ZOM_LEXER_G4.read_text(encoding="utf-8")
    kinds_h = KINDS_H.read_text(encoding="utf-8")
    token_cc = TOKEN_CC.read_text(encoding="utf-8")
    utils_cc = UTILS_CC.read_text(encoding="utf-8")
    lexer_cc = (LEXER_DIR / "lexer.cc").read_text(encoding="utf-8")
    inventory_test = LEXER_INVENTORY_TEST.read_text(encoding="utf-8")

    spec_keywords = lexical_spec_keywords(lexical_spec)
    spec_symbols = lexical_spec_symbols(lexical_spec)

    kind_keywords = {
        match.group(1).strip()
        for match in re.finditer(
            r"\b[A-Za-z][A-Za-z0-9_]*Keyword,\s*//\s*([a-z][a-z0-9_]*)",
            kinds_h,
        )
    }
    utils_keywords = {
        match.group(1)
        for match in re.finditer(
            r'if \(text == "([a-z][a-z0-9_]*)"_zcb\) return '
            r"ast::SyntaxKind::[A-Za-z][A-Za-z0-9_]*Keyword;",
            utils_cc,
        )
    }
    g4_keywords = {
        match.group(2)
        for match in re.finditer(
            r"^([A-Z][A-Z0-9_]*)\s*:\s*'([a-z][a-z0-9_]*)'\s*;",
            lexer_g4,
            re.M,
        )
    }

    static_spellings = static_token_spellings(token_cc)
    static_keywords = {
        spelling for kind, spelling in static_spellings.items() if kind.endswith("Keyword")
    }
    static_symbols = {
        spelling for kind, spelling in static_spellings.items() if not kind.endswith("Keyword")
    }
    g4_symbols = {
        match.group(1)
        for match in re.finditer(
            r"^[A-Z][A-Z0-9_]*\s*:\s*'([^a-zA-Z'\\][^']*)'\s*;",
            lexer_g4,
            re.M,
        )
    }

    check_equal_set("hard keywords", spec_keywords, kind_keywords, KINDS_H)
    check_equal_set("hard keywords", spec_keywords, utils_keywords, UTILS_CC)
    check_equal_set("hard keywords", spec_keywords, g4_keywords, ZOM_LEXER_G4)
    check_equal_set("hard keywords", spec_keywords, static_keywords, TOKEN_CC)
    check_equal_set("symbol tokens", spec_symbols, g4_symbols, ZOM_LEXER_G4)
    check_equal_set("symbol tokens", spec_symbols, static_symbols, TOKEN_CC)

    round_trip_kinds = inventory_test_token_kinds(inventory_test)
    check_equal_set(
        "static-token round-trip test kinds",
        set(static_spellings),
        round_trip_kinds,
        LEXER_INVENTORY_TEST,
    )

    form_token_kinds = set(
        re.findall(r"formToken\(ast::SyntaxKind::([A-Za-z][A-Za-z0-9_]*)", lexer_cc)
    )
    get_keyword_kinds = set(
        re.findall(r"return ast::SyntaxKind::([A-Za-z][A-Za-z0-9_]*);", utils_cc)
    )
    produced_kinds = form_token_kinds | get_keyword_kinds
    static_symbol_kinds = {
        kind for kind in static_spellings if not kind.endswith("Keyword") and kind != "EndOfFile"
    }
    non_produced = sorted(static_symbol_kinds - produced_kinds)
    if non_produced:
        fail(
            f"{rel(TOKEN_CC)} defines static text for token kinds the lexer cannot emit: "
            f"{', '.join(non_produced)}"
        )

    g4_rules = set(re.findall(r"^([A-Z][A-Z0-9_]*)\s*:", lexer_g4, re.M))
    missing_dynamic_rules = sorted(EXPECTED_DYNAMIC_G4_RULES - g4_rules)
    if missing_dynamic_rules:
        fail(
            f"{rel(ZOM_LEXER_G4)} is missing dynamic token rules: "
            f"{', '.join(missing_dynamic_rules)}"
        )

    dynamic_sources = "\n".join([lexer_cc, utils_cc])
    for kind, markers in EXPECTED_DYNAMIC_LEXER_KIND_MARKERS.items():
        if not any(marker in dynamic_sources for marker in markers):
            fail(f"{rel(LEXER_DIR / 'lexer.cc')} cannot emit dynamic token kind: {kind}")


def check_lexical_conformance_metadata() -> None:
    lexical_corpus = CONFORMANCE_CORPUS / "02-lexical"
    lexical_grammar = CONFORMANCE_GRAMMAR / "02-lexical"
    lexical_ast = CONFORMANCE_AST / "02-lexical"

    corpus = path_stems(lexical_corpus, ".zom")
    grammar = path_stems(lexical_grammar, ".yml")
    ast = path_stems(lexical_ast, ".check")

    missing_ast = sorted(corpus - ast)
    if missing_ast:
        fail(
            f"{rel(lexical_ast)} is missing AST expectations for lexical corpus files: "
            f"{', '.join(str(path) for path in missing_ast)}"
        )

    missing_grammar = sorted((corpus - LEXICAL_GRAMMAR_EXCEPTIONS) - grammar)
    if missing_grammar:
        fail(
            f"{rel(lexical_grammar)} is missing grammar expectations for lexical corpus files: "
            f"{', '.join(str(path) for path in missing_grammar)}"
        )

    orphan_grammar = sorted(grammar - corpus)
    if orphan_grammar:
        fail(
            f"{rel(lexical_grammar)} contains orphan grammar expectations: "
            f"{', '.join(str(path) for path in orphan_grammar)}"
        )


def check_unicode_data() -> None:
    header = UNICODE_H.read_text(encoding="utf-8")
    implementation = UNICODE_CC.read_text(encoding="utf-8")
    generator = GENERATOR.read_text(encoding="utf-8")

    require_contains(UNICODE_H, header, f'kUnicodeIdentifierDataVersion[] = "{EXPECTED_UCD_VERSION}"')
    require_contains(UNICODE_H, header, EXPECTED_UCD_SOURCE)
    require_contains(UNICODE_CC, implementation, "Generated by scripts/codegen/gen-unicode-data.py")
    require_contains(UNICODE_CC, implementation, f"UCD version: {EXPECTED_UCD_VERSION}")
    require_contains(UNICODE_CC, implementation, EXPECTED_UCD_SOURCE)
    require_contains(GENERATOR, generator, f'DEFAULT_UCD_VERSION = "{EXPECTED_UCD_VERSION}"')
    require_contains(GENERATOR, generator, "DerivedCoreProperties.txt")

    start_count = range_count(implementation, "ID_START_RANGES_DATA")
    part_count = range_count(implementation, "ID_PART_RANGES_DATA")
    if start_count != EXPECTED_START_RANGES:
        fail(f"{rel(UNICODE_CC)} has {start_count} ID start ranges, expected {EXPECTED_START_RANGES}")
    if part_count != EXPECTED_PART_RANGES:
        fail(f"{rel(UNICODE_CC)} has {part_count} ID part ranges, expected {EXPECTED_PART_RANGES}")


def check_public_lexer_contract() -> None:
    public_header = (LEXER_DIR / "lexer.h").read_text(encoding="utf-8")
    for banned in PUBLIC_LEXER_API_BANNED_TERMS:
        if banned in public_header:
            fail(f"{rel(LEXER_DIR / 'lexer.h')} exposes banned lexer API: {banned}")

    for path in parser_source_paths():
        text = path.read_text(encoding="utf-8")
        for banned in PARSER_BANNED_LEXER_API_TERMS:
            if banned in text:
                fail(f"{rel(path)} depends on banned lexer API: {banned}")
        for term in PARSER_RAW_SOURCE_ACCESS_TERMS:
            if term in text:
                fail(f"{rel(path)} directly accesses lexer/source buffer state: {term}")


def check_template_mode_contract() -> None:
    implementation = (LEXER_DIR / "lexer.cc").read_text(encoding="utf-8")
    literal_tests = (LEXER_TEST_DIR / "lexer-literal-test.cc").read_text(encoding="utf-8")

    for marker in TEMPLATE_MODE_IMPLEMENTATION_MARKERS:
        require_contains(LEXER_DIR / "lexer.cc", implementation, marker)
    for marker in TEMPLATE_MODE_TEST_MARKERS:
        require_contains(LEXER_TEST_DIR / "lexer-literal-test.cc", literal_tests, marker)


def check_design_stream_contract() -> None:
    for path, markers in DESIGN_DOC_MARKERS.items():
        if not path.exists():
            fail(f"{rel(path)} does not exist")
            continue

        text = path.read_text(encoding="utf-8")
        for marker in markers:
            require_contains(path, text, marker)
        for term in DESIGN_DOC_BANNED_TERMS:
            if term in text:
                fail(f"{rel(path)} contains obsolete lexer stream contract term: {term}")


def token_layout_violations(token_header: str, token_source: str, cursor_source: str) -> list[str]:
    violations = []
    if "static_assert(sizeof(Token) <= 40);" not in token_header:
        violations.append("Token must retain its compile-time size bound")
    if "Token::Impl" in token_source or "zc::Own<Impl>" in token_header:
        violations.append("Token must store its value inline")
    if "tokens.add(zc::mv(token));" not in cursor_source:
        violations.append("TokenStream must move the completed token into its buffer")
    return violations


def read_stream_sources() -> dict[Path, str]:
    paths = {path for path in LEXER_DIR.rglob("*") if path.is_file() or path.is_symlink()}
    paths.update(path for path in (CURSOR_H, CURSOR_CC) if path.is_file())
    # Unknown files fail the inventory even when they are not text.
    return {
        path: path.read_text(encoding="utf-8") if path in STREAM_FILES else ""
        for path in sorted(paths)
    }


def cpp_code(text: str) -> str:
    # Comments and literals cannot satisfy the direct stream contract.
    return re.sub(
        r'''//[^\n]*|/\*.*?\*/|'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"''',
        " ", text, flags=re.S,
    )


def stream_violations(sources: dict[Path, str]) -> list[str]:
    violations = [
        f"Missing stream source: {rel(path)}" for path in sorted(STREAM_FILES - sources.keys())
    ]
    for path in sorted(sources.keys() - STREAM_FILES):
        violations.append(f"Unregistered lexer file: {rel(path)}")
    if violations:
        return violations

    code = {
        path: text if path.name == "CMakeLists.txt" else cpp_code(text)
        for path, text in sources.items()
    }
    for path, text in code.items():
        if re.search(r"\bContextualLexer\b|contextual-lexer", text) or re.search(
            r'^\s*#\s*include\s*["<][^">]*contextual-lexer', sources[path], re.M
        ):
            violations.append(f"{rel(path)} references ContextualLexer")
        # The manager is borrowed, never owned, constructed or aliased.
        borrowed = re.sub(r"\bclass\s+SourceManager\s*;", "", text)
        if re.search(r"\bSourceManager\b(?!\s*(?:const\s*)?&(?!&))", borrowed):
            violations.append(f"{rel(path)} must only borrow SourceManager")
        if re.search(
            r"\b(?:re[Ss]can|re[Ll]ex)\w*|\b(?:class|struct)\s+\w+(?:Lexer|Scanner)\b", text
        ):
            violations.append(f"{rel(path)} declares a secondary scanner")
        if path not in LEXER_FILES:
            continue
        # Only the Lexer declaration, special members and qualified method
        # definitions may name Lexer. A wrapper must not create another instance.
        uses = re.sub(
            r"\bclass\s+Lexer\s*\{|\bZC_DISALLOW_COPY_AND_MOVE\s*\(\s*Lexer\s*\)"
            r"|~Lexer\s*\(\s*\)|\bLexer\s*\(\s*const\s+source::SourceManager\s*&"
            r"|\bLexer\s*::", "", text,
        )
        if re.search(r"\bLexer\b", uses):
            violations.append(f"{rel(path)} introduces a secondary Lexer")
        # Exempt each sanctioned declaration or call once. A second call, even
        # with the same spelling, would be a second pass over the source.
        if path == LEXER_DIR / "lexer.h":
            text = re.sub(r"\bvoid\s+lex\s*\(\s*Token\s*&", "", text, count=1)
        if path == LEXER_DIR / "lexer.cc":
            for pattern in (
                r"\bsourceMgr\s*\.\s*getEntireTextForBuffer\s*\(\s*bufferId\s*\)",
                r"\bvoid\s+lex\s*\(\s*\)\s*;",
                r"\bvoid\s+Lexer::Impl::lex\s*\(\s*\)",
                r"\bvoid\s+Lexer::lex\s*\(\s*Token\s*&",
                r"\bimpl\s*->\s*lex\s*\(\s*\)",
            ):
                text = re.sub(pattern, "", text, count=1)
        if re.search(r"\bgetEntireTextForBuffer\b", text):
            violations.append(f"{rel(path)} reads a secondary source buffer")
        if re.search(r"\blex\b", text):
            violations.append(f"{rel(path)} must only dispatch lex through Lexer::Impl")

    return violations + token_stream_violations(code[CURSOR_H], code[CURSOR_CC])


def token_stream_violations(header: str, source: str) -> list[str]:
    violations = []
    if not re.search(
        r"\bclass\s+TokenStream\s*\{[^}]*\bzc::Own\s*<\s*lexer::Lexer\s*>\s+lexer\s*;",
        header,
    ):
        violations.append(f"{rel(CURSOR_H)} TokenStream must own zc::Own<lexer::Lexer>")
    if not re.search(
        r"\bTokenStream::TokenStream\s*\([^;{}]*\)\s*:\s*lexer\s*\(\s*"
        r"zc::heap\s*<\s*lexer::Lexer\s*>\s*\(", source,
    ):
        violations.append(f"{rel(CURSOR_CC)} TokenStream must construct lexer::Lexer directly")
    if not re.search(
        r"\bTokenStream::lexNext\s*\(\s*\)\s*const\s*\{\s*(?:ZC_IREQUIRE\([^;]*;\s*)?"
        r"lexer::Token\s+token\s*;\s*lexer\s*->\s*lex\s*\(\s*token\s*\)\s*;\s*"
        r"reachedEof\s*=\s*token\.is\([^;]*;\s*tokens\.add\(zc::mv\(token\)\);\s*\}", source,
    ) or len(re.findall(r"\blex\b", source)) != 1:
        violations.append(f"{rel(CURSOR_CC)} TokenStream::lexNext must call lexer->lex(token) directly")
    return violations


def run_self_test(sources: dict[Path, str]) -> int:
    header = sources[LEXER_DIR / "token.h"]
    implementation = sources[TOKEN_CC]
    cursor = sources[CURSOR_CC]
    fixtures = (
        (header.replace("static_assert(sizeof(Token) <= 40);", "", 1), implementation, cursor),
        (header, implementation + "\nstruct Token::Impl {};\n", cursor),
        (header, implementation, cursor.replace("tokens.add(zc::mv(token));", "tokens.add(token);", 1)),
    )
    if token_layout_violations(header, implementation, cursor) or any(
        len(token_layout_violations(*fixture)) != 1 for fixture in fixtures
    ):
        print("Lexer token layout self-test failed.", file=sys.stderr)
        return 1
    print("Lexer token layout self-test passed (3 mutations).")
    mutations = (
        (LEXER_DIR / "contextual-lexer.h", "", "", "Unregistered lexer file"),
        (LEXER_DIR / "lexer.h", "", "class ContextualLexer {};", "references ContextualLexer"),
        (LEXER_DIR / "lexer.cc", "", "source::SourceManager scratch;", "only borrow SourceManager"),
        (TOKEN_CC, "", "auto mgr = zc::heap<source::SourceManager>();", "only borrow SourceManager"),
        (LEXER_DIR / "bigint.h", "", "struct Wrapper { Lexer nested; };", "secondary Lexer"),
        (LEXER_DIR / "lexer.cc", "", "nested.lex(token);", "dispatch lex"),
        (LEXER_DIR / "lexer.cc", "", "lex(token);", "dispatch lex"),
        (LEXER_DIR / "lexer.cc", "", "sourceMgr.getEntireTextForBuffer(bufferId);", "secondary source"),
        (CURSOR_H, "lexer::Lexer", "lexer::ContextualLexer", "must own"),
        (CURSOR_CC, "lexer::Lexer", "lexer::Wrapper", "must construct"),
        (CURSOR_CC, "lexer->lex(token);", "wrap(token); // lexer->lex(token);", "must call"),
        (CURSOR_CC, "lexer->lex(token);", "if (!prefix) lexer->lex(token);", "must call"),
    )
    for path, old, new, expected in mutations:
        text = sources.get(path, "")
        changed = text.replace(old, new, 1) if old else text + "\n" + new
        failures = stream_violations({**sources, path: changed})
        if not any(expected in message for message in failures):
            print(f"Missed stream mutation in {rel(path)}: {expected}", file=sys.stderr)
            return 1
    print(f"Single lexer and TokenStream self-test passed ({len(mutations)} mutations).")
    return 0


def main() -> int:
    if sys.argv[1:] not in ([], ["--check"], ["--self-test"]):
        print("usage: check-lexer-architecture.py [--check | --self-test]", file=sys.stderr)
        return 2
    sources = read_stream_sources()
    violations = stream_violations(sources)
    if violations:
        print("Lexer architecture check failed.", *violations, sep="\n  - ", file=sys.stderr)
        return 1
    if sys.argv[1:] == ["--self-test"]:
        return run_self_test(sources)
    errors.extend(token_layout_violations(
        sources[LEXER_DIR / "token.h"], sources[TOKEN_CC], sources[CURSOR_CC]
    ))
    check_token_inventory_alignment()
    check_lexical_conformance_metadata()
    check_unicode_data()
    check_public_lexer_contract()
    check_template_mode_contract()
    check_design_stream_contract()

    if errors:
        print("Lexer architecture check failed.", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        return 1

    print(
        "Lexer architecture check passed "
        f"(UCD {EXPECTED_UCD_VERSION}, {EXPECTED_START_RANGES} ID start ranges, "
        f"{EXPECTED_PART_RANGES} ID part ranges)."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
