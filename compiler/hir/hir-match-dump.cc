// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-dump.h"

namespace zomlang::compiler::hir::detail {

namespace {

zc::StringPtr patternName(HirMatchPatternKind kind) {
  switch (kind) {
    case HirMatchPatternKind::Wildcard:
      return "wildcard"_zc;
    case HirMatchPatternKind::Binding:
      return "binding"_zc;
    case HirMatchPatternKind::Literal:
      return "literal"_zc;
    case HirMatchPatternKind::Tuple:
      return "tuple"_zc;
    case HirMatchPatternKind::Struct:
      return "struct"_zc;
    case HirMatchPatternKind::Enum:
      return "enum"_zc;
  }
  ZC_UNREACHABLE
}

class MatchDump final {
public:
  MatchDump(const VerifiedHirModule& hir, const checker::CheckerIdentityAuthority& identities,
            const type::SemanticTypeStore& types, zc::Vector<char>& output)
      : module(hir.module()), identities(identities), types(types), output(output) {}

  bool appendType(zc::StringPtr label, identity::SemanticTypeId type) {
    const auto lookup = types.get(type);
    if (!lookup.is<type::SemanticTypeLookup>()) return false;
    append(output, label);
    append(output, zc::encodeHex(lookup.get<type::SemanticTypeLookup>().key().bytes()));
    return true;
  }

  bool pattern(const HirMatchPattern& record, bool child) {
    append(output, patternName(record.kind));
    if (child) append(output, zc::str(" index=", record.index));
    if (!appendType(" type="_zc, record.type) || !appendDefinition(" def="_zc, record.definition) ||
        !appendDefinition(" variant="_zc, record.variant) ||
        !appendDefinition(" field="_zc, record.field)) {
      return false;
    }
    if (record.local.isValid()) {
      append(output, zc::str(" local=", record.local.ordinal()));
      if (record.mutableBinding) append(output, " mut"_zc);
    }
    if (record.tagType.isValid() && !appendType(" tag-type="_zc, record.tagType)) return false;
    ZC_IF_SOME(value, record.value) {
      const auto encoded =
          checker::signature::SignatureFactsCanonicalCodec::encodeCanonicalConstValueFromAuthority(
              value, module, identities, types);
      if (encoded == zc::none) return false;
      append(output, " value="_zc);
      append(output, zc::encodeHex(ZC_ASSERT_NONNULL(encoded).asPtr()));
    }
    for (const auto& element : record.children) {
      append(output, " ["_zc);
      if (!pattern(element, true)) return false;
      append(output, "]"_zc);
    }
    return true;
  }

  template <typename Match>
  bool matches(zc::ArrayPtr<const Match> records, zc::StringPtr label) {
    for (const auto& match : records) {
      append(output, label);
      append(output,
             zc::str(" h", match.node.ordinal(), " scrutinee=h", match.scrutinee.ordinal()));
      if (!appendType(" scrutinee-type="_zc, match.scrutineeType)) return false;
      if constexpr (requires { match.type; }) {
        if (!appendType(" type="_zc, match.type)) return false;
      }
      append(output, "\n"_zc);
      for (const auto& arm : match.arms) {
        append(output, "  when "_zc);
        if (!pattern(arm.pattern, false)) return false;
        if (arm.guard.isValid()) append(output, zc::str(" guard=h", arm.guard.ordinal()));
        append(output, zc::str(" body=h", arm.body.ordinal(), "\n"));
      }
      if (match.defaultArm.isValid()) {
        append(output, zc::str("  default body=h", match.defaultArm.ordinal(), "\n"));
      }
    }
    return true;
  }

private:
  bool appendDefinition(zc::StringPtr label, identity::DefId definition) {
    if (!definition.isValid()) return true;
    const auto found = identities.definition(definition);
    if (found == zc::none) return false;
    append(output, label);
    append(output, zc::encodeHex(ZC_ASSERT_NONNULL(found).key().encode().asPtr()));
    return true;
  }

  identity::ModuleId module;
  const checker::CheckerIdentityAuthority& identities;
  const type::SemanticTypeStore& types;
  zc::Vector<char>& output;
};

}  // namespace

bool dumpHirMatchAndArrays(const VerifiedHirModule& hir,
                           const checker::CheckerIdentityAuthority& identities,
                           const type::SemanticTypeStore& types, zc::Vector<char>& output) {
  MatchDump dump(hir, identities, types, output);
  for (const auto& array : hir.arrayAggregates()) {
    append(output, zc::str("array-aggregate h", array.node.ordinal()));
    if (!dump.appendType(" type="_zc, array.type)) return false;
    for (const auto element : array.elements) {
      append(output, zc::str(" element=h", element.ordinal()));
    }
    append(output, "\n"_zc);
  }
  if (!dump.matches(hir.matchExpressions(), "match-expression"_zc) ||
      !dump.matches(hir.matchStatements(), "match-statement"_zc)) {
    return false;
  }
  for (const auto& loop : hir.forInStatements()) {
    append(output, zc::str("for-in h", loop.node.ordinal(), " collection=h",
                           loop.collection.ordinal(), " body=h", loop.body.ordinal()));
    if (!dump.appendType(" array-type="_zc, loop.arrayType) ||
        !dump.appendType(" index-type="_zc, loop.indexType) ||
        !dump.appendType(" bool-type="_zc, loop.boolType)) {
      return false;
    }
    append(output, " pattern="_zc);
    if (!dump.pattern(loop.pattern, false)) return false;
    append(output, "\n"_zc);
  }
  return true;
}

}  // namespace zomlang::compiler::hir::detail
