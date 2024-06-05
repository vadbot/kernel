/******************************************************************************
 *
 * Copyright(c) 2019 Realtek Corporation. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of version 2 of the GNU General Public License as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 ******************************************************************************/

#include "../mac_priv.h"
#include "init_8852b.h"
#include "pwr_seq_func_8852b.h"
#include "cmac_tx_8852b.h"
#include "fwcmd_8852b.h"
#include "rrsr_8852b.h"
#include "coex_8852b.h"
#include "phy_rpt_8852b.h"
#include "tblupd_8852b.h"
#include "../tblupd.h"
#include "dbgpkg_8852b.h"
#include "efuse_8852b.h"
#include "hci_fc_8852b.h"
#include "dle_8852b.h"
#if MAC_AX_PCIE_SUPPORT
#include "_pcie_8852b.h"
#endif
#if MAC_AX_USB_SUPPORT
#include "_usb_8852b.h"
#endif
#if MAC_AX_SDIO_SUPPORT
#include "_sdio_8852b.h"
#endif

#if MAC_AX_8852B_SUPPORT
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdesignated-init"
/* PineTab-V port: designated initializers (CONFIG_RANDSTRUCT rejects
 * positional initializers of randomized structs). */
static struct mac_ax_priv_ops mac8852b_priv_ops = {
	.pwr_off = ((void *)0),
	.pwr_on = ((void *)0),
	.intf_pwr_switch = ((void *)0),
	.dmac_func_en = dmac_func_en_8852b,
	.dmac_func_pre_en = dmac_func_pre_en_8852b,
	.init_cctl_info = mac_init_cctl_info_8852b,
	.cmac_init = cmac_init,
	.cmac_func_en = cmac_func_en,
	.macid_idle_ck = macid_idle_ck_8852b,
	.stop_sch_tx = stop_sch_tx_8852b,
	.switch_efuse_bank = switch_efuse_bank_8852b,
	.enable_efuse_sw_pwr_cut = enable_efuse_sw_pwr_cut_8852b,
	.disable_efuse_sw_pwr_cut = disable_efuse_sw_pwr_cut_8852b,
	.get_h2creg_offset = get_h2creg_offset_8852b,
	.get_c2hreg_offset = get_c2hreg_offset_8852b,
	.ser_imr_config = ser_imr_config,
	.disconnect_flush_key = disconnect_flush_key,
	.sec_info_tbl_init = sec_info_tbl_init,
	.free_sec_info_tbl = free_sec_info_tbl,
	.mac_wowlan_secinfo = mac_wowlan_secinfo,
	.get_rrsr_cfg = mac_get_rrsr_cfg_8852b,
	.set_rrsr_cfg = mac_set_rrsr_cfg_8852b,
	.get_cts_rrsr_cfg = mac_get_cts_rrsr_cfg_8852b,
	.set_cts_rrsr_cfg = mac_set_cts_rrsr_cfg_8852b,
	.cfg_gnt = mac_cfg_gnt_8852b,
	.cfg_ctrl_path = mac_cfg_ctrl_path_8852b,
	.get_gnt = mac_get_gnt_8852b,
	.get_ctrl_path = mac_get_ctrl_path_8852b,
	.get_bbrpt_dle_cfg = get_bbrpt_dle_cfg_8852b,
	.dbg_port_sel = dbg_port_sel_8852b,
	.tx_flow_ptcl_dbg_port = tx_flow_ptcl_dbg_port_8852b,
	.tx_flow_sch_dbg_port = tx_flow_sch_dbg_port_8852b,
	.ss_stat_chk = ss_stat_chk_8852b,
	.dmac_dbg_dump = dmac_dbg_dump_8852b,
	.cmac_dbg_dump = cmac_dbg_dump_8852b,
	.crit_dbg_dump = crit_dbg_dump_8852b,
	.tx_dbg_dump = tx_dbg_dump_8852b,
	.coex_mac_init = coex_mac_init_8852b,
	.set_fc_page_ctrl_reg = set_fc_page_ctrl_reg_8852b,
	.get_fc_page_info = get_fc_page_info_8852b,
	.set_fc_pubpg = set_fc_pubpg_8852b,
	.get_fc_mix_info = get_fc_mix_info_8852b,
	.set_fc_h2c = set_fc_h2c_8852b,
	.set_fc_mix_cfg = set_fc_mix_cfg_8852b,
	.set_fc_func_en = set_fc_func_en_8852b,
	.dle_dfi_ctrl = dle_dfi_ctrl_8852b,
	.dle_is_txq_empty = dle_is_txq_empty_8852b,
	.dle_is_rxq_empty = dle_is_rxq_empty_8852b,
	.preload_cfg_set = preload_cfg_set_8852b,
	.preload_init_set = preload_init_set_8852b,
	.dle_func_en = dle_func_en_8852b,
	.dle_clk_en = dle_clk_en_8852b,
	.dle_mix_cfg = dle_mix_cfg_8852b,
	.wde_quota_cfg = wde_quota_cfg_8852b,
	.ple_quota_cfg = ple_quota_cfg_8852b,
	.chk_dle_rdy = chk_dle_rdy_8852b,
	.is_dbg_port_not_valid = is_dbg_port_not_valid_8852b,
	.dbg_port_sel_rst = dbg_port_sel_rst_8852b,
	.dle_dfi_sel = dle_dfi_sel_8852b,
	.bacam_init = mac_bacam_init,
	.usb_ep_cfg = usb_ep_cfg_8852b,
};

#pragma GCC diagnostic pop

struct mac_ax_priv_ops *get_mac_8852b_priv_ops(enum mac_ax_intf intf)
{
	switch (intf) {
#if MAC_AX_SDIO_SUPPORT
	case MAC_AX_INTF_SDIO:
		mac8852b_priv_ops.pwr_on = mac_pwr_on_sdio_8852b;
		mac8852b_priv_ops.pwr_off = mac_pwr_off_sdio_8852b;
		mac8852b_priv_ops.intf_pwr_switch = sdio_pwr_switch_8852b;
		break;
#endif
#if MAC_AX_USB_SUPPORT
	case MAC_AX_INTF_USB:
		mac8852b_priv_ops.pwr_on = mac_pwr_on_usb_8852b;
		mac8852b_priv_ops.pwr_off = mac_pwr_off_usb_8852b;
		mac8852b_priv_ops.intf_pwr_switch = usb_pwr_switch_8852b;
		break;
#endif
#if MAC_AX_PCIE_SUPPORT
	case MAC_AX_INTF_PCIE:
		mac8852b_priv_ops.pwr_on = mac_pwr_on_pcie_8852b;
		mac8852b_priv_ops.pwr_off = mac_pwr_off_pcie_8852b;
		mac8852b_priv_ops.intf_pwr_switch = pcie_pwr_switch;
		break;
#endif
	default:
		return NULL;
	}

	return &mac8852b_priv_ops;
}
#endif /* #if MAC_AX_8852B_SUPPORT */
