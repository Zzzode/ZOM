// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

struct MatchArmNodes final {
  ast::NodeId pattern;
  ast::NodeId guard;
  ast::NodeId body;
};

MatchArmNodes matchArmNodes(const ast::Node& arm) {
  const auto& words = arm.payload.words;
  if (arm.kind == ast::SyntaxKind::MatchArmExpr) {
    return {ast::NodeId(words[ast::kMatchArmExprPatternWord]),
            ast::NodeId(words[ast::kMatchArmExprGuardWord]),
            ast::NodeId(words[ast::kMatchArmExprBodyWord])};
  }
  return {ast::NodeId(words[ast::kMatchArmStmtPatternWord]),
          ast::NodeId(words[ast::kMatchArmStmtGuardWord]),
          ast::NodeId(words[ast::kMatchArmStmtBodyWord])};
}

ast::NodeId armReturnValue(const ast::Tree& tree, ast::NodeId body) {
  if (!tree.contains(body)) return {};
  if (tree.node(body).kind == ast::SyntaxKind::BlockStmt) {
    const auto& words = tree.node(body).payload.words;
    const ast::NodeList statements{words[ast::kBlockStmtStmtsFirstWord],
                                   words[ast::kBlockStmtStmtsSizeWord]};
    if (statements.size != 1) return {};
    body = tree.list(statements)[0];
    if (tree.node(body).kind == ast::SyntaxKind::StatementListItem) {
      body = ast::NodeId(tree.node(body).payload.words[ast::kStatementListItemItemWord]);
    }
  }
  if (!tree.contains(body) || tree.node(body).kind != ast::SyntaxKind::ReturnStmt) return {};
  return ast::NodeId(tree.node(body).payload.words[ast::kReturnStmtValueWord]);
}

}  // namespace

MatchFactProfile matchFactProfile(const ast::Tree& tree, ast::NodeId node) {
  const auto& syntax = tree.node(node);
  const bool expression = syntax.kind == ast::SyntaxKind::MatchExpr;
  const auto& words = syntax.payload.words;
  const ast::NodeId scrutinee(
      words[expression ? ast::kMatchExprScrutineeWord : ast::kMatchStmtScrutineeWord]);
  if (!tree.contains(scrutinee)) return MatchFactProfile::RecursivePatterns;
  const auto scrutineeKind = tree.node(scrutinee).kind;
  if (scrutineeKind != ast::SyntaxKind::IdentExpr &&
      (!expression || scrutineeKind != ast::SyntaxKind::BoolLiteral)) {
    return MatchFactProfile::RecursivePatterns;
  }
  const ast::NodeList arms{
      words[expression ? ast::kMatchExprArmsFirstWord : ast::kMatchStmtArmsFirstWord],
      words[expression ? ast::kMatchExprArmsSizeWord : ast::kMatchStmtArmsSizeWord]};
  if (!tree.contains(arms) || arms.size < 2 || (expression && arms.size > 3)) {
    return MatchFactProfile::RecursivePatterns;
  }

  bool hasFalse = false;
  bool hasTrue = false;
  size_t index = 0;
  for (const auto arm : tree.list(arms)) {
    const auto nodes = matchArmNodes(tree.node(arm));
    const auto value = expression ? nodes.body : armReturnValue(tree, nodes.body);
    if (!tree.contains(nodes.pattern) || tree.contains(nodes.guard) || !tree.contains(value) ||
        !isScalarLiteral(tree.node(value).kind)) {
      return MatchFactProfile::RecursivePatterns;
    }
    const auto& pattern = tree.node(nodes.pattern);
    if (!expression) {
      if (pattern.kind != ast::SyntaxKind::EnumPattern ||
          pattern.payload.words[ast::kEnumPatternArgsSizeWord] != 0) {
        return MatchFactProfile::RecursivePatterns;
      }
    } else if (index < 2) {
      if (pattern.kind != ast::SyntaxKind::LiteralPattern) {
        return MatchFactProfile::RecursivePatterns;
      }
      const ast::NodeId literal(pattern.payload.words[ast::kLiteralPatternLiteralWord]);
      if (!tree.contains(literal) || tree.node(literal).kind != ast::SyntaxKind::BoolLiteral) {
        return MatchFactProfile::RecursivePatterns;
      }
      const bool value = tree.node(literal).payload.words[ast::kBoolLiteralValueWord] != 0;
      hasTrue |= value;
      hasFalse |= !value;
    } else if (pattern.kind != ast::SyntaxKind::WildcardPattern) {
      return MatchFactProfile::RecursivePatterns;
    }
    ++index;
  }
  if (!expression) return MatchFactProfile::UnitEnumDispatch;
  return hasTrue && hasFalse ? MatchFactProfile::BooleanSelect
                             : MatchFactProfile::RecursivePatterns;
}

CheckOutcome BodyCheckingContext::checkMatch(const BodyProductionSite& site, TypeHint expectedType,
                                             TypeHint& producedType) {
  const auto& match = syntaxTree.node(site.node);
  const auto& words = match.payload.words;
  const bool expression = match.kind == ast::SyntaxKind::MatchExpr;
  const ast::NodeId scrutinee(
      words[expression ? ast::kMatchExprScrutineeWord : ast::kMatchStmtScrutineeWord]);
  const ast::NodeList arms{
      words[expression ? ast::kMatchExprArmsFirstWord : ast::kMatchStmtArmsFirstWord],
      words[expression ? ast::kMatchExprArmsSizeWord : ast::kMatchStmtArmsSizeWord]};
  if (auto result = checkNode(scrutinee); !result.matched()) return result;
  const auto type = typeOf(scrutinee);
  const auto owner = enclosingBodyOwner(input.boundModule, site.node);
  if (type == zc::none || owner == zc::none) return rejectUnsupported(site);
  const auto ordinal = definitionPreorder(input.boundModule, ZC_ASSERT_NONNULL(owner));
  if (ordinal == zc::none) return rejectUnsupported(site);

  const auto boolType = internPrimitiveKind(input, type::semantic::PrimitiveKind::Bool);
  const auto profile = matchFactProfile(syntaxTree, site.node);
  const auto patternStart = patterns.size();
  if (profile == MatchFactProfile::BooleanSelect && type != boolType) {
    return BodyCheckingResult(attachRecoveryLedger(
        rejectMatchScrutineePatternMismatch(site, ZC_ASSERT_NONNULL(ordinal),
                                            ZC_ASSERT_NONNULL(type),
                                            checked::CheckerDisplayArgument(checked::TypeDisplayArg{
                                                ZC_ASSERT_NONNULL(boolType), {}})),
        input, factStoreBrands));
  }
  zc::Vector<ast::NodeId> unguarded;
  for (const auto arm : syntaxTree.list(arms)) {
    const auto nodes = matchArmNodes(syntaxTree.node(arm));
    if (profile == MatchFactProfile::BooleanSelect) {
      const auto& pattern = syntaxTree.node(nodes.pattern);
      if (pattern.kind == ast::SyntaxKind::LiteralPattern) {
        const ast::NodeId literal(pattern.payload.words[ast::kLiteralPatternLiteralWord]);
        if (auto result = checkExpr(literal, boolType); !result.matched()) return result;
      }
      continue;
    }
    if (auto result =
            checkPattern(nodes.pattern, ZC_ASSERT_NONNULL(type), ZC_ASSERT_NONNULL(ordinal));
        !result.matched()) {
      return result;
    }
    if (syntaxTree.contains(nodes.guard)) {
      if (auto result = checkExpr(nodes.guard, boolType); !result.matched()) return result;
      const auto guardType = typeOf(nodes.guard);
      if (guardType == zc::none) return rejectUnsupported(site);
      if (guardType != boolType) {
        const auto guardSite = siteFor(nodes.guard);
        const auto& blame = guardSite != zc::none ? ZC_ASSERT_NONNULL(guardSite) : site;
        return BodyCheckingResult(
            attachRecoveryLedger(rejectConditionMustBeBool(blame, ZC_ASSERT_NONNULL(ordinal),
                                                           ZC_ASSERT_NONNULL(guardType)),
                                 input, factStoreBrands));
      }
    } else {
      unguarded.add(nodes.pattern);
    }
  }
  if (profile != MatchFactProfile::BooleanSelect) {
    if (auto result = checkMatchCoverage(site, ZC_ASSERT_NONNULL(type), ZC_ASSERT_NONNULL(ordinal),
                                         unguarded.asPtr());
        !result.matched()) {
      return result;
    }
  }
  for (size_t index = patternStart; index < patterns.size(); ++index) {
    const auto& pattern = patterns[index].value;
    const auto& constructor = pattern.constructor.variant();
    if (!constructor.is<checked::LiteralPattern>()) continue;
    const auto tag = constructor.get<checked::LiteralPattern>().value.tag();
    using LiteralTag = signature::CanonicalConstValueTag;
    if (tag == LiteralTag::Bool || tag == LiteralTag::Integer || tag == LiteralTag::Char) {
      continue;
    }
    ZC_IF_SOME(patternSite, siteFor(pattern.node)) { return rejectUnsupported(patternSite); }
  }
  if (profile == MatchFactProfile::UnitEnumDispatch) {
    while (patterns.size() > patternStart) patterns.removeLast();
  }

  // Every arm starts from the pre-match role map; after the arms the binding
  // role map is the intersection of all arm outcomes so a role that one arm
  // clears cannot leak after the match.
  const auto rolePre = snapshotBindingRoles();
  zc::Vector<BindingRoleEntry> roleJoin;
  bool haveRoleJoin = false;
  for (const auto arm : syntaxTree.list(arms)) {
    const auto nodes = matchArmNodes(syntaxTree.node(arm));
    restoreBindingRoles(rolePre.asPtr());
    if (!expression) {
      if (auto result = checkNode(nodes.body); !result.matched()) return result;
    } else {
      const auto hint = expectedType != zc::none ? expectedType : producedType;
      if (auto result = checkExpr(nodes.body, hint); !result.matched()) return result;
      const auto armType = typeOf(nodes.body);
      if (armType == zc::none) return rejectUnsupported(site);
      if (hint != zc::none && hint != armType) {
        const auto bodySite = siteFor(nodes.body);
        const auto& blame = bodySite != zc::none ? ZC_ASSERT_NONNULL(bodySite) : site;
        return BodyCheckingResult(attachRecoveryLedger(
            rejectTypeMismatch(blame, ZC_ASSERT_NONNULL(ordinal), ZC_ASSERT_NONNULL(hint),
                               ZC_ASSERT_NONNULL(armType)),
            input, factStoreBrands));
      }
      producedType = armType;
    }
    if (!haveRoleJoin) {
      roleJoin = snapshotBindingRoles();
      haveRoleJoin = true;
    } else {
      // Intersect the current arm outcome with the accumulated join.
      intersectBindingRoles(roleJoin.asPtr());
      roleJoin = snapshotBindingRoles();
    }
  }
  if (haveRoleJoin) restoreBindingRoles(roleJoin.asPtr());
  return {};
}

CheckOutcome BodyCheckingContext::checkForIn(ast::NodeId node) {
  const auto& words = syntaxTree.node(node).payload.words;
  const ast::NodeId binding(words[ast::kForInStatementBindingWord]);
  const ast::NodeId collection(words[ast::kForInStatementExpressionWord]);
  if (auto result = checkNode(collection); !result.matched()) return result;
  const auto patternSite = siteFor(binding);
  const auto collectionType = typeOf(collection);
  if (patternSite == zc::none) return checkLoopFlow(node);
  const auto& site = ZC_ASSERT_NONNULL(patternSite);
  if (collectionType == zc::none) return rejectUnsupported(site);
  const auto data = lookupTypeData(input, ZC_ASSERT_NONNULL(collectionType));
  if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::FixedArrayTypeData>()) {
    return rejectUnsupported(site);
  }
  const auto owner = enclosingBodyOwner(input.boundModule, node);
  if (owner == zc::none) return rejectUnsupported(site);
  const auto ordinal = definitionPreorder(input.boundModule, ZC_ASSERT_NONNULL(owner));
  if (ordinal == zc::none) return rejectUnsupported(site);
  const auto element = ZC_ASSERT_NONNULL(data).get<type::semantic::FixedArrayTypeData>().element;
  if (auto result = checkPattern(binding, element, ZC_ASSERT_NONNULL(ordinal), true);
      !result.matched()) {
    return result;
  }
  // Clear loop-varying roles before snapshot so the join cannot retain a role
  // re-created by a body assignment on a break/back-edge path.
  clearLoopVaryingRoles(node);
  const auto rolePre = snapshotBindingRoles();
  if (auto result = checkNode(ast::NodeId(words[ast::kForInStatementBodyWord]));
      !result.matched()) {
    return result;
  }
  intersectBindingRoles(rolePre.asPtr());
  return {};
}

CheckOutcome BodyCheckingContext::checkPattern(ast::NodeId node, identity::SemanticTypeId type,
                                               uint32_t ownerOrdinal, bool irrefutable) {
  const auto production = siteFor(node);
  if (production == zc::none) {
    return BodyCheckingResult(rejectInvariant(signature::CheckerInvariantKind::MissingRequiredFact,
                                              module, node.value, zc::none, node));
  }
  const auto& site = ZC_ASSERT_NONNULL(production);
  const auto& syntax = syntaxTree.node(node);
  const auto& words = syntax.payload.words;
  checked::PatternConstructor constructor(checked::WildcardPattern{});
  const auto rejectMismatch = [&](checked::CheckerDisplayArgument&& pattern) -> CheckOutcome {
    return BodyCheckingResult(attachRecoveryLedger(
        rejectMatchScrutineePatternMismatch(site, ownerOrdinal, type, zc::mv(pattern)), input,
        factStoreBrands));
  };
  const auto mismatch = [&](identity::SemanticTypeId other) {
    return rejectMismatch(checked::CheckerDisplayArgument(checked::TypeDisplayArg{other, {}}));
  };
  switch (syntax.kind) {
    case ast::SyntaxKind::IdentifierPattern:
    case ast::SyntaxKind::WildcardPattern:
      break;
    case ast::SyntaxKind::LiteralPattern: {
      if (irrefutable) return rejectUnsupported(site);
      const ast::NodeId literal(words[ast::kLiteralPatternLiteralWord]);
      if (auto result = checkExpr(literal, type); !result.matched()) return result;
      const auto actual = typeOf(literal);
      const auto fact = factEntry(literals.asPtr(), literal);
      if (actual == zc::none || fact == zc::none) return rejectUnsupported(site);
      if (actual != type) return mismatch(ZC_ASSERT_NONNULL(actual));
      constructor = checked::PatternConstructor(
          checked::LiteralPattern{ZC_ASSERT_NONNULL(fact).value.literal.clone()});
      break;
    }
    case ast::SyntaxKind::EnumPattern: {
      if (irrefutable) return rejectUnsupported(site);
      const auto resolved = resolveEnumPatternVariant(input, node, type);
      if (resolved.miss == EnumPatternMiss::kUnknownQualifier ||
          resolved.miss == EnumPatternMiss::kUnknownMember) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectEnumPatternName(site, ownerOrdinal, resolved, node, site.key.sourceSpan.clone()),
            input, factStoreBrands));
      }
      if (resolved.shape == zc::none) {
        for (auto parent = syntaxTree.parentOf(node); syntaxTree.contains(parent);
             parent = syntaxTree.parentOf(parent)) {
          const auto kind = syntaxTree.node(parent).kind;
          if (kind != ast::SyntaxKind::MatchStmt && kind != ast::SyntaxKind::MatchExpr) continue;
          ZC_IF_SOME(matchSite, siteFor(parent)) { return rejectUnsupported(matchSite); }
          break;
        }
        return rejectUnsupported(site);
      }
      const auto& variant = ZC_ASSERT_NONNULL(resolved.shape);
      if (variant.enumType != type) return mismatch(variant.enumType);
      const ast::NodeList arguments{words[ast::kEnumPatternArgsFirstWord],
                                    words[ast::kEnumPatternArgsSizeWord]};
      if (arguments.size != variant.payload.size()) return mismatch(variant.enumType);
      const auto children = syntaxTree.list(arguments);
      for (size_t index = 0; index < children.size(); ++index) {
        if (auto result = checkPattern(children[index], variant.payload[index], ownerOrdinal);
            !result.matched()) {
          return result;
        }
      }
      auto discriminant = signature::CanonicalInteger::fromScalar(
          signature::IntegerSign::NonNegative, variant.discriminant);
      literals.add(checked::LiteralFactMap::Entry{
          node,
          checked::CheckedLiteralFact{node,
                                      signature::CanonicalConstValue::integer(zc::mv(discriminant)),
                                      type, site.key.sourceSpan.clone()},
          {}});
      constructor = checked::PatternConstructor(checked::EnumVariantPattern{variant.variant});
      break;
    }
    case ast::SyntaxKind::TuplePattern: {
      const ast::NodeList elements{words[ast::kTuplePatternPatsFirstWord],
                                   words[ast::kTuplePatternPatsSizeWord]};
      const auto data = lookupTypeData(input, type);
      if (data == zc::none || !ZC_ASSERT_NONNULL(data).is<type::semantic::TupleTypeData>() ||
          ZC_ASSERT_NONNULL(data).get<type::semantic::TupleTypeData>().elements.size() !=
              elements.size) {
        zc::Vector<checked::PatternConstructor> patterns;
        patterns.add(checked::PatternConstructor(checked::TuplePattern{elements.size}));
        return rejectMismatch(
            checked::CheckerDisplayArgument(checked::PatternsDisplayArg{zc::mv(patterns)}));
      }
      const auto& tuple = ZC_ASSERT_NONNULL(data).get<type::semantic::TupleTypeData>();
      const auto children = syntaxTree.list(elements);
      for (size_t index = 0; index < children.size(); ++index) {
        if (auto result =
                checkPattern(children[index], tuple.elements[index], ownerOrdinal, irrefutable);
            !result.matched()) {
          return result;
        }
      }
      constructor = checked::PatternConstructor(checked::TuplePattern{elements.size});
      break;
    }
    case ast::SyntaxKind::StructPattern:
      if (irrefutable) return rejectUnsupported(site);
      if (auto result = checkStructPattern(site, type, ownerOrdinal, constructor);
          !result.matched()) {
        return result;
      }
      break;
    case ast::SyntaxKind::PatternProperty: {
      const ast::NodeId child(words[ast::kPatternPropertyPatWord]);
      if (syntaxTree.contains(child)) {
        if (auto result = checkPattern(child, type, ownerOrdinal); !result.matched()) return result;
      }
      break;
    }
    default:
      return rejectUnsupported(site);
  }

  checkedNodes.insert(node.value);
  recordNodeType(node, type);
  zc::Vector<checked::PatternBindingFact> bindings;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.node == node && definition.site.value().is<binder::PatternBindingSite>()) {
      bindings.add(checked::PatternBindingFact{definition.definition, type});
      break;
    }
  }
  patterns.add(checked::PatternFactMap::Entry{
      node,
      checked::CheckedPatternFact{
          node, type, zc::mv(constructor), zc::mv(bindings), {}, true, zc::none},
      {}});
  return {};
}

CheckOutcome BodyCheckingContext::checkStructPattern(const BodyProductionSite& site,
                                                     identity::SemanticTypeId type,
                                                     uint32_t ownerOrdinal,
                                                     checked::PatternConstructor& constructor) {
  const auto& words = syntaxTree.node(site.node).payload.words;
  const ast::NodeId path(words[ast::kStructPatternTyPathWord]);
  if (!syntaxTree.contains(path)) return rejectUnsupported(site);
  const auto& pathSyntax = syntaxTree.node(path);
  const ast::IdentList names{pathSyntax.payload.words[ast::kModulePathSegmentsFirstWord],
                             pathSyntax.payload.words[ast::kModulePathSegmentsSizeWord]};
  if (names.size != 1) return rejectUnsupported(site);
  const auto name = syntaxTree.ident(syntaxTree.identList(names)[0]);

  const auto data = lookupTypeData(input, type);
  const auto nominal =
      data != zc::none && ZC_ASSERT_NONNULL(data).is<type::semantic::NominalTypeData>()
          ? zc::Maybe<const type::semantic::NominalTypeData&>(
                ZC_ASSERT_NONNULL(data).get<type::semantic::NominalTypeData>())
          : zc::none;
  const auto definition = nominal != zc::none
                              ? input.identities.definition(ZC_ASSERT_NONNULL(nominal).definition)
                              : zc::none;
  if (definition == zc::none || ZC_ASSERT_NONNULL(definition).record().name() != name ||
      ZC_ASSERT_NONNULL(definition).record().kind() != identity::DefinitionKind::Struct) {
    auto writtenName = identity::DeclaredDefinitionName::fromSource(name);
    if (writtenName == zc::none) return rejectUnsupported(site);
    return BodyCheckingResult(attachRecoveryLedger(
        rejectMatchScrutineePatternMismatch(
            site, ownerOrdinal, type,
            checked::CheckerDisplayArgument(
                checked::DeclaredDefinitionNameDisplayArg{zc::mv(ZC_ASSERT_NONNULL(writtenName))})),
        input, factStoreBrands));
  }

  const ast::NodeList fields{words[ast::kStructPatternFieldsFirstWord],
                             words[ast::kStructPatternFieldsSizeWord]};
  const auto& shape = ZC_ASSERT_NONNULL(nominal);
  zc::Vector<identity::DefId> selected;
  for (const auto property : syntaxTree.list(fields)) {
    const auto& fieldNode = syntaxTree.node(property);
    const auto fieldName =
        syntaxTree.ident(ast::IdentId(fieldNode.payload.words[ast::kPatternPropertyNameWord]));
    const auto field = nominalFieldShape(input, shape, fieldName);
    const auto propertySite = siteFor(property);
    if (propertySite == zc::none) return rejectUnsupported(site);
    auto error = checked::CheckerErrorId::UnknownStructField();
    if (field != zc::none) {
      const auto& resolved = ZC_ASSERT_NONNULL(field);
      bool duplicate = false;
      for (const auto prior : selected) duplicate |= prior == resolved.definition;
      if (!duplicate) {
        selected.add(resolved.definition);
        members.add(checked::MemberFactMap::Entry{
            property,
            checked::CheckedMemberFact{property, type, resolved.definition, resolved.type,
                                       zc::none},
            {}});
        if (auto result = checkPattern(property, resolved.type, ownerOrdinal); !result.matched()) {
          return result;
        }
        continue;
      }
      error = checked::CheckerErrorId::DuplicateStructField();
    }
    ZC_IF_SOME(identifier, identity::SemanticIdentifier::fromSource(fieldName)) {
      zc::Vector<checked::CheckerDisplayArgument> arguments;
      arguments.add(
          checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{zc::mv(identifier)}));
      return BodyCheckingResult(
          attachRecoveryLedger(rejectAggregateLiteralField(ZC_ASSERT_NONNULL(propertySite),
                                                           ownerOrdinal, error, zc::mv(arguments)),
                               input, factStoreBrands));
    }
    return rejectUnsupported(site);
  }
  if (syntaxTree.contains(ast::NodeId(words[ast::kStructPatternRestWord]))) {
    return rejectUnsupported(site);
  }
  constructor = checked::PatternConstructor(checked::NominalPattern{shape.definition});
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
