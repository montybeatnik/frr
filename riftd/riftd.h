// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef FRR_RIFTD_RIFTD_H
#define FRR_RIFTD_RIFTD_H

#include <stdbool.h>
#include <stdint.h>
#include <netinet/in.h>

struct prefix_ipv4;
struct vty;

void rift_protocol_init(void);
void rift_protocol_finish(void);

void rift_set_local_node_id(uint32_t node_id);
void rift_set_local_level(uint8_t level);
void rift_set_leaf_level(uint8_t level);
void rift_set_hello_interval(uint16_t interval);
void rift_set_hold_time(uint16_t hold_time);
void rift_set_recompute_delay(uint32_t delay_ms);
void rift_set_withdraw_on_peer_down(bool enabled);
void rift_set_ztp_enabled(bool enabled);
void rift_set_ztp_max_dynamic_peers(uint16_t max_peers);

int rift_peer_set(struct in_addr addr, bool present);
int rift_local_prefix_set(const struct prefix_ipv4 *p, uint32_t metric,
			  bool present);
int rift_node_name_set(uint32_t node_id, const char *name, bool present);

void rift_show_status(struct vty *vty);
void rift_show_neighbors(struct vty *vty);
void rift_show_neighbors_detail(struct vty *vty);
void rift_show_tie_db(struct vty *vty, bool detail);
void rift_show_routes(struct vty *vty);
void rift_show_config(struct vty *vty);

#endif /* FRR_RIFTD_RIFTD_H */
