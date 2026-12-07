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

// Named type declarations and their members.

#include "compiler/parser/parser-impl.h"

namespace zomlang {
namespace compiler {
namespace parser {

namespace {

bool isMemberStartToken(ast::SyntaxKind kind) {
  return kind == ast::SyntaxKind::FnKeyword || kind == ast::SyntaxKind::MutKeyword ||
         kind == ast::SyntaxKind::LetKeyword || kind == ast::SyntaxKind::ConstKeyword ||
         kind == ast::SyntaxKind::GetKeyword || kind == ast::SyntaxKind::SetKeyword ||
         kind == ast::SyntaxKind::InitKeyword || kind == ast::SyntaxKind::DeinitKeyword ||
         kind == ast::SyntaxKind::TypeKeyword;
}

}  // namespace

bool Parser::Impl::isUnsupportedVisibilityModifierSpelling(size_t index, size_t limit) const {
  if (index >= limit ||
      !(isSoftKeyword(index, "pub"_zc) || isSoftKeyword(index, "priv"_zc) ||
        isSoftKeyword(index, "internal"_zc) || kindAt(index) == ast::SyntaxKind::PackageKeyword)) {
    return false;
  }

  const size_t next = index + 1;
  if (next >= limit) { return false; }
  if (isMemberModifier(kindAt(next)) || isMemberStartToken(kindAt(next))) { return true; }
  return kindAt(next) == ast::SyntaxKind::Identifier && next + 1 < limit &&
         kindAt(next + 1) == ast::SyntaxKind::Colon;
}

size_t Parser::Impl::consumeMemberBoundary(size_t start, size_t limit) const {
  const ast::SyntaxKind head = kindAt(start);
  const bool bodyBearingHead =
      head == ast::SyntaxKind::FnKeyword || head == ast::SyntaxKind::GetKeyword ||
      head == ast::SyntaxKind::SetKeyword || head == ast::SyntaxKind::InitKeyword ||
      head == ast::SyntaxKind::DeinitKeyword ||
      (head == ast::SyntaxKind::Identifier &&
       (isSoftKeyword(start, "init"_zc) || isSoftKeyword(start, "deinit"_zc)));
  int32_t angleDepth = 0;
  bool sawFieldColon = false;
  bool sawEquals = false;
  TokenCursor cursor = tokenCursorAt(start);
  TokenCursor::ScopedSplitMode splitMode(cursor);
  while (cursor.position() < limit) {
    const size_t index = cursor.position();
    const ast::SyntaxKind kind = cursor.peek();
    if (kind == ast::SyntaxKind::EndOfFile) { return index; }
    if (angleDepth == 0) {
      if (kind == ast::SyntaxKind::Semicolon || kind == ast::SyntaxKind::Comma) {
        return index + 1;
      }
      // Stop at member-starting keywords when we've advanced past the head token.
      const bool rawPointerQualifier =
          sawFieldColon && !sawEquals && index > start &&
          (kind == ast::SyntaxKind::ConstKeyword || kind == ast::SyntaxKind::MutKeyword) &&
          kindAt(index - 1) == ast::SyntaxKind::Asterisk;
      if (index > start && isMemberStartToken(kind) && !rawPointerQualifier &&
          !(head == ast::SyntaxKind::FnKeyword && index == start + 1 &&
            isFunctionNameToken(kind))) {
        return index;
      }
      if (kind == ast::SyntaxKind::Colon) { sawFieldColon = true; }
      if (kind == ast::SyntaxKind::Equals) { sawEquals = true; }
      if (kind == ast::SyntaxKind::LeftParen) {
        const size_t closeParen = findMatchingRightParen(index, limit);
        cursor.moveTo(closeParen < limit ? closeParen + 1 : limit);
        continue;
      }
      if (kind == ast::SyntaxKind::LeftBracket) {
        const size_t closeBracket = findMatchingRightBracket(index, limit);
        cursor.moveTo(closeBracket < limit ? closeBracket + 1 : limit);
        continue;
      }
      if (kind == ast::SyntaxKind::LeftBrace) {
        // Pass limit+1 so that a closing brace at position `limit` (e.g. the
        // class body's own '}' when a method body ends exactly there) is still
        // found by findMatchingRightBrace (which iterates index < limit).
        const size_t bodyEnd = consumeBracedBodyEnd(index, limit + 1);
        const bool fieldAccessorBody = head == ast::SyntaxKind::Identifier && sawFieldColon &&
                                       !sawEquals && index > start &&
                                       kindAt(index - 1) != ast::SyntaxKind::Colon;
        if (bodyBearingHead || fieldAccessorBody) { return bodyEnd; }
        cursor.moveTo(bodyEnd);
        continue;
      }
    }

    if (kind == ast::SyntaxKind::LessThan) {
      ++angleDepth;
    } else if (kind == ast::SyntaxKind::GreaterThan) {
      if (angleDepth > 0) { --angleDepth; }
    }
    cursor.advance();
  }
  return limit;
}

void Parser::Impl::diagnoseMissingFieldMemberSemicolon(size_t start, size_t end) const {
  if (start >= end || kindAt(start) != ast::SyntaxKind::Identifier) { return; }

  TokenCursor colonCursor = tokenCursorAt(start + 1);
  const size_t colon = consumeBalancedUntil(colonCursor, end, ast::SyntaxKind::Colon);
  if (colon >= end) { return; }

  int32_t parenDepth = 0;
  int32_t bracketDepth = 0;
  int32_t braceDepth = 0;
  int32_t angleDepth = 0;
  TokenCursor cursor = tokenCursorAt(colon + 1);
  TokenCursor::ScopedSplitMode splitMode(cursor);
  while (cursor.position() + 1 < end) {
    const size_t index = cursor.position();
    const ast::SyntaxKind kind = cursor.peek();

    if (parenDepth == 0 && bracketDepth == 0 && braceDepth == 0 && angleDepth == 0 &&
        kind == ast::SyntaxKind::Identifier && kindAt(index + 1) == ast::SyntaxKind::Colon) {
      diagnosticEngine.report<diagnostics::DiagID::MissingSemicolon>(tokenAt(index).getLocation(),
                                                                     tokenLabel(tokenAt(index)));
      return;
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
        ++angleDepth;
        break;
      case ast::SyntaxKind::GreaterThan:
        if (angleDepth > 0) { --angleDepth; }
        break;
      default:
        break;
    }
    cursor.advance();
  }
}

void Parser::Impl::diagnoseNamedTypeBody(size_t bodyOpen, size_t bodyClose,
                                         ast::SyntaxKind kind) const {
  bool previousClassMemberWasGetter = false;
  size_t cursor = bodyOpen + 1;
  while (cursor < bodyClose) {
    const size_t memberStart = cursor;
    cursor = skipOuterAttributePrefix(cursor, bodyClose);

    const size_t modifiersStart = cursor;
    while (cursor < bodyClose && isMemberModifier(kindAt(cursor))) { ++cursor; }
    const size_t modifiersEnd = cursor;
    if (cursor >= bodyClose) { break; }

    const ast::SyntaxKind head = kindAt(cursor);
    const size_t memberEnd = consumeMemberBoundary(cursor, bodyClose);
    TokenCursor semiCursor = tokenCursorAt(cursor);
    const size_t semi = consumeBalancedUntil(semiCursor, memberEnd, ast::SyntaxKind::Semicolon);
    TokenCursor bodyCursor = tokenCursorAt(cursor);
    const size_t body = consumeBalancedUntil(bodyCursor, memberEnd, ast::SyntaxKind::LeftBrace);

    if (modifiersStart < modifiersEnd) {
      diagnoseDeclarationModifierGroup(modifiersStart, modifiersEnd);
    }

    if (isNamedTypeDeclarationHead(head)) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(cursor).getLocation());
    }

    if ((kind == ast::SyntaxKind::ClassDecl || kind == ast::SyntaxKind::StructDecl) &&
        head == ast::SyntaxKind::Identifier) {
      diagnoseMissingFieldMemberSemicolon(cursor, memberEnd);
    }

    if ((kind == ast::SyntaxKind::ClassDecl || kind == ast::SyntaxKind::StructDecl) &&
        head == ast::SyntaxKind::FnKeyword) {
      size_t abstractIndex = modifiersEnd;
      if (modifierGroupContains(modifiersStart, modifiersEnd, ast::SyntaxKind::AbstractKeyword,
                                abstractIndex) &&
          body < memberEnd && (semi >= memberEnd || body < semi)) {
        diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
            tokenAt(body).getLocation());
      }
    }

    if (kind == ast::SyntaxKind::ClassDecl) {
      if (head == ast::SyntaxKind::SetKeyword && !previousClassMemberWasGetter) {
        diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
            tokenAt(cursor).getLocation());
      }
      previousClassMemberWasGetter = head == ast::SyntaxKind::GetKeyword;
    }

    if (kind == ast::SyntaxKind::InterfaceDecl) {
      if (head == ast::SyntaxKind::InitKeyword || head == ast::SyntaxKind::DeinitKeyword) {
        diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
            tokenAt(cursor).getLocation());
      }

      if ((head == ast::SyntaxKind::FnKeyword || head == ast::SyntaxKind::GetKeyword ||
           head == ast::SyntaxKind::SetKeyword) &&
          body < memberEnd && (semi >= memberEnd || body < semi)) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(tokenAt(body).getLocation(),
                                                                    ";"_zc);
      }

      if (head == ast::SyntaxKind::TypeKeyword && semi >= memberEnd) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(memberEnd),
                                                                    ";"_zc);
      }
    }

    if (kind == ast::SyntaxKind::EnumDeclaration) {
      if (body < memberEnd) {
        diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
            tokenAt(body).getLocation());
      }
      TokenCursor equalsCursor = tokenCursorAt(cursor);
      const size_t equals = consumeBalancedUntil(equalsCursor, memberEnd, ast::SyntaxKind::Equals);
      if (equals < memberEnd &&
          (equals + 1 >= memberEnd || kindAt(equals + 1) == ast::SyntaxKind::Comma ||
           kindAt(equals + 1) == ast::SyntaxKind::RightBrace)) {
        diagnosticEngine.report<diagnostics::DiagID::ExpressionExpected>(diagnosticLoc(equals + 1));
      }
    }

    cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
  }
}

ast::NodeId Parser::Impl::makeEmptyClassMemberList(ParserSyntaxFactory& builder,
                                                   source::SourceRange range) const {
  zc::Vector<ast::NodeId> members;
  return builder.makeClassMemberList(zc::mv(range), static_cast<uint16_t>(members.size()),
                                     builder.makeList(members.asPtr()));
}

ast::NodeId Parser::Impl::makeEmptyEnumVariantList(ParserSyntaxFactory& builder,
                                                   source::SourceRange range) const {
  zc::Vector<ast::NodeId> variants;
  return builder.makeEnumVariantList(zc::mv(range), static_cast<uint16_t>(variants.size()),
                                     builder.makeList(variants.asPtr()));
}

ast::NodeId Parser::Impl::parseClassMemberList(ParserSyntaxFactory& builder, size_t bodyOpen,
                                               size_t bodyClose, ast::SyntaxKind parentKind) const {
  zc::Vector<ast::NodeId> members;
  bool previousWasGetter = false;
  size_t cursor = bodyOpen + 1;

  while (cursor < bodyClose) {
    const size_t memberStart = cursor;
    cursor = skipOuterAttributePrefix(cursor, bodyClose);
    if (cursor != memberStart) {
      diagnosticEngine.report<diagnostics::DiagID::AttributeRequiresSupportedTarget>(
          tokenAt(memberStart).getLocation());
    }

    if (isUnsupportedVisibilityModifierSpelling(cursor, bodyClose)) {
      diagnosticEngine.report<diagnostics::DiagID::UnsupportedVisibilityModifierSpelling>(
          tokenAt(cursor).getLocation(), tokenLabel(tokenAt(cursor)));
    }

    // Parse modifier group.
    const size_t modifiersStart = cursor;
    while (cursor < bodyClose && isMemberModifier(kindAt(cursor))) { ++cursor; }
    const size_t modifiersEnd = cursor;
    if (cursor >= bodyClose) { break; }

    // Detect modifier flags.
    bool isStatic = false;
    bool isMutating = false;
    size_t mutatingIdx = modifiersEnd;
    uint8_t visibility = 0;  // Default
    size_t foundIdx = 0;
    if (modifierGroupContains(modifiersStart, modifiersEnd, ast::SyntaxKind::StaticKeyword,
                              foundIdx)) {
      isStatic = true;
    }
    if (modifierGroupContains(modifiersStart, modifiersEnd, ast::SyntaxKind::MutatingKeyword,
                              mutatingIdx)) {
      isMutating = true;
    }
    if (modifierGroupContains(modifiersStart, modifiersEnd, ast::SyntaxKind::PublicKeyword,
                              foundIdx)) {
      visibility = 1;  // Public
    } else if (modifierGroupContains(modifiersStart, modifiersEnd, ast::SyntaxKind::PrivateKeyword,
                                     foundIdx)) {
      visibility = 2;  // Private
    } else if (modifierGroupContains(modifiersStart, modifiersEnd,
                                     ast::SyntaxKind::ProtectedKeyword, foundIdx)) {
      visibility = 3;  // Protected
    }

    if (modifiersStart < modifiersEnd) {
      diagnoseDeclarationModifierGroup(modifiersStart, modifiersEnd);
    }

    const ast::SyntaxKind head = kindAt(cursor);
    const size_t memberEnd = consumeMemberBoundary(cursor, bodyClose);
    size_t memberContentEnd = memberEnd;
    if (memberContentEnd > cursor && (kindAt(memberContentEnd - 1) == ast::SyntaxKind::Comma ||
                                      kindAt(memberContentEnd - 1) == ast::SyntaxKind::Semicolon)) {
      --memberContentEnd;
    }

    if (parentKind == ast::SyntaxKind::InterfaceDecl && head != ast::SyntaxKind::FnKeyword &&
        head != ast::SyntaxKind::GetKeyword && head != ast::SyntaxKind::SetKeyword &&
        head != ast::SyntaxKind::TypeKeyword) {
      diagnosticEngine.report<diagnostics::DiagID::InterfaceMemberExpected>(
          tokenAt(cursor).getLocation());
      cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
      continue;
    }
    if (head == ast::SyntaxKind::Semicolon) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(cursor).getLocation());
      cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
      continue;
    }

    // Find body brace within member range.
    TokenCursor bodyCursor = tokenCursorAt(cursor);
    const size_t bodyBrace =
        consumeBalancedUntil(bodyCursor, memberContentEnd, ast::SyntaxKind::LeftBrace);

    // Find semicolon within member range.
    TokenCursor semiCursor = tokenCursorAt(cursor);
    const size_t semi = consumeBalancedUntil(semiCursor, memberEnd, ast::SyntaxKind::Semicolon);

    // Run existing diagnostics for this member.
    if (isNamedTypeDeclarationHead(head)) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(cursor).getLocation());
    }

    if (parentKind == ast::SyntaxKind::StandaloneImplDecl &&
        head == ast::SyntaxKind::AliasKeyword) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(cursor).getLocation());
    }

    if ((parentKind == ast::SyntaxKind::ClassDecl || parentKind == ast::SyntaxKind::StructDecl) &&
        head == ast::SyntaxKind::Identifier) {
      diagnoseMissingFieldMemberSemicolon(cursor, memberEnd);
    }

    if (parentKind == ast::SyntaxKind::ClassDecl) {
      if (head == ast::SyntaxKind::SetKeyword && !previousWasGetter) {
        diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
            tokenAt(cursor).getLocation());
      }
      previousWasGetter = head == ast::SyntaxKind::GetKeyword;
    }

    // Build AST node based on head token.
    if (isUnsupportedStatementKeyword(head) && !shouldSuppressDiagnostic(cursor)) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(cursor).getLocation());
    }
    const bool isConstructor =
        head == ast::SyntaxKind::InitKeyword ||
        (head == ast::SyntaxKind::Identifier && isSoftKeyword(cursor, "init"_zc));
    const bool isDestructor =
        head == ast::SyntaxKind::DeinitKeyword ||
        (head == ast::SyntaxKind::Identifier && isSoftKeyword(cursor, "deinit"_zc));
    const bool isInitOrDeinit = isConstructor || isDestructor;
    // `mutating` only qualifies a method, getter, or setter. A mutating
    // constructor/destructor or a mutating field/associated type is invalid;
    // reject it on the modifier token rather than silently dropping it.
    const bool isCallableMember = head == ast::SyntaxKind::FnKeyword ||
                                  head == ast::SyntaxKind::GetKeyword ||
                                  head == ast::SyntaxKind::SetKeyword;
    if (isMutating && !isCallableMember) {
      diagnosticEngine.report<diagnostics::DiagID::MutatingModifierRequiresMethod>(
          tokenAt(mutatingIdx).getLocation());
    }
    if (isCallableMember || isInitOrDeinit) {
      // Method / getter / setter.
      size_t nameIndex = memberEnd;
      if (isInitOrDeinit) {
        nameIndex = cursor;  // init/deinit is the name itself.
      } else {
        for (size_t i = cursor + 1; i < memberContentEnd; ++i) {
          if (kindAt(i) == ast::SyntaxKind::LeftParen) { break; }
          if (isFunctionNameToken(kindAt(i))) {
            nameIndex = i;
            break;
          }
        }
      }

      // Find parameter list.
      ast::NodeId typeParams;
      size_t openParen = memberEnd;
      size_t openParenSearch = isInitOrDeinit ? cursor + 1 : nameIndex + 1;
      if (openParenSearch < memberContentEnd &&
          kindAt(openParenSearch) == ast::SyntaxKind::LessThan) {
        if (isInitOrDeinit) {
          diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
              tokenAt(openParenSearch).getLocation());
          cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
          continue;
        }
        typeParams = parseTypeParameters(builder, openParenSearch, memberContentEnd);
        TokenCursor angleCursor = tokenCursorAt(openParenSearch);
        openParenSearch = consumeBalancedAngleList(angleCursor, memberContentEnd)
                              ? angleCursor.position()
                              : memberContentEnd;
      }
      for (size_t i = openParenSearch; i < memberContentEnd; ++i) {
        if (kindAt(i) == ast::SyntaxKind::LeftParen) {
          openParen = i;
          break;
        }
      }

      ast::NodeId paramsId;
      if (openParen < memberContentEnd) {
        const size_t closeParen = findMatchingRightParen(openParen, memberContentEnd);
        paramsId = parseFunctionParameterList(builder, openParen, closeParen,
                                              CallableParameterContext::Member);
      } else if (isInitOrDeinit) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(cursor + 1),
                                                                    "("_zc);
        cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
        continue;
      } else {
        zc::Vector<ast::NodeId> emptyParams;
        paramsId = builder.makeFunctionParameterList(rangeFor(nameIndex, nameIndex), 0,
                                                     builder.makeList(emptyParams.asPtr()));
      }

      // Find return type after arrow.
      ast::NodeId retTy;
      ast::NodeId raisesTy;
      if (openParen < memberContentEnd) {
        const size_t closeParen = findMatchingRightParen(openParen, memberContentEnd);
        TokenCursor arrowCursor = tokenCursorAt(closeParen + 1);
        const size_t arrow =
            consumeBalancedTypeUntil(arrowCursor, memberContentEnd, ast::SyntaxKind::Arrow);
        TokenCursor raisesCursor = tokenCursorAt(closeParen + 1);
        const size_t raises = consumeBalancedTypeUntil(raisesCursor, memberContentEnd,
                                                       ast::SyntaxKind::RaisesKeyword);
        if (arrow < memberContentEnd) {
          size_t retEnd = raises < memberContentEnd ? raises : memberContentEnd;
          if (bodyBrace < memberContentEnd && bodyBrace < retEnd) { retEnd = bodyBrace; }
          retTy = parseTypeRange(builder, arrow + 1, retEnd);
        }
        if (raises < memberContentEnd) {
          const size_t raisesEnd = bodyBrace < memberContentEnd ? bodyBrace : memberContentEnd;
          raisesTy = parseTypeRange(builder, raises + 1, raisesEnd);
        }
      }

      // Parse body block if present.
      ast::NodeId body;
      if (bodyBrace < memberContentEnd && (semi >= memberEnd || bodyBrace < semi)) {
        body = parseBlock(builder, bodyBrace, memberContentEnd);
      }
      if (isInitOrDeinit && !body) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(memberEnd),
                                                                    "{"_zc);
        cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
        continue;
      }

      if (nameIndex < memberEnd) {
        if (isConstructor) {
          members.add(builder.makeConstructorDecl(rangeFor(memberStart, memberEnd),
                                                  internIdent(builder, nameIndex), paramsId,
                                                  raisesTy, body, visibility));
        } else if (isDestructor) {
          members.add(builder.makeDestructorDecl(rangeFor(memberStart, memberEnd),
                                                 internIdent(builder, nameIndex), paramsId,
                                                 raisesTy, body, visibility));
        } else {
          const uint8_t methodMode = isStatic ? (isMutating ? uint8_t{3} : uint8_t{1})
                                              : (isMutating ? uint8_t{2} : uint8_t{0});
          members.add(builder.makeMethodDecl(rangeFor(memberStart, memberEnd),
                                             internIdent(builder, nameIndex), paramsId, typeParams,
                                             retTy, raisesTy, body, methodMode, visibility));
        }
      }
    } else if (head == ast::SyntaxKind::TypeKeyword) {
      // Associated type members belong to interfaces (declaration) and impl
      // blocks (assignment) per Ch.09 and the classMember/structMember/implMember
      // grammar rules; a class, struct, or error body has no such element.
      if (parentKind != ast::SyntaxKind::InterfaceDecl &&
          parentKind != ast::SyntaxKind::StandaloneImplDecl) {
        diagnosticEngine.report<diagnostics::DiagID::AssociatedTypeMemberNotAllowed>(
            tokenAt(cursor).getLocation());
        cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
        continue;
      }
      // Associated type declaration.
      size_t nameIndex = memberEnd;
      for (size_t i = cursor + 1; i < memberContentEnd; ++i) {
        if (kindAt(i) == ast::SyntaxKind::Identifier) {
          nameIndex = i;
          break;
        }
      }

      ast::NodeId bounds;
      ast::NodeId defaultTy;
      ast::NodeId typeParams;

      if (nameIndex < memberEnd) {
        size_t constraintSearchStart = nameIndex + 1;
        if (constraintSearchStart < memberContentEnd &&
            kindAt(constraintSearchStart) == ast::SyntaxKind::LessThan) {
          typeParams = parseTypeParameters(builder, constraintSearchStart, memberContentEnd);
          TokenCursor angleCursor = tokenCursorAt(constraintSearchStart);
          constraintSearchStart = consumeBalancedAngleList(angleCursor, memberContentEnd)
                                      ? angleCursor.position()
                                      : memberContentEnd;
        }

        // Find colon and equals within the rest of the member.
        size_t colonPos = memberContentEnd;
        size_t equalsPos = memberContentEnd;
        TokenCursor equalsCursor = tokenCursorAt(constraintSearchStart);
        equalsPos =
            consumeBalancedTypeUntil(equalsCursor, memberContentEnd, ast::SyntaxKind::Equals);
        TokenCursor colonCursor = tokenCursorAt(constraintSearchStart);
        colonPos = consumeBalancedTypeUntil(colonCursor, memberContentEnd, ast::SyntaxKind::Colon);
        if (equalsPos < memberContentEnd && colonPos > equalsPos) { colonPos = memberContentEnd; }

        if (parentKind == ast::SyntaxKind::StandaloneImplDecl) {
          // implMember permits only an associated type assignment
          // (`type Name = Type;`): the `=` is mandatory and a bound clause is
          // not part of the assignment form.
          if (colonPos < memberContentEnd) {
            diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(colonPos),
                                                                        "="_zc);
            cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
            continue;
          }
          if (equalsPos >= memberContentEnd) {
            diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(
                diagnosticLoc(memberContentEnd), "="_zc);
            cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
            continue;
          }
        }

        if (colonPos < memberContentEnd) {
          const size_t boundEnd = equalsPos < memberContentEnd ? equalsPos : memberContentEnd;
          bounds = parseAssociatedTypeBoundList(builder, colonPos + 1, boundEnd);
        }
        if (equalsPos < memberContentEnd) {
          size_t defaultEnd = memberContentEnd;
          if (defaultEnd > equalsPos + 1 && kindAt(defaultEnd - 1) == ast::SyntaxKind::Semicolon) {
            --defaultEnd;
          }
          defaultTy = parseTypeRange(builder, equalsPos + 1, defaultEnd);
        }

        members.add(builder.makeAssociatedTypeDecl(rangeFor(memberStart, memberEnd),
                                                   internIdent(builder, nameIndex), typeParams,
                                                   bounds, defaultTy));
      }

      if (parentKind == ast::SyntaxKind::InterfaceDecl && semi >= memberEnd) {
        diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(memberEnd),
                                                                    ";"_zc);
      }
    } else if (head == ast::SyntaxKind::Identifier || head == ast::SyntaxKind::MutKeyword ||
               head == ast::SyntaxKind::LetKeyword || head == ast::SyntaxKind::ConstKeyword) {
      // Field declaration: [mut|let|const] name: Ty [= init]
      const size_t nameIndex =
          (head == ast::SyntaxKind::MutKeyword || head == ast::SyntaxKind::LetKeyword ||
           head == ast::SyntaxKind::ConstKeyword)
              ? cursor + 1
              : cursor;

      // Find colon after name.
      size_t colonPos = memberContentEnd;
      for (size_t i = nameIndex + 1; i < memberContentEnd; ++i) {
        const ast::SyntaxKind k = kindAt(i);
        if (k == ast::SyntaxKind::Colon) {
          colonPos = i;
          break;
        }
        if (k == ast::SyntaxKind::Equals || k == ast::SyntaxKind::Semicolon) { break; }
      }

      ast::NodeId ty;
      ast::NodeId init;

      // Find equals for an initializer independently of an optional type.
      size_t equalsPos = memberContentEnd;
      const size_t equalsSearchLimit = bodyBrace < memberContentEnd ? bodyBrace : memberContentEnd;
      for (size_t i = nameIndex + 1; i < equalsSearchLimit; ++i) {
        if (kindAt(i) == ast::SyntaxKind::Equals) {
          equalsPos = i;
          break;
        }
      }

      if (colonPos < memberContentEnd) {
        // Type range ends at equals, body brace, or member end.
        size_t tyEnd = equalsPos < memberContentEnd ? equalsPos : memberContentEnd;
        if (bodyBrace < memberContentEnd && bodyBrace > colonPos && bodyBrace < tyEnd) {
          tyEnd = bodyBrace;
        }
        ty = parseTypeRange(builder, colonPos + 1, tyEnd);
      }

      if (equalsPos < memberContentEnd) {
        size_t initEnd = memberContentEnd;
        if (initEnd > equalsPos + 1 && kindAt(initEnd - 1) == ast::SyntaxKind::Semicolon) {
          --initEnd;
        }
        init = parseExpressionRange(builder, equalsPos + 1, initEnd);
      }

      const bool isMut = head == ast::SyntaxKind::MutKeyword;

      if (head == ast::SyntaxKind::ConstKeyword) {
        // The classMember and implMember grammar rules admit a `const` member
        // only through constDeclarationList, whose items carry an initializer.
        // struct/error bodies do not yet define value-member grammar (their
        // `let`/`const` members are a parser-only surface pending Ch.08
        // grammar), so the requirement is not enforced there.
        if ((parentKind == ast::SyntaxKind::ClassDecl ||
             parentKind == ast::SyntaxKind::StandaloneImplDecl) &&
            equalsPos >= memberContentEnd) {
          diagnosticEngine.report<diagnostics::DiagID::ConstInitializerRequired>(
              tokenAt(cursor).getLocation());
          cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
          continue;
        }
        members.add(builder.makeClassConstDecl(rangeFor(memberStart, memberEnd),
                                               internIdent(builder, nameIndex), ty, init, isStatic,
                                               visibility));
      } else {
        members.add(builder.makeFieldDecl(rangeFor(memberStart, memberEnd),
                                          internIdent(builder, nameIndex), ty, init, isMut,
                                          isStatic, visibility));
      }
    }

    cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
  }

  return builder.makeClassMemberList(rangeFor(bodyOpen, bodyClose + 1),
                                     static_cast<uint16_t>(members.size()),
                                     builder.makeList(members.asPtr()));
}

ast::NodeId Parser::Impl::parseEnumVariantList(ParserSyntaxFactory& builder, size_t bodyOpen,
                                               size_t bodyClose) const {
  zc::Vector<ast::NodeId> variants;
  size_t cursor = bodyOpen + 1;

  while (cursor < bodyClose) {
    const size_t memberStart = cursor;
    cursor = skipOuterAttributePrefix(cursor, bodyClose);
    if (cursor != memberStart) {
      diagnosticEngine.report<diagnostics::DiagID::AttributeRequiresSupportedTarget>(
          tokenAt(memberStart).getLocation());
    }
    if (cursor >= bodyClose) { break; }

    const ast::SyntaxKind head = kindAt(cursor);
    const size_t memberEnd = consumeMemberBoundary(cursor, bodyClose);

    // Run enum-specific diagnostics.
    TokenCursor bodyCursor = tokenCursorAt(cursor);
    const size_t body = consumeBalancedUntil(bodyCursor, memberEnd, ast::SyntaxKind::LeftBrace);
    if (body < memberEnd) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(body).getLocation());
    }

    if (head == ast::SyntaxKind::Identifier) {
      const size_t nameIndex = cursor;

      // Determine variant form by looking at what follows the name.
      size_t afterName = cursor + 1;
      // Skip to next meaningful token.
      while (afterName < memberEnd && kindAt(afterName) == ast::SyntaxKind::Identifier) {
        ++afterName;
      }

      // Check for discriminant: `= value`.
      TokenCursor equalsCursor = tokenCursorAt(cursor);
      const size_t equals = consumeBalancedUntil(equalsCursor, memberEnd, ast::SyntaxKind::Equals);
      ast::NodeId discriminant;

      if (equals < memberEnd) {
        const size_t discStart = equals + 1;
        size_t discEnd = memberEnd;
        if (discEnd > discStart && (kindAt(discEnd - 1) == ast::SyntaxKind::Comma ||
                                    kindAt(discEnd - 1) == ast::SyntaxKind::Semicolon)) {
          --discEnd;
        }
        if (discStart < discEnd) {
          discriminant = parseExpressionRange(builder, discStart, discEnd);
        } else {
          diagnosticEngine.report<diagnostics::DiagID::ExpressionExpected>(
              diagnosticLoc(discStart));
        }
      }

      // Check for variant form.
      size_t openParen = memberEnd;
      for (size_t i = nameIndex + 1; i < memberEnd && i < equals; ++i) {
        if (kindAt(i) == ast::SyntaxKind::LeftParen) {
          openParen = i;
          break;
        }
      }

      size_t openBrace = memberEnd;
      for (size_t i = nameIndex + 1; i < memberEnd && i < equals; ++i) {
        if (kindAt(i) == ast::SyntaxKind::LeftBrace) {
          openBrace = i;
          break;
        }
      }

      if (openParen < memberEnd) {
        // Tuple variant: Name(ty1, ty2, ...)
        const size_t closeParen = findMatchingRightParen(openParen, memberEnd);
        zc::Vector<ast::NodeId> tys;
        if (closeParen < memberEnd) {
          // Parse comma-separated types within parens.
          size_t tyCursor = openParen + 1;
          while (tyCursor < closeParen) {
            while (tyCursor < closeParen && kindAt(tyCursor) == ast::SyntaxKind::Comma) {
              ++tyCursor;
            }
            if (tyCursor >= closeParen) { break; }

            // Find next comma at depth 0.
            size_t tyEnd = closeParen;
            int32_t angleDepth = 0;
            for (size_t i = tyCursor; i < closeParen; ++i) {
              const ast::SyntaxKind k = kindAt(i);
              if (k == ast::SyntaxKind::LessThan) {
                ++angleDepth;
              } else if (k == ast::SyntaxKind::GreaterThan) {
                if (angleDepth > 0) --angleDepth;
              } else if (angleDepth == 0 && k == ast::SyntaxKind::Comma) {
                tyEnd = i;
                break;
              }
            }

            const ast::NodeId ty = parseTypeRange(builder, tyCursor, tyEnd);
            if (ty) { tys.add(ty); }
            tyCursor = tyEnd < closeParen ? tyEnd + 1 : closeParen;
          }
        }

        variants.add(builder.makeTupleVariant(
            rangeFor(memberStart, memberEnd), internIdent(builder, nameIndex),
            static_cast<uint16_t>(tys.size()), builder.makeList(tys.asPtr()), discriminant));
      } else if (openBrace < memberEnd) {
        // The diagnostic above rejects named-field variants.
      } else {
        // Unit variant: Name [= disc]
        variants.add(builder.makeUnitVariant(rangeFor(memberStart, memberEnd),
                                             internIdent(builder, nameIndex), discriminant));
      }
    }

    cursor = memberEnd > memberStart ? memberEnd : memberStart + 1;
  }

  return builder.makeEnumVariantList(rangeFor(bodyOpen, bodyClose + 1),
                                     static_cast<uint16_t>(variants.size()),
                                     builder.makeList(variants.asPtr()));
}

size_t Parser::Impl::consumeNamedTypeDeclarationEnd(size_t start, size_t limit) const {
  RecoveryFrameScope recoveryFrame(*this, RecoveryContext::Declaration, start);
  size_t cursor = start + 1;
  while (cursor < limit && kindAt(cursor) != ast::SyntaxKind::EndOfFile &&
         kindAt(cursor) != ast::SyntaxKind::Identifier) {
    ++cursor;
  }
  if (cursor < limit && kindAt(cursor) != ast::SyntaxKind::EndOfFile) { ++cursor; }

  if (cursor < limit && kindAt(cursor) == ast::SyntaxKind::LessThan) {
    TokenCursor angleCursor = tokenCursorAt(cursor);
    cursor = consumeBalancedAngleList(angleCursor, limit) ? angleCursor.position() : limit;
  }

  while (cursor < limit) {
    const ast::SyntaxKind kind = kindAt(cursor);
    if (kind == ast::SyntaxKind::EndOfFile) { return recoveryFrame.finish(cursor); }
    if (kind == ast::SyntaxKind::LeftBrace) {
      return recoveryFrame.finish(consumeBracedBodyEnd(cursor, limit));
    }
    if (kind == ast::SyntaxKind::Semicolon) { return recoveryFrame.finish(cursor + 1); }

    ++cursor;
  }

  return recoveryFrame.finish(limit);
}

ast::NodeId Parser::Impl::parseNamedTypeDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                    size_t end, ast::SyntaxKind kind) const {
  size_t nameIndex = end;
  for (size_t index = start + 1; index < end; ++index) {
    if (kindAt(index) == ast::SyntaxKind::Identifier) {
      nameIndex = index;
      break;
    }
  }

  // Locate the generic parameter list only to advance the header cursor past
  // it (cursor math; no AST node is built here). The GenericParams node is
  // built once below, at source-preorder position, with the where clause known.
  bool hasTypeParameters = false;
  size_t headerCursor = nameIndex < end ? nameIndex + 1 : end;
  if (headerCursor < end && kindAt(headerCursor) == ast::SyntaxKind::LessThan) {
    hasTypeParameters = true;
    TokenCursor angleCursor = tokenCursorAt(headerCursor);
    headerCursor = consumeBalancedAngleList(angleCursor, end) ? angleCursor.position() : end;
  } else if (nameIndex < end) {
    diagnoseDeclarationTypeParameterSyntax(nameIndex + 1, end);
  }

  if (kind == ast::SyntaxKind::StructDecl && headerCursor < end &&
      kindAt(headerCursor) == ast::SyntaxKind::LeftParen) {
    if (!shouldSuppressDiagnostic(headerCursor)) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(headerCursor).getLocation());
    }
    return ast::NodeId();
  }

  TokenCursor bodyCursor = tokenCursorAt(headerCursor);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, end, ast::SyntaxKind::LeftBrace);
  const size_t headerEnd = bodyOpen < end ? bodyOpen : end;
  TokenCursor whereCursor = tokenCursorAt(headerCursor);
  const size_t where = consumeBalancedTypeIdentifierUntil(whereCursor, headerEnd, "where"_zc);
  const size_t heritageEnd = where < headerEnd ? where : headerEnd;

  // Parse the where clause first (cursor-only scan above found its range). The
  // WhereClause node has a later source position than the parameter list, so a
  // larger preorder id is correct. Interfaces carry their own heritage-before-
  // where grammar and do not accept a trailing clause here.
  ast::NodeId whereClause;
  if (where < headerEnd && kind != ast::SyntaxKind::InterfaceDecl) {
    whereClause = parseWhereClause(builder, where, headerEnd);
    if (!whereClause) { return ast::NodeId(); }
  } else if (where < headerEnd) {
    if (!shouldSuppressDiagnostic(where)) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          tokenAt(where).getLocation());
    }
    return ast::NodeId();
  }

  // Build the GenericParams node exactly once, before heritage and body so its
  // preorder id matches the source position. The previous code parsed it once
  // without the where clause and then again with it, orphaning the first node
  // set and tripping the binder whole-tree preorder invariant.
  ast::NodeId typeParams;
  if (hasTypeParameters) {
    typeParams = whereClause ? parseTypeParameters(builder, nameIndex + 1, end, whereClause)
                             : parseTypeParameters(builder, nameIndex + 1, end);
  } else if (whereClause) {
    zc::Vector<ast::NodeId> emptyParams;
    typeParams = builder.makeGenericParams(rangeFor(where, headerEnd), 0,
                                           builder.makeList(emptyParams.asPtr()), whereClause);
  }

  // Parse the heritage (class base or interface list) after the parameter list
  // so heritage nodes get their correct later preorder ids.
  ast::NodeId classBase;
  if (kind == ast::SyntaxKind::ClassDecl && headerCursor < heritageEnd) {
    if (kindAt(headerCursor) != ast::SyntaxKind::Colon || headerCursor + 1 >= heritageEnd) {
      diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
          diagnosticLoc(headerCursor));
      return ast::NodeId();
    }
    classBase = parseTypeRange(builder, headerCursor + 1, heritageEnd);
    if (!classBase) { return ast::NodeId(); }
  } else if ((kind == ast::SyntaxKind::StructDecl || kind == ast::SyntaxKind::EnumDeclaration) &&
             headerCursor < heritageEnd) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        diagnosticLoc(headerCursor));
    return ast::NodeId();
  }
  ast::NodeId ifaces;
  if (kind == ast::SyntaxKind::InterfaceDecl) {
    const size_t errorCountBeforeHeritage = diagnosticFacts.errorCount();
    ifaces = parseInterfaceHeritage(builder, headerCursor, heritageEnd);
    if (diagnosticFacts.errorCount() != errorCountBeforeHeritage) { return ast::NodeId(); }
  }

  // Run body diagnostics and build real member AST.
  ast::NodeId members;
  if (bodyOpen < end) {
    const size_t bodyClose = findMatchingRightBrace(bodyOpen, end);
    if (bodyClose < end) {
      diagnoseNamedTypeBody(bodyOpen, bodyClose, kind);
      if (kind == ast::SyntaxKind::EnumDeclaration) {
        members = parseEnumVariantList(builder, bodyOpen, bodyClose);
      } else {
        members = parseClassMemberList(builder, bodyOpen, bodyClose, kind);
      }
    }
  }

  if (kind == ast::SyntaxKind::ClassDecl) {
    ast::IdentId name;
    if (nameIndex < end) { name = internIdent(builder, nameIndex); }
    return builder.makeClassDecl(
        rangeFor(start, end), name, typeParams, classBase,
        members ? members : makeEmptyClassMemberList(builder, rangeFor(start, end)));
  } else if (kind == ast::SyntaxKind::StructDecl) {
    ast::IdentId name;
    if (nameIndex < end) { name = internIdent(builder, nameIndex); }
    return builder.makeStructDecl(
        rangeFor(start, end), name, typeParams,
        members ? members : makeEmptyClassMemberList(builder, rangeFor(start, end)));
  } else if (kind == ast::SyntaxKind::InterfaceDecl) {
    ast::IdentId name;
    if (nameIndex < end) { name = internIdent(builder, nameIndex); }
    return builder.makeInterfaceDecl(
        rangeFor(start, end), name, typeParams, ifaces,
        members ? members : makeEmptyClassMemberList(builder, rangeFor(start, end)));
  } else if (kind == ast::SyntaxKind::EnumDeclaration) {
    ast::IdentId name;
    if (nameIndex < end) { name = internIdent(builder, nameIndex); }
    return builder.makeEnumDeclaration(
        rangeFor(start, end), name, typeParams,
        members ? members : makeEmptyEnumVariantList(builder, rangeFor(start, end)));
  }
  return ast::NodeId();
}

ast::NodeId Parser::Impl::parseErrorDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                size_t end) const {
  size_t nameIndex = end;
  for (size_t index = start + 1; index < end; ++index) {
    if (kindAt(index) == ast::SyntaxKind::Identifier) {
      nameIndex = index;
      break;
    }
  }

  // Find body brace and reject unsupported header syntax before parsing members.
  ast::NodeId members;
  const size_t headerStart = nameIndex < end ? nameIndex + 1 : start + 1;
  TokenCursor bodyCursor = tokenCursorAt(headerStart);
  const size_t bodyOpen = consumeBalancedUntil(bodyCursor, end, ast::SyntaxKind::LeftBrace);
  if (headerStart < bodyOpen) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        diagnosticLoc(headerStart));
    return ast::NodeId();
  }
  if (bodyOpen < end) {
    const size_t bodyClose = findMatchingRightBrace(bodyOpen, end);
    if (bodyClose < end) {
      members = parseClassMemberList(builder, bodyOpen, bodyClose, ast::SyntaxKind::ErrorDecl);
    }
  }

  ast::IdentId name;
  if (nameIndex < end) { name = internIdent(builder, nameIndex); }
  return builder.makeErrorDecl(
      rangeFor(start, end), name,
      members ? members : makeEmptyClassMemberList(builder, rangeFor(start, end)));
}

ast::NodeId Parser::Impl::parseAliasDeclaration(ParserSyntaxFactory& builder, size_t start,
                                                size_t end) const {
  if (kindAt(start) == ast::SyntaxKind::TypeKeyword) {
    diagnosticEngine.report<diagnostics::DiagID::UnexpectedTokenExpected>(
        tokenAt(start).getLocation());
    return ast::NodeId();
  }

  size_t nameIndex = end;
  for (size_t index = start + 1; index < end; ++index) {
    if (kindAt(index) == ast::SyntaxKind::Identifier) {
      nameIndex = index;
      break;
    }
  }

  // Skip type parameter defaults before looking for the alias target delimiter.
  TokenCursor equalsCursor = tokenCursorAt(nameIndex < end ? nameIndex + 1 : start + 1);
  if (equalsCursor.position() < end && equalsCursor.peek() == ast::SyntaxKind::LessThan) {
    consumeBalancedAngleList(equalsCursor, end);
  }
  const size_t equals = consumeBalancedUntil(equalsCursor, end, ast::SyntaxKind::Equals);
  ast::IdentId name;
  if (nameIndex < end) { name = internIdent(builder, nameIndex); }
  ast::NodeId typeParams;
  if (nameIndex < end && nameIndex + 1 < equals &&
      kindAt(nameIndex + 1) == ast::SyntaxKind::LessThan) {
    typeParams = parseTypeParameters(builder, nameIndex + 1, equals);
  } else if (nameIndex < end) {
    diagnoseDeclarationTypeParameterSyntax(nameIndex + 1, equals);
  }
  if (end == 0 || kindAt(end - 1) != ast::SyntaxKind::Semicolon) {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(end), ";"_zc);
    return ast::NodeId();
  }
  if (equals < end) {
    const size_t errorCountBeforeTarget = diagnosticFacts.errorCount();
    const size_t targetEnd =
        end > equals + 1 && kindAt(end - 1) == ast::SyntaxKind::Semicolon ? end - 1 : end;
    const ast::NodeId target = parseTypeRange(builder, equals + 1, targetEnd);
    if (!target) {
      if (diagnosticFacts.errorCount() == errorCountBeforeTarget) {
        diagnosticEngine.report<diagnostics::DiagID::TypeExpected>(diagnosticLoc(equals + 1));
      }
      return ast::NodeId();
    }
    return builder.makeAliasDecl(rangeFor(start, end), name, typeParams, target);
  } else {
    diagnosticEngine.report<diagnostics::DiagID::ExpectedToken>(diagnosticLoc(nameIndex + 1),
                                                                "="_zc);
    return ast::NodeId();
  }
}

}  // namespace parser
}  // namespace compiler
}  // namespace zomlang
