// SPDX-License-Identifier: GPL-2.0
/*
 * Rockchip PVTPLL clock driver
 *
 * The PVTPLL is a process/voltage/temperature compensated ring
 * oscillator that clocks a hard IP block (so far the CPU cluster) at
 * whatever frequency the silicon actually reaches under the current
 * conditions. There is no feedback loop and no readback: software only
 * selects one of a few rings and a delay-line length, and the rate the
 * oscillator is nominally configured for is what recalc reports.
 *
 * Register layout and the per-rate ring settings come from the vendor
 * BSP driver (Copyright (c) 2024 Rockchip Electronics Co., Ltd).
 */

#include <linux/clk-provider.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/regmap.h>

#include "clk.h"

#define RK3506_PVTPLL_CON0_L		0x00
#define RK3506_PVTPLL_CON0_H		0x04

#define RK3506_PVTPLL_START		BIT(0)
#define RK3506_PVTPLL_OSC_EN		BIT(1)
#define RK3506_PVTPLL_RING_SEL_SHIFT	8
#define RK3506_PVTPLL_RING_SEL_MASK	0x3
#define RK3506_PVTPLL_LENGTH_SHIFT	0
#define RK3506_PVTPLL_LENGTH_MASK	0x7f

struct rockchip_pvtpll;

struct rockchip_pvtpll_table {
	unsigned long rate;
	u32 ring_sel;
	u32 length;
};

struct rockchip_pvtpll_info {
	const struct rockchip_pvtpll_table *table;
	unsigned int table_size;
	int (*config)(struct rockchip_pvtpll *pvtpll,
		      const struct rockchip_pvtpll_table *table);
	unsigned long boot_rate;
};

struct rockchip_pvtpll {
	const struct rockchip_pvtpll_info *info;
	struct regmap *regmap;
	struct clk_hw hw;
	unsigned long cur_rate;
};

#define to_rockchip_pvtpll(_hw) container_of(_hw, struct rockchip_pvtpll, hw)

static const struct rockchip_pvtpll_table rk3506_core_pvtpll_table[] = {
	/* rate_hz, ring_sel, length */
	{ 1608000000, 0, 6 },
	{ 1512000000, 0, 6 },
	{ 1416000000, 0, 6 },
	{ 1296000000, 0, 6 },
	{ 1200000000, 0, 8 },
	{ 1008000000, 0, 15 },
};

static const struct rockchip_pvtpll_table *
rockchip_pvtpll_lookup(struct rockchip_pvtpll *pvtpll, unsigned long rate)
{
	const struct rockchip_pvtpll_info *info = pvtpll->info;
	unsigned int i;

	for (i = 0; i < info->table_size; i++)
		if (rate == info->table[i].rate)
			return &info->table[i];

	return NULL;
}

static int rk3506_pvtpll_config(struct rockchip_pvtpll *pvtpll,
				const struct rockchip_pvtpll_table *table)
{
	int ret;

	ret = regmap_write(pvtpll->regmap, RK3506_PVTPLL_CON0_L,
			   HIWORD_UPDATE(table->ring_sel,
					 RK3506_PVTPLL_RING_SEL_MASK,
					 RK3506_PVTPLL_RING_SEL_SHIFT));
	if (ret)
		return ret;

	ret = regmap_write(pvtpll->regmap, RK3506_PVTPLL_CON0_H,
			   HIWORD_UPDATE(table->length,
					 RK3506_PVTPLL_LENGTH_MASK,
					 RK3506_PVTPLL_LENGTH_SHIFT));
	if (ret)
		return ret;

	return regmap_write(pvtpll->regmap, RK3506_PVTPLL_CON0_L,
			    HIWORD_UPDATE(RK3506_PVTPLL_START |
					  RK3506_PVTPLL_OSC_EN,
					  RK3506_PVTPLL_START |
					  RK3506_PVTPLL_OSC_EN, 0));
}

static unsigned long rockchip_pvtpll_recalc_rate(struct clk_hw *hw,
						 unsigned long parent_rate)
{
	return to_rockchip_pvtpll(hw)->cur_rate;
}

static int rockchip_pvtpll_determine_rate(struct clk_hw *hw,
					  struct clk_rate_request *req)
{
	if (!rockchip_pvtpll_lookup(to_rockchip_pvtpll(hw), req->rate))
		return -EINVAL;

	return 0;
}

static int rockchip_pvtpll_set_rate(struct clk_hw *hw, unsigned long rate,
				    unsigned long parent_rate)
{
	struct rockchip_pvtpll *pvtpll = to_rockchip_pvtpll(hw);
	const struct rockchip_pvtpll_table *table;
	int ret;

	table = rockchip_pvtpll_lookup(pvtpll, rate);
	if (!table)
		return -EINVAL;

	ret = pvtpll->info->config(pvtpll, table);
	if (ret)
		return ret;

	pvtpll->cur_rate = rate;

	return 0;
}

static const struct clk_ops rockchip_pvtpll_ops = {
	.recalc_rate = rockchip_pvtpll_recalc_rate,
	.determine_rate = rockchip_pvtpll_determine_rate,
	.set_rate = rockchip_pvtpll_set_rate,
};

static const struct rockchip_pvtpll_info rk3506_core_pvtpll_info = {
	.table = rk3506_core_pvtpll_table,
	.table_size = ARRAY_SIZE(rk3506_core_pvtpll_table),
	.config = rk3506_pvtpll_config,
	.boot_rate = 1200000000,
};

static int rockchip_pvtpll_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_init_data init = {};
	struct rockchip_pvtpll *pvtpll;
	int ret;

	pvtpll = devm_kzalloc(dev, sizeof(*pvtpll), GFP_KERNEL);
	if (!pvtpll)
		return -ENOMEM;

	pvtpll->info = device_get_match_data(dev);
	if (!pvtpll->info)
		return -EINVAL;

	pvtpll->regmap = device_node_to_regmap(dev->of_node);
	if (IS_ERR(pvtpll->regmap))
		return PTR_ERR(pvtpll->regmap);

	init.name = "pvtpll";
	init.ops = &rockchip_pvtpll_ops;
	init.flags = CLK_GET_RATE_NOCACHE;
	of_property_read_string_index(dev->of_node, "clock-output-names",
				      0, &init.name);

	/*
	 * Out of reset the oscillator runs with the settings for the
	 * boot rate. Report that instead of 0 from the start, so that a
	 * reparent onto us before the first set_rate is not vetoed by
	 * the armclk divider notifier as an off-table rate.
	 */
	pvtpll->cur_rate = pvtpll->info->boot_rate;

	pvtpll->hw.init = &init;
	ret = devm_clk_hw_register(dev, &pvtpll->hw);
	if (ret)
		return ret;

	return devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get,
					   &pvtpll->hw);
}

static const struct of_device_id rockchip_pvtpll_match[] = {
	{
		.compatible = "rockchip,rk3506-core-pvtpll",
		.data = &rk3506_core_pvtpll_info,
	},
	{ /* sentinel */ }
};

static struct platform_driver rockchip_pvtpll_driver = {
	.driver = {
		.name = "rockchip-pvtpll",
		.of_match_table = rockchip_pvtpll_match,
	},
	.probe = rockchip_pvtpll_probe,
};
builtin_platform_driver(rockchip_pvtpll_driver);
