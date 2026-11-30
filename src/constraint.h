#pragma once

#include "version.h"

/// Bound on the number of ANDed ranges in one constraint.  The prototype has no
/// bound; eight is far beyond anything a package should need.
#define PKG_CONSTRAINT_MAX_RANGES 8

enum pkg_operator {
    pkg_operator_equal,
    pkg_operator_greater,
    pkg_operator_greater_equal,
    pkg_operator_less,
    pkg_operator_less_equal,
};

struct pkg_range {
    enum pkg_operator   op;
    struct pkg_version version;
};

/// `range ("," range)*`, each `op? version`; a range without an operator is an
/// exact match.  `count == 0` means "no constraint".
struct pkg_constraint {
    int              count;
    struct pkg_range ranges[PKG_CONSTRAINT_MAX_RANGES];
};

/// Parse a constraint; prints a diagnostic and returns 0 on failure.
int pkg_constraint_parse(const char* text, struct pkg_constraint* out);

/// True when `version` satisfies every range.
int pkg_constraint_satisfied(const struct pkg_constraint* constraint,
                             const struct pkg_version*    version);
