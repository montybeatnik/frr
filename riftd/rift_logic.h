// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef FRR_RIFTD_RIFT_LOGIC_H
#define FRR_RIFTD_RIFT_LOGIC_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

enum rift_neighbor_direction {
	RIFT_DIR_INVALID = 0,
	RIFT_DIR_NORTHBOUND,
	RIFT_DIR_SOUTHBOUND,
	RIFT_DIR_EAST_WEST,
};

enum rift_lie_state {
	RIFT_LIE_ONE_WAY = 0,
	RIFT_LIE_TWO_WAY,
	RIFT_LIE_THREE_WAY,
};

enum rift_lie_transition_reason {
	RIFT_LIE_REASON_NONE = 0,
	RIFT_LIE_REASON_VALID_HELLO,
	RIFT_LIE_REASON_HOLD_EXPIRED,
};

bool rift_should_drop_replay(uint32_t rx_count, uint32_t last_rx_seq,
			     uint32_t rx_seq);
bool rift_should_age_out(bool is_up, time_t last_rx, time_t now,
			 uint16_t hold_time);
bool rift_is_valid_level_adjacency(uint8_t local_level, uint8_t remote_level,
				   uint8_t leaf_level, bool leaf_2_leaf_ok);
enum rift_neighbor_direction
rift_neighbor_direction_from_levels(uint8_t local_level, uint8_t remote_level);
bool rift_should_flood_tie_to_neighbor(enum rift_neighbor_direction direction,
				       bool neighbor_is_up);
bool rift_should_flood_prefix_tie_to_neighbor(
	enum rift_neighbor_direction direction, bool neighbor_is_up);
bool rift_should_flood_learned_prefix_southbound(
	enum rift_neighbor_direction source_direction,
	bool covered_by_local_aggregate);
enum rift_neighbor_direction rift_preferred_route_plane(uint8_t local_level,
							uint8_t leaf_level,
							bool has_southbound);
enum rift_lie_state rift_lie_state_for_valid_rx(uint32_t valid_rx_streak);
const char *rift_lie_state_name(enum rift_lie_state state);
const char *rift_lie_reason_name(enum rift_lie_transition_reason reason);

#endif /* FRR_RIFTD_RIFT_LOGIC_H */
