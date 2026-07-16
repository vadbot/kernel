// SPDX-License-Identifier: GPL-2.0-only
/*
 * bes2600 firmware download for the cw1200 driver
 *
 * Copyright (c) 2022, Bestechnic
 * Copyright (c) 2023, Ondrej Jirman <megi@xff.cz>
 *
 * The bes2600 SoC embeds a cw1200-like core reachable over SDIO, but boots
 * through its own bootloader download protocol instead of the ST-Ericsson
 * DOWNLOAD_* handshake. Bring-up is:
 *
 *   two config-register pokes -> factory.bin -> DPD/calibration boot fw ->
 *   read back DPD data -> main wifi fw -> run.
 *
 * The protocol is a request/reply exchange of 0xB0-0xB4 framed messages over
 * the low SDIO registers described in bes2600.h. This mirrors the userspace
 * bes-ctl loader; the WSM stack is shared with cw1200.
 */

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <linux/crc32.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/wait.h>
#include <linux/completion.h>
#include <linux/firmware.h>
#include <linux/module.h>
#include <linux/unaligned.h>

#include "cw1200.h"
#include "hwio.h"
#include "fwio.h"
#include "bes2600.h"

#define CODE_DATA_USELESS_SIZE		0x04

/* bootloader message frame types */
#define FRAME_HEADER_REPLY		0xB0
#define FRAME_HEADER_DOWNLOAD_INFO	0xB1
#define FRAME_HEADER_DOWNLOAD_DATA	0xB2
#define FRAME_HEADER_DOWNLOAD_END	0xB3
#define FRAME_HEADER_RUN_CODE		0xB4

/* device reply payload: 0 == ok */
#define BL_REPLY_OK			0x00

#define BES_FW_MSG_TOTAL_LEN(msg) \
	(sizeof(struct fw_msg_hdr_t) + ((struct fw_msg_hdr_t)(msg)).len)

/* load addresses */
#define BES2600_FACTORY_ADDR		0x2008B000

/* DPD calibration blob */
#define DPD_BIN_SIZE			0x3B14
#define DPD_BIN_FILE_SIZE		0x4000

struct frame_struct_t {
	u8 type;
	u8 frame_num;
	u16 len;
	u32 payload;
};

struct fw_msg_hdr_t {
	u8 type;
	u8 seq;
	u16 len;
};

struct fw_info_t {
	u32 len;
	u32 addr;
};

struct download_fw_t {
	u32 addr;
	u8 data[];
};

struct fw_crc_t {
	u32 crc32;
};

struct run_fw_t {
	u32 addr;
};

struct exec_struct_t {
	u32 entry;
	u32 param;
	u32 sp;
	u32 exec_addr;
};

/* Poll the RX buffer-count register until the device can accept a message,
 * then read the buffer size it is offering.
 */
static int bes_slave_rx_ready(struct cw1200_common *priv, u8 *buf_cnt,
			      u16 *buf_len, int timeout)
{
	unsigned long start = jiffies;
	u8 *cnt;
	int ret;

	cnt = kmalloc(sizeof(*cnt), GFP_KERNEL);
	if (!cnt)
		return -ENOMEM;

	do {
		ret = cw1200_reg_read(priv, BES_RX_BUF_CNT_REG_ID, cnt, 1);
		if (!ret && !*cnt) {
			msleep(50);
			continue;
		} else if (ret) {
			pr_err("bes2600: rx-ready read failed: %d\n", ret);
		} else {
			ret = cw1200_reg_read_16(priv, BES_RX_BUF_LEN_REG_ID,
						 buf_len);
		}
		break;
	} while (time_before(jiffies, start + timeout));

	*buf_cnt = *cnt;
	kfree(cnt);

	return ret;
}

/* Wait (via the download IRQ completion) until the device has a reply queued,
 * then read its size from the TX-size register.
 */
static int bes_slave_tx_ready(struct cw1200_common *priv, u16 *tx_len,
			      int timeout)
{
	int ret, retry = 0;

	msleep(2);

	ret = wait_for_completion_interruptible_timeout(&priv->fw_completion,
							timeout);
	if (ret > 0) {
		do {
			ret = cw1200_reg_read_16(priv, BES_TX_CTRL_REG_ID,
						 tx_len);
			if (!ret && *tx_len)
				break;
			pr_err("bes2600: tx-ready read: ret=%d len=%x retry=%d\n",
			       ret, *tx_len, retry);
		} while (retry++ <= 5);
		reinit_completion(&priv->fw_completion);
	} else if (!ret) {
		pr_err("bes2600: timed out waiting for device reply\n");
		ret = -ETIMEDOUT;
	}
	/* ret < 0 (interrupted) is returned as-is */

	return ret;
}

/* Validate a 0xB0 reply frame against the sequence number we sent. */
static int bes_frame_rsp_check(struct frame_struct_t *frame, u8 frame_num)
{
	if (frame->type != FRAME_HEADER_REPLY) {
		pr_err("bes2600: bad reply type 0x%x (num %u)\n",
		       frame->type, frame->frame_num);
		return -EPROTO;
	}
	if (frame->frame_num != frame_num) {
		pr_err("bes2600: reply seq mismatch 0x%x != 0x%x\n",
		       frame->frame_num, frame_num);
		return -EPROTO;
	}
	if (frame->len != 4) {
		pr_err("bes2600: bad reply len %u\n", frame->len);
		return -EPROTO;
	}
	if (frame->payload != BL_REPLY_OK) {
		pr_err("bes2600: device reply error 0x%x\n", frame->payload);
		return -EIO;
	}

	return 0;
}

/* Download an arbitrary blob to a device memory address using the INFO/DATA
 * bootloader messages, optionally finishing with a CRC32-checked END frame,
 * with a couple of retries. This mirrors bes-ctl's bl_download().
 */
static int bes_bl_download(struct cw1200_common *priv, u32 addr,
			   const u8 *data, u32 len, bool do_crc)
{
	u8 frame_num, last_frame_num, buf_cnt;
	u16 tx_size, rx_size;
	u32 length, code_length;
	u32 retry_cnt = 0;
	const u8 *data_p;
	u8 *short_buf, *long_buf;
	struct fw_msg_hdr_t header;
	struct fw_info_t fw_info;
	struct download_fw_t download_addr;
	struct fw_crc_t crc32_t;
	int ret;

retry:
	frame_num = 0;
	fw_info.addr = addr;
	fw_info.len = len;
	code_length = len;
	data_p = data;

	crc32_t.crc32 = crc32_le(~0U, data, len) ^ ~0U;

	ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
	if (ret) {
		pr_err("bes2600: rx not ready: %d\n", ret);
		return ret;
	}

	short_buf = kzalloc(512, GFP_KERNEL);
	if (!short_buf)
		return -ENOMEM;

	long_buf = kmalloc(1024 * 32, GFP_KERNEL);
	if (!long_buf) {
		kfree(short_buf);
		return -ENOMEM;
	}

	header.type = FRAME_HEADER_DOWNLOAD_INFO;
	header.seq = frame_num;
	header.len = sizeof(struct fw_info_t);
	last_frame_num = frame_num++;
	memcpy(short_buf, &header, sizeof(struct fw_msg_hdr_t));
	memcpy(short_buf + sizeof(struct fw_msg_hdr_t), &fw_info,
	       sizeof(struct fw_info_t));
	length = BES_FW_MSG_TOTAL_LEN(header);

	if (tx_size <= length) {
		pr_err("bes2600: device buffer too small %u/%u\n",
		       tx_size, length);
		ret = -ENOSPC;
		goto out;
	}

	ret = cw1200_data_write(priv, short_buf, max_t(u32, length, 512));
	if (ret)
		goto out;

	ret = bes_slave_tx_ready(priv, &rx_size, HZ);
	if (ret)
		goto out;

	ret = cw1200_data_read(priv, short_buf, rx_size);
	if (ret)
		goto out;

	ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
				  last_frame_num);
	if (ret)
		goto out;

	download_addr.addr = fw_info.addr;

	while (code_length) {
		ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
		if (ret)
			goto out;

		if (tx_size < 4 || tx_size % 4) {
			pr_err("bes2600: bad tx size %u\n", tx_size);
			ret = -EPROTO;
			goto out;
		}

		if (code_length + sizeof(struct fw_msg_hdr_t) +
		    sizeof(struct download_fw_t) < tx_size)
			length = code_length + sizeof(struct download_fw_t);
		else
			length = tx_size - sizeof(struct fw_msg_hdr_t);

		header.type = FRAME_HEADER_DOWNLOAD_DATA;
		header.seq = frame_num;
		header.len = length;
		last_frame_num = frame_num++;

		memcpy(long_buf, &header, sizeof(struct fw_msg_hdr_t));
		memcpy(long_buf + sizeof(struct fw_msg_hdr_t),
		       &download_addr.addr, sizeof(struct download_fw_t));
		length -= sizeof(struct download_fw_t);
		memcpy(long_buf + sizeof(struct fw_msg_hdr_t) +
		       sizeof(struct download_fw_t), data_p, length);
		length += sizeof(struct fw_msg_hdr_t) +
			  sizeof(struct download_fw_t);

		ret = cw1200_data_write(priv, long_buf,
					max_t(u32, length, 512));
		if (ret)
			goto out;
		length -= sizeof(struct fw_msg_hdr_t) +
			  sizeof(struct download_fw_t);

		ret = bes_slave_tx_ready(priv, &rx_size, HZ);
		if (ret)
			goto out;

		ret = cw1200_data_read(priv, short_buf, rx_size);
		if (ret)
			goto out;

		ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
					  last_frame_num);
		if (ret)
			goto out;

		code_length -= length;
		data_p += length;
		download_addr.addr += length;
	}

	if (do_crc) {
		ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
		if (ret)
			goto out;

		header.type = FRAME_HEADER_DOWNLOAD_END;
		header.seq = frame_num;
		header.len = sizeof(struct fw_crc_t);
		last_frame_num = frame_num++;
		memcpy(short_buf, &header, sizeof(struct fw_msg_hdr_t));
		memcpy(short_buf + sizeof(struct fw_msg_hdr_t), &crc32_t.crc32,
		       sizeof(struct fw_crc_t));
		length = BES_FW_MSG_TOTAL_LEN(header);

		ret = cw1200_data_write(priv, short_buf,
					max_t(u32, length, 512));
		if (ret)
			goto out;

		ret = bes_slave_tx_ready(priv, &rx_size, HZ);
		if (ret)
			goto out;

		ret = cw1200_data_read(priv, short_buf, rx_size);
		if (ret)
			goto out;

		ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
					  last_frame_num);
	}
out:
	kfree(long_buf);
	kfree(short_buf);

	if (ret && retry_cnt++ < 3)
		goto retry;

	return ret;
}

/* Poke a single 32-bit device register through the bootloader (no CRC). */
static int bes_firmware_download_write_reg(struct cw1200_common *priv,
					   u32 addr, u32 val)
{
	__le32 v = cpu_to_le32(val);

	return bes_bl_download(priv, addr, (u8 *)&v, sizeof(v), false);
}

/* Parse the firmware image trailer: load address comes from the exec_struct
 * header, overridden by the last 4 bytes when non-zero; CRC is over everything
 * but those last 4 bytes.
 */
static void bes_parse_fw_info(const u8 *data, u32 data_len, u32 *load_addr,
			      u32 *crc32)
{
	const struct exec_struct_t *exec = (const struct exec_struct_t *)data;
	u32 exec_addr = exec->exec_addr;
	u32 exec_addr_last4;

	*crc32 = crc32_le(~0U, data, data_len - CODE_DATA_USELESS_SIZE) ^ ~0U;

	exec_addr_last4 = get_unaligned_le32(data + data_len - 4);
	if (!exec_addr || (exec_addr != exec_addr_last4 && exec_addr_last4))
		exec_addr = exec_addr_last4;

	*load_addr = exec_addr;
}

/* Download a firmware image via request_firmware and optionally start it. */
static int bes_firmware_download(struct cw1200_common *priv, const char *fw_name,
				 bool auto_run)
{
	u8 frame_num, last_frame_num, buf_cnt;
	u16 tx_size, rx_size;
	u32 length, code_length;
	u32 retry_cnt = 0;
	const u8 *data_p;
	u8 *short_buf, *long_buf;
	const struct firmware *fw_bin;
	struct fw_msg_hdr_t header;
	struct fw_info_t fw_info;
	struct download_fw_t download_addr;
	struct fw_crc_t crc32_t;
	struct run_fw_t run_addr;
	int ret;

	ret = request_firmware(&fw_bin, fw_name, priv->pdev);
	if (ret) {
		pr_err("bes2600: request_firmware(%s) failed: %d\n",
		       fw_name, ret);
		return ret;
	}

	bes_parse_fw_info(fw_bin->data, fw_bin->size, &fw_info.addr,
			  &crc32_t.crc32);
	code_length = fw_bin->size - CODE_DATA_USELESS_SIZE;
	fw_info.len = code_length;

	pr_info("bes2600: %s: %zu bytes -> 0x%08x (crc 0x%08x)\n",
		fw_name, fw_bin->size, fw_info.addr, crc32_t.crc32);

retry:
	frame_num = 0;
	data_p = fw_bin->data;
	code_length = fw_info.len;

	ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
	if (ret)
		goto release;

	short_buf = kzalloc(512, GFP_KERNEL);
	if (!short_buf) {
		ret = -ENOMEM;
		goto release;
	}

	long_buf = kmalloc(1024 * 32, GFP_KERNEL);
	if (!long_buf) {
		kfree(short_buf);
		ret = -ENOMEM;
		goto release;
	}

	header.type = FRAME_HEADER_DOWNLOAD_INFO;
	header.seq = frame_num;
	header.len = sizeof(struct fw_info_t);
	last_frame_num = frame_num++;
	memcpy(short_buf, &header, sizeof(struct fw_msg_hdr_t));
	memcpy(short_buf + sizeof(struct fw_msg_hdr_t), &fw_info,
	       sizeof(struct fw_info_t));
	length = BES_FW_MSG_TOTAL_LEN(header);

	if (tx_size <= length) {
		pr_err("bes2600: device buffer too small %u/%u\n",
		       tx_size, length);
		ret = -ENOSPC;
		goto out;
	}

	ret = cw1200_data_write(priv, short_buf, max_t(u32, length, 512));
	if (ret)
		goto out;

	ret = bes_slave_tx_ready(priv, &rx_size, HZ);
	if (ret)
		goto out;

	ret = cw1200_data_read(priv, short_buf, rx_size);
	if (ret)
		goto out;

	ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
				  last_frame_num);
	if (ret)
		goto out;

	download_addr.addr = fw_info.addr;

	while (code_length) {
		ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
		if (ret)
			goto out;

		if (tx_size < 4 || tx_size % 4) {
			pr_err("bes2600: bad tx size %u\n", tx_size);
			ret = -EPROTO;
			goto out;
		}

		if (code_length + sizeof(struct fw_msg_hdr_t) +
		    sizeof(struct download_fw_t) < tx_size)
			length = code_length + sizeof(struct download_fw_t);
		else
			length = tx_size - sizeof(struct fw_msg_hdr_t);

		header.type = FRAME_HEADER_DOWNLOAD_DATA;
		header.seq = frame_num;
		header.len = length;
		last_frame_num = frame_num++;

		memcpy(long_buf, &header, sizeof(struct fw_msg_hdr_t));
		memcpy(long_buf + sizeof(struct fw_msg_hdr_t),
		       &download_addr.addr, sizeof(struct download_fw_t));
		length -= sizeof(struct download_fw_t);
		memcpy(long_buf + sizeof(struct fw_msg_hdr_t) +
		       sizeof(struct download_fw_t), data_p, length);
		length += sizeof(struct fw_msg_hdr_t) +
			  sizeof(struct download_fw_t);

		ret = cw1200_data_write(priv, long_buf,
					max_t(u32, length, 512));
		if (ret)
			goto out;
		length -= sizeof(struct fw_msg_hdr_t) +
			  sizeof(struct download_fw_t);

		ret = bes_slave_tx_ready(priv, &rx_size, HZ);
		if (ret)
			goto out;

		ret = cw1200_data_read(priv, short_buf, rx_size);
		if (ret)
			goto out;

		ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
					  last_frame_num);
		if (ret)
			goto out;

		code_length -= length;
		data_p += length;
		download_addr.addr += length;
	}

	ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
	if (ret)
		goto out;

	header.type = FRAME_HEADER_DOWNLOAD_END;
	header.seq = frame_num;
	header.len = sizeof(struct fw_crc_t);
	last_frame_num = frame_num++;
	memcpy(short_buf, &header, sizeof(struct fw_msg_hdr_t));
	memcpy(short_buf + sizeof(struct fw_msg_hdr_t), &crc32_t.crc32,
	       sizeof(struct fw_crc_t));
	length = BES_FW_MSG_TOTAL_LEN(header);

	ret = cw1200_data_write(priv, short_buf, max_t(u32, length, 512));
	if (ret)
		goto out;

	ret = bes_slave_tx_ready(priv, &rx_size, HZ);
	if (ret)
		goto out;

	ret = cw1200_data_read(priv, short_buf, rx_size);
	if (ret)
		goto out;

	ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
				  last_frame_num);
	if (ret)
		goto out;

	if (!auto_run)
		goto out;

	ret = bes_slave_rx_ready(priv, &buf_cnt, &tx_size, HZ);
	if (ret)
		goto out;

	run_addr.addr = fw_info.addr;
	header.type = FRAME_HEADER_RUN_CODE;
	header.seq = frame_num;
	header.len = sizeof(struct run_fw_t);
	last_frame_num = frame_num++;
	memcpy(short_buf, &header, sizeof(struct fw_msg_hdr_t));
	memcpy(short_buf + sizeof(struct fw_msg_hdr_t), &run_addr.addr,
	       sizeof(struct run_fw_t));
	length = BES_FW_MSG_TOTAL_LEN(header);

	ret = cw1200_data_write(priv, short_buf, max_t(u32, length, 512));
	if (ret)
		goto out;

	ret = bes_slave_tx_ready(priv, &rx_size, HZ);
	if (ret)
		goto out;

	ret = cw1200_data_read(priv, short_buf, rx_size);
	if (ret)
		goto out;

	ret = bes_frame_rsp_check((struct frame_struct_t *)short_buf,
				  last_frame_num);
	if (!ret) {
		pr_info("bes2600: %s downloaded and running\n", fw_name);
		msleep(500);
	}
out:
	kfree(long_buf);
	kfree(short_buf);
	if (ret && retry_cnt++ < 3)
		goto retry;
release:
	release_firmware(fw_bin);
	return ret;
}

/* After the boot/calibration firmware runs it produces a DPD calibration blob.
 * Wait for it, read it back and validate its CRC. For the boot milestone we
 * only validate it; persisting/re-uploading it is future work.
 */
static int bes_read_dpd_data(struct cw1200_common *priv)
{
	unsigned long wait_timeout = jiffies + 15 * HZ;
	u16 dpd_size = 0;
	u8 *status, *dpd_buf;
	u32 cal_crc, dpd_crc;
	int ret;

	status = kmalloc(sizeof(*status), GFP_KERNEL);
	if (!status)
		return -ENOMEM;
	*status = 0;

	do {
		msleep(100);
		ret = cw1200_reg_read(priv, BES_SLAVE_STATUS_REG_ID, status, 1);
	} while (!ret && !(*status & BES_SLAVE_STATUS_DPD_READY) &&
		 time_before(jiffies, wait_timeout));
	kfree(status);

	if (ret || time_after(jiffies, wait_timeout)) {
		pr_err("bes2600: DPD-ready wait failed: %d\n", ret);
		return ret ? ret : -ETIMEDOUT;
	}

	ret = bes_slave_tx_ready(priv, &dpd_size, HZ);
	if (ret) {
		pr_err("bes2600: DPD data not ready: %d\n", ret);
		return ret;
	}

	if (dpd_size != DPD_BIN_SIZE) {
		pr_err("bes2600: bad DPD size %u\n", dpd_size);
		return -EPROTO;
	}

	dpd_buf = kmalloc(DPD_BIN_FILE_SIZE, GFP_KERNEL);
	if (!dpd_buf)
		return -ENOMEM;

	ret = cw1200_data_read(priv, dpd_buf, dpd_size);
	if (ret) {
		pr_err("bes2600: DPD read failed: %d\n", ret);
		goto out;
	}

	dpd_crc = le32_to_cpup((__le32 *)dpd_buf);
	cal_crc = crc32_le(~0U, dpd_buf + 4, dpd_size - 4) ^ ~0U;
	if (cal_crc != dpd_crc) {
		pr_err("bes2600: DPD CRC mismatch calc 0x%08x != 0x%08x\n",
		       cal_crc, dpd_crc);
		ret = -EBADMSG;
		goto out;
	}

	pr_info("bes2600: DPD calibration data valid\n");
out:
	kfree(dpd_buf);
	return ret;
}

/* Activate the wifi subsystem once the firmware is running. The MCU only emits
 * the WSM startup indication after this host->device handshake. Signal mode
 * only (no BT / no-signal test paths).
 */
int bes2600_start(struct cw1200_common *priv)
{
	u16 cfg = BES_HOST_INT | BES_SUBSYSTEM_WIFI_ACTIVE;
	unsigned long deadline = jiffies + 5 * HZ;
	int ret, retries = 0;
	u8 *buf;

	buf = kmalloc(1, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	/* wait for the MCU to come up */
	for (;;) {
		ret = cw1200_reg_read(priv, BES_SLAVE_STATUS_REG_ID, buf, 1);
		if (ret)
			goto out;
		if (*buf & BES_SLAVE_STATUS_MCU_READY)
			break;
		if (time_after(jiffies, deadline)) {
			ret = -ETIMEDOUT;
			goto out;
		}
		msleep(10);
	}

	/* request wifi-subsystem activation (high byte then low byte) and wait
	 * for the device to acknowledge with WIFI_READY.
	 */
	do {
		*buf = (cfg >> 8) & 0xff;
		ret = cw1200_reg_write(priv, BES_HOST_INT_REG_ID + 1, buf, 1);
		if (ret)
			goto out;
		*buf = cfg & 0xff;
		ret = cw1200_reg_write(priv, BES_HOST_INT_REG_ID, buf, 1);
		if (ret)
			goto out;

		msleep(25);

		ret = cw1200_reg_read(priv, BES_SLAVE_STATUS_REG_ID, buf, 1);
		if (ret)
			goto out;
	} while (!(*buf & BES_SLAVE_STATUS_WIFI_READY) && ++retries <= 200);

	if (!(*buf & BES_SLAVE_STATUS_WIFI_READY)) {
		pr_err("bes2600: wifi subsystem activation timed out\n");
		ret = -ETIMEDOUT;
		goto out;
	}

	pr_info("bes2600: wifi subsystem active\n");
	ret = 0;
out:
	kfree(buf);
	return ret;
}

int bes2600_load_firmware(struct cw1200_common *priv)
{
	const struct firmware *fac_bin;
	int ret;

	init_completion(&priv->fw_completion);
	priv->fw_completion_on_irq = true;

	/* configure SDIO control register and pin pull-ups */
	ret = bes_firmware_download_write_reg(priv, 0x40100000, 0x802006);
	if (ret)
		goto out;
	ret = bes_firmware_download_write_reg(priv, 0x4008602C, 0x3E00C000);
	if (ret)
		goto out;

	ret = request_firmware(&fac_bin, BES2600_FACTORY_NAME, priv->pdev);
	if (ret)
		goto out;
	if (fac_bin->size != 72) {
		pr_err("bes2600: factory.bin must be 72 bytes, got %zu\n",
		       fac_bin->size);
		release_firmware(fac_bin);
		ret = -EINVAL;
		goto out;
	}
	ret = bes_bl_download(priv, BES2600_FACTORY_ADDR,
			      fac_bin->data, fac_bin->size, true);
	release_firmware(fac_bin);
	if (ret) {
		pr_err("bes2600: factory data download failed: %d\n", ret);
		goto out;
	}

	ret = bes_firmware_download(priv, BES2600_LOAD_BOOT_NAME, true);
	if (ret) {
		pr_err("bes2600: boot/calibration firmware failed: %d\n", ret);
		goto out;
	}

	ret = bes_read_dpd_data(priv);
	if (ret) {
		pr_err("bes2600: DPD calibration failed: %d\n", ret);
		goto out;
	}

	ret = bes_firmware_download(priv, BES2600_LOAD_FW_NAME, true);
	if (ret)
		pr_err("bes2600: wifi firmware failed: %d\n", ret);
out:
	priv->fw_completion_on_irq = false;
	return ret;
}

MODULE_FIRMWARE(BES2600_FACTORY_NAME);
MODULE_FIRMWARE(BES2600_LOAD_BOOT_NAME);
MODULE_FIRMWARE(BES2600_LOAD_FW_NAME);
