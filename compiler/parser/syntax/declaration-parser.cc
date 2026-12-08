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

// Declaration parsing implementation.

#include "compiler/parser/parser-impl.h"

namespace zomlang {
namespace compiler {
namespace parser {

bool Parser::Impl::isExternDeclarationStart(size_t index, size_t limit) const {
  if (index >= limit) { return false; }
  return isSoftKeyword(index, "extern"_zc);
}

bool Parser::Impl::isSoftDeclarationHead(size_t index, size_t limit) const {
  if (index >= limit) { return false; }
  if (isExternDeclarationStart(index, limit) || isSoftKeyword(index, "impl"_zc)) { return true; }
  return isSoftKeyword(index, "unsafe"_zc) && index + 1 < limit &&
         isSoftKeyword(index + 1, "impl"_zc);
}

bool Parser::Impl::isMarkerImplDeclarationStart(size_t index, size_t limit) const {
  if (index >= limit) { return false; }

  size_t cursor = index;
  if (isSoftKeyword(cursor, "unsafe"_zc)) { ++cursor; }
  if (cursor >= limit || !isSoftKeyword(cursor, "impl"_zc)) { return false; }
  ++cursor;

  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::LessThan) {
    TokenCursor angleCursor = tokenCursorAt(cursor);
    if (!consumeBalancedAngleList(angleCursor, limit)) { return false; }
    cursor = angleCursor.position();
  }

  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::Exclamation) { return true; }

  TokenCursor bodyCursor = tokenCursorAt(cursor);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, limit, ast::SyntaxKind::LeftBrace);
  TokenCursor semiCursor = tokenCursorAt(cursor);
  const size_t semicolon = consumeBalancedUntil(semiCursor, limit, ast::SyntaxKind::Semicolon);
  return semicolon < limit && (bodyOpen >= limit || semicolon < bodyOpen);
}

bool Parser::Impl::parseExternAbi(size_t index, ast::Abi& abi) const {
  abi = ast::Abi::Cdecl;
  if (kindAt(index) != ast::SyntaxKind::StringLiteral) { return true; }

  const zc::StringPtr text = tokenAt(index).getValue();
  if (text == "C"_zc || text == "Cdecl"_zc) {
    abi = ast::Abi::Cdecl;
    return true;
  }
  if (text == "system"_zc) {
    abi = ast::Abi::Stdcall;
    return true;
  }
  if (text == "zom-cdecl"_zc) {
    abi = ast::Abi::ZomNative;
    return true;
  }

  diagnosticEngine.report<diagnostics::DiagID::UnknownExternAbi>(tokenAt(index).getLocation(),
                                                                 text);
  return false;
}

bool Parser::Impl::isOuterAttributeStart(size_t index, size_t limit) const {
  return index + 1 < limit && kindAt(index) != ast::SyntaxKind::EndOfFile &&
         isAttributeStart(kindAt(index), kindAt(index + 1)) &&
         tokenAt(index).getRange().getEnd() == tokenAt(index + 1).getRange().getStart();
}

size_t Parser::Impl::skipOuterAttributePrefix(size_t start, size_t end) const {
  size_t cursor = start;
  while (isOuterAttributeStart(cursor, end)) {
    const size_t closeBracket = findMatchingRightBracket(cursor + 1, end);
    if (closeBracket >= end) { break; }
    cursor = closeBracket + 1;
  }
  return cursor;
}

ast::NodeId Parser::Impl::makeAttributePath(ParserSyntaxFactory& builder, size_t start,
                                            size_t end) const {
  zc::Vector<ast::IdentId> segments;
  for (size_t index = start; index < end; ++index) {
    if (isAttributePathSegment(kindAt(index))) { segments.add(internIdent(builder, index)); }
  }

  const bool leading = start < end && kindAt(start) == ast::SyntaxKind::ColonColon;
  return builder.makeAttributePath(rangeFor(start, end), builder.makeIdentList(segments.asPtr()),
                                   leading);
}

size_t Parser::Impl::findAttributePathEnd(size_t start, size_t end) const {
  size_t cursor = start;
  bool expectSegment = true;
  while (cursor < end) {
    if (expectSegment) {
      if (!isAttributePathSegment(kindAt(cursor))) { break; }
      expectSegment = false;
      ++cursor;
      continue;
    }

    if (kindAt(cursor) == ast::SyntaxKind::ColonColon) {
      ++cursor;
      expectSegment = true;
      continue;
    }
    break;
  }
  return cursor;
}

bool Parser::Impl::isWhitelistedBareAttribute(size_t start, size_t end) const {
  if (attributePathSegmentCount(start, end) != 1) { return false; }
  zc::StringPtr text = tokenAt(start).getValue();
  if (text.size() == 0) { text = tokenLabel(tokenAt(start)); }
  return text == "inline"_zc || text == "deprecated"_zc || text == "cold"_zc || text == "repr"_zc;
}

bool Parser::Impl::isUnavailableConditionalAttributePath(size_t start, size_t end) const {
  if (attributePathSegmentCount(start, end) != 2) { return false; }

  bool sawZom = false;
  for (size_t index = start; index < end; ++index) {
    if (!isAttributePathSegment(kindAt(index))) { continue; }
    zc::StringPtr text = tokenAt(index).getValue();
    if (text.size() == 0) { text = tokenLabel(tokenAt(index)); }
    if (!sawZom) {
      if (text != "zom"_zc) { return false; }
      sawZom = true;
    } else {
      return text == "cfg"_zc;
    }
  }
  return false;
}

ast::CoreIntrinsicRole Parser::Impl::normalizeIntrinsicAttribute(size_t attrStart,
                                                                 size_t nodeStart) const {
  ast::CoreIntrinsicRole resolved = ast::CoreIntrinsicRole::None;
  size_t cursor = attrStart;
  while (isOuterAttributeStart(cursor, nodeStart)) {
    const size_t openBracket = cursor + 1;
    const size_t closeBracket = findMatchingRightBracket(openBracket, nodeStart);
    if (closeBracket >= nodeStart) { break; }

    const size_t pathEnd = findAttributePathEnd(openBracket + 1, closeBracket);
    const bool isIntrinsicPath = attributePathSegmentCount(openBracket + 1, pathEnd) == 2 &&
                                 tokenAt(openBracket + 1).getValue() == "zom"_zc &&
                                 kindAt(openBracket + 1) == ast::SyntaxKind::Identifier;
    if (isIntrinsicPath) {
      int segmentIndex = 0;
      bool intrinsicName = true;
      for (size_t index = openBracket + 1; index < pathEnd; ++index) {
        if (!isAttributePathSegment(kindAt(index))) { continue; }
        if (segmentIndex == 1 && tokenAt(index).getValue() != "intrinsic"_zc) {
          intrinsicName = false;
          break;
        }
        ++segmentIndex;
      }
      if (intrinsicName && segmentIndex == 2) {
        if (resolved != ast::CoreIntrinsicRole::None) {
          diagnosticEngine.report<diagnostics::DiagID::InvalidIntrinsicArgument>(
              tokenAt(cursor).getLocation());
        } else if (pathEnd >= closeBracket || kindAt(pathEnd) != ast::SyntaxKind::LeftParen) {
          diagnosticEngine.report<diagnostics::DiagID::InvalidIntrinsicArgument>(
              tokenAt(cursor).getLocation());
        } else {
          // The only admitted shape is exactly `( role = <identifier> )`
          // inside the square brackets, so the identifier is followed by one
          // RightParen and then the closing bracket.
          const size_t key = pathEnd + 1;
          const size_t op = key + 1;
          const size_t value = key + 2;
          const bool wellFormed =
              value + 2 == closeBracket && kindAt(key) == ast::SyntaxKind::Identifier &&
              tokenAt(key).getValue() == "role"_zc && kindAt(op) == ast::SyntaxKind::Equals &&
              kindAt(value) == ast::SyntaxKind::Identifier &&
              kindAt(value + 1) == ast::SyntaxKind::RightParen;
          if (!wellFormed) {
            diagnosticEngine.report<diagnostics::DiagID::InvalidIntrinsicArgument>(
                tokenAt(cursor).getLocation());
          } else {
            const zc::StringPtr roleText = tokenAt(value).getValue();
            if (roleText == "task_spawn"_zc) {
              resolved = ast::CoreIntrinsicRole::TaskSpawn;
            } else if (roleText == "task_join"_zc) {
              resolved = ast::CoreIntrinsicRole::TaskJoin;
            } else {
              diagnosticEngine.report<diagnostics::DiagID::UnknownIntrinsicRole>(
                  tokenAt(value).getLocation(), roleText);
            }
          }
        }
      }
    }
    cursor = closeBracket + 1;
  }
  return resolved;
}

ast::NodeId Parser::Impl::parseAttribute(ParserSyntaxFactory& builder, size_t start,
                                         size_t end) const {
  size_t cursor = start;
  while (cursor < end && kindAt(cursor) == ast::SyntaxKind::Comma) { ++cursor; }
  if (cursor >= end) { return ast::NodeId(); }

  const size_t pathEnd = findAttributePathEnd(cursor, end);
  if (pathEnd == cursor) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor),
                                                                "attribute path"_zc);
    return ast::NodeId();
  }
  if (pathEnd < end && kindAt(pathEnd) == ast::SyntaxKind::Period) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(pathEnd).getLocation());
  }
  if (attributePathSegmentCount(cursor, pathEnd) < 2 &&
      !isWhitelistedBareAttribute(cursor, pathEnd)) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(cursor).getLocation());
  }
  if (isUnavailableConditionalAttributePath(cursor, pathEnd)) {
    diagnosticEngine.report<diagnostics::DiagID::ConditionalCompilationUnavailable>(
        tokenAt(cursor).getLocation());
  }

  zc::Vector<ast::NodeId> args;
  if (pathEnd < end && kindAt(pathEnd) == ast::SyntaxKind::LeftParen) {
    const size_t closeParen = findMatchingRightParen(pathEnd, end);
    const size_t argsEnd = closeParen < end ? closeParen : end;
    TokenCursor argCursor = tokenCursorAt(pathEnd + 1);
    while (argCursor.position() < argsEnd) {
      const size_t argStart = argCursor.position();
      const size_t argEnd = consumeCommaDelimitedItem(argCursor, argsEnd);
      if (argStart < argEnd && !containsUnmodeledRangeOperator(argStart, argEnd)) {
        addNodeIfPresent(args, parseExpressionRange(builder, argStart, argEnd));
      }
      if (argCursor.position() < argsEnd && argCursor.peek() == ast::SyntaxKind::Comma) {
        argCursor.advance();
      }
    }
  } else if (pathEnd < end && kindAt(pathEnd) == ast::SyntaxKind::Equals && pathEnd + 1 < end) {
    addNodeIfPresent(args, parseExpressionRange(builder, pathEnd + 1, end));
  }

  return builder.makeAttribute(rangeFor(start, end), makeAttributePath(builder, cursor, pathEnd),
                               builder.makeList(args.asPtr()));
}

ast::NodeId Parser::Impl::parseOuterAttributeList(ParserSyntaxFactory& builder, size_t start,
                                                  size_t end) const {
  zc::Vector<ast::NodeId> attrs;
  size_t cursor = start;
  while (isOuterAttributeStart(cursor, end)) {
    const size_t closeBracket = findMatchingRightBracket(cursor + 1, end);
    if (closeBracket >= end) { break; }

    TokenCursor itemCursor = tokenCursorAt(cursor + 2);
    if (itemCursor.position() >= closeBracket) {
      diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(
          diagnosticLoc(itemCursor.position()), "attribute path"_zc);
    }
    while (itemCursor.position() < closeBracket) {
      const size_t itemStart = itemCursor.position();
      const size_t itemEnd = consumeCommaDelimitedItem(itemCursor, closeBracket);
      if (itemStart < itemEnd) {
        addNodeIfPresent(attrs, parseAttribute(builder, itemStart, itemEnd));
      }
      if (itemCursor.position() < closeBracket && itemCursor.peek() == ast::SyntaxKind::Comma) {
        itemCursor.advance();
      }
    }
    cursor = closeBracket + 1;
  }

  if (attrs.empty()) { return ast::NodeId(); }

  return builder.makeAttributeList(rangeFor(start, cursor), builder.makeList(attrs.asPtr()));
}

void Parser::Impl::diagnoseDeclarationModifierGroup(size_t start, size_t end) const {
  for (size_t cursor = start; cursor < end; ++cursor) {
    for (size_t previous = start; previous < cursor; ++previous) {
      if (kindAt(previous) == kindAt(cursor)) {
        diagnosticEngine.report<diagnostics::DiagID::DuplicateDeclarationModifier>(
            tokenAt(cursor).getLocation(), tokenLabel(tokenAt(cursor)));
        break;
      }
    }
  }

  size_t abstractIndex = end;
  size_t staticIndex = end;
  size_t mutatingIndex = end;
  const bool hasAbstract =
      modifierGroupContains(start, end, ast::SyntaxKind::AbstractKeyword, abstractIndex);
  const bool hasStatic =
      modifierGroupContains(start, end, ast::SyntaxKind::StaticKeyword, staticIndex);
  const bool hasMutating =
      modifierGroupContains(start, end, ast::SyntaxKind::MutatingKeyword, mutatingIndex);

  if (hasAbstract && hasStatic) {
    diagnosticEngine.report<diagnostics::DiagID::IncompatibleDeclarationModifiers>(
        tokenAt(staticIndex).getLocation(), tokenLabel(tokenAt(abstractIndex)),
        tokenLabel(tokenAt(staticIndex)));
  }
  if (hasStatic && hasMutating) {
    diagnosticEngine.report<diagnostics::DiagID::IncompatibleDeclarationModifiers>(
        tokenAt(mutatingIndex).getLocation(), tokenLabel(tokenAt(staticIndex)),
        tokenLabel(tokenAt(mutatingIndex)));
  }
}

size_t Parser::Impl::recoverFunctionParameter(TokenCursor& cursor, size_t closeParen) const {
  while (cursor.position() < closeParen && cursor.peek() != ast::SyntaxKind::Comma) {
    cursor.advance();
  }
  return cursor.position();
}

ast::NodeId Parser::Impl::parseFunctionParameter(ParserSyntaxFactory& builder, TokenCursor& cursor,
                                                 size_t closeParen, size_t parameterOrdinal,
                                                 CallableParameterContext context) const {
  const size_t parameterStart = cursor.position();
  const ast::NodeId attrs = parseOuterAttributeList(builder, parameterStart, closeParen);
  cursor.moveTo(skipOuterAttributePrefix(parameterStart, closeParen));

  if (cursor.position() >= closeParen) { return ast::NodeId(); }

  const size_t nameIndex = cursor.position();
  if (cursor.peek() != ast::SyntaxKind::Identifier &&
      cursor.peek() != ast::SyntaxKind::ThisKeyword) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(
        tokenAt(nameIndex).getLocation());
    recoverFunctionParameter(cursor, closeParen);
    return ast::NodeId();
  }
  const ast::IdentId name = internIdent(builder, nameIndex);
  cursor.advance();

  const bool isReceiver = kindAt(nameIndex) == ast::SyntaxKind::ThisKeyword;
  if (isReceiver && context != CallableParameterContext::Member) {
    zc::StringPtr callableKind;
    switch (context) {
      case CallableParameterContext::Member:
        ZC_UNREACHABLE;
      case CallableParameterContext::ModuleFunction:
        callableKind = "module function"_zc;
        break;
      case CallableParameterContext::BlockFunction:
        callableKind = "block function"_zc;
        break;
      case CallableParameterContext::ExternFunction:
        callableKind = "extern function"_zc;
        break;
      case CallableParameterContext::FunctionExpression:
        callableKind = "function expression"_zc;
        break;
      case CallableParameterContext::Lambda:
        callableKind = "lambda"_zc;
        break;
    }
    diagnosticEngine.report<diagnostics::DiagID::ReceiverNotAllowedHere>(
        tokenAt(nameIndex).getLocation(), callableKind);
    recoverFunctionParameter(cursor, closeParen);
    return ast::NodeId();
  }
  if (isReceiver && parameterOrdinal != 0) {
    diagnosticEngine.report<diagnostics::DiagID::ReceiverMustBeFirstParameter>(
        tokenAt(nameIndex).getLocation());
    recoverFunctionParameter(cursor, closeParen);
    return ast::NodeId();
  }
  if (isReceiver && cursor.position() < closeParen && cursor.peek() == ast::SyntaxKind::Equals) {
    diagnosticEngine.report<diagnostics::DiagID::ReceiverDefaultNotAllowed>(
        tokenAt(cursor.position()).getLocation());
    recoverFunctionParameter(cursor, closeParen);
    return ast::NodeId();
  }

  if (isReceiver && (cursor.position() >= closeParen || cursor.peek() == ast::SyntaxKind::Comma)) {
    zc::Vector<ast::IdentId> selfSegment;
    selfSegment.add(builder.internIdent("Self"_zc));
    const ast::NodeId selfPath = builder.makeModulePath(
        rangeFor(nameIndex, nameIndex + 1), builder.makeIdentList(selfSegment.asPtr()), uint8_t{0});
    const ast::NodeId selfType =
        builder.makeNamedTypeExpr(rangeFor(nameIndex, nameIndex + 1), selfPath, ast::NodeList());
    return builder.makeFunctionParameterDecl(rangeFor(parameterStart, cursor.position()), name,
                                             selfType, ast::NodeId(), attrs);
  }

  if (cursor.position() >= closeParen || cursor.peek() != ast::SyntaxKind::Colon) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor.position()),
                                                                ":"_zc);
    recoverFunctionParameter(cursor, closeParen);
    return ast::NodeId();
  }
  cursor.advance();

  const size_t typeStart = cursor.position();
  TypeParseResult ty = parseTypeExpression(builder, cursor, closeParen);
  if (!ty.node) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(typeStart));
    recoverFunctionParameter(cursor, closeParen);
    return ast::NodeId();
  }

  ast::NodeId defaultValue;

  if (cursor.position() < closeParen && cursor.peek() == ast::SyntaxKind::Equals) {
    if (isReceiver) {
      diagnosticEngine.report<diagnostics::DiagID::ReceiverDefaultNotAllowed>(
          tokenAt(cursor.position()).getLocation());
      recoverFunctionParameter(cursor, closeParen);
      return ast::NodeId();
    }
    cursor.advance();
    const size_t defaultStart = cursor.position();
    const size_t defaultEnd = consumeVariableInitializer(cursor, closeParen);
    if (defaultStart >= defaultEnd) {
      diagnoseExpressionExpected(defaultStart);
      return ast::NodeId();
    }
    defaultValue = parseRequiredExpression(builder, defaultStart, defaultEnd);
  }

  return builder.makeFunctionParameterDecl(rangeFor(parameterStart, cursor.position()), name,
                                           ty.node, defaultValue, attrs);
}

ast::NodeList Parser::Impl::parseFunctionParameterNodeList(ParserSyntaxFactory& builder,
                                                           size_t openParen, size_t closeParen,
                                                           CallableParameterContext context) const {
  zc::Vector<ast::NodeId> parameters;
  if (openParen < closeParen && !isAtEnd(closeParen)) {
    TokenCursor cursor = tokenCursorAt(openParen + 1);
    size_t parameterOrdinal = 0;
    while (cursor.position() < closeParen) {
      if (cursor.peek() == ast::SyntaxKind::Comma) {
        cursor.advance();
        continue;
      }

      const size_t parameterStart = cursor.position();
      addNodeIfPresent(parameters, parseFunctionParameter(builder, cursor, closeParen,
                                                          parameterOrdinal, context));
      ++parameterOrdinal;
      if (cursor.position() <= parameterStart) { cursor.moveTo(parameterStart + 1); }
      if (cursor.position() >= closeParen) { break; }

      if (cursor.peek() == ast::SyntaxKind::Comma) {
        cursor.advance();
        continue;
      }

      diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor.position()),
                                                                  ","_zc);
      recoverFunctionParameter(cursor, closeParen);
    }
  }
  return builder.makeList(parameters.asPtr());
}

ast::NodeId Parser::Impl::parseFunctionParameterList(ParserSyntaxFactory& builder, size_t openParen,
                                                     size_t closeParen,
                                                     CallableParameterContext context) const {
  const ast::NodeList parameterList =
      parseFunctionParameterNodeList(builder, openParen, closeParen, context);
  return builder.makeFunctionParameterList(rangeFor(openParen, closeParen + 1),
                                           static_cast<uint16_t>(parameterList.size),
                                           parameterList);
}

size_t Parser::Impl::consumeExternDeclarationEnd(size_t start, size_t limit) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Declaration, start);
  size_t cursor = start;
  if (cursor < limit && isSoftKeyword(cursor, "extern"_zc)) { ++cursor; }
  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::StringLiteral) { ++cursor; }

  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::LeftBrace) {
    return recoveryFrame.finish(consumeBracedBodyEnd(cursor, limit));
  }

  return recoveryFrame.finish(consumeSimpleStatementEnd(start, limit));
}

size_t Parser::Impl::findBindingDeclarationRecoveryStart(size_t start, size_t limit) const {
  int32_t parenDepth = 0;
  int32_t bracketDepth = 0;
  int32_t braceDepth = 0;
  int32_t angleDepth = 0;
  bool inTypeAnnotation = false;
  bool inInitializer = false;
  TokenCursor cursor = tokenCursorAt(start + 1);
  TokenCursor::ScopedSplitMode splitMode(cursor);
  while (cursor.position() < limit) {
    const size_t index = cursor.position();
    const ast::SyntaxKind kind = cursor.peek();
    if (kind == ast::SyntaxKind::EndOfFile) { return index; }
    if (parenDepth == 0 && bracketDepth == 0 && braceDepth == 0 && angleDepth == 0) {
      if (kind == ast::SyntaxKind::Comma) {
        inTypeAnnotation = false;
        inInitializer = false;
      } else if (kind == ast::SyntaxKind::Equals) {
        inTypeAnnotation = false;
        inInitializer = true;
      } else if (kind == ast::SyntaxKind::Colon && !inInitializer) {
        inTypeAnnotation = true;
      }
    }

    if (parenDepth == 0 && bracketDepth == 0 && braceDepth == 0 && angleDepth == 0 &&
        !inTypeAnnotation && canStartStatementAfterBindingDeclaration(kind) &&
        !canContinueLetInitializerBefore(index)) {
      return index;
    }

    switch (kind) {
      case ast::SyntaxKind::LeftParen:
        ++parenDepth;
        break;
      case ast::SyntaxKind::RightParen:
        if (parenDepth > 0) { --parenDepth; }
        break;
      case ast::SyntaxKind::LeftBracket:
        ++bracketDepth;
        break;
      case ast::SyntaxKind::RightBracket:
        if (bracketDepth > 0) { --bracketDepth; }
        break;
      case ast::SyntaxKind::LeftBrace:
        ++braceDepth;
        break;
      case ast::SyntaxKind::RightBrace:
        if (braceDepth > 0) { --braceDepth; }
        break;
      case ast::SyntaxKind::LessThan:
        if (inTypeAnnotation) { ++angleDepth; }
        break;
      case ast::SyntaxKind::GreaterThan:
        if (inTypeAnnotation && angleDepth > 0) { --angleDepth; }
        break;
      default:
        break;
    }
    cursor.advance();
  }
  return limit;
}

size_t Parser::Impl::consumeBindingDeclarationEnd(size_t start, size_t limit) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Declaration, start);
  TokenCursor semicolonCursor = tokenCursorAt(start + 1);
  const size_t semicolon = consumeBalancedUntil(semicolonCursor, limit, ast::SyntaxKind::Semicolon);
  if (semicolon < limit) { return recoveryFrame.finish(semicolon + 1); }

  const size_t recoveryStart = findBindingDeclarationRecoveryStart(start, limit);
  if (recoveryStart < limit) {
    if (!shouldSuppressDiagnostic(recoveryStart)) {
      diagnosticEngine.report<diagnostics::DiagID::MissingSemicolon>(
          tokenAt(recoveryStart).getLocation(), tokenLabel(tokenAt(recoveryStart)));
    }
    return recoveryFrame.finish(recoveryStart);
  }
  return recoveryFrame.finish(consumeSimpleStatementEnd(start, limit));
}

Parser::Impl::FunctionDeclarationParts Parser::Impl::parseFunctionDeclarationParts(
    size_t start, size_t limit) const {
  FunctionDeclarationParts parts;
  parts.nameIndex = limit;
  parts.openParen = limit;
  parts.closeParen = limit;
  parts.headerEnd = limit;
  parts.bodyOpen = limit;
  parts.end = limit;
  parts.arrow = limit;
  parts.raises = limit;

  for (size_t index = start + 1; index < limit; ++index) {
    if (isFunctionNameToken(kindAt(index))) {
      parts.nameIndex = index;
      break;
    }
  }

  size_t cursor = parts.nameIndex < limit ? parts.nameIndex + 1 : start + 1;
  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::LessThan) {
    TokenCursor angleCursor = tokenCursorAt(cursor);
    cursor = consumeBalancedAngleList(angleCursor, limit) ? angleCursor.position() : limit;
  }
  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::LeftParen) {
    parts.openParen = cursor;
  } else {
    TokenCursor openParenCursor = tokenCursorAt(cursor);
    parts.openParen = consumeBalancedUntil(openParenCursor, limit, ast::SyntaxKind::LeftParen);
  }
  if (parts.openParen >= limit) {
    parts.end = consumeSimpleStatementEnd(start, limit);
    return parts;
  }

  parts.closeParen = findMatchingRightParen(parts.openParen, limit);
  if (parts.closeParen >= limit) { return parts; }

  parts.bodyOpen = findFunctionBodyOpenAfterParams(parts.closeParen, limit);
  parts.headerEnd = parts.bodyOpen < limit ? parts.bodyOpen : limit;
  TokenCursor semiCursor = tokenCursorAt(parts.closeParen + 1);
  const size_t semi = consumeBalancedUntil(semiCursor, parts.headerEnd, ast::SyntaxKind::Semicolon);
  if (semi < parts.headerEnd) {
    parts.headerEnd = semi;
    parts.end = semi + 1;
  } else {
    parts.end = parts.bodyOpen < limit ? consumeBracedBodyEnd(parts.bodyOpen, limit) : limit;
  }
  TokenCursor arrowCursor = tokenCursorAt(parts.closeParen + 1);
  parts.arrow = consumeBalancedTypeUntil(arrowCursor, parts.headerEnd, ast::SyntaxKind::Arrow);
  TokenCursor raisesCursor = tokenCursorAt(parts.closeParen + 1);
  parts.raises =
      consumeBalancedTypeUntil(raisesCursor, parts.headerEnd, ast::SyntaxKind::RaisesKeyword);
  return parts;
}

size_t Parser::Impl::consumeFunctionDeclarationEnd(size_t start, size_t limit) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Declaration, start);
  return recoveryFrame.finish(parseFunctionDeclarationParts(start, limit).end);
}

size_t Parser::Impl::consumeBracedDeclarationEnd(size_t start, size_t limit) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Declaration, start);
  TokenCursor bodyCursor = tokenCursorAt(start + 1);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, limit, ast::SyntaxKind::LeftBrace);
  TokenCursor semiCursor = tokenCursorAt(start + 1);
  const size_t semi = consumeBalancedUntil(semiCursor, limit, ast::SyntaxKind::Semicolon);
  if (bodyOpen < limit && (semi >= limit || bodyOpen < semi)) {
    return recoveryFrame.finish(consumeBracedBodyEnd(bodyOpen, limit));
  }
  return recoveryFrame.finish(semi < limit ? semi + 1 : limit);
}

size_t Parser::Impl::consumeVariableInitializer(TokenCursor& cursor, size_t limit) const {
  while (cursor.position() < limit) {
    const ast::SyntaxKind kind = cursor.peek();
    if (kind == ast::SyntaxKind::EndOfFile) { return cursor.position(); }
    if (kind == ast::SyntaxKind::Comma) { return cursor.position(); }

    if (kind == ast::SyntaxKind::LeftParen) {
      const size_t closeParen = findMatchingRightParen(cursor.position(), limit);
      cursor.moveTo(closeParen < limit ? closeParen + 1 : limit);
      continue;
    }
    if (kind == ast::SyntaxKind::LeftBracket) {
      const size_t closeBracket = findMatchingRightBracket(cursor.position(), limit);
      cursor.moveTo(closeBracket < limit ? closeBracket + 1 : limit);
      continue;
    }
    if (kind == ast::SyntaxKind::LeftBrace) {
      const size_t closeBrace = findMatchingRightBrace(cursor.position(), limit);
      cursor.moveTo(closeBrace < limit ? closeBrace + 1 : limit);
      continue;
    }
    if (kind == ast::SyntaxKind::LessThan && isInitializerGenericAngle(cursor.position(), limit)) {
      const size_t closeAngle = findMatchingAngleClose(cursor.position(), limit);
      cursor.moveTo(closeAngle + 1);
      continue;
    }

    cursor.advance();
  }

  return cursor.position();
}

Parser::Impl::VariableDeclaratorParseResult Parser::Impl::parseVariableDeclarator(
    ParserSyntaxFactory& builder, TokenCursor& cursor, size_t limit,
    bool requireInitializer) const {
  const size_t start = cursor.position();
  if (start >= limit) {
    diagnosticEngine.report<diagnostics::DiagID::VariableDeclarationExpected>(diagnosticLoc(start));
    return VariableDeclaratorParseResult();
  }

  const size_t patternEnd = consumeVariableDeclaratorPattern(cursor, limit);
  if (patternEnd <= start) {
    diagnosticEngine.report<diagnostics::DiagID::VariableDeclarationExpected>(diagnosticLoc(start));
    return VariableDeclaratorParseResult();
  }

  const size_t errorCountBeforePattern = diagnosticFacts.errorCount();
  const ast::NodeId pattern = parsePatternRange(builder, start, patternEnd);
  if (!pattern) {
    if (diagnosticFacts.errorCount() == errorCountBeforePattern) {
      diagnosticEngine.report<diagnostics::DiagID::VariableDeclarationExpected>(
          diagnosticLoc(start));
    }
    return VariableDeclaratorParseResult();
  }

  ast::NodeId tyNode;
  ast::NodeId initNode;

  if (cursor.position() < limit && cursor.peek() == ast::SyntaxKind::Colon) {
    cursor.advance();
    const size_t typeStart = cursor.position();
    TypeParseResult ty = parseTypeExpression(builder, cursor, limit);
    if (!ty.node) {
      diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(typeStart));
      return VariableDeclaratorParseResult();
    }
    tyNode = ty.node;
  }

  if (cursor.position() < limit && cursor.peek() == ast::SyntaxKind::Equals) {
    cursor.advance();
    const size_t initStart = cursor.position();
    const size_t initEnd = consumeVariableInitializer(cursor, limit);
    if (initStart >= initEnd) {
      diagnoseExpressionExpected(initStart);
      return VariableDeclaratorParseResult();
    }

    initNode = parseRequiredExpression(builder, initStart, initEnd);
    if (!initNode) { return VariableDeclaratorParseResult(); }
  } else if (requireInitializer) {
    // A `const` binding must carry an initializer per Ch.06 and the
    // constDeclarationList grammar rule; `let`/`mut` may omit one under the
    // definite-assignment rule.
    diagnosticEngine.report<diagnostics::DiagID::ConstInitializerRequired>(diagnosticLoc(start));
    return VariableDeclaratorParseResult();
  }

  return {
      builder.makeVariableDeclarator(rangeFor(start, cursor.position()), pattern, tyNode, initNode),
      cursor.position()};
}

ast::NodeId Parser::Impl::parseVariableDeclaratorList(ParserSyntaxFactory& builder, size_t start,
                                                      size_t end, bool requireInitializer) const {
  zc::Vector<ast::NodeId> declarators;
  TokenCursor cursor = tokenCursorAt(start);
  while (cursor.position() < end) {
    if (cursor.peek() == ast::SyntaxKind::Comma) {
      if (declarators.size() > 0 && cursor.position() + 1 >= end) {
        cursor.advance();
        break;
      }
      diagnosticEngine.report<diagnostics::DiagID::VariableDeclarationExpected>(
          diagnosticLoc(cursor.position()));
      return ast::NodeId();
    }

    const size_t declaratorStart = cursor.position();
    const VariableDeclaratorParseResult declarator =
        parseVariableDeclarator(builder, cursor, end, requireInitializer);
    if (!declarator.node) { return ast::NodeId(); }
    declarators.add(declarator.node);

    if (cursor.position() <= declaratorStart) { cursor.moveTo(declaratorStart + 1); }
    if (cursor.position() >= end) { break; }
    if (cursor.peek() == ast::SyntaxKind::Comma) {
      cursor.advance();
      continue;
    }

    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor.position()),
                                                                ","_zc);
    return ast::NodeId();
  }

  if (declarators.size() == 0) {
    diagnosticEngine.report<diagnostics::DiagID::VariableDeclarationExpected>(diagnosticLoc(start));
    return ast::NodeId();
  }

  return builder.makeVariableDeclaratorList(rangeFor(start, end),
                                            static_cast<uint16_t>(declarators.size()),
                                            builder.makeList(declarators.asPtr()));
}

ast::NodeId Parser::Impl::parseExternFunctionDecl(ParserSyntaxFactory& builder, size_t start,
                                                  size_t end, ast::Abi abi) const {
  if (end <= start || kindAt(end - 1) != ast::SyntaxKind::Semicolon) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(end), ";"_zc);
    return ast::NodeId();
  }

  const FunctionDeclarationParts parts = parseFunctionDeclarationParts(start, end);
  if (parts.nameIndex >= end || parts.openParen >= end || parts.closeParen >= end) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(start + 1));
    return ast::NodeId();
  }
  if (parts.nameIndex + 1 < end && kindAt(parts.nameIndex + 1) == ast::SyntaxKind::LessThan) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(parts.nameIndex + 1).getLocation());
    return ast::NodeId();
  }

  ast::NodeId retTy;
  ast::NodeId raisesTy;
  if (parts.arrow < parts.headerEnd) {
    const size_t retEnd = parts.raises < parts.headerEnd ? parts.raises : parts.headerEnd;
    retTy = parseTypeRange(builder, parts.arrow + 1, retEnd);
  }
  if (parts.raises < parts.headerEnd) {
    raisesTy = parseTypeRange(builder, parts.raises + 1, parts.headerEnd);
  }
  return builder.makeExternDecl(
      rangeFor(start, end), internIdent(builder, parts.nameIndex), abi,
      parseFunctionParameterNodeList(builder, parts.openParen, parts.closeParen,
                                     CallableParameterContext::ExternFunction),
      retTy, raisesTy);
}

ast::NodeId Parser::Impl::parseExternVarDecl(ParserSyntaxFactory& builder, size_t start, size_t end,
                                             ast::Abi abi) const {
  const size_t nameIndex = start + 1;
  TokenCursor colonCursor = tokenCursorAt(nameIndex + 1);
  const size_t colon = consumeBalancedUntil(colonCursor, end, ast::SyntaxKind::Colon);
  if (nameIndex >= end || kindAt(nameIndex) != ast::SyntaxKind::Identifier) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(nameIndex));
    return ast::NodeId();
  }
  if (colon >= end) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(nameIndex + 1),
                                                                ":"_zc);
    return ast::NodeId();
  }

  size_t typeEnd = end;
  if (typeEnd > colon && kindAt(typeEnd - 1) == ast::SyntaxKind::Semicolon) { --typeEnd; }
  return builder.makeExternVarDecl(rangeFor(start, end), internIdent(builder, nameIndex),
                                   parseTypeRange(builder, colon + 1, typeEnd), abi, true);
}

ast::NodeId Parser::Impl::parseFunctionDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                   size_t end, bool isBlockFunction,
                                                   ast::CoreIntrinsicRole intrinsicRole) const {
  const FunctionDeclarationParts parts = parseFunctionDeclarationParts(start, end);

  // Resolve the optional where clause BEFORE parsing type parameters so the
  // generic parameter list is parsed exactly once. Parsing it first without the
  // where clause and then again with it appended orphaned the first pass's
  // GenericParams/GenericTypeParam nodes, which the binder whole-tree preorder
  // invariant rejects.
  const size_t whereSearchStart =
      parts.closeParen < parts.headerEnd ? parts.closeParen + 1 : parts.headerEnd;
  TokenCursor whereCursor = tokenCursorAt(whereSearchStart);
  const size_t where = consumeBalancedTypeIdentifierUntil(whereCursor, parts.headerEnd, "where"_zc);
  ast::NodeId whereClause;
  if (where < parts.headerEnd) { whereClause = parseWhereClause(builder, where, parts.headerEnd); }

  // Parse type parameters (also runs diagnostics).
  ast::NodeId typeParams;
  if (parts.nameIndex < end) {
    size_t typeParamStart = parts.nameIndex + 1;
    if (typeParamStart < end && kindAt(typeParamStart) == ast::SyntaxKind::LessThan) {
      typeParams = whereClause ? parseTypeParameters(builder, typeParamStart, end, whereClause)
                               : parseTypeParameters(builder, typeParamStart, end);
    } else {
      diagnoseDeclarationTypeParameterSyntax(parts.nameIndex + 1, end);
    }
  }

  ast::IdentId name;
  if (parts.nameIndex < end) { name = internIdent(builder, parts.nameIndex); }
  const ast::NodeId params =
      parseFunctionParameterList(builder, parts.openParen, parts.closeParen,
                                 isBlockFunction ? CallableParameterContext::BlockFunction
                                                 : CallableParameterContext::ModuleFunction);
  ast::NodeId retTy;
  const size_t signatureEnd = where < parts.headerEnd ? where : parts.headerEnd;
  if (parts.arrow < signatureEnd) {
    const size_t retEnd = parts.raises < signatureEnd ? parts.raises : signatureEnd;
    retTy = parseTypeRange(builder, parts.arrow + 1, retEnd);
  }
  ast::NodeId raisesTy;
  if (parts.raises < signatureEnd) {
    if (parts.raises + 1 >= signatureEnd || kindAt(parts.raises + 1) == ast::SyntaxKind::Arrow) {
      diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(parts.raises + 1));
      return ast::NodeId();
    }
    raisesTy = parseTypeRange(builder, parts.raises + 1, signatureEnd);
  }
  if (where < parts.headerEnd && !whereClause) { return ast::NodeId(); }
  // A where clause without a generic parameter list still attaches to an empty
  // GenericParams node. The non-empty list was parsed exactly once above.
  if (!typeParams && whereClause) {
    zc::Vector<ast::NodeId> emptyParams;
    typeParams = builder.makeGenericParams(rangeFor(where, parts.headerEnd), 0,
                                           builder.makeList(emptyParams.asPtr()), whereClause);
  }
  ast::NodeId body;
  const bool hasBlockBody = parts.bodyOpen < end;
  if (hasBlockBody) {
    body = parseBlock(builder, parts.bodyOpen, end);
  } else {
    zc::Vector<ast::NodeId> emptyBody;
    body = builder.makeBlockStmt(rangeFor(parts.headerEnd, parts.headerEnd),
                                 builder.makeList(emptyBody.asPtr()));
  }
  // An intrinsic must be a receiver-less body-less module function. Existing
  // ZOM2089/ZOM2095 diagnostics keep their precedence for member placement and
  // illegal receivers in other contexts.
  if (intrinsicRole != ast::CoreIntrinsicRole::None) {
    bool hasReceiver = false;
    for (size_t index = parts.openParen + 1; index < parts.closeParen; ++index) {
      if (kindAt(index) == ast::SyntaxKind::ThisKeyword) {
        hasReceiver = true;
        break;
      }
    }
    if (hasBlockBody || hasReceiver || isBlockFunction) {
      diagnosticEngine.report<diagnostics::DiagID::IntrinsicRequiresBodylessFunction>(
          tokenAt(start).getLocation());
      intrinsicRole = ast::CoreIntrinsicRole::None;
    }
  }
  // Body form keeps `;` distinguishable from `{}` for the binder intrinsic
  // association even when no intrinsic is present.
  return builder.makeFunctionDecl(
      rangeFor(start, end), name, params, typeParams, retTy, raisesTy, body,
      hasBlockBody ? ast::FunctionBodyForm::Block : ast::FunctionBodyForm::Semicolon,
      intrinsicRole);
}

ast::NodeId Parser::Impl::parseImplInterfaceBound(ParserSyntaxFactory& builder, size_t start,
                                                  size_t end) const {
  if (start >= end) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(start));
    return ast::NodeId();
  }

  const size_t pathEnd = findTypePathEnd(start, end);
  if (pathEnd == start) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(start));
    return ast::NodeId();
  }

  size_t boundEnd = pathEnd;
  const auto opener = kindAt(pathEnd);
  if (pathEnd < end &&
      (opener == ast::SyntaxKind::LessThan || opener == ast::SyntaxKind::LessThanLessThan)) {
    const size_t closeAngle = findMatchingAngleClose(pathEnd, end);
    if (closeAngle >= end || closeAngle + 1 != end) {
      diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(pathEnd), ">"_zc);
      return ast::NodeId();
    }
    boundEnd = end;
  }

  if (boundEnd != end) {
    TokenCursor barCursor = tokenCursorAt(start);
    const size_t bar = consumeBalancedTypeUntil(barCursor, end, ast::SyntaxKind::Bar);
    TokenCursor ampersandCursor = tokenCursorAt(start);
    const size_t ampersand =
        consumeBalancedTypeUntil(ampersandCursor, end, ast::SyntaxKind::Ampersand);
    TokenCursor commaCursor = tokenCursorAt(start);
    const size_t comma = consumeBalancedTypeUntil(commaCursor, end, ast::SyntaxKind::Comma);
    size_t location = boundEnd;
    if (bar < end) {
      location = bar;
    } else if (ampersand < end) {
      location = ampersand;
    } else if (comma < end) {
      location = comma;
    }
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(location), "+"_zc);
    return ast::NodeId();
  }

  const ast::NodeId iface = parseTypeRange(builder, start, end);
  if (!iface) { diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(start)); }
  return iface;
}

ast::NodeId Parser::Impl::parseStandaloneImplDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                         size_t end) const {
  bool isUnsafe = false;
  size_t implIndex = start;
  if (isSoftKeyword(implIndex, "unsafe"_zc)) {
    isUnsafe = true;
    ++implIndex;
  }

  if (!isSoftKeyword(implIndex, "impl"_zc)) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(implIndex),
                                                                "impl"_zc);
    return ast::NodeId();
  }

  size_t ifaceStart = implIndex + 1;
  ast::NodeId typeParams;
  if (ifaceStart < end && kindAt(ifaceStart) == ast::SyntaxKind::LessThan) {
    typeParams = parseTypeParameters(builder, ifaceStart, end);
    TokenCursor angleCursor = tokenCursorAt(ifaceStart);
    ifaceStart = consumeBalancedAngleList(angleCursor, end) ? angleCursor.position() : end;
  }

  TokenCursor bodyCursor = tokenCursorAt(implIndex + 1);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, end, ast::SyntaxKind::LeftBrace);
  TokenCursor semiCursor = tokenCursorAt(implIndex + 1);
  const size_t semi = consumeBalancedUntil(semiCursor, end, ast::SyntaxKind::Semicolon);
  const size_t headerEnd = bodyOpen < end ? bodyOpen : (semi < end ? semi : end);
  TokenCursor forCursor = tokenCursorAt(ifaceStart);
  const size_t forIndex =
      consumeBalancedTypeUntil(forCursor, headerEnd, ast::SyntaxKind::ForKeyword, true);
  if (forIndex >= headerEnd) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(headerEnd), "for"_zc);
    return ast::NodeId();
  }
  if (ifaceStart >= forIndex) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(ifaceStart));
    return ast::NodeId();
  }
  if (forIndex + 1 >= headerEnd) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(forIndex + 1));
    return ast::NodeId();
  }
  if (bodyOpen >= end && semi >= end) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(headerEnd), "{"_zc);
    return ast::NodeId();
  }

  TokenCursor whereCursor = tokenCursorAt(forIndex + 1);
  const size_t where = consumeBalancedTypeIdentifierUntil(whereCursor, headerEnd, "where"_zc);
  ast::NodeId whereClause;
  if (where < headerEnd) {
    whereClause = parseWhereClause(builder, where, headerEnd);
    if (!whereClause) { return ast::NodeId(); }
    if (!typeParams) {
      zc::Vector<ast::NodeId> emptyParams;
      typeParams = builder.makeGenericParams(rangeFor(where, headerEnd), 0,
                                             builder.makeList(emptyParams.asPtr()), ast::NodeId());
    }
  }

  TokenCursor plusCursor = tokenCursorAt(ifaceStart);
  const size_t plus = consumeBalancedTypeUntil(plusCursor, forIndex, ast::SyntaxKind::Plus, true);
  if (plus < forIndex) {
    diagnosticEngine.report<diagnostics::DiagID::ImplRequiresSingleInterface>(diagnosticLoc(plus));
    return ast::NodeId();
  }
  const ast::NodeId interface = parseImplInterfaceBound(builder, ifaceStart, forIndex);
  if (!interface) { return ast::NodeId(); }
  const ast::NodeId forTy =
      parseTypeRange(builder, forIndex + 1, where < headerEnd ? where : headerEnd);
  if (!forTy) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(forIndex + 1));
    return ast::NodeId();
  }

  ast::NodeId members;
  if (bodyOpen >= end) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(
        diagnosticLoc(semi < end ? semi : headerEnd), "{"_zc);
    return ast::NodeId();
  }
  const size_t bodyClose = findMatchingRightBrace(bodyOpen, end);
  if (bodyClose < end) {
    members =
        parseClassMemberList(builder, bodyOpen, bodyClose, ast::SyntaxKind::StandaloneImplDecl);
  }
  if (!members) { members = makeEmptyClassMemberList(builder, rangeFor(bodyOpen, end)); }
  return builder.makeStandaloneImplDecl(rangeFor(start, end), isUnsafe, interface, forTy,
                                        whereClause, typeParams, members);
}

ast::NodeId Parser::Impl::parseMarkerImplDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                     size_t end) const {
  bool isUnsafe = false;
  size_t implIndex = start;
  if (isSoftKeyword(implIndex, "unsafe"_zc)) {
    isUnsafe = true;
    ++implIndex;
  }

  if (!isSoftKeyword(implIndex, "impl"_zc)) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(implIndex),
                                                                "impl"_zc);
    return ast::NodeId();
  }

  size_t markerStart = implIndex + 1;
  const size_t typeParametersStart = markerStart;
  bool hasTypeParameters = false;
  if (markerStart < end && kindAt(markerStart) == ast::SyntaxKind::LessThan) {
    hasTypeParameters = true;
    TokenCursor angleCursor = tokenCursorAt(markerStart);
    markerStart = consumeBalancedAngleList(angleCursor, end) ? angleCursor.position() : end;
  }

  bool isNegated = false;
  if (markerStart < end && kindAt(markerStart) == ast::SyntaxKind::Exclamation) {
    isNegated = true;
    ++markerStart;
  }

  TokenCursor bodyCursor = tokenCursorAt(implIndex + 1);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, end, ast::SyntaxKind::LeftBrace);
  TokenCursor semiCursor = tokenCursorAt(implIndex + 1);
  const size_t semi = consumeBalancedUntil(semiCursor, end, ast::SyntaxKind::Semicolon);
  const size_t headerEnd = bodyOpen < end ? bodyOpen : (semi < end ? semi : end);
  if (bodyOpen >= end && semi >= end) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(headerEnd), "{"_zc);
    return ast::NodeId();
  }

  const size_t markerEnd = findAttributePathEnd(markerStart, headerEnd);
  if (markerEnd <= markerStart) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(markerStart));
    return ast::NodeId();
  }

  TokenCursor forCursor = tokenCursorAt(markerEnd);
  const size_t forIndex =
      consumeBalancedTypeUntil(forCursor, headerEnd, ast::SyntaxKind::ForKeyword);
  if (forIndex >= headerEnd) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(headerEnd), "for"_zc);
    return ast::NodeId();
  }
  if (forIndex + 1 >= headerEnd) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(forIndex + 1));
    return ast::NodeId();
  }

  TokenCursor whereCursor = tokenCursorAt(forIndex + 1);
  const size_t where = consumeBalancedTypeIdentifierUntil(whereCursor, headerEnd, "where"_zc);

  if (isUnsafe && isNegated) {
    diagnosticEngine.report<diagnostics::DiagID::NegativeMarkerImplCannotBeUnsafe>(
        diagnosticLoc(start));
    return ast::NodeId();
  }
  if (hasTypeParameters) {
    diagnosticEngine.report<diagnostics::DiagID::MarkerImplCannotBeGeneric>(
        diagnosticLoc(typeParametersStart));
    return ast::NodeId();
  }
  if (where < headerEnd) {
    diagnosticEngine.report<diagnostics::DiagID::MarkerImplCannotHaveWhereClause>(
        diagnosticLoc(where));
    return ast::NodeId();
  }
  if (bodyOpen < end) {
    diagnosticEngine.report<diagnostics::DiagID::MarkerImplCannotHaveBody>(diagnosticLoc(bodyOpen));
    return ast::NodeId();
  }

  const ast::NodeId forTy =
      parseTypeRange(builder, forIndex + 1, where < headerEnd ? where : headerEnd);
  if (!forTy) {
    diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(forIndex + 1));
    return ast::NodeId();
  }

  return builder.makeMarkerImpl(rangeFor(start, end), isUnsafe, isNegated,
                                makeAttributePath(builder, markerStart, markerEnd), forTy);
}

}  // namespace parser
}  // namespace compiler
}  // namespace zomlang
