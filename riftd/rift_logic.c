// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - pure logic helpers for unit testing.
 */
#include "riftd/rift_logic.h"

bool rift_should_drop_replay(uint32_t rx_count, uint32_t last_rx_seq,
			     uint32_t rx_seq)
{
	if (rx_count == 0)
		return false;

	return rx_seq <= last_rx_seq;
}

bool rift_should_age_out(bool is_up, time_t last_rx, time_t now,
			 uint16_t hold_time)
{
	if (!is_up || last_rx <= 0)
		return false;

	return (now - last_rx) > hold_time;
}

bool rift_is_valid_level_adjacency(uint8_t local_level, uint8_t remote_level,
				   uint8_t leaf_level, bool leaf_2_leaf_ok)
{
	uint8_t diff;

	/* RFC 9692, Section 6.1 "minimally valid" LIE condition 6:
	 * - non-leaf nodes can only form adjacency one level away,
	 * - leaf-to-leaf requires explicit support (6.8.9).
	 */
	if (local_level == leaf_level && remote_level == leaf_level &&
	    !leaf_2_leaf_ok)
		return false;

	diff = (local_level > remote_level) ? (local_level - remote_level)
					    : (remote_level - local_level);
	return diff <= 1;
}

enum rift_neighbor_direction
rift_neighbor_direction_from_levels(uint8_t local_level, uint8_t remote_level)
{
	/* RFC 9692 uses level ordering to distinguish northbound/southbound
	 * flooding and SPF planes (Sections 6.3 and 6.4).
	 */
	if (remote_level > local_level)
		return RIFT_DIR_NORTHBOUND;
	if (remote_level < local_level)
		return RIFT_DIR_SOUTHBOUND;
	return RIFT_DIR_EAST_WEST;
}

bool rift_should_flood_tie_to_neighbor(enum rift_neighbor_direction direction,
				       bool neighbor_is_up)
{
	/* RFC 9692 Section 6.3.1:
	 * northbound flooding uses neighbors above this node.
	 */
	return neighbor_is_up && direction == RIFT_DIR_NORTHBOUND;
}

bool rift_should_flood_prefix_tie_to_neighbor(
	enum rift_neighbor_direction direction, bool neighbor_is_up)
{
	/* RFC 9692 Section 6.4:
	 * positive-disaggregation/prefix information is advertised southbound.
	 */
	return neighbor_is_up && direction == RIFT_DIR_SOUTHBOUND;
}

bool rift_should_flood_learned_prefix_southbound(
	enum rift_neighbor_direction source_direction,
	bool covered_by_local_aggregate)
{
	/* RFC 9692 Section 6.4:
	 * downward distribution carries aggregates by default; specifics are
	 * sent as positive disaggregation where needed.
	 */
	if (source_direction != RIFT_DIR_NORTHBOUND &&
	    source_direction != RIFT_DIR_SOUTHBOUND)
		return false;

	return !covered_by_local_aggregate;
}

enum rift_neighbor_direction rift_preferred_route_plane(uint8_t local_level,
							uint8_t leaf_level,
							bool has_southbound)
{
	/* RFC 9692 route-plane intent (high-level):
	 * - leaves route via northbound parents,
	 * - non-leaf nodes prefer southbound child reachability where present,
	 *   and can fall back northbound when needed.
	 */
	if (local_level == leaf_level)
		return RIFT_DIR_NORTHBOUND;

	return has_southbound ? RIFT_DIR_SOUTHBOUND : RIFT_DIR_NORTHBOUND;
}

enum rift_lie_state rift_lie_state_for_valid_rx(uint32_t valid_rx_streak)
{
	/* RFC 9692 Section 6.2.1 defines an LIE FSM with OneWay and ThreeWay
	 * states; we keep an explicit intermediate TwoWay scaffolding state
	 * during bring-up to make transition debugging visible.
	 */
	if (valid_rx_streak == 0)
		return RIFT_LIE_ONE_WAY;
	if (valid_rx_streak == 1)
		return RIFT_LIE_TWO_WAY;
	return RIFT_LIE_THREE_WAY;
}

const char *rift_lie_state_name(enum rift_lie_state state)
{
	switch (state) {
	case RIFT_LIE_ONE_WAY:
		return "OneWay";
	case RIFT_LIE_TWO_WAY:
		return "TwoWay";
	case RIFT_LIE_THREE_WAY:
		return "ThreeWay";
	}

	return "Unknown";
}

const char *rift_lie_reason_name(enum rift_lie_transition_reason reason)
{
	switch (reason) {
	case RIFT_LIE_REASON_NONE:
		return "None";
	case RIFT_LIE_REASON_VALID_HELLO:
		return "ValidHello";
	case RIFT_LIE_REASON_HOLD_EXPIRED:
		return "HoldExpired";
	}

	return "Unknown";
}
