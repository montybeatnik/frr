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
