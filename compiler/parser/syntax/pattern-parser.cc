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

// Pattern parsing implementation.

#include "compiler/parser/parser-impl.h"

namespace zomlang {
namespace compiler {
namespace parser {

bool Parser::Impl::followsFieldTypeColonWithoutSemicolon(size_t index) const {
  const ast::SyntaxKind kind = kindAt(index);
  return kind == ast::SyntaxKind::LeftParen || kind == ast::SyntaxKind::LeftBracket ||
         kind == ast::SyntaxKind::LeftBrace || kind == ast::SyntaxKind::ColonColon ||
         kind == ast::SyntaxKind::LessThan || kind == ast::SyntaxKind::LessThanLessThan ||
         isPrimitiveTypeKeyword(kind);
}

bool Parser::Impl::continuesDynType(size_t interfaceIndex) const {
  const size_t count = context.bufferedTokenLimit();
  size_t cursor = findTypePathEnd(interfaceIndex, count);
  // A generic principal can have a separate associated binding list.
  if (cursor < count && kindAt(cursor) == ast::SyntaxKind::LessThan) {
    TokenCursor angleCursor = tokenCursorAt(cursor);
    if (!consumeBalancedAngleList(angleCursor, count)) { return false; }
    const bool bindings = isDynAssocBindingArgList(cursor, angleCursor.position() - 1);
    cursor = angleCursor.position();
    if (!bindings && cursor < count && kindAt(cursor) == ast::SyntaxKind::LessThan) {
      if (!consumeBalancedAngleList(angleCursor, count) ||
          !isDynAssocBindingArgList(cursor, angleCursor.position() - 1)) {
        return false;
      }
      cursor = angleCursor.position();
    }
  }
  // Skip the same qualified marker paths as the type parser.
  while (cursor < count && kindAt(cursor) == ast::SyntaxKind::Plus) {
    ++cursor;
    if (cursor < count && kindAt(cursor) == ast::SyntaxKind::ColonColon) ++cursor;
    cursor = findAttributePathEnd(cursor, count);
  }
  if (cursor >= count) { return false; }
  switch (kindAt(cursor)) {
    case ast::SyntaxKind::Semicolon:
    case ast::SyntaxKind::Equals:
    case ast::SyntaxKind::Comma:
    case ast::SyntaxKind::RightParen:
    case ast::SyntaxKind::RightBracket:
    case ast::SyntaxKind::GreaterThan:
    case ast::SyntaxKind::Bar:
      return true;
    // RightBrace is deliberately excluded: a label or expression statement
    // missing its semicolon ends right before the closing brace (`a: dyn b }`),
    // so a brace alone must not be read as the end of a dyn type annotation.
    default:
      return false;
  }
}

void Parser::Impl::diagnoseTokenPatterns() {
  int32_t braceDepth = 0;
  bool sawTopLevelBlock = false;
  bool waitingForInterfaceBody = false;
  int32_t interfaceBodyDepth = -1;
  int32_t typeLiteralBraceDepth = -1;
  int32_t bindingPatternBraceDepth = -1;
  int32_t matchArmPatternBraceDepth = -1;
  // Tracks unmatched ternary '?' tokens so the object-literal property-name
  // check does not fire on the 'then' branch of a ternary (e.g. `? 1 : 0`).
  // '?' in type position (after ':', '->', '<', ',') is not counted.
  int32_t ternaryDepth = 0;
  // RFC 0002: Forward state tracking for match arm pattern detection.
  // whenPatternDepth tracks nesting depth from the 'when' keyword (parens,
  // brackets, braces, angles). When it returns to 0 and we see '=>', we
  // know we've reached the match arm arrow. Replaces consumeBalancedUntil.
  int32_t whenPatternDepth = -1;

  // RFC 0002: Forward state tracking replaces backward scans for interface
  // element head and method initializer detection.
  bool lastNonModifierWasBoundary = false;
  bool sawFnSinceLastInterfaceBoundary = false;

  const size_t count = context.bufferedTokenLimit();
  for (size_t i = 0; i < count; ++i) {
    const lexer::Token& current = tokenAt(i);
    const ast::SyntaxKind kind = current.getKind();
    const ast::SyntaxKind next = i + 1 < count ? kindAt(i + 1) : ast::SyntaxKind::EndOfFile;

    // Track ternary '?' tokens to suppress the object-literal property-name
    // false positive on the 'then' branch (e.g. `? 1 : 0`). '?' in type
    // position (after ':', '->', '<', ',') is not a ternary operator.
    if (kind == ast::SyntaxKind::Question) {
      const ast::SyntaxKind prev = i > 0 ? kindAt(i - 1) : ast::SyntaxKind::EndOfFile;
      if (prev != ast::SyntaxKind::Colon && prev != ast::SyntaxKind::Arrow &&
          prev != ast::SyntaxKind::LessThan && prev != ast::SyntaxKind::Comma) {
        ++ternaryDepth;
      }
    } else if (kind == ast::SyntaxKind::Colon && ternaryDepth > 0) {
      --ternaryDepth;
    } else if (kind == ast::SyntaxKind::Semicolon || kind == ast::SyntaxKind::RightBrace) {
      ternaryDepth = 0;
    }

    const bool insideInterfaceBody = interfaceBodyDepth >= 0 && braceDepth >= interfaceBodyDepth;
    const bool insideInterfaceTopLevel =
        interfaceBodyDepth >= 0 && braceDepth == interfaceBodyDepth;

    // RFC 0002: Forward state tracking for interface element head detection.
    // atInterfaceElementHead is true when the current token follows a '{' or ';'
    // with only interface modifiers in between - computed without backward scanning.
    const bool atInterfaceElementHead =
        insideInterfaceTopLevel && lastNonModifierWasBoundary && !isInterfaceModifier(kind) &&
        kind != ast::SyntaxKind::LeftBrace && kind != ast::SyntaxKind::Semicolon;

    // Update element-head boundary state for the next iteration.
    if (isInterfaceModifier(kind)) {
      // Interface modifiers are transparent to element-head boundaries.
    } else if (kind == ast::SyntaxKind::LeftBrace || kind == ast::SyntaxKind::Semicolon) {
      lastNonModifierWasBoundary = true;
    } else {
      lastNonModifierWasBoundary = false;
    }

    // RFC 0002: Forward state tracking for interface method initializer detection.
    // sawFnSinceLastInterfaceBoundary is true when 'fn' appeared since the last
    // '{', ';', or '}' - replaces backward scan in isInterfaceMethodInitializer.
    if (kind == ast::SyntaxKind::LeftBrace || kind == ast::SyntaxKind::Semicolon ||
        kind == ast::SyntaxKind::RightBrace) {
      sawFnSinceLastInterfaceBoundary = false;
    }
    if (insideInterfaceTopLevel && kind == ast::SyntaxKind::FnKeyword) {
      sawFnSinceLastInterfaceBoundary = true;
    }

    if (isNamedDeclarationModifier(kind) &&
        (i == 0 || !isNamedDeclarationModifier(kindAt(i - 1)))) {
      size_t head = i + 1;
      while (head < count && isNamedDeclarationModifier(kindAt(head))) { ++head; }
      if (head < count && isDeclarationHead(kindAt(head))) {
        diagnoseDeclarationModifierGroup(i, head);
      }
    }

    if (isUnsupportedStatementKeyword(kind)) { emitUnexpected(current); }

    if (kind == ast::SyntaxKind::InterfaceKeyword) { waitingForInterfaceBody = true; }

    if (kind == ast::SyntaxKind::ExportKeyword && next == ast::SyntaxKind::DefaultKeyword) {
      diagnosticEngine.report<diagnostics::DiagID::DeclarationExpected>(current.getLocation());
    }

    if (kind == ast::SyntaxKind::LetKeyword && next == ast::SyntaxKind::Equals) {
      diagnosticEngine.report<diagnostics::DiagID::VariableDeclarationExpected>(
          tokenAt(i + 1).getLocation());
    }

    if (kind == ast::SyntaxKind::AsKeyword && current.hasPrecedingLineBreak()) {
      diagnosticEngine.report<diagnostics::DiagID::MissingSemicolon>(current.getLocation(),
                                                                     tokenLabel(current));
    }

    if (kind == ast::SyntaxKind::SuperKeyword && next != ast::SyntaxKind::Period &&
        next != ast::SyntaxKind::LeftParen && next != ast::SyntaxKind::LeftBracket) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(current.getLocation());
    }

    if (kind == ast::SyntaxKind::Comma && next == ast::SyntaxKind::Comma) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(i + 1).getLocation());
    }

    if (kind == ast::SyntaxKind::Question && next == ast::SyntaxKind::Colon) {
      diagnosticEngine.report<diagnostics::DiagID::ExpressionExpected>(
          tokenAt(i + 1).getLocation());
    }

    if (kind == ast::SyntaxKind::Bar && next == ast::SyntaxKind::Semicolon) {
      diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(tokenAt(i + 1).getLocation());
    }

    if (isTemplateLiteralToken(kind) && i > 0 && canPrecedeTaggedTemplate(kindAt(i - 1))) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(current.getLocation());
    }

    if (kind == ast::SyntaxKind::WhenKeyword && matchArmPatternBraceDepth < 0) {
      // RFC 0002: Assume 'when' starts a match arm pattern (confirmed by '=>'
      // at whenPatternDepth == 0 below). This replaces the consumeBalancedUntil
      // forward scan that previously searched for '=>' at depth 0.
      matchArmPatternBraceDepth = braceDepth;
      whenPatternDepth = 0;
    }
    // Update when-pattern nesting depth (tracks parens/brackets/braces/angles
    // from the 'when' keyword to distinguish match-arm '=>' from nested '=>').
    if (whenPatternDepth >= 0) {
      if (kind == ast::SyntaxKind::LeftParen || kind == ast::SyntaxKind::LeftBracket ||
          kind == ast::SyntaxKind::LeftBrace || kind == ast::SyntaxKind::LessThan) {
        whenPatternDepth++;
      } else if (kind == ast::SyntaxKind::RightParen || kind == ast::SyntaxKind::RightBracket ||
                 kind == ast::SyntaxKind::RightBrace || kind == ast::SyntaxKind::GreaterThan) {
        whenPatternDepth--;
      }
    }
    bool insideMatchArmPattern = matchArmPatternBraceDepth >= 0;
    if (kind == ast::SyntaxKind::EqualsGreaterThan && matchArmPatternBraceDepth >= 0 &&
        whenPatternDepth == 0) {
      matchArmPatternBraceDepth = -1;
      whenPatternDepth = -1;
    }

    if (kind == ast::SyntaxKind::QuestionDot) {
      if (next == ast::SyntaxKind::Semicolon || next == ast::SyntaxKind::RightBracket ||
          next == ast::SyntaxKind::EndOfFile) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(current.getLocation(),
                                                                    "member"_zc);
      }
      if (next == ast::SyntaxKind::LeftBracket && i + 2 < count &&
          kindAt(i + 2) == ast::SyntaxKind::RightBracket) {
        diagnosticEngine.report<diagnostics::DiagID::ExpressionExpected>(
            tokenAt(i + 2).getLocation());
      }
    }

    if (kind == ast::SyntaxKind::NewKeyword) {
      for (size_t j = i + 1; j < count; ++j) {
        const ast::SyntaxKind nested = kindAt(j);
        if (nested == ast::SyntaxKind::Semicolon || nested == ast::SyntaxKind::RightBrace) {
          break;
        }
        if (nested == ast::SyntaxKind::QuestionDot) {
          diagnosticEngine.report<diagnostics::DiagID::InvalidOptionalChainFromNewExpression>(
              tokenAt(j).getLocation());
          break;
        }
      }
    }

    if (kind == ast::SyntaxKind::OfKeyword) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(current.getLocation());
    }

    if (braceDepth > 0 && kind == ast::SyntaxKind::ModuleKeyword) {
      diagnosticEngine.report<diagnostics::DiagID::ModuleDeclarationMustBeFirst>(
          current.getLocation());
    }

    if (insideInterfaceBody) {
      if (kind == ast::SyntaxKind::StringLiteral || kind == ast::SyntaxKind::IntegerLiteral ||
          kind == ast::SyntaxKind::FloatLiteral || kind == ast::SyntaxKind::CharacterLiteral) {
        if (next == ast::SyntaxKind::Colon) {
          diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(current.getLocation());
        }
      }

      // A `[` preceded immediately by `#` is an outer attribute (`#[...]`),
      // not an array type; the parameter type annotation's `:` lives inside
      // it and must not trigger the array-element identifier heuristic.
      const bool outerAttributeBracket = i != 0 && kindAt(i - 1) == ast::SyntaxKind::Hash;
      if (kind == ast::SyntaxKind::LeftBracket && !outerAttributeBracket) {
        for (size_t j = i + 1; j < count; ++j) {
          const ast::SyntaxKind nested = kindAt(j);
          if (nested == ast::SyntaxKind::Colon) {
            diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(current.getLocation());
            break;
          }
          if (nested == ast::SyntaxKind::Semicolon || nested == ast::SyntaxKind::RightBrace) {
            break;
          }
        }
      }

      if (atInterfaceElementHead && kind == ast::SyntaxKind::Identifier &&
          next == ast::SyntaxKind::LeftParen) {
        diagnosticEngine.report<diagnostics::DiagID::PropertyOrSignatureExpected>(
            current.getLocation());
      }

      if (atInterfaceElementHead && kind == ast::SyntaxKind::ClassKeyword) {
        diagnosticEngine.report<diagnostics::DiagID::PropertyOrSignatureExpected>(
            current.getLocation());
      }

      if (insideInterfaceTopLevel && kind == ast::SyntaxKind::LetKeyword &&
          next == ast::SyntaxKind::Colon) {
        diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(
            tokenAt(i + 1).getLocation());
      }

      if (insideInterfaceTopLevel && kind == ast::SyntaxKind::FnKeyword) {
        for (size_t j = i + 1; j < count; ++j) {
          const ast::SyntaxKind nested = kindAt(j);
          if (nested == ast::SyntaxKind::LeftParen || nested == ast::SyntaxKind::Semicolon ||
              nested == ast::SyntaxKind::LeftBrace || nested == ast::SyntaxKind::RightBrace) {
            break;
          }
          if (nested == ast::SyntaxKind::Arrow) {
            diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(tokenAt(j).getLocation(),
                                                                        "("_zc);
            break;
          }
        }
      }

      if (insideInterfaceTopLevel && kind == ast::SyntaxKind::LetKeyword && i + 2 < count &&
          next == ast::SyntaxKind::Identifier && kindAt(i + 2) == ast::SyntaxKind::Arrow) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(tokenAt(i + 2).getLocation(),
                                                                    ":"_zc);
      }

      if (insideInterfaceTopLevel && kind == ast::SyntaxKind::Equals &&
          sawFnSinceLastInterfaceBoundary) {
        diagnosticEngine.report<diagnostics::DiagID::InterfaceMethodSignatureInitializerNotAllowed>(
            current.getLocation());
      }
    }

    if (braceDepth > 0 && ternaryDepth == 0 && isInvalidObjectLiteralPropertyName(kind) &&
        next == ast::SyntaxKind::Colon) {
      diagnosticEngine.report<diagnostics::DiagID::ExceptedIdentifier>(current.getLocation(),
                                                                       tokenLabel(current));
    }

    if (kind == ast::SyntaxKind::LeftBrace && braceDepth == 0) {
      sawTopLevelBlock = true;
      if (i > 0 && kindAt(i - 1) == ast::SyntaxKind::Colon) {
        typeLiteralBraceDepth = braceDepth + 1;
      }
      if (i > 0 && (kindAt(i - 1) == ast::SyntaxKind::LetKeyword ||
                    kindAt(i - 1) == ast::SyntaxKind::ConstKeyword)) {
        bindingPatternBraceDepth = braceDepth + 1;
      }
    }
    if (kind == ast::SyntaxKind::LeftBrace) {
      ++braceDepth;
      if (waitingForInterfaceBody) {
        interfaceBodyDepth = braceDepth;
        waitingForInterfaceBody = false;
      }
    }
    if (kind == ast::SyntaxKind::RightBrace) {
      if (braceDepth == 0) {
        diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
            current.getLocation());
      } else {
        const bool closesTypeLiteral = braceDepth == typeLiteralBraceDepth;
        const bool closesBindingPattern = braceDepth == bindingPatternBraceDepth;
        if (braceDepth == interfaceBodyDepth) { interfaceBodyDepth = -1; }
        if (closesTypeLiteral) { typeLiteralBraceDepth = -1; }
        if (closesBindingPattern) { bindingPatternBraceDepth = -1; }
        --braceDepth;
        if (sawTopLevelBlock && braceDepth == 0 && next == ast::SyntaxKind::Equals &&
            !closesTypeLiteral && !closesBindingPattern) {
          diagnosticEngine.report<diagnostics::DiagID::DeclarationOrStatementExpectedAfterBlock>(
              tokenAt(i + 1).getLocation());
        }
      }
    }

    // `ident : statement statement` with no separating semicolon. This must not
    // fire for a dyn type annotation (`let x: dyn I;`): `dyn` is a contextual
    // type keyword spelled as a plain Identifier, so a dyn type has the same
    // raw token shape as the missing-semicolon pattern. Text matching "dyn"
    // alone is insufficient because `dyn` is also a legal value identifier and
    // COLON starts an expression in ternary/object/struct/label positions, so
    // additionally require the dyn interface name to be followed by a type
    // continuation or terminator, never by another Identifier or COLON (which
    // would make it the `a: dyn b:` missing-separator statement shape).
    if (!insideMatchArmPattern && braceDepth > 0 && kind == ast::SyntaxKind::Identifier &&
        i + 3 < count && kindAt(i + 1) == ast::SyntaxKind::Colon &&
        kindAt(i + 2) != ast::SyntaxKind::Semicolon &&
        kindAt(i + 2) != ast::SyntaxKind::RightBrace && !isPrefixUnaryOperator(kindAt(i + 2)) &&
        !followsFieldTypeColonWithoutSemicolon(i + 2) &&
        !(isIdentifierText(i + 2, "dyn"_zc) && kindAt(i + 3) == ast::SyntaxKind::Identifier &&
          continuesDynType(i + 3)) &&
        kindAt(i + 3) == ast::SyntaxKind::Identifier) {
      diagnosticEngine.report<diagnostics::DiagID::MissingSemicolon>(tokenAt(i + 3).getLocation(),
                                                                     tokenLabel(tokenAt(i + 3)));
    }
  }

  if (braceDepth > 0 && count > 0) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(tokenAt(count - 1).getLocation(),
                                                                "}"_zc);
  }
  if (waitingForInterfaceBody && count > 0) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(tokenAt(count - 1).getLocation(),
                                                                "{"_zc);
  }
}

ast::NodeId Parser::Impl::parsePatternRange(ParserSyntaxFactory& builder, size_t start,
                                            size_t end) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Pattern, start);
  if (start >= end) { return ast::NodeId(); }

  // RFC 0002: Cursor-driven binding pattern detection.
  // Instead of scanning the entire range for '@' with consumeBalancedUntil,
  // find the identifier path end (boundary detection) and check if '@' follows.
  if (kindAt(start) == ast::SyntaxKind::Identifier) {
    const size_t pathEnd = findTypePathEnd(start, end);
    if (pathEnd > start && pathEnd < end && kindAt(pathEnd) == ast::SyntaxKind::At) {
      const size_t at = pathEnd;
      // Check for duplicate '@' in the sub-pattern range.
      bool hasDuplicateAt = false;
      if (at + 1 < end && kindAt(at + 1) == ast::SyntaxKind::Identifier) {
        const size_t subPathEnd = findTypePathEnd(at + 1, end);
        hasDuplicateAt =
            subPathEnd > at + 1 && subPathEnd < end && kindAt(subPathEnd) == ast::SyntaxKind::At;
      }
      if (at == start || hasDuplicateAt) {
        if (!shouldSuppressDiagnostic(at)) {
          diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
              tokenAt(at).getLocation());
        }
        return ast::NodeId();
      }
      if (tokenAt(start).getValue() == "_"_zc) {
        if (!shouldSuppressDiagnostic(start)) {
          diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
              tokenAt(start).getLocation());
        }
        return ast::NodeId();
      }
      return builder.makeBindingPattern(rangeFor(start, end), internIdent(builder, start), false,
                                        false, parsePatternRange(builder, at + 1, end));
    }
  }

  if (kindAt(start) == ast::SyntaxKind::IsKeyword) {
    if (start + 1 >= end) {
      if (!shouldSuppressDiagnostic(end)) {
        diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(end));
      }
      return ast::NodeId();
    }
    const ast::NodeId ty = parseTypeRange(builder, start + 1, end);
    if (!ty) {
      if (!shouldSuppressDiagnostic(start + 1)) {
        diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(start + 1));
      }
      return ast::NodeId();
    }
    return builder.makeIsPattern(rangeFor(start, end), ty);
  }

  if (rangeIsWrapped(start, end, ast::SyntaxKind::LeftParen, ast::SyntaxKind::RightParen)) {
    // RFC 0002: Cursor-driven tuple vs expression pattern disambiguation.
    // Use consumeCommaDelimitedItem (boundary detection) to find the first
    // element end, then check if a comma follows at depth 0.
    TokenCursor commaCursor = tokenCursorAt(start + 1);
    const size_t firstItemEnd = consumeCommaDelimitedItem(commaCursor, end - 1);
    (void)firstItemEnd;
    const bool hasComma =
        commaCursor.position() < end - 1 && commaCursor.peek() == ast::SyntaxKind::Comma;
    if (start + 1 < end - 1 && !hasComma && kindAt(start + 1) != ast::SyntaxKind::DotDotDot) {
      const ast::NodeId expr = parseExpressionRange(builder, start + 1, end - 1);
      if (expr) { return builder.makeExpressionPattern(rangeFor(start, end), expr); }
      return parsePatternRange(builder, start + 1, end - 1);
    }

    zc::Vector<ast::NodeId> pats;
    const size_t listEnd = end - 1;
    TokenCursor cursor = tokenCursorAt(start + 1);
    while (cursor.position() < listEnd) {
      const size_t itemStart = cursor.position();
      const size_t itemEnd = consumeCommaDelimitedItem(cursor, listEnd);
      if (itemStart < itemEnd) {
        if (kindAt(itemStart) == ast::SyntaxKind::DotDotDot) {
          if (cursor.position() < listEnd) {
            if (!shouldSuppressDiagnostic(itemStart)) {
              diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
                  tokenAt(itemStart).getLocation());
            }
            return ast::NodeId();
          }
          ast::IdentId binding;
          if (itemStart + 1 < itemEnd && kindAt(itemStart + 1) == ast::SyntaxKind::Identifier) {
            binding = internIdent(builder, itemStart + 1);
          }
          pats.add(builder.makeRestPattern(rangeFor(itemStart, itemEnd), binding));
        } else {
          addNodeIfPresent(pats, parsePatternRange(builder, itemStart, itemEnd));
        }
      }
      if (cursor.position() < listEnd && cursor.peek() == ast::SyntaxKind::Comma) {
        cursor.advance();
      }
    }
    return builder.makeTuplePattern(rangeFor(start, end), builder.makeList(pats.asPtr()));
  }

  if (rangeIsWrapped(start, end, ast::SyntaxKind::LeftBracket, ast::SyntaxKind::RightBracket)) {
    zc::Vector<ast::NodeId> pats;
    ast::NodeId rest;
    const size_t listEnd = end - 1;
    TokenCursor cursor = tokenCursorAt(start + 1);
    while (cursor.position() < listEnd) {
      const size_t itemStart = cursor.position();
      const size_t itemEnd = consumeCommaDelimitedItem(cursor, listEnd);
      if (itemStart < itemEnd) {
        if (kindAt(itemStart) == ast::SyntaxKind::DotDotDot) {
          if (cursor.position() < listEnd) {
            if (!shouldSuppressDiagnostic(itemStart)) {
              diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
                  tokenAt(itemStart).getLocation());
            }
            return ast::NodeId();
          }
          ast::IdentId binding;
          if (itemStart + 1 < itemEnd && kindAt(itemStart + 1) == ast::SyntaxKind::Identifier) {
            binding = internIdent(builder, itemStart + 1);
          }
          rest = builder.makeRestPattern(rangeFor(itemStart, itemEnd), binding);
        } else {
          addNodeIfPresent(pats, parsePatternRange(builder, itemStart, itemEnd));
        }
      }
      if (cursor.position() < listEnd && cursor.peek() == ast::SyntaxKind::Comma) {
        cursor.advance();
      }
    }
    return builder.makeArrayPattern(rangeFor(start, end), builder.makeList(pats.asPtr()), rest);
  }

  // Detect enum patterns (e.g., `Some(x)`, `Module::Ok(val)`) by forward-scanning
  // to find the identifier path end, then checking for a trailing `(...)`.
  if (kindAt(start) == ast::SyntaxKind::Identifier) {
    const size_t pathEnd = findTypePathEnd(start, end);
    const bool enumCallShape =
        pathEnd > start && pathEnd < end && kindAt(pathEnd) == ast::SyntaxKind::LeftParen &&
        rangeIsWrapped(pathEnd, end, ast::SyntaxKind::LeftParen, ast::SyntaxKind::RightParen);
    const bool enumUnitShape = pathEnd > start && pathEnd == end;
    // A9: an enum pattern names the variant with `::`, the separator the variant
    // construction form uses. The path scanner accepts both separators, so the
    // `.` spelling is rejected here with the correct form named, and the pattern
    // recovers as the variant name so the arm still carries a node. The scan is
    // scoped to the two enum shapes: a struct pattern's type path
    // (`Shape.Rect { ... }`) is a different construct with its own rule.
    if (enumCallShape || enumUnitShape) {
      for (size_t index = start + 1; index < pathEnd; ++index) {
        if (kindAt(index) != ast::SyntaxKind::Period) { continue; }
        if (!shouldSuppressDiagnostic(start)) {
          // The hint names the whole corrected path, not just its first token:
          // `Inner.Color.Red` must suggest `Inner::Color::Red`, so every
          // identifier before the variant joins with the separator the
          // construction form uses.
          zc::String qualifier = zc::str(tokenAt(start).getValue());
          for (size_t segment = start + 1; segment + 1 < pathEnd; ++segment) {
            if (kindAt(segment) != ast::SyntaxKind::Identifier) { continue; }
            qualifier = zc::str(qualifier, "::", tokenAt(segment).getValue());
          }
          diagnosticEngine.report<diagnostics::DiagID::EnumPatternRequiresColonColonForm>(
              tokenAt(start).getLocation(), zc::mv(qualifier), tokenAt(pathEnd - 1).getValue());
        }
        return builder.makeIdentifierPattern(rangeFor(start, end),
                                             internIdent(builder, pathEnd - 1), ast::NodeId());
      }
    }
    if (enumCallShape) {
      zc::Vector<ast::NodeId> args;
      const size_t listEnd = end - 1;
      TokenCursor cursor = tokenCursorAt(pathEnd + 1);
      while (cursor.position() < listEnd) {
        const size_t itemStart = cursor.position();
        const size_t itemEnd = consumeCommaDelimitedItem(cursor, listEnd);
        if (itemStart < itemEnd) {
          addNodeIfPresent(args, parsePatternRange(builder, itemStart, itemEnd));
        }
        if (cursor.position() < listEnd && cursor.peek() == ast::SyntaxKind::Comma) {
          cursor.advance();
        }
      }
      return builder.makeEnumPattern(rangeFor(start, end), makeModulePath(builder, start, pathEnd),
                                     builder.makeList(args.asPtr()));
    }
    // A unit enum pattern (e.g., `Color::Red`) has a qualified path that
    // extends to the end of the pattern range with no trailing `(...)`.
    // A bare identifier (e.g., `value` in `const value = 1`) is a simple
    // identifier pattern, not an enum pattern, so require at least one path
    // separator to distinguish the two.
    if (enumUnitShape) {
      bool hasSeparator = false;
      for (size_t i = start + 1; i < pathEnd; ++i) {
        if (isModulePathSeparatorAt(i, pathEnd)) {
          hasSeparator = true;
          break;
        }
      }
      if (hasSeparator) {
        return builder.makeEnumPattern(rangeFor(start, end),
                                       makeModulePath(builder, start, pathEnd),
                                       builder.makeList(zc::ArrayPtr<const ast::NodeId>()));
      }
    }
  }

  size_t structStart = start;
  ast::NodeId structTyPath;
  if (kindAt(start) == ast::SyntaxKind::Identifier) {
    // RFC 0002: Cursor-driven struct pattern detection.
    // Use findTypePathEnd (boundary detection) to find the identifier path
    // end, then check if '{' follows (analogous to enum pattern detection).
    const size_t pathEnd = findTypePathEnd(start, end);
    if (pathEnd > start && pathEnd < end && kindAt(pathEnd) == ast::SyntaxKind::LeftBrace &&
        rangeIsWrapped(pathEnd, end, ast::SyntaxKind::LeftBrace, ast::SyntaxKind::RightBrace)) {
      structTyPath = makeModulePath(builder, start, pathEnd);
      structStart = pathEnd;
    }
  }

  if (rangeIsWrapped(structStart, end, ast::SyntaxKind::LeftBrace, ast::SyntaxKind::RightBrace)) {
    zc::Vector<ast::NodeId> properties;
    ast::NodeId rest;
    const size_t listEnd = end - 1;
    TokenCursor cursor = tokenCursorAt(structStart + 1);
    while (cursor.position() < listEnd) {
      const size_t itemStart = cursor.position();
      const size_t itemEnd = consumeCommaDelimitedItem(cursor, listEnd);
      if (itemStart < itemEnd) {
        if (kindAt(itemStart) == ast::SyntaxKind::DotDotDot) {
          if (cursor.position() < listEnd) {
            if (!shouldSuppressDiagnostic(itemStart)) {
              diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
                  tokenAt(itemStart).getLocation());
            }
            return ast::NodeId();
          }
          ast::IdentId binding;
          if (itemStart + 1 < itemEnd && kindAt(itemStart + 1) == ast::SyntaxKind::Identifier) {
            binding = internIdent(builder, itemStart + 1);
          }
          rest = builder.makeRestPattern(rangeFor(itemStart, itemEnd), binding);
        } else {
          // RFC 0002: Cursor-driven struct pattern property ':' detection.
          // Use findTypePathEnd (boundary detection) to find the identifier
          // end, then check if ':' follows.
          const size_t nameEnd = kindAt(itemStart) == ast::SyntaxKind::Identifier
                                     ? findTypePathEnd(itemStart, itemEnd)
                                     : itemStart;
          const size_t colon = (nameEnd > itemStart && nameEnd < itemEnd &&
                                kindAt(nameEnd) == ast::SyntaxKind::Colon)
                                   ? nameEnd
                                   : itemEnd;
          if (kindAt(itemStart) != ast::SyntaxKind::Identifier) {
            if (!shouldSuppressDiagnostic(itemStart)) {
              diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(
                  diagnosticLoc(itemStart));
            }
            return ast::NodeId();
          }
          ast::NodeId pat;
          bool shortForm = false;
          if (colon < itemEnd) {
            pat = parsePatternRange(builder, colon + 1, itemEnd);
          } else {
            shortForm = true;
          }
          properties.add(builder.makePatternProperty(
              rangeFor(itemStart, itemEnd), internIdent(builder, itemStart), shortForm, pat));
        }
      }
      if (cursor.position() < listEnd && cursor.peek() == ast::SyntaxKind::Comma) {
        cursor.advance();
      }
    }

    return builder.makeStructPattern(rangeFor(start, end), structTyPath,
                                     builder.makeList(properties.asPtr()), rest);
  }

  if (end == start + 1 && kindAt(start) == ast::SyntaxKind::Identifier) {
    return builder.makeIdentifierPattern(rangeFor(start, end), internIdent(builder, start),
                                         ast::NodeId());
  }

  if (end == start + 1 && kindAt(start) == ast::SyntaxKind::Underscore) {
    return builder.makeWildcardPattern(rangeFor(start, end), ast::NodeId());
  }

  if (end - start == 2 && kindAt(start) == ast::SyntaxKind::Minus &&
      kindAt(start + 1) == ast::SyntaxKind::IntegerLiteral) {
    const auto value = tokenAt(start + 1).getValue();
    const auto range = rangeFor(start, end);
    const auto signedValue = zc::str("-", value);
    const auto literal = builder.makeIntLiteral(range, integerBase(value),
                                                builder.internBigInt(signedValue.asPtr()));
    return builder.makeLiteralPattern(range, literal);
  }

  if (end == start + 1 && isLiteralPatternToken(kindAt(start))) {
    const ast::NodeId literal = parseExpressionRange(builder, start, end);
    if (!literal) { return ast::NodeId(); }
    return builder.makeLiteralPattern(rangeFor(start, end), literal);
  }

  if (rangeIsWrapped(start, end, ast::SyntaxKind::LeftParen, ast::SyntaxKind::RightParen)) {
    const ast::NodeId expr = parseExpressionRange(builder, start + 1, end - 1);
    if (expr) { return builder.makeExpressionPattern(rangeFor(start, end), expr); }
  }

  return ast::NodeId();
}

size_t Parser::Impl::consumeVariableDeclaratorPattern(TokenCursor& cursor, size_t limit) const {
  int32_t parenDepth = 0;
  int32_t bracketDepth = 0;
  int32_t braceDepth = 0;

  while (cursor.position() < limit) {
    const ast::SyntaxKind kind = cursor.peek();
    if (kind == ast::SyntaxKind::EndOfFile) { return cursor.position(); }
    if (parenDepth == 0 && bracketDepth == 0 && braceDepth == 0) {
      if (kind == ast::SyntaxKind::Colon || kind == ast::SyntaxKind::Equals ||
          kind == ast::SyntaxKind::Comma) {
        return cursor.position();
      }
    }

    if (kind == ast::SyntaxKind::LeftParen) {
      ++parenDepth;
    } else if (kind == ast::SyntaxKind::RightParen) {
      if (parenDepth > 0) { --parenDepth; }
    } else if (kind == ast::SyntaxKind::LeftBracket) {
      ++bracketDepth;
    } else if (kind == ast::SyntaxKind::RightBracket) {
      if (bracketDepth > 0) { --bracketDepth; }
    } else if (kind == ast::SyntaxKind::LeftBrace) {
      ++braceDepth;
    } else if (kind == ast::SyntaxKind::RightBrace) {
      if (braceDepth > 0) { --braceDepth; }
    }
    cursor.advance();
  }

  return cursor.position();
}

}  // namespace parser
}  // namespace compiler
}  // namespace zomlang
