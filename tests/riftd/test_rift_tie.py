# SPDX-License-Identifier: GPL-2.0-or-later
import frrtest


class TestRiftTie(frrtest.TestMultiOut):
    program = "./test_rift_tie"


TestRiftTie.exit_cleanly()
