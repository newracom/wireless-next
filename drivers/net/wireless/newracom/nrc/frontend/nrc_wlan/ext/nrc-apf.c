// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 */

#include <linux/kernel.h>
#include <linux/version.h>

#include "nrc.h"
#include "nrc-hif.h"
#include "nrc-debug.h"
#include "nrc-ps.h"
#include "nrc-mac80211.h"
#include "nrc-apf.h"
#include "nrc-hal-core-interface.h"
#include "nrc-wim-wlan.h"

/*
 * ===========================================================================
 * APF (Android Packet Filter) Operations
 * ===========================================================================
 */

static int nrc_apf_wim_get_enable(struct nrc_hif_device *hdev, int *enable)
{
	int ret;

	if (!enable) {
		ERR_WLAN("Invalid enable pointer");
		return -EINVAL;
	}

	ret = nrc_wim_wlan_get(hdev, NULL, WIM_TLV_APF_ENABLE, NULL, 0, enable,
			       sizeof(*enable), WIM_RESP_TIMEOUT);
	if (ret)
		ERR_WLAN("Failed to get APF enable: %d", ret);
	return ret;
}

static int nrc_apf_wim_set_enable(struct nrc_hif_device *hdev, int enable)
{
	struct sk_buff *req_skb;

	req_skb = nrc_hal_ops_wim_alloc_skb_vif(0, WIM_CMD_SET,
						tlv_len(sizeof(int)));
	nrc_hal_ops_wim_skb_add_tlv(req_skb, WIM_TLV_APF_ENABLE, sizeof(int),
				    &enable);

	return nrc_hal_ops_wim_send(req_skb, GFP_KERNEL);
}

/* Return: the APF version, or (u32)-1 on failure */
static u32 nrc_apf_wim_get_version(struct nrc_hif_device *hdev)
{
	u32 version = -1;
	int ret;

	ret = nrc_wim_wlan_get(hdev, NULL, WIM_TLV_APF_VERSION, NULL, 0,
			       &version, sizeof(version), WIM_RESP_TIMEOUT);
	if (ret)
		ERR_WLAN("Failed to get APF version: %d", ret);
	return version;
}

/* Return: the APF program size limit, or (u32)-1 on failure */
static u32 nrc_apf_wim_get_maxlen(struct nrc_hif_device *hdev)
{
	u32 maxlen = -1;
	int ret;

	ret = nrc_wim_wlan_get(hdev, NULL, WIM_TLV_APF_MAXLEN, NULL, 0, &maxlen,
			       sizeof(maxlen), WIM_RESP_TIMEOUT);
	if (ret)
		ERR_WLAN("Failed to get APF maxlen: %d", ret);
	return maxlen;
}

static int nrc_apf_wim_set_packet_filter(struct nrc_hif_device *hdev,
					 u8 *program, size_t len)
{
	struct sk_buff *skb;

	skb = nrc_hal_ops_wim_alloc_skb_vif(0, WIM_CMD_SET, tlv_len(len));
	nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_APF_SET_FILTER, len, program);

	return nrc_hal_ops_wim_send(skb, GFP_KERNEL);
}

static int nrc_apf_wim_get_packet_filter(struct nrc_hif_device *hdev,
					 u32 src_offset, u8 *host_dst, u32 len)
{
	u64 param;
	int ret;

	if (len > WIM_MAX_SIZE) {
		ERR_WLAN("Filter length (%u) exceeds WIM size (%zu)", len,
			 WIM_MAX_SIZE);
		return -EMSGSIZE;
	}

	if (!host_dst) {
		ERR_WLAN("Invalid host_dst pointer");
		return -EINVAL;
	}

	param = (u64)src_offset << 32 | len;

	ret = nrc_wim_wlan_get(hdev, NULL, WIM_TLV_APF_GET_FILTER, &param,
			       sizeof(param), host_dst, len,
			       WIM_RESP_TIMEOUT * 10);
	if (ret)
		ERR_WLAN("Failed to get packet filter: %d", ret);
	return ret;
}

static int nrc_apf_wake_target(struct nrc *nw)
{
	int ret = 0;

	if (NRC_DRV_IS_ASLEEP(nw->hdev)) {
		DBG_STATE("Wake target for APF");
		ret = nrc_ps_set_mode(nw, NRC_PS_NONE, 2000, NULL,
				      NRC_PS_REASON_DRV_APF_CONFIG);
		if (ret == -1) {
			ret = -EBUSY;
		}
	}

	return ret;
}

static int nrc_apf_sleep_target(struct nrc *nw)
{
	if (!NRC_DRV_IS_ASLEEP(nw->hdev)) {
		nrc_ps_set_idle_mode(nw, "APF");
	}

	return 0;
}

static bool nrc_apf_is_supported(struct nrc *nw)
{
	int max_len;

	max_len = nrc_apf_get_maxlen(nw);
	if (max_len <= 0) {
		ERR("Operation not supported in current firmware");
		return false;
	}

	return true;
}

int nrc_apf_set_enable(struct nrc *nw, int enable)
{
	int ret;

	if (!nrc_apf_is_supported(nw)) {
		return -EOPNOTSUPP;
	}

	ret = nrc_apf_wim_set_enable(nw->hdev, enable);

	return ret;
}

int nrc_apf_get_enable(struct nrc *nw, int *enable)
{
	int ret;

	if (!nrc_apf_is_supported(nw)) {
		return -EOPNOTSUPP;
	}

	ret = nrc_apf_wim_get_enable(nw->hdev, enable);

	return ret;
}

int nrc_apf_get_version(struct nrc *nw)
{
	int ret;

	if (!nrc_apf_is_supported(nw)) {
		return -EOPNOTSUPP;
	}

	ret = nrc_apf_wim_get_version(nw->hdev);

	return ret;
}

int nrc_apf_get_maxlen(struct nrc *nw)
{
	int ret;

	ret = nrc_apf_wim_get_maxlen(nw->hdev);

	return ret;
}

int nrc_apf_set_packet_filter(struct nrc *nw, u8 *program, size_t len)
{
	int ret;
	int max_len;

	if (!nrc_apf_is_supported(nw)) {
		return -EOPNOTSUPP;
	}

	max_len = nrc_apf_get_maxlen(nw);
	/* maxlen <= 0 is "unsupported" (or a rejected read); it must not
	 * reach the unsigned comparison below as a huge value */
	if (max_len <= 0)
		return -EOPNOTSUPP;

	if (len > max_len) {
		ERR("The length value(%zu) exceeds the filter size(%d)",
			 len, max_len);
		return -EMSGSIZE;
	}

	ret = nrc_apf_wim_set_packet_filter(nw->hdev, program, len);
	if (ret)
		return ret;

	return len;
}

#define MAX_SYSBUF_SIZE 430

int nrc_apf_read_packet_filter(struct nrc *nw, u32 src_offset, u8 *host_dst,
			       u32 len)
{
	int ret = 0;
	u32 offset, remain, read;
	int max_len;

	remain = len;
	offset = 0;

	DBG_STATE("APF read (offset: %u, len: %u)", src_offset, len);

	if (!nrc_apf_is_supported(nw)) {
		return -EOPNOTSUPP;
	}

	max_len = nrc_apf_get_maxlen(nw);
	/* maxlen <= 0 is "unsupported" (or a rejected read); it must not
	 * reach the unsigned comparison below as a huge value */
	if (max_len <= 0)
		return -EOPNOTSUPP;

	if (src_offset >= max_len) {
		ERR("The offset value(%u) exceeds the filter size(%u)",
			 src_offset, max_len);
		return -EINVAL;
	}

	len = min_t(int, max_len - src_offset, len);
	DBG_STATE("Real read len: %u", len);
	remain = len;

	while (remain) {
		if (remain > MAX_SYSBUF_SIZE) {
			read = MAX_SYSBUF_SIZE;
		} else {
			read = remain;
		}

		ret = nrc_apf_wim_get_packet_filter(nw->hdev,
						    src_offset + offset,
						    host_dst + offset, read);
		if (ret) {
			goto done;
		}
		offset += read;
		remain -= read;
	}

done:
	return (len - remain);
}

static ssize_t nrc_apf_cap_version_read(struct file *file,
					char __user *user_buf, size_t count,
					loff_t *ppos)
{
	struct nrc *nw = file->private_data;

	char *text;
	int m, ret, text_size = 256;

	int version = 0;

	if (*ppos != 0) {
		return 0;
	}
	ret = nrc_apf_wake_target(nw);
	if (ret)
		return ret;

	text = kmalloc(text_size, GFP_KERNEL);
	if (!text) {
		ret = -ENOMEM;
		goto done;
	}

	version = nrc_apf_get_version(nw);
	if (version <= 0) {
		ret = version;
		goto done;
	}

	m = 0;

	m += scnprintf(text + m, text_size - m, "%d\n", version);

	m = min_t(int, m, text_size);

	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);

done:
	if (text)
		kfree(text);
	nrc_apf_sleep_target(nw);
	return ret;
}

static ssize_t nrc_apf_cap_version_write(struct file *file,
					 const char __user *buf, size_t len,
					 loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return len;
}

static const struct file_operations nrc_apf_cap_version_ops = {
	.owner = THIS_MODULE,
	.read = nrc_apf_cap_version_read,
	.write = nrc_apf_cap_version_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static ssize_t nrc_apf_cap_maxlen_read(struct file *file, char __user *user_buf,
				       size_t count, loff_t *ppos)
{
	struct nrc *nw = file->private_data;

	char *text = NULL;
	int m, ret, text_size = 256;

	int maxlen = 0;

	if (*ppos != 0) {
		return 0;
	}
	ret = nrc_apf_wake_target(nw);
	if (ret)
		return ret;

	text = kmalloc(text_size, GFP_KERNEL);
	if (!text) {
		ret = -ENOMEM;
		goto done;
	}

	maxlen = nrc_apf_get_maxlen(nw);
	if (maxlen <= 0) {
		ret = -EOPNOTSUPP;
		goto done;
	}

	m = 0;

	m += scnprintf(text + m, text_size - m, "%d\n", maxlen);

	m = min_t(int, m, text_size);

	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);

done:
	if (text)
		kfree(text);
	nrc_apf_sleep_target(nw);
	return ret;
}

static ssize_t nrc_apf_cap_maxlen_write(struct file *file,
					const char __user *buf, size_t len,
					loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return len;
}

static const struct file_operations nrc_apf_cap_maxlen_ops = {
	.owner = THIS_MODULE,
	.read = nrc_apf_cap_maxlen_read,
	.write = nrc_apf_cap_maxlen_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static ssize_t nrc_apf_set_packet_filter_read(struct file *file,
					      char __user *user_buf,
					      size_t count, loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return 0;
}

static ssize_t nrc_apf_set_packet_filter_write(struct file *file,
					       const char __user *buf,
					       size_t len, loff_t *ppos)
{
	struct nrc *nw = file->private_data;

	u8 *text = NULL;
	int ret = 0;

	if (*ppos != 0) {
		return 0;
	}
	/* too long, as nrc_apf_set_packet_filter() says past the FW limit */
	if (len > MAX_APF_LEN)
		return -EMSGSIZE;

	ret = nrc_apf_wake_target(nw);
	if (ret)
		return ret;

	text = kmalloc(len, GFP_KERNEL);
	if (!text) {
		ret = -ENOMEM;
		goto done;
	}

	ret = simple_write_to_buffer(text, len, ppos, buf, len);

	if (len == 1 && text[0] == '\n') { /* echo > /sys/xx */
		ret = nrc_apf_set_packet_filter(nw, text, 0);
		if (ret == 0) {
			ret = len;
		}
	} else {
		ret = nrc_apf_set_packet_filter(nw, text, len);
	}

	if (ret < 0) {
		ERR("Failed to write packet filter");
		goto done;
	}

done:
	if (text)
		kfree(text);
	nrc_apf_sleep_target(nw);
	return ret;
}

static const struct file_operations nrc_apf_set_packet_filter_ops = {
	.owner = THIS_MODULE,
	.read = nrc_apf_set_packet_filter_read,
	.write = nrc_apf_set_packet_filter_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static u32 apf_read_offset;
static u32 apf_read_len;

static ssize_t nrc_apf_read_packet_filter_read(struct file *file,
					       char __user *user_buf,
					       size_t count, loff_t *ppos)
{
	struct nrc *nw = file->private_data;

	int ret;
	char *text = NULL;

	if (*ppos != 0) {
		return 0;
	}

	ret = nrc_apf_wake_target(nw);
	if (ret)
		return ret;

	text = kmalloc(apf_read_len, GFP_KERNEL);
	if (!text) {
		ret = -ENOMEM;
		goto done;
	}

	ret = nrc_apf_read_packet_filter(nw, apf_read_offset, text,
					 apf_read_len);
	if (ret < 0) {
		ERR("Failed to read packet filter");
		goto done;
	}

	ret = simple_read_from_buffer(user_buf, count, ppos, text, ret);

done:
	if (text)
		kfree(text);
	nrc_apf_sleep_target(nw);
	return ret;
}

static ssize_t nrc_apf_read_packet_filter_write(struct file *file,
						const char __user *user_buf,
						size_t count, loff_t *ppos)
{
	char buf[16];
	u32 offset, len;
	int ret;

	if (count >= sizeof(buf))
		return -EINVAL;

	if (copy_from_user(buf, user_buf, count))
		return -EFAULT;

	if (count && buf[count - 1] == '\n')
		buf[count - 1] = '\0';
	else
		buf[count] = '\0';

	ret = sscanf(buf, "%u %u", &offset, &len);
	if (ret != 2) {
		ERR("Invalid format, expected format 'offset len'");
		return -EINVAL;
	}
	/* the bounds of the netlink read request */
	if (offset > MAX_APF_LEN || len > MAX_APF_LEN)
		return -EINVAL;
	apf_read_offset = offset;
	apf_read_len = len;

	DBG_STATE("APF read (offset: %u, len: %u)", apf_read_offset,
		  apf_read_len);

	return count;
}

static const struct file_operations nrc_apf_read_packet_filter_ops = {
	.owner = THIS_MODULE,
	.read = nrc_apf_read_packet_filter_read,
	.write = nrc_apf_read_packet_filter_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static int nrc_apf_enable_read(void *data, u64 *val)
{
	struct nrc *nw = data;

	int ret;
	int enable;

	DBG_STATE("APF enable read");

	ret = nrc_apf_wake_target(nw);
	if (ret)
		return ret;

	ret = nrc_apf_get_enable(nw, &enable);
	if (ret < 0) {
		ERR("Failed to read enable");
		goto done;
	}

	*val = enable;

done:
	nrc_apf_sleep_target(nw);
	return ret;
}

static int nrc_apf_enable_write(void *data, u64 val)
{
	struct nrc *nw = data;
	int ret;

	DBG_STATE("APF enable write (%llu)", val);

	ret = nrc_apf_wake_target(nw);
	if (ret)
		return ret;

	ret = nrc_apf_set_enable(nw, val);
	if (ret < 0) {
		ERR("Failed to write enable");
		goto done;
	}

done:
	nrc_apf_sleep_target(nw);
	return ret;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_apf_enable_ops, nrc_apf_enable_read,
			nrc_apf_enable_write, "%llu\n");

void nrc_apf_debugfs_init(struct dentry *root, void *nw) /* (struct nrc *nw) */
{
	debugfs_create_file("version", 0600, root, nw,
			    &nrc_apf_cap_version_ops);
	debugfs_create_file("maxlen", 0600, root, nw, &nrc_apf_cap_maxlen_ops);
	debugfs_create_file("set_packet_filter", 0600, root, nw,
			    &nrc_apf_set_packet_filter_ops);
	debugfs_create_file("read_packet_filter", 0600, root, nw,
			    &nrc_apf_read_packet_filter_ops);
	debugfs_create_file("enable", 0600, root, nw, &nrc_apf_enable_ops);
}
