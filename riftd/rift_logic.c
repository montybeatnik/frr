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
