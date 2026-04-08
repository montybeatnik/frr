// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - CLI wiring for scaffolding phase.
 */
#include <zebra.h>

#include "command.h"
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

DEFPY(rift_peer, rift_peer_cmd, "[no] rift peer A.B.C.D$peer",
      NO_STR
      "RIFT global configuration\n"
      "Configure a RIFT peer address\n"
      "Peer IPv4 address\n")
{
	rift_peer_set(peer, !no);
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

	install_element(CONFIG_NODE, &rift_local_node_id_cmd);
	install_element(CONFIG_NODE, &rift_local_level_cmd);
	install_element(CONFIG_NODE, &rift_leaf_level_cmd);
	install_element(CONFIG_NODE, &rift_hello_interval_cmd);
	install_element(CONFIG_NODE, &rift_hold_time_cmd);
	install_element(CONFIG_NODE, &rift_peer_cmd);
}
