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

// Module, import, and export declaration parsing.

#include "compiler/parser/parser-impl.h"

namespace zomlang {
namespace compiler {
namespace parser {

ast::NodeId Parser::Impl::makeModulePath(ParserSyntaxFactory& builder, size_t start,
                                         size_t end) const {
  const uint8_t root =
      start < end && kindAt(start) == ast::SyntaxKind::ColonColon ? uint8_t{1} : uint8_t{0};
  return builder.makeModulePath(rangeFor(start, end), makeIdentList(builder, start, end), root);
}

bool Parser::Impl::isModulePathSeparatorAt(size_t index, size_t end) const {
  if (index >= end) { return false; }
  if (kindAt(index) == ast::SyntaxKind::Period) { return true; }
  return kindAt(index) == ast::SyntaxKind::ColonColon;
}

size_t Parser::Impl::findModulePathEnd(size_t start, size_t end) const {
  size_t cursor = start;
  size_t lastSegmentEnd = start;
  bool expectSegment = true;

  while (cursor < end) {
    if (expectSegment) {
      if (kindAt(cursor) != ast::SyntaxKind::Identifier) { break; }
      lastSegmentEnd = cursor + 1;
      ++cursor;
      expectSegment = false;
      continue;
    }

    if (!isModulePathSeparatorAt(cursor, end) || modulePathSeparatorPrecedesGroup(cursor, end)) {
      break;
    }

    cursor += modulePathSeparatorWidth(cursor, end);
    expectSegment = true;
  }

  return expectSegment ? lastSegmentEnd : cursor;
}

size_t Parser::Impl::findModuleSpecifierGroupOpen(size_t pathEnd, size_t end) const {
  if (pathEnd >= end) { return end; }
  if (pathEnd + 1 < end && kindAt(pathEnd) == ast::SyntaxKind::ColonColon &&
      kindAt(pathEnd + 1) == ast::SyntaxKind::LeftBrace) {
    return pathEnd + 1;
  }
  return end;
}

ast::NodeId Parser::Impl::makeImportSpecifier(ParserSyntaxFactory& builder, size_t nameIndex,
                                              size_t aliasIndex, size_t end) const {
  ast::IdentId alias;
  if (aliasIndex < end) { alias = internIdent(builder, aliasIndex); }
  return builder.makeImportSpecifier(rangeFor(nameIndex, end), internIdent(builder, nameIndex),
                                     alias);
}

ast::NodeId Parser::Impl::makeExportSpecifier(ParserSyntaxFactory& builder, size_t nameIndex,
                                              size_t aliasIndex, size_t end) const {
  ast::IdentId alias;
  if (aliasIndex < end) { alias = internIdent(builder, aliasIndex); }
  return builder.makeExportSpecifier(rangeFor(nameIndex, end), internIdent(builder, nameIndex),
                                     alias);
}

void Parser::Impl::recoverModuleSpecifier(TokenCursor& cursor, size_t end) const {
  while (cursor.position() < end && cursor.peek() != ast::SyntaxKind::Comma) { cursor.advance(); }
}

ast::NodeId Parser::Impl::parseImportSpecifier(ParserSyntaxFactory& builder, TokenCursor& cursor,
                                               size_t end) const {
  const size_t start = cursor.position();
  if (start >= end) { return ast::NodeId(); }
  if (cursor.peek() != ast::SyntaxKind::Identifier) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(start));
    recoverModuleSpecifier(cursor, end);
    return ast::NodeId();
  }

  const size_t nameIndex = cursor.position();
  cursor.advance();
  size_t nodeEnd = cursor.position();
  size_t aliasIndex = nodeEnd;

  if (cursor.position() < end && cursor.peek() == ast::SyntaxKind::AsKeyword) {
    cursor.advance();
    if (cursor.position() < end && cursor.peek() == ast::SyntaxKind::Identifier) {
      aliasIndex = cursor.position();
      cursor.advance();
      nodeEnd = cursor.position();
    } else {
      diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(
          diagnosticLoc(cursor.position()));
      nodeEnd = cursor.position();
    }
  }

  if (cursor.position() < end && cursor.peek() != ast::SyntaxKind::Comma) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor.position()),
                                                                ","_zc);
    recoverModuleSpecifier(cursor, end);
  }

  return makeImportSpecifier(builder, nameIndex, aliasIndex, nodeEnd);
}

ast::NodeId Parser::Impl::parseExportSpecifier(ParserSyntaxFactory& builder, TokenCursor& cursor,
                                               size_t end) const {
  const size_t start = cursor.position();
  if (start >= end) { return ast::NodeId(); }
  if (cursor.peek() != ast::SyntaxKind::Identifier) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(start));
    recoverModuleSpecifier(cursor, end);
    return ast::NodeId();
  }

  const size_t nameIndex = cursor.position();
  cursor.advance();
  size_t nodeEnd = cursor.position();
  size_t aliasIndex = nodeEnd;

  if (cursor.position() < end && cursor.peek() == ast::SyntaxKind::AsKeyword) {
    cursor.advance();
    if (cursor.position() < end && cursor.peek() == ast::SyntaxKind::Identifier) {
      aliasIndex = cursor.position();
      cursor.advance();
      nodeEnd = cursor.position();
    } else {
      diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(
          diagnosticLoc(cursor.position()));
      nodeEnd = cursor.position();
    }
  }

  if (cursor.position() < end && cursor.peek() != ast::SyntaxKind::Comma) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor.position()),
                                                                ","_zc);
    recoverModuleSpecifier(cursor, end);
  }

  return makeExportSpecifier(builder, nameIndex, aliasIndex, nodeEnd);
}

zc::Vector<ast::NodeId> Parser::Impl::parseImportSpecifierList(ParserSyntaxFactory& builder,
                                                               size_t start, size_t end) const {
  zc::Vector<ast::NodeId> specifiers;
  TokenCursor cursor = tokenCursorAt(start);
  while (cursor.position() < end) {
    if (cursor.peek() == ast::SyntaxKind::Comma) {
      cursor.advance();
      continue;
    }

    const size_t specifierStart = cursor.position();
    addNodeIfPresent(specifiers, parseImportSpecifier(builder, cursor, end));
    if (cursor.position() <= specifierStart) { cursor.moveTo(specifierStart + 1); }
    if (cursor.position() < end && cursor.peek() == ast::SyntaxKind::Comma) { cursor.advance(); }
  }
  return specifiers;
}

zc::Vector<ast::NodeId> Parser::Impl::parseExportSpecifierList(ParserSyntaxFactory& builder,
                                                               size_t start, size_t end) const {
  zc::Vector<ast::NodeId> specifiers;
  TokenCursor cursor = tokenCursorAt(start);
  while (cursor.position() < end) {
    if (cursor.peek() == ast::SyntaxKind::Comma) {
      cursor.advance();
      continue;
    }

    const size_t specifierStart = cursor.position();
    addNodeIfPresent(specifiers, parseExportSpecifier(builder, cursor, end));
    if (cursor.position() <= specifierStart) { cursor.moveTo(specifierStart + 1); }
    if (cursor.position() < end && cursor.peek() == ast::SyntaxKind::Comma) { cursor.advance(); }
  }
  return specifiers;
}

void Parser::Impl::diagnoseImportPathSyntax(size_t clauseStart, size_t clauseEnd, size_t pathEnd,
                                            size_t groupOpen) const {
  TokenCursor periodCursor = tokenCursorAt(clauseStart);
  const size_t period = consumeBalancedUntil(periodCursor, clauseEnd, ast::SyntaxKind::Period);
  if (period < clauseEnd) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(period).getLocation());
    return;
  }

  TokenCursor rangeCursor = tokenCursorAt(clauseStart);
  const size_t range = consumeBalancedUntil(rangeCursor, clauseEnd, ast::SyntaxKind::DotDotDot);
  if (range < clauseEnd) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(range).getLocation());
    return;
  }

  if (pathEnd < clauseEnd && kindAt(pathEnd) != ast::SyntaxKind::AsKeyword &&
      !(groupOpen < clauseEnd && pathEnd + 1 == groupOpen)) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(pathEnd).getLocation());
    return;
  }

  if (groupOpen >= clauseEnd && attributePathSegmentCount(clauseStart, pathEnd) < 2) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(clauseStart).getLocation());
  }
}

size_t Parser::Impl::consumeExportDeclarationEnd(size_t start, size_t limit) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Declaration, start);
  size_t declarationHead = start + 1;
  while (declarationHead < limit && kindAt(declarationHead) != ast::SyntaxKind::EndOfFile &&
         isNamedDeclarationModifier(kindAt(declarationHead))) {
    ++declarationHead;
  }
  if (declarationHead < limit && (isDeclarationHead(kindAt(declarationHead)) ||
                                  isSoftDeclarationHead(declarationHead, limit))) {
    TokenCursor cursor = tokenCursorAt(declarationHead);
    return recoveryFrame.finish(consumeSourceElement(cursor, limit).end);
  }
  return recoveryFrame.finish(consumeSimpleStatementEnd(start, limit));
}

ast::NodeId Parser::Impl::parseModuleDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                 size_t end) const {
  const bool exportedAlias = kindAt(start) == ast::SyntaxKind::ExportKeyword;
  const size_t moduleKeyword = exportedAlias ? start + 1 : start;
  const size_t nameIndex = moduleKeyword + 1;
  if (moduleKeyword >= end || kindAt(moduleKeyword) != ast::SyntaxKind::ModuleKeyword ||
      nameIndex >= end || kindAt(nameIndex) != ast::SyntaxKind::Identifier) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(nameIndex));
    return ast::NodeId();
  }

  TokenCursor semicolonCursor = tokenCursorAt(nameIndex + 1);
  const size_t semicolon = consumeBalancedUntil(semicolonCursor, end, ast::SyntaxKind::Semicolon);
  TokenCursor equalsCursor = tokenCursorAt(nameIndex + 1);
  const size_t equals = consumeBalancedUntil(equalsCursor, end, ast::SyntaxKind::Equals);
  TokenCursor bodyCursor = tokenCursorAt(nameIndex + 1);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, end, ast::SyntaxKind::LeftBrace);

  ast::ModuleDeclarationForm form = ast::ModuleDeclarationForm::RootDeclaration;
  ast::NodeId aliasTarget;
  zc::Vector<ast::NodeId> inlineItems;

  if (equals < end && equals < bodyOpen && equals < semicolon) {
    if (equals != nameIndex + 1) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          diagnosticLoc(nameIndex + 1));
      return ast::NodeId();
    }
    form = ast::ModuleDeclarationForm::Alias;
    const size_t aliasEnd = semicolon < end ? semicolon : end;
    if (equals + 1 >= aliasEnd) {
      diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(equals + 1));
      return ast::NodeId();
    }
    const size_t parsedAliasEnd = findModulePathEnd(equals + 1, aliasEnd);
    if (parsedAliasEnd != aliasEnd) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          diagnosticLoc(parsedAliasEnd));
      return ast::NodeId();
    }
    TokenCursor separatorCursor = tokenCursorAt(equals + 1);
    if (consumeBalancedUntil(separatorCursor, aliasEnd, ast::SyntaxKind::ColonColon) >= aliasEnd) {
      diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(aliasEnd), "::"_zc);
      return ast::NodeId();
    }
    aliasTarget = makeModulePath(builder, equals + 1, parsedAliasEnd);
  } else if (bodyOpen < end && bodyOpen < semicolon) {
    if (bodyOpen != nameIndex + 1) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          diagnosticLoc(nameIndex + 1));
      return ast::NodeId();
    }
    form = ast::ModuleDeclarationForm::InlineRoot;
    const size_t bodyClose = findMatchingRightBrace(bodyOpen, end);
    const size_t bodyEnd = bodyClose < end ? bodyClose : end;
    TokenCursor cursor = tokenCursorAt(bodyOpen + 1);
    while (cursor.position() < bodyEnd) {
      const size_t itemStart = cursor.position();
      const SourceElementParseResult itemResult =
          parseSourceElement(builder, cursor, bodyEnd, SourceElementContext::ModuleItem);
      if (itemResult.node) {
        inlineItems.add(makeStatementListItem(builder, itemResult.node,
                                              rangeFor(itemStart, itemResult.boundary.end),
                                              itemResult.attrs));
      }
      if (cursor.position() <= itemStart) { cursor.moveTo(itemStart + 1); }
    }
  } else {
    if (semicolon >= end) {
      diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(end), ";"_zc);
      return ast::NodeId();
    }
    if (semicolon != nameIndex + 1) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          diagnosticLoc(nameIndex + 1));
      return ast::NodeId();
    }
  }

  if (exportedAlias && form != ast::ModuleDeclarationForm::Alias) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(nameIndex + 1),
                                                                "="_zc);
    return ast::NodeId();
  }

  return builder.makeModuleDeclaration(rangeFor(start, end), form, internIdent(builder, nameIndex),
                                       aliasTarget, builder.makeList(inlineItems.asPtr()),
                                       exportedAlias);
}

ast::NodeId Parser::Impl::parseImportDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                 size_t end) const {
  const size_t clauseStart = start + 1;
  const size_t clauseEnd =
      end > clauseStart && kindAt(end - 1) == ast::SyntaxKind::Semicolon ? end - 1 : end;
  const size_t pathEnd = findModulePathEnd(clauseStart, clauseEnd);
  const size_t groupOpen = findModuleSpecifierGroupOpen(pathEnd, clauseEnd);
  zc::Vector<ast::NodeId> specifiers;
  ast::IdentId alias;
  if (pathEnd <= clauseStart) {
    diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(clauseStart));
  }
  diagnoseImportPathSyntax(clauseStart, clauseEnd, pathEnd, groupOpen);
  if (groupOpen < clauseEnd) {
    const size_t closeBrace = findMatchingRightBrace(groupOpen, clauseEnd);
    specifiers = parseImportSpecifierList(builder, groupOpen + 1,
                                          closeBrace < clauseEnd ? closeBrace : clauseEnd);
  } else if (pathEnd < clauseEnd && kindAt(pathEnd) == ast::SyntaxKind::AsKeyword) {
    const size_t aliasIndex = pathEnd + 1;
    if (aliasIndex < clauseEnd && kindAt(aliasIndex) == ast::SyntaxKind::Identifier) {
      alias = internIdent(builder, aliasIndex);
    } else {
      diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(aliasIndex));
    }
  }
  return builder.makeImportDeclaration(rangeFor(start, end),
                                       makeModulePath(builder, clauseStart, pathEnd), alias,
                                       builder.makeList(specifiers.asPtr()));
}

ast::NodeId Parser::Impl::parseExportDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                 size_t end) const {
  const size_t clauseStart = start + 1;
  const size_t clauseEnd =
      end > clauseStart && kindAt(end - 1) == ast::SyntaxKind::Semicolon ? end - 1 : end;
  zc::Vector<ast::NodeId> specifiers;
  ast::NodeId declarationNode;
  ast::NodeId pathNode;
  size_t declarationHead = clauseStart;
  while (declarationHead < clauseEnd && isNamedDeclarationModifier(kindAt(declarationHead))) {
    ++declarationHead;
  }
  if (declarationHead < clauseEnd && (isDeclarationHead(kindAt(declarationHead)) ||
                                      isSoftDeclarationHead(declarationHead, clauseEnd))) {
    TokenCursor cursor = tokenCursorAt(clauseStart);
    const SourceElementParseResult declaration =
        parseSourceElement(builder, cursor, end, SourceElementContext::ExportedDeclaration);
    declarationNode = declaration.node;
  } else if (clauseStart < clauseEnd && kindAt(clauseStart) == ast::SyntaxKind::LeftBrace) {
    const size_t closeBrace = findMatchingRightBrace(clauseStart, clauseEnd);
    specifiers = parseExportSpecifierList(builder, clauseStart + 1,
                                          closeBrace < clauseEnd ? closeBrace : clauseEnd);
  } else if (clauseStart < clauseEnd) {
    const size_t pathEnd = findModulePathEnd(clauseStart, clauseEnd);
    const size_t groupOpen = findModuleSpecifierGroupOpen(pathEnd, clauseEnd);
    if (pathEnd <= clauseStart) {
      diagnosticEngine.report<diagnostics::DiagID::IdentifierExpected>(diagnosticLoc(clauseStart));
    } else if (groupOpen < clauseEnd) {
      pathNode = makeModulePath(builder, clauseStart, pathEnd);
      const size_t closeBrace = findMatchingRightBrace(groupOpen, clauseEnd);
      specifiers = parseExportSpecifierList(builder, groupOpen + 1,
                                            closeBrace < clauseEnd ? closeBrace : clauseEnd);
    } else if (kindAt(clauseStart) != ast::SyntaxKind::DefaultKeyword) {
      diagnosticEngine.report<diagnostics::DiagID::DeclarationExpected>(diagnosticLoc(clauseStart));
    }
  }
  return builder.makeExportDeclaration(rangeFor(start, end), declarationNode, pathNode,
                                       builder.makeList(specifiers.asPtr()));
}

}  // namespace parser
}  // namespace compiler
}  // namespace zomlang
