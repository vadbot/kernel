/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * bes2600 SDIO register map and helpers for the cw1200 driver
 *
 * Copyright (c) 2022, Bestechnic
 * Copyright (c) 2023, Ondrej Jirman <megi@xff.cz>
 */

#ifndef BES2600_H_INCLUDED
#define BES2600_H_INCLUDED

#include <linux/bits.h>

struct cw1200_common;

/* bes2600 SDIO function-1 register map (direct low registers, unlike the
 * ST90TDS SPI-style register file used by cw1200).
 */
#define BES_TX_CTRL_REG_ID		0x00	/* device->host frame size / ready */
#define BES_TX_NEXT_LEN_REG_ID		0x104	/* next device->host frame length */
#define BES_TX_NEXT_LEN_MASK		0xffff
#define BES_RX_BUF_CNT_REG_ID		0x108	/* host->device buffer count */
#define BES_RX_BUF_LEN_REG_ID		0x109	/* host->device buffer size */

#define BES_SLAVE_STATUS_REG_ID			0x10c
#define BES_SLAVE_STATUS_MCU_READY		BIT(0)
#define BES_SLAVE_STATUS_DPD_READY		BIT(1)
#define BES_SLAVE_STATUS_WIFI_READY		BIT(2)
#define BES_SLAVE_STATUS_BT_READY		BIT(3)
#define BES_SLAVE_STATUS_MCU_WAKEUP_READY	BIT(4)
#define BES_SLAVE_STATUS_BT_WAKE_READY		BIT(5)
#define BES_SLAVE_STATUS_DPD_LOG_READY		BIT(6)

#define BES_HOST_INT_REG_ID		0x120
#define BES_HOST_INT			BIT(0)
#define BES_AP_WAKEUP_CFG		BIT(1)
#define BES_SUBSYSTEM_MCU_DEACTIVE	BIT(2)
#define BES_SUBSYSTEM_MCU_ACTIVE	BIT(3)
#define BES_SUBSYSTEM_WIFI_DEACTIVE	BIT(4)
#define BES_SUBSYSTEM_WIFI_ACTIVE	BIT(5)
#define BES_SUBSYSTEM_WIFI_DEBUG	BIT(6)
#define BES_SUBSYSTEM_BT_DEACTIVE	BIT(7)
#define BES_SUBSYSTEM_BT_ACTIVE		BIT(8)
#define BES_SUBSYSTEM_SYSTEM_CLOSE	BIT(9)
#define BES_SUBSYSTEM_BT_WAKEUP		BIT(10)
#define BES_SUBSYSTEM_BT_SLEEP		BIT(11)

#define BES_AP_WAKEUP_REG_ID		0x124

#endif /* BES2600_H_INCLUDED */
