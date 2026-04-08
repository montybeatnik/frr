// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Unit tests for RIFT pure logic helpers.
 */
#include <zebra.h>

#include "riftd/rift_logic.h"

static int fail;

static void expect_bool(const char *name, bool got, bool expected)
{
	if (got == expected) {
		printf("%s: ok\n", name);
		return;
	}

	printf("%s: failed (got=%s expected=%s)\n", name,
	       got ? "true" : "false", expected ? "true" : "false");
	fail = 1;
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;

	expect_bool("replay-first-packet",
		    rift_should_drop_replay(0, 0, 1), false);
	expect_bool("replay-increasing-seq",
		    rift_should_drop_replay(10, 100, 101), false);
	expect_bool("replay-equal-seq",
		    rift_should_drop_replay(10, 100, 100), true);
	expect_bool("replay-decreasing-seq",
		    rift_should_drop_replay(10, 100, 99), true);

	expect_bool("hold-down-peer",
		    rift_should_age_out(false, 100, 200, 3), false);
	expect_bool("hold-no-rx",
		    rift_should_age_out(true, 0, 200, 3), false);
	expect_bool("hold-within-threshold",
		    rift_should_age_out(true, 198, 200, 3), false);
	expect_bool("hold-equal-threshold",
		    rift_should_age_out(true, 197, 200, 3), false);
	expect_bool("hold-expired",
		    rift_should_age_out(true, 196, 200, 3), true);

	printf("final tally: %s\n", fail ? "FAILED" : "ok");
	return fail;
}
