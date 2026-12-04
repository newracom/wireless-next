// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * nrc_wlan_ext: the extension of nrc_wlan (nrc-wlan-ext-api.h). Its entry
 * points register the ops with nrc_wlan; nrc_wlan attaches the device it
 * brings up. Attaching registers the private generic netlink family and the
 * APF debugfs directory under the device's; detaching removes both.
 */

#include <linux/debugfs.h>

#include "nrc.h"
#include "nrc-debug-common.h"
#include "nrc-apf.h"
#include "nrc-layers.h"
#include "nrc-netlink.h"
#include "nrc-wlan-ext-api.h"

/* Debug device of this module; level and mask are in nrc-wlan-ext-module.c */
struct device *nrc_debug_dev;

static struct dentry *nrc_ext_apf_dir;

static int nrc_ext_attach(struct nrc *nw)
{
	int ret;

	nrc_dbg_init(&nw->hw->wiphy->dev);
	ret = nrc_netlink_init(nw);
	if (ret) {
		nrc_dbg_init(NULL);
		return ret;
	}

	nrc_ext_apf_dir = debugfs_create_dir("apf", nw->debugfs);
	nrc_apf_debugfs_init(nrc_ext_apf_dir, nw);
	return 0;
}

static void nrc_ext_detach(struct nrc *nw)
{
	debugfs_remove(nrc_ext_apf_dir);
	nrc_ext_apf_dir = NULL;
	nrc_netlink_exit();
	nrc_dbg_init(NULL);
}

static const struct nrc_wlan_ext_ops nrc_ext_ops = {
	.attach = nrc_ext_attach,
	.detach = nrc_ext_detach,
	.log_rx = nrc_netlink_rx,
	.dcs_switch = nrc_netlink_dcs_switch_req,
	.chmgr_relay = nrc_netlink_chmgr_relay,
	.recovery = nrc_netlink_trigger_recovery,
};

int nrc_wlan_ext_init(void)
{
	return nrc_wlan_register_ext(&nrc_ext_ops);
}

void nrc_wlan_ext_exit(void)
{
	nrc_wlan_unregister_ext(&nrc_ext_ops);
}
