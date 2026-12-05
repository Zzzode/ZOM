// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/body/body-checker-context.h"

namespace zomlang::compiler::checker::body {

struct VerifiedBodyFactRequirementInventory::Impl final {
  Impl(identity::SemanticContextBrand semanticContext, identity::ModuleId module,
       const identity::Sha256Digest& sourceContentDigest,
       const binder::ParsedModuleReceipt& parsedModuleReceipt,
       zc::Vector<BodyFactFamilyCoverage>&& familyCoverage,
       zc::Vector<checked::NodeFactRequirement>&& nodeRequirements,
       zc::Vector<checked::DefinitionFactRequirement>&& definitionRequirements,
       zc::Vector<checked::CaptureFactRequirement>&& captureRequirements,
       zc::Vector<detail::BodyProductionSite>&& productionSites)
      : semanticContextValue(semanticContext),
        moduleValue(module),
        sourceContentDigestValue(sourceContentDigest),
        parsedModuleReceiptValue(parsedModuleReceipt),
        familyCoverageValues(zc::mv(familyCoverage)),
        nodeRequirementValues(zc::mv(nodeRequirements)),
        definitionRequirementValues(zc::mv(definitionRequirements)),
        captureRequirementValues(zc::mv(captureRequirements)),
        productionSiteValues(zc::mv(productionSites)) {}

  identity::SemanticContextBrand semanticContextValue;
  identity::ModuleId moduleValue;
  identity::Sha256Digest sourceContentDigestValue;
  binder::ParsedModuleReceipt parsedModuleReceiptValue;
  zc::Vector<BodyFactFamilyCoverage> familyCoverageValues;
  zc::Vector<checked::NodeFactRequirement> nodeRequirementValues;
  zc::Vector<checked::DefinitionFactRequirement> definitionRequirementValues;
  zc::Vector<checked::CaptureFactRequirement> captureRequirementValues;
  zc::Vector<detail::BodyProductionSite> productionSiteValues;
};

}  // namespace zomlang::compiler::checker::body
