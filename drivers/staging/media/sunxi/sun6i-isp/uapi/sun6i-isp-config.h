/* SPDX-License-Identifier: ((GPL-2.0+ WITH Linux-syscall-note) OR MIT) */
/*
 * Allwinner A31 ISP Configuration
 */

#ifndef _UAPI_SUN6I_ISP_CONFIG_H
#define _UAPI_SUN6I_ISP_CONFIG_H

#include <linux/types.h>

#define V4L2_META_FMT_SUN6I_ISP_PARAMS v4l2_fourcc('S', '6', 'I', 'P') /* Allwinner A31 ISP Parameters */

#define SUN6I_ISP_MODULE_BAYER			(1U << 0)
#define SUN6I_ISP_MODULE_BDNF			(1U << 1)
#define SUN6I_ISP_MODULE_YUV_GAIN_OFFSET	(1U << 2)
#define SUN6I_ISP_MODULE_CNR			(1U << 3)
#define SUN6I_ISP_MODULE_CONTRAST		(1U << 4)
#define SUN6I_ISP_MODULE_SATURATION		(1U << 5)
#define SUN6I_ISP_MODULE_SHARP			(1U << 6)
#define SUN6I_ISP_MODULE_RGB2RGB		(1U << 7)
#define SUN6I_ISP_MODULE_GAMMA			(1U << 8)
#define SUN6I_ISP_MODULE_LSC			(1U << 9)
#define SUN6I_ISP_MODULE_DRC			(1U << 10)
#define SUN6I_ISP_MODULE_AE			(1U << 11)
#define SUN6I_ISP_MODULE_AF			(1U << 12)
#define SUN6I_ISP_MODULE_HIST			(1U << 13)
#define SUN6I_ISP_MODULE_AWB			(1U << 14)
#define SUN6I_ISP_MODULE_AFS			(1U << 15)

struct sun6i_isp_params_config_bayer {
	__u16	offset_r;
	__u16	offset_gr;
	__u16	offset_gb;
	__u16	offset_b;

	__u16	gain_r;
	__u16	gain_gr;
	__u16	gain_gb;
	__u16	gain_b;
};

struct sun6i_isp_params_config_bdnf {
	__u8	in_dis_min;
	__u8	in_dis_max;

	__u8	coefficients_g[7];
	__u8	coefficients_rb[5];
};

/*
 * Shares hardware registers with the bayer gain/offset, so BAYER and
 * YUV_GAIN_OFFSET are mutually exclusive in modules_used.
 */
struct sun6i_isp_params_config_yuv_gain_offset {
	__u16	gain_y;
	__u16	gain_u;
	__u16	gain_v;

	__u16	offset_y;
	__u16	offset_u;
	__u16	offset_v;
};

struct sun6i_isp_params_config_cnr {
	__u16	offset;
};

struct sun6i_isp_params_config_contrast {
	__u8	level;
	__u8	min;
	__u8	max;
};

struct sun6i_isp_params_config_saturation {
	__u8	saturation_r;
	__u8	saturation_g;
	__u8	saturation_b;

	__u16	gain;
};

struct sun6i_isp_params_config_sharp {
	__u16	level;

	__u8	min;
	__u8	max;
};

/* A 3x3 colour correction matrix and a per-channel offset. */
struct sun6i_isp_params_config_rgb2rgb {
	__u16	matrix[3][3];
	__u16	offset[3];
};

/* Gamma curve, one 16-bit entry per input level. */
struct sun6i_isp_params_config_gamma {
	__u16	table[256];
};

/*
 * Lens shading: the centre the falloff is measured from, a scale for how
 * fast it runs, and a per-channel correction curve along the radius.
 */
struct sun6i_isp_params_config_lsc {
	__u16	center_x;
	__u16	center_y;
	__u16	scale;

	__u16	table_r[256];
	__u16	table_g[256];
	__u16	table_b[256];
};

/* Dynamic range compression curve, one 16-bit entry per input level. */
struct sun6i_isp_params_config_drc {
	__u16	table[256];
};

/*
 * Window the statistics are gathered over, divided into a grid of zones
 * for the ones that report per-zone. Sizes and positions are in pixels;
 * the hardware wants them halved, which the driver does.
 */
struct sun6i_isp_params_config_h3a_window {
	__u8	horz_num;
	__u8	vert_num;

	__u16	width;
	__u16	height;
	__u16	horz_start;
	__u16	vert_start;
};

struct sun6i_isp_params_config_ae {
	struct sun6i_isp_params_config_h3a_window	window;

	__u16	low_brightness_threshold;
	__u16	high_brightness_threshold;
};

struct sun6i_isp_params_config_af {
	struct sun6i_isp_params_config_h3a_window	window;
};

/* No zone grid: the histogram covers its window as a whole. */
struct sun6i_isp_params_config_hist {
	struct sun6i_isp_params_config_h3a_window	window;

	__u8	mode;
};

/*
 * White balance gathers over a window with no zone grid of its own, and
 * takes a pair of saturation limits. The zone counts in the window are
 * ignored here.
 */
struct sun6i_isp_params_config_awb {
	struct sun6i_isp_params_config_h3a_window	window;

	__u16	saturation[2];
};

/* Flicker avoidance, a single tuning value. */
struct sun6i_isp_params_config_afs {
	__u8	anti_flicker;
};

struct sun6i_isp_params_config {
	__u32					modules_used;

	struct sun6i_isp_params_config_bayer	bayer;
	struct sun6i_isp_params_config_bdnf	bdnf;
	struct sun6i_isp_params_config_yuv_gain_offset	yuv_gain_offset;
	struct sun6i_isp_params_config_cnr	cnr;
	struct sun6i_isp_params_config_contrast	contrast;
	struct sun6i_isp_params_config_saturation	saturation;
	struct sun6i_isp_params_config_sharp	sharp;
	struct sun6i_isp_params_config_rgb2rgb	rgb2rgb;
	struct sun6i_isp_params_config_gamma	gamma;
	struct sun6i_isp_params_config_lsc	lsc;
	struct sun6i_isp_params_config_drc	drc;
	struct sun6i_isp_params_config_ae	ae;
	struct sun6i_isp_params_config_af	af;
	struct sun6i_isp_params_config_hist	hist;
	struct sun6i_isp_params_config_awb	awb;
	struct sun6i_isp_params_config_afs	afs;
};

#endif /* _UAPI_SUN6I_ISP_CONFIG_H */
