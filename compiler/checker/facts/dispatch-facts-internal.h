// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "compiler/checker/facts/dispatch-facts.h"

namespace zomlang::compiler::checker::dispatch::detail {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;
bool sameBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept;
zc::Maybe<checked::CoercionAdjustment> cloneCoercion(
    const zc::Maybe<checked::CoercionAdjustment>& adjustment);

}  // namespace zomlang::compiler::checker::dispatch::detail
