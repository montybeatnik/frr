// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef FRR_RIFTD_RIFT_LOGIC_H
#define FRR_RIFTD_RIFT_LOGIC_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

bool rift_should_drop_replay(uint32_t rx_count, uint32_t last_rx_seq,
			     uint32_t rx_seq);
bool rift_should_age_out(bool is_up, time_t last_rx, time_t now,
			 uint16_t hold_time);

#endif /* FRR_RIFTD_RIFT_LOGIC_H */
