# SPDX-License-Identifier: GPL-2.0-or-later
import frrtest


class TestRiftLogic(frrtest.TestMultiOut):
    program = "./test_rift_logic"


TestRiftLogic.exit_cleanly()
