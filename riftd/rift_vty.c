// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - CLI wiring for scaffolding phase.
 */
#include <zebra.h>

#include "command.h"
#include "vty.h"

#include "riftd/rift_vty.h"

DEFUN(show_rift_status, show_rift_status_cmd, "show rift status",
      SHOW_STR
      "RIFT information\n"
      "RIFT daemon status\n")
{
	vty_out(vty,
		"RIFT daemon is running (scaffold phase; protocol behavior not implemented yet).\n");
	return CMD_SUCCESS;
}

void rift_vty_init(void)
{
	install_element(VIEW_NODE, &show_rift_status_cmd);
	install_element(ENABLE_NODE, &show_rift_status_cmd);
}
