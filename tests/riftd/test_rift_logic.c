// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Unit tests for RIFT pure logic helpers.
 */
#include <zebra.h>
#include <string.h>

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

	expect_bool("level-leaf2leaf-default-disallow",
		    rift_is_valid_level_adjacency(0, 0, 0, false), false);
	expect_bool("level-eastwest-nonleaf-allow",
		    rift_is_valid_level_adjacency(1, 1, 0, false), true);
	expect_bool("level-valid-up-one",
		    rift_is_valid_level_adjacency(1, 2, 0, false), true);
	expect_bool("level-valid-down-one",
		    rift_is_valid_level_adjacency(2, 1, 0, false), true);
	expect_bool("level-invalid-gap-two",
		    rift_is_valid_level_adjacency(0, 2, 0, false), false);
	expect_bool("level-leaf2leaf-supported",
		    rift_is_valid_level_adjacency(0, 0, 0, true), true);

	expect_bool("dir-northbound",
		    rift_neighbor_direction_from_levels(0, 1) ==
			    RIFT_DIR_NORTHBOUND,
		    true);
	expect_bool("dir-southbound",
		    rift_neighbor_direction_from_levels(2, 1) ==
			    RIFT_DIR_SOUTHBOUND,
		    true);
	expect_bool("dir-east-west",
		    rift_neighbor_direction_from_levels(1, 1) ==
			    RIFT_DIR_EAST_WEST,
		    true);
	expect_bool("flood-northbound-up",
		    rift_should_flood_tie_to_neighbor(RIFT_DIR_NORTHBOUND, true),
		    true);
	expect_bool("flood-northbound-down",
		    rift_should_flood_tie_to_neighbor(RIFT_DIR_NORTHBOUND, false),
		    false);
	expect_bool("flood-southbound-up",
		    rift_should_flood_tie_to_neighbor(RIFT_DIR_SOUTHBOUND, true),
		    false);
	expect_bool("flood-eastwest-up",
		    rift_should_flood_tie_to_neighbor(RIFT_DIR_EAST_WEST, true),
		    false);
	expect_bool("flood-prefix-southbound-up",
		    rift_should_flood_prefix_tie_to_neighbor(
			    RIFT_DIR_SOUTHBOUND, true),
		    true);
	expect_bool("flood-prefix-northbound-up",
		    rift_should_flood_prefix_tie_to_neighbor(
			    RIFT_DIR_NORTHBOUND, true),
		    false);
	expect_bool("flood-prefix-southbound-down",
		    rift_should_flood_prefix_tie_to_neighbor(
			    RIFT_DIR_SOUTHBOUND, false),
		    false);
	expect_bool("flood-learned-southbound-covered",
		    rift_should_flood_learned_prefix_southbound(
			    RIFT_DIR_SOUTHBOUND, true),
		    false);
	expect_bool("flood-learned-southbound-uncovered",
		    rift_should_flood_learned_prefix_southbound(
			    RIFT_DIR_SOUTHBOUND, false),
		    true);
	expect_bool("flood-learned-northbound-covered",
		    rift_should_flood_learned_prefix_southbound(
			    RIFT_DIR_NORTHBOUND, true),
		    false);
	expect_bool("flood-learned-northbound-uncovered",
		    rift_should_flood_learned_prefix_southbound(
			    RIFT_DIR_NORTHBOUND, false),
		    true);
	expect_bool("flood-learned-eastwest",
		    rift_should_flood_learned_prefix_southbound(
			    RIFT_DIR_EAST_WEST, false),
		    false);
	expect_bool("route-plane-leaf",
		    rift_preferred_route_plane(0, 0, true) ==
			    RIFT_DIR_NORTHBOUND,
		    true);
	expect_bool("route-plane-nonleaf-has-southbound",
		    rift_preferred_route_plane(1, 0, true) ==
			    RIFT_DIR_SOUTHBOUND,
		    true);
	expect_bool("route-plane-nonleaf-fallback-northbound",
		    rift_preferred_route_plane(2, 0, false) ==
			    RIFT_DIR_NORTHBOUND,
		    true);
	expect_bool("lie-state-streak-0",
		    rift_lie_state_for_valid_rx(0) == RIFT_LIE_ONE_WAY, true);
	expect_bool("lie-state-streak-1",
		    rift_lie_state_for_valid_rx(1) == RIFT_LIE_TWO_WAY, true);
	expect_bool("lie-state-streak-2",
		    rift_lie_state_for_valid_rx(2) == RIFT_LIE_THREE_WAY, true);
	expect_bool("lie-state-name", strcmp(rift_lie_state_name(RIFT_LIE_TWO_WAY),
					    "TwoWay") == 0,
		    true);
	expect_bool("lie-reason-name",
		    strcmp(rift_lie_reason_name(RIFT_LIE_REASON_HOLD_EXPIRED),
			   "HoldExpired") == 0,
		    true);

	printf("final tally: %s\n", fail ? "FAILED" : "ok");
	return fail;
}
