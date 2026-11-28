#pragma once

#include "cx/solver/provider.hpp"

#include <map>
#include <string>
#include <variant>

namespace cx::solver {

struct Solution {
    /// The selected version of every package, the root included.
    std::map<PackageId, Version> versions;
};

/// The constraints cannot be satisfied. `report` explains why, in plain language.
struct NoSolution {
    std::string report;
};

/// A solve that ran to completion. "No solution" is a valid outcome, so
/// Result's error channel only carries provider failures (fetch errors etc.).
using SolveOutcome = std::variant<Solution, NoSolution>;

/// Runs PubGrub.
Result<SolveOutcome> solve(DependencyProvider& provider, const Version& root_version);

} // namespace cx::solver
