/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/*
 * Sony IMX214 sensor driver controls.
 */

#ifndef __UAPI_IMX214_H_
#define __UAPI_IMX214_H_

#include <linux/v4l2-controls.h>

/*
 * The sensor's own pixel corrections, on by default: dynamic correction of
 * single defective pixels, correction of the defect couplets mapped in the
 * sensor's OTP, and black level correction.
 */
#define V4L2_CID_IMX214_SINGLE_DEFECT_CORRECTION	(V4L2_CID_USER_IMX214_BASE + 0x01)
#define V4L2_CID_IMX214_COUPLET_CORRECTION		(V4L2_CID_USER_IMX214_BASE + 0x02)
#define V4L2_CID_IMX214_BLACK_LEVEL_CORRECTION		(V4L2_CID_USER_IMX214_BASE + 0x03)

/*
 * The sensor lengthens the frame by itself when the exposure needs it.
 * Off by default: the frame length is then what V4L2_CID_VBLANK sets.
 */
#define V4L2_CID_IMX214_AUTO_FRAME_LENGTH		(V4L2_CID_USER_IMX214_BASE + 0x04)

/* The sensor's temperature, -20 to 80 degrees C, read while streaming */
#define V4L2_CID_IMX214_TEMPERATURE			(V4L2_CID_USER_IMX214_BASE + 0x05)

/* The sensor's 8-bit frame counter, read while streaming */
#define V4L2_CID_IMX214_FRAME_COUNT			(V4L2_CID_USER_IMX214_BASE + 0x06)

/*
 * The 4 embedded data lines and the statistics lines sent with each frame
 * (CSI-2 data types 0x12 and 0x35). Fixed while streaming.
 */
#define V4L2_CID_IMX214_EMBEDDED_DATA			(V4L2_CID_USER_IMX214_BASE + 0x07)
#define V4L2_CID_IMX214_STATS_OUTPUT			(V4L2_CID_USER_IMX214_BASE + 0x08)

/*
 * Long exposure mode, 0 (off) to 7: the exposure, up to 128 frames of the
 * longest vertical period, scaled by 2 to this power.
 */
#define V4L2_CID_IMX214_LONG_EXPOSURE_SHIFT		(V4L2_CID_USER_IMX214_BASE + 0x09)

/*
 * How the binned modes combine the pixels: averaged (0), summed for low
 * light (1), or with Bayer weighting (2).
 */
#define V4L2_CID_IMX214_BINNING_WEIGHTING		(V4L2_CID_USER_IMX214_BASE + 0x0a)

#endif /* __UAPI_IMX214_H_ */
