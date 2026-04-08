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

bool rift_should_drop_replay(uint32_t rx_count, uint32_t last_rx_seq,
			     uint32_t rx_seq);
bool rift_should_age_out(bool is_up, time_t last_rx, time_t now,
			 uint16_t hold_time);
bool rift_is_valid_level_adjacency(uint8_t local_level, uint8_t remote_level,
				   uint8_t leaf_level, bool leaf_2_leaf_ok);
enum rift_neighbor_direction
rift_neighbor_direction_from_levels(uint8_t local_level, uint8_t remote_level);

#endif /* FRR_RIFTD_RIFT_LOGIC_H */
