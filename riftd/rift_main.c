// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - main daemon entrypoint.
 */
#include <zebra.h>

#include <lib/version.h>
#include "getopt.h"
#include "libfrr.h"
#include "log.h"
#include "privs.h"
#include "sigevent.h"

#include "riftd/riftd.h"
#include "riftd/rift_vty.h"

DEFINE_MGROUP(RIFTD, "riftd");

zebra_capabilities_t _caps_p[] = {
	ZCAP_BIND,
};

struct zebra_privs_t rift_privs = {
#if defined(FRR_USER) && defined(FRR_GROUP)
	.user = FRR_USER,
	.group = FRR_GROUP,
#endif
#if defined(VTY_GROUP)
	.vty_group = VTY_GROUP,
#endif
	.caps_p = _caps_p,
	.cap_num_p = array_size(_caps_p),
	.cap_num_i = 0};

/* Master of threads. */
struct event_loop *master;

/* SIGHUP handler. */
static void sighup(void)
{
	zlog_info("SIGHUP received");
}

/* SIGINT / SIGTERM handler. */
static FRR_NORETURN void sigint(void)
{
	zlog_notice("Terminating on signal");
	rift_protocol_finish();
	frr_fini();
	exit(0);
}

/* SIGUSR1 handler. */
static void sigusr1(void)
{
	zlog_rotate();
}

static struct option longopts[] = {
	{0},
};

static struct frr_signal_t rift_signals[] = {
	{
		.signal = SIGHUP,
		.handler = &sighup,
	},
	{
		.signal = SIGUSR1,
		.handler = &sigusr1,
	},
	{
		.signal = SIGINT,
		.handler = &sigint,
	},
	{
		.signal = SIGTERM,
		.handler = &sigint,
	},
};

/* clang-format off */
FRR_DAEMON_INFO(riftd, RIFT,
	.vty_port = RIFT_VTY_PORT,
	.proghelp = "RIFT: Routing in Fat Trees daemon.",

	.signals = rift_signals,
	.n_signals = array_size(rift_signals),

	.privs = &rift_privs,
);
/* clang-format on */

int main(int argc, char **argv, char **envp)
{
	frr_preinit(&riftd_di, argc, argv);
	frr_opt_add("", longopts, "");

	while (1) {
		int opt;

		opt = frr_getopt(argc, argv, NULL);

		if (opt == EOF)
			break;

		switch (opt) {
		case 0:
			break;
		default:
			frr_help_exit(1);
		}
	}

	master = frr_init();
	rift_protocol_init();
	rift_vty_init();

	frr_config_fork();
	frr_run(master);

	/* Not reached. */
	return 0;
}
