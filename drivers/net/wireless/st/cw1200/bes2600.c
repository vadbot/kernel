// SPDX-License-Identifier: GPL-2.0-only
/*
 * bes2600 firmware download for the cw1200 driver
 *
 * Copyright (c) 2022, Bestechnic
 * Copyright (c) 2023, Ondrej Jirman <megi@xff.cz>
 *
 * The bes2600 SoC embeds a cw1200-like core reachable over SDIO, but boots
 * through its own bootloader download protocol instead of the ST-Ericsson
 * DOWNLOAD_* handshake. The loader is implemented here; the rest of the WSM
 * stack is shared with cw1200.
 */

#include <linux/kernel.h>

#include "cw1200.h"

/* Real implementation lands in a later step. */
int bes2600_load_firmware(struct cw1200_common *priv)
{
	pr_err("bes2600: firmware loader not implemented yet\n");
	return -EOPNOTSUPP;
}
