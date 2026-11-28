#pragma once

#include "cx/solver/incompatibility.hpp"

#include <string>
#include <vector>

namespace cx::solver {

/// Explains why `root` (the final derived incompatibility) makes solving impossible,
/// using PubGrub's linear error format.
std::string explain(const std::vector<Incompatibility>& incompatibilities, IncompatId root,
                    const DependencyProvider& provider);

/// One-line description of an incompatibility ("foo 1.0.0 depends on bar ^2").
std::string describe(const Incompatibility& incompatibility, const DependencyProvider& provider);

} // namespace cx::solver
