// Copyright (c) 2026 Zode.Z. All rights reserved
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

#include "compiler/ownership/facts/loan-access.h"

namespace zomlang::compiler::ownership::facts::reference_detail {

zc::Maybe<size_t> dereferenceIndex(const mir::MirPlace& place) {
  for (size_t i = 0; i < place.projections().size(); ++i) {
    if (place.projections()[i].kind() == mir::MirProjectionKind::Dereference) return i;
  }
  return zc::none;
}

zc::Vector<ResolvedAccess> LoanAccesses::resolve(
    const mir::MirPlace& place, ReferenceUse site,
    zc::ArrayPtr<const MirEventKey> throughLoans) const {
  zc::Vector<ResolvedAccess> resolved;
  ZC_IF_SOME(deref, dereferenceIndex(place)) {
    site.projections = place.projections();
    zc::Vector<mir::MirLocalId> parameters;
    const auto issues = reachingLoans(body, predecessors, site, identities, evidence,
                                      LoanTrace::Immediate, parameters);
    for (const auto parameter : parameters) {
      const auto& root = body.locals[parameter.ordinal() - 1];
      if (root.type != place.projections()[deref].inputType()) continue;
      zc::Vector<mir::MirProjection> projections;
      for (const auto& projection : place.projections().slice(deref)) {
        projections.add(projection.clone());
      }
      zc::Vector<MirEventKey> path;
      path.addAll(throughLoans);
      resolved.add(ResolvedAccess{
          mir::MirPlace(parameter, root.type, zc::mv(projections), place.resultType()),
          zc::mv(path)});
    }
    for (const auto& issue : issues) {
      if (throughLoans.findFirst(issue) != zc::none) continue;
      const auto& point = issue.location.point.beforeStatementValue();
      const auto& block = body.blocks[point.block.ordinal() - 1];
      const auto& borrowed = block.statements[point.ordinal].borrowCreationValue().source;
      if (borrowed.resultType() != place.projections()[deref].resultType()) continue;
      zc::Vector<MirEventKey> path;
      path.addAll(throughLoans);
      path.add(issue);
      auto sources = resolve(borrowed, {point.block, point.ordinal, borrowed.local()}, path);
      for (auto& source : sources) {
        zc::Vector<mir::MirProjection> projections;
        for (const auto& projection : source.place.projections()) {
          projections.add(projection.clone());
        }
        for (size_t index = deref + 1; index < place.projections().size(); ++index) {
          projections.add(place.projections()[index].clone());
        }
        resolved.add(ResolvedAccess{mir::MirPlace(source.place.local(), source.place.rootType(),
                                                  zc::mv(projections), place.resultType()),
                                    zc::mv(source.throughLoans)});
      }
    }
  }
  if (resolved.empty()) {
    zc::Vector<MirEventKey> path;
    path.addAll(throughLoans);
    resolved.add(ResolvedAccess{place.clone(), zc::mv(path)});
  }
  return resolved;
}

zc::Vector<MirEventKey> LoanAccesses::moveOrigins(ReferenceUse site,
                                                  zc::Vector<mir::MirLocalId>& inputs) const {
  return reachingLoans(body, predecessors, site, identities, evidence, LoanTrace::Immediate,
                       inputs);
}

bool LoanAccesses::conflicts(const LoanFact& loan,
                             zc::ArrayPtr<const ResolvedAccess> requested) const {
  const auto& point = loan.issue.location.point.beforeStatementValue();
  const auto sources = resolve(loan.source.place,
                               ReferenceUse{point.block, point.ordinal, loan.source.place.local()});
  for (const auto& access : requested) {
    if (access.throughLoans.contains(loan.issue)) continue;
    for (const auto& source : sources) {
      if (placesConflict(access.place, source.place)) return true;
    }
  }
  return false;
}

}  // namespace zomlang::compiler::ownership::facts::reference_detail
