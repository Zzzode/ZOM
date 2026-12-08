// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#pragma once

#include "zc/core/memory.h"

namespace zomlang::compiler::checker::checked {

struct CheckedFactsSourceRejected;
struct CheckedFactsVerificationInput;
struct CheckerFailureRef;

/// \brief One verified projection rejection carried by the local annotation diagnostic batch.
class VerifiedBodyProjectionFailure final {
public:
  ~VerifiedBodyProjectionFailure() noexcept(false);
  VerifiedBodyProjectionFailure(VerifiedBodyProjectionFailure&&) noexcept;
  VerifiedBodyProjectionFailure& operator=(VerifiedBodyProjectionFailure&&) noexcept;
  ZC_DISALLOW_COPY(VerifiedBodyProjectionFailure);

  ZC_NODISCARD static zc::Maybe<VerifiedBodyProjectionFailure> verify(
      CheckedFactsSourceRejected&& rejection, const CheckedFactsVerificationInput& input);
  ZC_NODISCARD const CheckerFailureRef& failure() const noexcept;

private:
  struct Impl;
  explicit VerifiedBodyProjectionFailure(zc::Own<Impl>&& impl) noexcept;
  zc::Own<Impl> impl;
};

}  // namespace zomlang::compiler::checker::checked
