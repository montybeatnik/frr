// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Unit tests for RIFT TIE decision logic.
 */
#include <zebra.h>

#include <string.h>

#include "riftd/rift_tie.h"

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

static void expect_action(const char *name, enum rift_tie_update_action got,
			  enum rift_tie_update_action expected)
{
	if (got == expected) {
		printf("%s: ok\n", name);
		return;
	}

	printf("%s: failed (got=%s expected=%s)\n", name,
	       rift_tie_update_action_name(got),
	       rift_tie_update_action_name(expected));
	fail = 1;
}

int main(int argc, char **argv)
{
	struct rift_tie_key k1 = {.originator = 1, .type = RIFT_TIE_TYPE_NODE, .tie_nr = 0};
	struct rift_tie_key k2 = {.originator = 1, .type = RIFT_TIE_TYPE_NODE, .tie_nr = 0};
	struct rift_tie_key k3 = {.originator = 2, .type = RIFT_TIE_TYPE_NODE, .tie_nr = 0};

	(void)argc;
	(void)argv;

	expect_bool("key-equal", rift_tie_key_equal(&k1, &k2), true);
	expect_bool("key-different", rift_tie_key_equal(&k1, &k3), false);

	expect_action("decide-add",
		      rift_tie_update_decide(false, 0, 0, 1, 100),
		      RIFT_TIE_ACT_ADD);
	expect_action("decide-replace-newer-seq",
		      rift_tie_update_decide(true, 10, 100, 11, 100),
		      RIFT_TIE_ACT_REPLACE);
	expect_action("decide-ignore-older-seq",
		      rift_tie_update_decide(true, 10, 100, 9, 100),
		      RIFT_TIE_ACT_IGNORE);
	expect_action("decide-refresh-same-seq-new-lifetime",
		      rift_tie_update_decide(true, 10, 100, 10, 99),
		      RIFT_TIE_ACT_REFRESH);
	expect_action("decide-ignore-same",
		      rift_tie_update_decide(true, 10, 100, 10, 100),
		      RIFT_TIE_ACT_IGNORE);

	expect_bool("action-name", strcmp(rift_tie_update_action_name(RIFT_TIE_ACT_REPLACE),
					"Replace") == 0, true);

	printf("final tally: %s\n", fail ? "FAILED" : "ok");
	return fail;
}
