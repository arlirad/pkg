#include "constraint.h"
#include "http_limit.h"
#include "version.h"

#include <assert.h>
#include <string.h>

static struct pkg_version parse(const char* text) {
    struct pkg_version value;

    assert(pkg_version_parse(text, &value));

    return value;
}

static void expect_bad_version(const char* text) {
    struct pkg_version value;

    assert(!pkg_version_parse(text, &value));
}

static void test_valid_versions() {
    const char* valid[] = {
        "0.0.0",
        "1.2.3",
        "10.20.30",
        "1.0.0-0",
        "1.0.0-alpha",
        "1.0.0-alpha.1",
        "1.0.0-alpha.beta",
        "1.0.0-beta",
        "1.0.0-beta.2",
        "1.0.0-beta.11",
        "1.0.0-rc.1",
        "1.0.0+build.7",
        "1.0.0-rc.1+build.7",
        "1.0.0-x-y-z.--",
    };

    for (size_t index = 0; index < sizeof valid / sizeof valid[0]; ++index) {
        const struct pkg_version value = parse(valid[index]);

        assert(value.major == (unsigned) (index == 0 ? 0 : value.major));
    }

    const struct pkg_version full = parse("1.0.0-rc.1+build.7");

    assert(strcmp(full.prerelease, "rc.1") == 0);
    assert(strcmp(full.build, "build.7") == 0);
}

static void test_invalid_versions() {
    const char* invalid[] = {
        "",       "1",        "1.0",        "01.0.0",      "1.01.0",   "1.0.01",
        "1.0.0-", "1.0.0-01", "1.0.0-a..b", "1.0.0-a_b",   "1.0.0+",   "1.0.0-a+",
        "v1.0.0", "-1.0.0",   "1.0.0 ",     "1.0.0-rc..1", "1.0.0++x",
    };

    for (size_t index = 0; index < sizeof invalid / sizeof invalid[0]; ++index) {
        expect_bad_version(invalid[index]);
    }
}

static int compare(const char* left, const char* right) {
    const struct pkg_version first  = parse(left);
    const struct pkg_version second = parse(right);

    return pkg_version_compare(&first, &second);
}

static void test_order() {
    // The chain from SemVer 2.0.0 section 11.
    const char* chain[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
                           "1.0.0-beta",  "1.0.0-beta.2",  "1.0.0-beta.11",
                           "1.0.0-rc.1",  "1.0.0"};

    for (size_t index = 0; index + 1 < sizeof chain / sizeof chain[0]; ++index) {
        const struct pkg_version left  = parse(chain[index]);
        const struct pkg_version right = parse(chain[index + 1]);

        assert(pkg_version_compare(&left, &right) < 0);
        assert(pkg_version_compare(&right, &left) > 0);
        assert(pkg_version_compare(&left, &left) == 0);
    }

    // Numeric identifiers compare numerically, alphanumeric lexically.
    assert(compare("1.0.0-2", "1.0.0-10") < 0);

    // Build metadata does not affect precedence.
    assert(compare("1.0.0+a", "1.0.0+b") == 0);

    assert(compare("1.0.1", "1.0.0") > 0);
}

static struct pkg_constraint constraint(const char* text) {
    struct pkg_constraint value;

    assert(pkg_constraint_parse(text, &value));

    return value;
}

static int allows(const char* text, const char* version) {
    const struct pkg_constraint range   = constraint(text);
    const struct pkg_version    subject = parse(version);

    return pkg_constraint_satisfied(&range, &subject);
}

static void test_constraints() {
    assert(allows("1.2.3", "1.2.3"));
    assert(!allows("1.2.3", "1.2.4"));
    assert(allows("=1.2.3", "1.2.3"));

    assert(allows(">=1.2.0, <2.0.0", "1.2.0"));
    assert(allows(">=1.2.0, <2.0.0", "1.9.9"));
    assert(!allows(">=1.2.0, <2.0.0", "2.0.0"));
    assert(!allows(">=1.2.0, <2.0.0", "1.1.9"));

    assert(allows("  >=1.0.0  ", "1.0.0"));
    assert(allows(">1.0.0", "1.0.1"));
    assert(!allows(">1.0.0", "1.0.0"));
    assert(allows("<=2.0.0", "2.0.0"));
    assert(!allows("<=2.0.0", "2.0.1"));

    // A prerelease sorts before its release, so >=1.0.0 excludes it.
    assert(!allows(">=1.0.0", "1.0.0-rc.1"));
    assert(allows(">=1.0.0-rc.1", "1.0.0-rc.1"));
}

static void test_invalid_constraints() {
    const char* invalid[] = {
        "",       ",",   ">=1.0.0,",        ",>=1.0.0", "~1.0.0",
        "^1.0.0", "1.0", ">=1.0.0,,<2.0.0", "=>1.0.0",
    };

    for (size_t index = 0; index < sizeof invalid / sizeof invalid[0]; ++index) {
        struct pkg_constraint value;

        assert(!pkg_constraint_parse(invalid[index], &value));
    }
}

static void test_names() {
    const char* valid[] = {"hello", "libfoo-bar", "a", "9lives", "x+1", "a.b_c-d"};

    for (size_t index = 0; index < sizeof valid / sizeof valid[0]; ++index) {
        assert(pkg_valid_name(valid[index]));
    }

    const char* invalid[] = {"", "-x", ".x", "_x", "a b", "a/b", "a\\b", "ä"};

    for (size_t index = 0; index < sizeof invalid / sizeof invalid[0]; ++index) {
        assert(!pkg_valid_name(invalid[index]));
    }
}

static void test_http_archive_limit(void) {
    const unsigned long long limit = PKG_HTTP_ARCHIVE_LIMIT;

    assert(pkg_http_accept_body(0, 0));
    assert(pkg_http_accept_body(0, limit));
    assert(pkg_http_accept_body(limit, 0));
    assert(!pkg_http_accept_body(0, limit + 1));
    assert(!pkg_http_accept_body(limit, 1));
    assert(!pkg_http_accept_body(limit + 1, 0));
    assert(!pkg_http_accept_body(limit - 1, 2));
    assert(pkg_http_accept_body(limit - 1, 1));
}

int main() {
    test_valid_versions();
    test_invalid_versions();
    test_order();
    test_constraints();
    test_invalid_constraints();
    test_names();

    test_http_archive_limit();

    return 0;
}
