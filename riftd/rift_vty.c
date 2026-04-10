// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - CLI wiring for scaffolding phase.
 */
#include <zebra.h>

#include "command.h"
#include "prefix.h"
#include "vty.h"

#include "riftd/riftd.h"
#include "riftd/rift_vty.h"
#include "riftd/rift_vty_clippy.c"

DEFUN(show_rift_status, show_rift_status_cmd, "show rift status",
      SHOW_STR
      "RIFT information\n"
      "RIFT daemon status\n")
{
	rift_show_status(vty);
	return CMD_SUCCESS;
}

DEFUN(show_rift_neighbors, show_rift_neighbors_cmd, "show rift neighbors",
      SHOW_STR
      "RIFT information\n"
      "RIFT peers and packet counters\n")
{
	rift_show_neighbors(vty);
	return CMD_SUCCESS;
}

DEFUN(show_rift_neighbors_detail, show_rift_neighbors_detail_cmd,
      "show rift neighbors detail",
      SHOW_STR
      "RIFT information\n"
      "RIFT peers and packet counters\n"
      "Detailed peer state\n")
{
	rift_show_neighbors_detail(vty);
	return CMD_SUCCESS;
}

DEFUN(show_rift_tie_db, show_rift_tie_db_cmd, "show rift tie-db",
      SHOW_STR
      "RIFT information\n"
      "RIFT TIE database\n")
{
	rift_show_tie_db(vty, false);
	return CMD_SUCCESS;
}

DEFUN(show_rift_tie_db_detail, show_rift_tie_db_detail_cmd,
      "show rift tie-db detail",
      SHOW_STR
      "RIFT information\n"
      "RIFT TIE database\n"
      "Detailed TIE entries\n")
{
	rift_show_tie_db(vty, true);
	return CMD_SUCCESS;
}

DEFUN(show_rift_routes, show_rift_routes_cmd, "show rift routes",
      SHOW_STR
      "RIFT information\n"
      "RIFT reachable prefixes\n")
{
	rift_show_routes(vty);
	return CMD_SUCCESS;
}

DEFUN(show_rift_config, show_rift_config_cmd, "show rift config",
      SHOW_STR
      "RIFT information\n"
      "RIFT effective running configuration\n")
{
	rift_show_config(vty);
	return CMD_SUCCESS;
}

DEFPY(rift_local_node_id, rift_local_node_id_cmd,
      "rift local-node-id (1-4294967295)$node_id",
      "RIFT global configuration\n"
      "Set local node identifier\n"
      "Node identifier\n")
{
	rift_set_local_node_id(node_id);
	return CMD_SUCCESS;
}

DEFPY(rift_local_level, rift_local_level_cmd, "rift local-level (0-24)$level",
      "RIFT global configuration\n"
      "Set local RIFT level\n"
      "RIFT level\n")
{
	rift_set_local_level(level);
	return CMD_SUCCESS;
}

DEFPY(rift_leaf_level, rift_leaf_level_cmd, "rift leaf-level (0-24)$level",
      "RIFT global configuration\n"
      "Set configured leaf-level value\n"
      "Leaf level\n")
{
	rift_set_leaf_level(level);
	return CMD_SUCCESS;
}

DEFPY(rift_hello_interval, rift_hello_interval_cmd,
      "rift hello-interval (1-60)$interval",
      "RIFT global configuration\n"
      "Set hello transmit interval\n"
      "Seconds\n")
{
	rift_set_hello_interval(interval);
	return CMD_SUCCESS;
}

DEFPY(rift_hold_time, rift_hold_time_cmd, "rift hold-time (1-180)$hold_time",
      "RIFT global configuration\n"
      "Set neighbor hold time\n"
      "Seconds\n")
{
	rift_set_hold_time(hold_time);
	return CMD_SUCCESS;
}

DEFPY(rift_recompute_delay, rift_recompute_delay_cmd,
      "rift recompute-delay (0-5000)$delay",
      "RIFT global configuration\n"
      "Set route recomputation debounce delay\n"
      "Delay in milliseconds\n")
{
	rift_set_recompute_delay(delay);
	return CMD_SUCCESS;
}

DEFPY(rift_withdraw_on_peer_down, rift_withdraw_on_peer_down_cmd,
      "[no] rift withdraw-on-peer-down",
      NO_STR
      "RIFT global configuration\n"
      "Immediately withdraw peer-learned state when adjacency drops\n")
{
	rift_set_withdraw_on_peer_down(!no);
	return CMD_SUCCESS;
}

DEFPY(rift_ztp, rift_ztp_cmd, "[no] rift ztp",
      NO_STR
      "RIFT global configuration\n"
      "Enable zero-touch peer discovery from received LIE hellos\n")
{
	rift_set_ztp_enabled(!no);
	return CMD_SUCCESS;
}

DEFPY(rift_ztp_max_dynamic_peers, rift_ztp_max_dynamic_peers_cmd,
      "rift ztp max-dynamic-peers (1-1024)$max_peers",
      "RIFT global configuration\n"
      "Zero-touch provisioning settings\n"
      "Limit auto-discovered peers\n"
      "Maximum dynamic peers\n")
{
	rift_set_ztp_max_dynamic_peers(max_peers);
	return CMD_SUCCESS;
}

DEFPY(rift_node_name, rift_node_name_cmd,
      "rift node-name (1-4294967295)$node_id WORD$name",
      "RIFT global configuration\n"
      "Configure display name for a remote node-id\n"
      "Remote node-id\n"
      "Node hostname label\n")
{
	if (rift_node_name_set(node_id, name, true) < 0)
		return CMD_WARNING_CONFIG_FAILED;
	return CMD_SUCCESS;
}

DEFPY(no_rift_node_name, no_rift_node_name_cmd,
      "no rift node-name (1-4294967295)$node_id",
      NO_STR
      "RIFT global configuration\n"
      "Remove display name mapping for a remote node-id\n"
      "Remote node-id\n")
{
	(void)rift_node_name_set(node_id, NULL, false);
	return CMD_SUCCESS;
}

DEFPY(rift_peer, rift_peer_cmd, "[no] rift peer A.B.C.D$peer",
      NO_STR
      "RIFT global configuration\n"
      "Configure a RIFT peer address\n"
      "Peer IPv4 address\n")
{
	rift_peer_set(peer, !no);
	return CMD_SUCCESS;
}

DEFPY(rift_prefix, rift_prefix_cmd, "[no] rift prefix A.B.C.D/M$prefix",
      NO_STR
      "RIFT global configuration\n"
      "Originate/withdraw a local RIFT IPv4 prefix\n"
      "IPv4 prefix\n")
{
	struct prefix parsed;
	struct prefix_ipv4 p4 = {};

	if (!str2prefix(prefix_str, &parsed) || parsed.family != AF_INET)
		return CMD_WARNING_CONFIG_FAILED;

	p4.family = AF_INET;
	p4.prefix = parsed.u.prefix4;
	p4.prefixlen = parsed.prefixlen;
	apply_mask_ipv4(&p4);

	if (rift_local_prefix_set(&p4, 1, !no) < 0)
		return CMD_WARNING_CONFIG_FAILED;

	return CMD_SUCCESS;
}

void rift_vty_init(void)
{
	install_element(VIEW_NODE, &show_rift_status_cmd);
	install_element(ENABLE_NODE, &show_rift_status_cmd);
	install_element(VIEW_NODE, &show_rift_neighbors_cmd);
	install_element(ENABLE_NODE, &show_rift_neighbors_cmd);
	install_element(VIEW_NODE, &show_rift_neighbors_detail_cmd);
	install_element(ENABLE_NODE, &show_rift_neighbors_detail_cmd);
	install_element(VIEW_NODE, &show_rift_tie_db_cmd);
	install_element(ENABLE_NODE, &show_rift_tie_db_cmd);
	install_element(VIEW_NODE, &show_rift_tie_db_detail_cmd);
	install_element(ENABLE_NODE, &show_rift_tie_db_detail_cmd);
	install_element(VIEW_NODE, &show_rift_routes_cmd);
	install_element(ENABLE_NODE, &show_rift_routes_cmd);
	install_element(VIEW_NODE, &show_rift_config_cmd);
	install_element(ENABLE_NODE, &show_rift_config_cmd);

	install_element(CONFIG_NODE, &rift_local_node_id_cmd);
	install_element(CONFIG_NODE, &rift_local_level_cmd);
	install_element(CONFIG_NODE, &rift_leaf_level_cmd);
	install_element(CONFIG_NODE, &rift_hello_interval_cmd);
	install_element(CONFIG_NODE, &rift_hold_time_cmd);
	install_element(CONFIG_NODE, &rift_recompute_delay_cmd);
	install_element(CONFIG_NODE, &rift_withdraw_on_peer_down_cmd);
	install_element(CONFIG_NODE, &rift_ztp_cmd);
	install_element(CONFIG_NODE, &rift_ztp_max_dynamic_peers_cmd);
	install_element(CONFIG_NODE, &rift_node_name_cmd);
	install_element(CONFIG_NODE, &no_rift_node_name_cmd);
	install_element(CONFIG_NODE, &rift_peer_cmd);
	install_element(CONFIG_NODE, &rift_prefix_cmd);
}
