// SPDX-License-Identifier: GPL-2.0
/*
 * Rockchip Camera Interface (CIF) Driver
 *
 * Copyright (C) 2018 Rockchip Electronics Co., Ltd.
 * Copyright (C) 2025 Michael Riesch <michael.riesch@wolfvision.net>
 * Copyright (C) 2025 Collabora, Ltd.
 */

#include <linux/debugfs.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/module.h>

#include <media/mipi-csi2.h>
#include <media/v4l2-common.h>
#include <media/v4l2-event.h>
#include <media/v4l2-fh.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mc.h>
#include <media/v4l2-subdev.h>

#include "rkcif-capture-mipi.h"
#include "rkcif-common.h"
#include "rkcif-interface.h"
#include "rkcif-regs.h"
#include "rkcif-stream.h"

#define RK3568_MIPI_CTRL0_HIGH_ALIGN  BIT(31)
#define RK3568_MIPI_CTRL0_UV_SWAP_EN  BIT(7)
#define RK3568_MIPI_CTRL0_COMPACT_EN  BIT(6)
#define RK3568_MIPI_CTRL0_CROP_EN     BIT(5)
#define RK3568_MIPI_CTRL0_WRDDR(type) ((type) << 1)

#define RK3588_MIPI_CTRL0_DMA_EN      BIT(28)
#define RK3588_MIPI_CTRL0_HIGH_ALIGN  BIT(27)
#define RK3588_MIPI_CTRL0_WRDDR(type) ((type) << 5)
#define RK3588_MIPI_CTRL0_CROP_EN     BIT(4)
#define RK3588_MIPI_CTRL0_PARSE(type) ((type) << 1)

#define RK3568_MIPI_CTRL_PRESS(v)     (((v) & 0x3) << 13)
#define RK3568_MIPI_CTRL_PRESS_EN     BIT(12)
#define RK3568_MIPI_CTRL_HURRY(v)     (((v) & 0x3) << 5)
#define RK3568_MIPI_CTRL_HURRY_EN     BIT(4)
#define RK3568_MIPI_CTRL_WATER_LINE_25 (0x2 << 1)
#define RK3568_MIPI_CTRL_WATER_LINE_EN BIT(0)
#define RK3568_MIPI_CTRL_TUNABLE      (GENMASK(14, 12) | GENMASK(6, 4) | \
				       GENMASK(2, 0))

#define RK3588_MIPI_CTRL_CAP_EN       BIT(0)

#define RKCIF_MIPI_CTRL0_DT_ID(id)    ((id) << 10)
#define RKCIF_MIPI_CTRL0_VC_ID(id)    ((id) << 8)
#define RKCIF_MIPI_CTRL0_CAP_EN	      BIT(0)

#define RKCIF_MIPI_INT_FRAME0_END(id) BIT(8 + (id) * 2 + 0)
#define RKCIF_MIPI_INT_FRAME1_END(id) BIT(8 + (id) * 2 + 1)
#define RKCIF_MIPI_INT_FRAME_END_ALL  GENMASK(15, 8)

/*
 * DMA Y and UV FIFO overflow, config FIFO overflow, bandwidth lack and
 * CSI-2 receiver FIFO overflow
 */
#define RK3568_MIPI_INT_ERRORS	      GENMASK(20, 16)

/* error interrupts after which they are masked until the next start */
#define RKCIF_MIPI_ERRORS_MAX	      100

static const struct rkcif_output_fmt mipi_out_fmts[] = {
	/* YUV formats */
	{
		.fourcc = V4L2_PIX_FMT_YUYV,
		.mbus_code = MEDIA_BUS_FMT_YUYV8_1X16,
		.depth = 16,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_YUV422_8B,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_UYVY,
		.mbus_code = MEDIA_BUS_FMT_UYVY8_1X16,
		.depth = 16,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_YUV422_8B,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_YVYU,
		.mbus_code = MEDIA_BUS_FMT_YVYU8_1X16,
		.depth = 16,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_YUV422_8B,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_VYUY,
		.mbus_code = MEDIA_BUS_FMT_VYUY8_1X16,
		.depth = 16,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_YUV422_8B,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	/* RGB formats */
	{
		.fourcc = V4L2_PIX_FMT_RGB24,
		.mbus_code = MEDIA_BUS_FMT_RGB888_1X24,
		.depth = 24,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RGB888,
			.type = RKCIF_MIPI_TYPE_RGB888,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_BGR24,
		.mbus_code = MEDIA_BUS_FMT_BGR888_1X24,
		.depth = 24,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RGB888,
			.type = RKCIF_MIPI_TYPE_RGB888,
		},
	},
	/* Bayer formats */
	{
		.fourcc = V4L2_PIX_FMT_SBGGR8,
		.mbus_code = MEDIA_BUS_FMT_SBGGR8_1X8,
		.depth = 8,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW8,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGBRG8,
		.mbus_code = MEDIA_BUS_FMT_SGBRG8_1X8,
		.depth = 8,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW8,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGRBG8,
		.mbus_code = MEDIA_BUS_FMT_SGRBG8_1X8,
		.depth = 8,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW8,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SRGGB8,
		.mbus_code = MEDIA_BUS_FMT_SRGGB8_1X8,
		.depth = 8,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW8,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SBGGR10,
		.mbus_code = MEDIA_BUS_FMT_SBGGR10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SBGGR10P,
		.mbus_code = MEDIA_BUS_FMT_SBGGR10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGBRG10,
		.mbus_code = MEDIA_BUS_FMT_SGBRG10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGBRG10P,
		.mbus_code = MEDIA_BUS_FMT_SGBRG10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGRBG10,
		.mbus_code = MEDIA_BUS_FMT_SGRBG10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGRBG10P,
		.mbus_code = MEDIA_BUS_FMT_SGRBG10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SRGGB10,
		.mbus_code = MEDIA_BUS_FMT_SRGGB10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SRGGB10P,
		.mbus_code = MEDIA_BUS_FMT_SRGGB10_1X10,
		.depth = 10,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW10,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW10,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SBGGR12,
		.mbus_code = MEDIA_BUS_FMT_SBGGR12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SBGGR12P,
		.mbus_code = MEDIA_BUS_FMT_SBGGR12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGBRG12,
		.mbus_code = MEDIA_BUS_FMT_SGBRG12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGBRG12P,
		.mbus_code = MEDIA_BUS_FMT_SGBRG12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGRBG12,
		.mbus_code = MEDIA_BUS_FMT_SGRBG12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SGRBG12P,
		.mbus_code = MEDIA_BUS_FMT_SGRBG12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SRGGB12,
		.mbus_code = MEDIA_BUS_FMT_SRGGB12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
	{
		.fourcc = V4L2_PIX_FMT_SRGGB12P,
		.mbus_code = MEDIA_BUS_FMT_SRGGB12_1X12,
		.depth = 12,
		.cplanes = 1,
		.mipi = {
			.dt = MIPI_CSI2_DT_RAW12,
			.compact = true,
			.type = RKCIF_MIPI_TYPE_RAW12,
		},
	},
};

static const struct rkcif_input_fmt mipi_in_fmts[] = {
	/* YUV formats */
	{
		.mbus_code = MEDIA_BUS_FMT_YUYV8_1X16,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_UYVY8_1X16,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_YVYU8_1X16,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_VYUY8_1X16,
	},
	/* RGB formats */
	{
		.mbus_code = MEDIA_BUS_FMT_RGB888_1X24,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_BGR888_1X24,
	},
	/* Bayer formats */
	{
		.mbus_code = MEDIA_BUS_FMT_SBGGR8_1X8,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SGBRG8_1X8,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SGRBG8_1X8,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SRGGB8_1X8,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SBGGR10_1X10,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SGBRG10_1X10,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SGRBG10_1X10,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SRGGB10_1X10,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SBGGR12_1X12,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SGBRG12_1X12,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SGRBG12_1X12,
	},
	{
		.mbus_code = MEDIA_BUS_FMT_SRGGB12_1X12,
	},
};

static u32
rkcif_rk3568_mipi_ctrl0(struct rkcif_stream *stream,
			const struct rkcif_output_fmt *active_out_fmt)
{
	u32 ctrl0 = RKCIF_MIPI_CTRL0_DT_ID(active_out_fmt->mipi.dt) |
		    RKCIF_MIPI_CTRL0_CAP_EN | RK3568_MIPI_CTRL0_CROP_EN;

	if (active_out_fmt->mipi.compact)
		ctrl0 |= RK3568_MIPI_CTRL0_COMPACT_EN;

	switch (active_out_fmt->mipi.type) {
	case RKCIF_MIPI_TYPE_RAW8:
		break;
	case RKCIF_MIPI_TYPE_RAW10:
		ctrl0 |= RK3568_MIPI_CTRL0_WRDDR(0x1);
		break;
	case RKCIF_MIPI_TYPE_RAW12:
		ctrl0 |= RK3568_MIPI_CTRL0_WRDDR(0x2);
		break;
	case RKCIF_MIPI_TYPE_RGB888:
		ctrl0 |= RK3568_MIPI_CTRL0_WRDDR(0x3);
		break;
	case RKCIF_MIPI_TYPE_YUV422SP:
		ctrl0 |= RK3568_MIPI_CTRL0_WRDDR(0x4);
		break;
	case RKCIF_MIPI_TYPE_YUV420SP:
		ctrl0 |= RK3568_MIPI_CTRL0_WRDDR(0x5);
		break;
	case RKCIF_MIPI_TYPE_YUV400:
		ctrl0 |= RK3568_MIPI_CTRL0_WRDDR(0x6);
		break;
	default:
		break;
	}

	return ctrl0;
}

const struct rkcif_mipi_match_data rkcif_rk3568_vicap_mipi_match_data = {
	.mipi_num = 1,
	.int_err_mask = RK3568_MIPI_INT_ERRORS,
	/*
	 * Raise the urgency of the DMA writes once the FIFO fills to the
	 * water line, with the vendor kernel's values (the reset value 0x1
	 * leaves them off).
	 */
	.mipi_ctrl = RK3568_MIPI_CTRL_PRESS(3) | RK3568_MIPI_CTRL_PRESS_EN |
		     RK3568_MIPI_CTRL_HURRY(3) | RK3568_MIPI_CTRL_HURRY_EN |
		     RK3568_MIPI_CTRL_WATER_LINE_25 |
		     RK3568_MIPI_CTRL_WATER_LINE_EN,
	.mipi_ctrl_tunable = RK3568_MIPI_CTRL_TUNABLE,
	.mipi_ctrl0 = rkcif_rk3568_mipi_ctrl0,
	.regs = {
		[RKCIF_MIPI_CTRL] = 0x20,
		[RKCIF_MIPI_INTEN] = 0xa4,
		[RKCIF_MIPI_INTSTAT] = 0xa8,
	},
	.regs_id = {
		[RKCIF_ID0] = {
			[RKCIF_MIPI_CTRL0] = 0x00,
			[RKCIF_MIPI_CTRL1] = 0x04,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x24,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x2c,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x34,
			[RKCIF_MIPI_FRAME0_VLW_UV] = 0x3c,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x28,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x30,
			[RKCIF_MIPI_FRAME1_VLW_Y] = 0x38,
			[RKCIF_MIPI_FRAME1_VLW_UV] = 0x40,
			[RKCIF_MIPI_CROP_START] = 0xbc,
		},
		[RKCIF_ID1] = {
			[RKCIF_MIPI_CTRL0] = 0x08,
			[RKCIF_MIPI_CTRL1] = 0x0c,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x44,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x4c,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x54,
			[RKCIF_MIPI_FRAME0_VLW_UV] = 0x5c,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x48,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x50,
			[RKCIF_MIPI_FRAME1_VLW_Y] = 0x58,
			[RKCIF_MIPI_FRAME1_VLW_UV] = 0x60,
			[RKCIF_MIPI_CROP_START] = 0xc0,
		},
		[RKCIF_ID2] = {
			[RKCIF_MIPI_CTRL0] = 0x10,
			[RKCIF_MIPI_CTRL1] = 0x14,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x64,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x6c,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x74,
			[RKCIF_MIPI_FRAME0_VLW_UV] = 0x7c,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x68,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x70,
			[RKCIF_MIPI_FRAME1_VLW_Y] = 0x78,
			[RKCIF_MIPI_FRAME1_VLW_UV] = 0x80,
			[RKCIF_MIPI_CROP_START] = 0xc4,
		},
		[RKCIF_ID3] = {
			[RKCIF_MIPI_CTRL0] = 0x18,
			[RKCIF_MIPI_CTRL1] = 0x1c,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x84,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x8c,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x94,
			[RKCIF_MIPI_FRAME0_VLW_UV] = 0x9c,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x88,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x90,
			[RKCIF_MIPI_FRAME1_VLW_Y] = 0x98,
			[RKCIF_MIPI_FRAME1_VLW_UV] = 0xa0,
			[RKCIF_MIPI_CROP_START] = 0xc8,
		},
	},
	.blocks = {
		{
			.offset = 0x80,
		},
	},
};

static u32
rkcif_rk3588_mipi_ctrl0(struct rkcif_stream *stream,
			const struct rkcif_output_fmt *active_out_fmt)
{
	u32 ctrl0 = 0;

	ctrl0 |= RK3588_MIPI_CTRL0_DMA_EN;
	ctrl0 |= RKCIF_MIPI_CTRL0_DT_ID(active_out_fmt->mipi.dt);
	ctrl0 |= RK3588_MIPI_CTRL0_CROP_EN;
	ctrl0 |= RKCIF_MIPI_CTRL0_CAP_EN;

	switch (active_out_fmt->mipi.type) {
	case RKCIF_MIPI_TYPE_RAW8:
		break;
	case RKCIF_MIPI_TYPE_RAW10:
		ctrl0 |= RK3588_MIPI_CTRL0_PARSE(0x1);
		if (!active_out_fmt->mipi.compact)
			ctrl0 |= RK3588_MIPI_CTRL0_WRDDR(0x1);
		break;
	case RKCIF_MIPI_TYPE_RAW12:
		ctrl0 |= RK3588_MIPI_CTRL0_PARSE(0x2);
		if (!active_out_fmt->mipi.compact)
			ctrl0 |= RK3588_MIPI_CTRL0_WRDDR(0x1);
		break;
	case RKCIF_MIPI_TYPE_RGB888:
		break;
	case RKCIF_MIPI_TYPE_YUV422SP:
		ctrl0 |= RK3588_MIPI_CTRL0_WRDDR(0x4);
		break;
	case RKCIF_MIPI_TYPE_YUV420SP:
		ctrl0 |= RK3588_MIPI_CTRL0_WRDDR(0x5);
		break;
	case RKCIF_MIPI_TYPE_YUV400:
		ctrl0 |= RK3588_MIPI_CTRL0_WRDDR(0x3);
		break;
	default:
		break;
	}

	return ctrl0;
}

const struct rkcif_mipi_match_data rkcif_rk3588_vicap_mipi_match_data = {
	.mipi_num = 6,
	.mipi_ctrl = RK3588_MIPI_CTRL_CAP_EN,
	.mipi_ctrl0 = rkcif_rk3588_mipi_ctrl0,
	.regs = {
		[RKCIF_MIPI_CTRL] = 0x20,
		[RKCIF_MIPI_INTEN] = 0x74,
		[RKCIF_MIPI_INTSTAT] = 0x78,
	},
	.regs_id = {
		[RKCIF_ID0] = {
			[RKCIF_MIPI_CTRL0] = 0x00,
			[RKCIF_MIPI_CTRL1] = 0x04,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x24,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x2c,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x34,
			[RKCIF_MIPI_FRAME0_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x28,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x30,
			[RKCIF_MIPI_FRAME1_VLW_Y] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_CROP_START] = 0x8c,
		},
		[RKCIF_ID1] = {
			[RKCIF_MIPI_CTRL0] = 0x08,
			[RKCIF_MIPI_CTRL1] = 0x0c,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x38,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x40,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x48,
			[RKCIF_MIPI_FRAME0_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x3c,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x44,
			[RKCIF_MIPI_FRAME1_VLW_Y] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_CROP_START] = 0x90,
		},
		[RKCIF_ID2] = {
			[RKCIF_MIPI_CTRL0] = 0x10,
			[RKCIF_MIPI_CTRL1] = 0x14,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x4c,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x54,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x5c,
			[RKCIF_MIPI_FRAME0_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x50,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x58,
			[RKCIF_MIPI_FRAME1_VLW_Y] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_CROP_START] = 0x94,
		},
		[RKCIF_ID3] = {
			[RKCIF_MIPI_CTRL0] = 0x18,
			[RKCIF_MIPI_CTRL1] = 0x1c,
			[RKCIF_MIPI_FRAME0_ADDR_Y] = 0x60,
			[RKCIF_MIPI_FRAME0_ADDR_UV] = 0x68,
			[RKCIF_MIPI_FRAME0_VLW_Y] = 0x70,
			[RKCIF_MIPI_FRAME0_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_ADDR_Y] = 0x64,
			[RKCIF_MIPI_FRAME1_ADDR_UV] = 0x6c,
			[RKCIF_MIPI_FRAME1_VLW_Y] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_FRAME1_VLW_UV] = RKCIF_REGISTER_NOTSUPPORTED,
			[RKCIF_MIPI_CROP_START] = 0x98,
		},
	},
	.blocks = {
		{
			.offset = 0x100,
		},
		{
			.offset = 0x200,
		},
		{
			.offset = 0x300,
		},
		{
			.offset = 0x400,
		},
		{
			.offset = 0x500,
		},
		{
			.offset = 0x600,
		},
	},
};

static inline unsigned int rkcif_mipi_get_reg(struct rkcif_interface *interface,
					      unsigned int index)
{
	struct rkcif_device *rkcif = interface->rkcif;
	unsigned int block, offset, reg;

	block = interface->index - RKCIF_MIPI_BASE;

	if (WARN_ON_ONCE(block >= ARRAY_SIZE(rkcif->match_data->mipi->blocks)) ||
	    WARN_ON_ONCE(index >= ARRAY_SIZE(rkcif->match_data->mipi->regs)))
		return RKCIF_REGISTER_NOTSUPPORTED;

	offset = rkcif->match_data->mipi->blocks[block].offset;
	reg = rkcif->match_data->mipi->regs[index];
	if (reg == RKCIF_REGISTER_NOTSUPPORTED)
		return reg;

	return offset + reg;
}

static inline unsigned int rkcif_mipi_id_get_reg(struct rkcif_stream *stream,
						 unsigned int index)
{
	struct rkcif_device *rkcif = stream->rkcif;
	unsigned int block, id, offset, reg;

	block = stream->interface->index - RKCIF_MIPI_BASE;
	id = stream->id;

	if (WARN_ON_ONCE(block >= ARRAY_SIZE(rkcif->match_data->mipi->blocks)) ||
	    WARN_ON_ONCE(id >= ARRAY_SIZE(rkcif->match_data->mipi->regs_id)) ||
	    WARN_ON_ONCE(index >= ARRAY_SIZE(rkcif->match_data->mipi->regs_id[id])))
		return RKCIF_REGISTER_NOTSUPPORTED;

	offset = rkcif->match_data->mipi->blocks[block].offset;
	reg = rkcif->match_data->mipi->regs_id[id][index];
	if (reg == RKCIF_REGISTER_NOTSUPPORTED)
		return reg;

	return offset + reg;
}

static inline __maybe_unused void
rkcif_mipi_write(struct rkcif_interface *interface, unsigned int index, u32 val)
{
	unsigned int addr = rkcif_mipi_get_reg(interface, index);

	if (addr == RKCIF_REGISTER_NOTSUPPORTED)
		return;

	writel(val, interface->rkcif->base_addr + addr);
}

static inline __maybe_unused void
rkcif_mipi_stream_write(struct rkcif_stream *stream, unsigned int index,
			u32 val)
{
	unsigned int addr = rkcif_mipi_id_get_reg(stream, index);

	if (addr == RKCIF_REGISTER_NOTSUPPORTED)
		return;

	writel(val, stream->rkcif->base_addr + addr);
}

static inline __maybe_unused u32
rkcif_mipi_read(struct rkcif_interface *interface, unsigned int index)
{
	unsigned int addr = rkcif_mipi_get_reg(interface, index);

	if (addr == RKCIF_REGISTER_NOTSUPPORTED)
		return 0;

	return readl(interface->rkcif->base_addr + addr);
}

static inline __maybe_unused u32
rkcif_mipi_stream_read(struct rkcif_stream *stream, unsigned int index)
{
	unsigned int addr = rkcif_mipi_id_get_reg(stream, index);

	if (addr == RKCIF_REGISTER_NOTSUPPORTED)
		return 0;

	return readl(stream->rkcif->base_addr + addr);
}

static void rkcif_mipi_queue_buffer(struct rkcif_stream *stream,
				    unsigned int index)
{
	struct rkcif_buffer *buffer = stream->buffers[index];
	u32 frm_addr_y, frm_addr_uv;

	frm_addr_y = index ? RKCIF_MIPI_FRAME1_ADDR_Y :
			     RKCIF_MIPI_FRAME0_ADDR_Y;
	frm_addr_uv = index ? RKCIF_MIPI_FRAME1_ADDR_UV :
			      RKCIF_MIPI_FRAME0_ADDR_UV;

	rkcif_mipi_stream_write(stream, frm_addr_y,
				buffer->buff_addr[RKCIF_PLANE_Y]);
	rkcif_mipi_stream_write(stream, frm_addr_uv,
				buffer->buff_addr[RKCIF_PLANE_UV]);
}

/*
 * Clear status bits by writing them. The TRM marks them write 1 to clear,
 * which is to be confirmed on the hardware: log what the write does.
 */
static void rkcif_mipi_clear_intstat(struct rkcif_interface *interface,
				     u32 bits, const char *what)
{
	u32 before, after;

	before = rkcif_mipi_read(interface, RKCIF_MIPI_INTSTAT);
	rkcif_mipi_write(interface, RKCIF_MIPI_INTSTAT, bits);
	after = rkcif_mipi_read(interface, RKCIF_MIPI_INTSTAT);

	dev_info(interface->rkcif->dev,
		 "%s: intstat %#x, wrote %#x, now %#x%s\n", what, before, bits,
		 after, after & bits ? " (written bits still set)" : "");
}

/*
 * Experimental: capture the lines of another CSI-2 data type, such as a
 * sensor's embedded data (0x12), beside stream ID0 through ID3, into a buffer
 * that debugfs shows (rkcif/side). Both of ID3's frame addresses point to the
 * buffer, so it holds the latest frame's lines; read it after dequeuing the
 * frame. The lines are as long as stream ID0's in bytes.
 */
static int side_dt;
module_param(side_dt, int, 0644);
MODULE_PARM_DESC(side_dt,
		 "CSI-2 data type captured beside stream ID0 for debugfs (0: off)");

static int side_lines = 4;
module_param(side_lines, int, 0644);
MODULE_PARM_DESC(side_lines, "lines of the side capture");

static struct {
	void *cpu;
	dma_addr_t dma;
	size_t size;
	struct debugfs_blob_wrapper blob;
	struct dentry *file;
} rkcif_side;

/* rkcif/ in debugfs */
static struct dentry *rkcif_debugfs;

static void rkcif_mipi_side_start(struct rkcif_stream *stream,
				  const struct rkcif_output_fmt *fmt)
{
	struct rkcif_interface *interface = stream->interface;
	struct rkcif_device *rkcif = stream->rkcif;
	struct rkcif_output_fmt side_fmt = {
		.mipi = {
			.dt = side_dt,
			.type = RKCIF_MIPI_TYPE_RAW8,
		},
	};
	struct rkcif_stream *side;
	u32 width, vlw, lines = clamp(side_lines, 1, 64);
	size_t size;

	if (!side_dt || stream->id != RKCIF_ID0 ||
	    interface->streams_num <= RKCIF_ID3)
		return;

	side = &interface->streams[RKCIF_ID3];
	width = stream->pix.width * fmt->depth / 8;
	vlw = ALIGN(width, 8);
	size = vlw * lines;

	if (rkcif_side.cpu && rkcif_side.size < size) {
		dma_free_coherent(rkcif->dev, rkcif_side.size, rkcif_side.cpu,
				  rkcif_side.dma);
		rkcif_side.cpu = NULL;
	}

	if (!rkcif_side.cpu) {
		rkcif_side.cpu = dma_alloc_coherent(rkcif->dev, size,
						    &rkcif_side.dma, GFP_KERNEL);
		if (!rkcif_side.cpu)
			return;
		rkcif_side.size = size;
	}

	memset(rkcif_side.cpu, 0, rkcif_side.size);
	rkcif_side.blob.data = rkcif_side.cpu;
	rkcif_side.blob.size = size;

	if (!rkcif_side.file)
		rkcif_side.file = debugfs_create_blob("side", 0444,
						      rkcif_debugfs,
						      &rkcif_side.blob);

	rkcif_mipi_stream_write(side, RKCIF_MIPI_FRAME0_ADDR_Y, rkcif_side.dma);
	rkcif_mipi_stream_write(side, RKCIF_MIPI_FRAME1_ADDR_Y, rkcif_side.dma);
	rkcif_mipi_stream_write(side, RKCIF_MIPI_FRAME0_VLW_Y, vlw);
	rkcif_mipi_stream_write(side, RKCIF_MIPI_FRAME1_VLW_Y, vlw);
	rkcif_mipi_stream_write(side, RKCIF_MIPI_CROP_START, 0);
	rkcif_mipi_stream_write(side, RKCIF_MIPI_CTRL1,
				RKCIF_XY_COORD(width, lines));
	rkcif_mipi_stream_write(side, RKCIF_MIPI_CTRL0,
				rkcif->match_data->mipi->mipi_ctrl0(side,
								    &side_fmt));

	dev_info(rkcif->dev, "side capture: data type %#x, %u lines of %u bytes\n",
		 side_dt, lines, width);
}

static void rkcif_mipi_side_stop(struct rkcif_stream *stream)
{
	struct rkcif_interface *interface = stream->interface;

	if (stream->id != RKCIF_ID0 || interface->streams_num <= RKCIF_ID3 ||
	    !rkcif_side.cpu)
		return;

	rkcif_mipi_stream_write(&interface->streams[RKCIF_ID3],
				RKCIF_MIPI_CTRL0, 0);
}

static int rkcif_mipi_start_streaming(struct rkcif_stream *stream)
{
	struct rkcif_interface *interface = stream->interface;
	const struct rkcif_output_fmt *active_out_fmt;
	const struct rkcif_mipi_match_data *match_data;
	struct v4l2_subdev_state *state;
	u32 ctrl0 = 0, ctrl1 = 0, int_temp = 0, int_mask = 0, vlw = 0;
	u16 height, width;
	int ret = -EINVAL;

	state = v4l2_subdev_lock_and_get_active_state(&interface->sd);

	active_out_fmt = rkcif_stream_find_output_fmt(stream, false,
						      stream->pix.pixelformat);
	if (!active_out_fmt)
		goto out;

	height = stream->pix.height;
	width = stream->pix.width;
	vlw = stream->pix.plane_fmt[0].bytesperline;

	match_data = stream->rkcif->match_data->mipi;
	if (match_data->mipi_ctrl0)
		ctrl0 = match_data->mipi_ctrl0(stream, active_out_fmt);

	ctrl1 = RKCIF_XY_COORD(width, height);

	int_mask |= RKCIF_MIPI_INT_FRAME0_END(stream->id);
	int_mask |= RKCIF_MIPI_INT_FRAME1_END(stream->id);
	int_mask |= match_data->int_err_mask;
	interface->errors = 0;

	/* the status bits are write 1 to clear: drop stale ones, then enable */
	rkcif_mipi_clear_intstat(interface, int_mask, "start");

	int_temp = rkcif_mipi_read(interface, RKCIF_MIPI_INTEN);
	int_temp |= int_mask;
	rkcif_mipi_write(interface, RKCIF_MIPI_INTEN, int_temp);

	rkcif_mipi_stream_write(stream, RKCIF_MIPI_FRAME0_VLW_Y, vlw);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_FRAME1_VLW_Y, vlw);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_FRAME0_VLW_UV, vlw);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_FRAME1_VLW_UV, vlw);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_CROP_START, 0x0);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_CTRL1, ctrl1);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_CTRL0, ctrl0);

	rkcif_mipi_side_start(stream, active_out_fmt);

	rkcif_mipi_write(interface, RKCIF_MIPI_CTRL,
			 (match_data->mipi_ctrl & ~match_data->mipi_ctrl_tunable) |
			 (READ_ONCE(interface->mipi_ctrl) &
			  match_data->mipi_ctrl_tunable));

	ret = 0;

out:
	v4l2_subdev_unlock_state(state);
	return ret;
}

/*
 * Called from the interrupt handler at the frame end after a stop request,
 * so it takes no locks: it touches only the stream's registers.
 */
static void rkcif_mipi_stop_streaming(struct rkcif_stream *stream)
{
	struct rkcif_interface *interface = stream->interface;
	u32 int_temp = 0, int_mask = 0;

	rkcif_mipi_stream_write(stream, RKCIF_MIPI_CTRL0, 0);
	rkcif_mipi_side_stop(stream);

	int_mask |= RKCIF_MIPI_INT_FRAME0_END(stream->id);
	int_mask |= RKCIF_MIPI_INT_FRAME1_END(stream->id);

	int_temp = rkcif_mipi_read(interface, RKCIF_MIPI_INTEN);
	int_temp &= ~int_mask;
	/* the error interrupts stay on while another stream runs */
	if (!(int_temp & RKCIF_MIPI_INT_FRAME_END_ALL))
		int_temp &= ~stream->rkcif->match_data->mipi->int_err_mask;
	rkcif_mipi_write(interface, RKCIF_MIPI_INTEN, int_temp);

	/* write 1 to clear: only this stream's bits */
	rkcif_mipi_clear_intstat(interface, int_mask, "stop");

	stream->stopping = false;
}

static void rkcif_mipi_set_crop(struct rkcif_stream *stream, u16 left, u16 top)
{
	u32 val;

	val = RKCIF_XY_COORD(left, top);
	rkcif_mipi_stream_write(stream, RKCIF_MIPI_CROP_START, val);
}

irqreturn_t rkcif_mipi_isr(int irq, void *ctx)
{
	struct device *dev = ctx;
	struct rkcif_device *rkcif = dev_get_drvdata(dev);
	irqreturn_t ret = IRQ_NONE;
	u32 intstat;

	for (unsigned int i = 0; i < rkcif->match_data->mipi->mipi_num; i++) {
		enum rkcif_interface_index index = RKCIF_MIPI_BASE + i;
		struct rkcif_interface *interface = &rkcif->interfaces[index];

		/* an interface without an endpoint has no streams */
		if (!interface->streams_num)
			continue;

		intstat = rkcif_mipi_read(interface, RKCIF_MIPI_INTSTAT);
		rkcif_mipi_write(interface, RKCIF_MIPI_INTSTAT, intstat);

		/* debug: does writing the status back clear it? */
		if (intstat) {
			u32 after = rkcif_mipi_read(interface,
						    RKCIF_MIPI_INTSTAT);

			if (after & intstat)
				dev_warn_ratelimited(rkcif->dev,
						     "mipi%u: intstat %#x, after writing it back %#x\n",
						     i, intstat, after);
			else
				dev_info_once(rkcif->dev,
					      "mipi%u: intstat %#x, after writing it back %#x\n",
					      i, intstat, after);
		}

		if (intstat & rkcif->match_data->mipi->int_err_mask) {
			u32 err_mask = rkcif->match_data->mipi->int_err_mask;

			ret = IRQ_HANDLED;
			dev_err_ratelimited(rkcif->dev,
					    "mipi%u: error interrupt, status %#x\n",
					    i, intstat & err_mask);

			if (++interface->errors == RKCIF_MIPI_ERRORS_MAX) {
				dev_err(rkcif->dev,
					"mipi%u: too many errors, masking them\n",
					i);
				rkcif_mipi_write(interface, RKCIF_MIPI_INTEN,
						 rkcif_mipi_read(interface,
								 RKCIF_MIPI_INTEN) &
						 ~err_mask);
			}
		}

		for (unsigned int j = 0; j < interface->streams_num; j++) {
			struct rkcif_stream *stream = &interface->streams[j];

			if (intstat & RKCIF_MIPI_INT_FRAME0_END(stream->id) ||
			    intstat & RKCIF_MIPI_INT_FRAME1_END(stream->id)) {
				ret = IRQ_HANDLED;

				if (stream->stopping) {
					rkcif_mipi_stop_streaming(stream);
					wake_up(&stream->wq_stopped);
					continue;
				}

				rkcif_stream_pingpong(stream);
			}
		}
	}

	return ret;
}

/*
 * rkcif/mipiN_ctrl: the path control register's value from the next stream
 * start on, for trying other DMA urgency settings. Only the bits the SoC lets
 * be tuned are used.
 */
static void rkcif_mipi_debugfs_init(struct rkcif_device *rkcif)
{
	const struct rkcif_mipi_match_data *match_data = rkcif->match_data->mipi;
	char name[16];

	rkcif_debugfs = debugfs_create_dir("rkcif", NULL);

	if (!match_data->mipi_ctrl_tunable)
		return;

	for (unsigned int i = 0; i < match_data->mipi_num; i++) {
		struct rkcif_interface *interface =
			&rkcif->interfaces[RKCIF_MIPI_BASE + i];

		if (!interface->streams_num)
			continue;

		snprintf(name, sizeof(name), "mipi%u_ctrl", i);
		debugfs_create_x32(name, 0644, rkcif_debugfs,
				   &interface->mipi_ctrl);
	}
}

int rkcif_mipi_register(struct rkcif_device *rkcif)
{
	int ret;

	if (!rkcif->match_data->mipi)
		return 0;

	for (unsigned int i = 0; i < rkcif->match_data->mipi->mipi_num; i++) {
		enum rkcif_interface_index index = RKCIF_MIPI_BASE + i;
		struct rkcif_interface *interface = &rkcif->interfaces[index];

		interface->index = index;
		interface->type = RKCIF_IF_MIPI;
		interface->in_fmts = mipi_in_fmts;
		interface->in_fmts_num = ARRAY_SIZE(mipi_in_fmts);
		interface->set_crop = rkcif_mipi_set_crop;
		interface->mipi_ctrl = rkcif->match_data->mipi->mipi_ctrl;
		interface->streams_num = 0;
		ret = rkcif_interface_register(rkcif, interface);
		if (ret)
			continue;

		for (unsigned int j = 0; j < RKCIF_ID_MAX; j++) {
			struct rkcif_stream *stream = &interface->streams[j];

			stream->id = j;
			stream->interface = interface;
			stream->out_fmts = mipi_out_fmts;
			stream->out_fmts_num = ARRAY_SIZE(mipi_out_fmts);
			stream->queue_buffer = rkcif_mipi_queue_buffer;
			stream->start_streaming = rkcif_mipi_start_streaming;
			stream->stop_streaming = rkcif_mipi_stop_streaming;
			ret = rkcif_stream_register(rkcif, stream);
			if (ret)
				goto err;
			interface->streams_num++;
		}
	}

	rkcif_mipi_debugfs_init(rkcif);

	return 0;

err:
	for (unsigned int i = 0; i < rkcif->match_data->mipi->mipi_num; i++) {
		enum rkcif_interface_index index = RKCIF_MIPI_BASE + i;
		struct rkcif_interface *interface = &rkcif->interfaces[index];

		for (unsigned int j = 0; j < interface->streams_num; j++)
			rkcif_stream_unregister(&interface->streams[j]);

		rkcif_interface_unregister(interface);
	}
	return ret;
}

void rkcif_mipi_unregister(struct rkcif_device *rkcif)
{
	if (!rkcif->match_data->mipi)
		return;

	debugfs_remove_recursive(rkcif_debugfs);
	rkcif_debugfs = NULL;
	if (rkcif_side.cpu)
		dma_free_coherent(rkcif->dev, rkcif_side.size, rkcif_side.cpu,
				  rkcif_side.dma);
	memset(&rkcif_side, 0, sizeof(rkcif_side));

	for (unsigned int i = 0; i < rkcif->match_data->mipi->mipi_num; i++) {
		enum rkcif_interface_index index = RKCIF_MIPI_BASE + i;
		struct rkcif_interface *interface = &rkcif->interfaces[index];

		for (unsigned int j = 0; j < interface->streams_num; j++)
			rkcif_stream_unregister(&interface->streams[j]);

		rkcif_interface_unregister(interface);
	}
}
