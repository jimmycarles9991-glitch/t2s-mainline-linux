// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2018-2019, Samsung Electronics.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 */

#include <linux/netdevice.h>
#include <linux/slab.h>
#include "shm_ipc.h"
#include "modem_prj.h"
#include "modem_utils.h"
#include "link_device_memory.h"
#include "mcu_ipc.h"
#include "p3s_board.h"

/*
 * Port notes (out-of-tree build for the Galaxy S21 Ultra):
 *  - only what the board uses is left: version 2, "sktbuf" descriptors with
 *    fixed data slots (no buffer manager), one queue, NAPI, an exclusive
 *    mailbox interrupt. Every packet is copied out of the shared region
 *    into a freshly allocated skb.
 *  - removed: "ringbuf" descriptor mode, the buffer manager (zero-copy skbs
 *    built on the shared region), DMA cache handling for cached regions,
 *    the hand-over to the DIT hardware, the performance test and the packet
 *    generator.
 *  - the regions are write-combining mappings of no-map reserved memory.
 */

static bool pktproc_check_hw_checksum(u8 status)
{
	if (unlikely(status & PKTPROC_STATUS_IGNR))
		return false;
	if (unlikely(!(status & PKTPROC_STATUS_IPCS) || !(status & PKTPROC_STATUS_TCPC)))
		return false;
	if (unlikely((status & PKTPROC_STATUS_IPCSF) || (status & PKTPROC_STATUS_TCPCF)))
		return false;

	return true;
}

static int pktproc_clear_data_addr_without_bm(struct pktproc_queue *q)
{
	struct pktproc_desc_sktbuf *desc = q->desc_sktbuf;

	if (q->ppa->desc_mode != DESC_MODE_SKTBUF) {
		mif_err_limited("Invalid desc_mode %d\n", q->ppa->desc_mode);
		return -EINVAL;
	}

	if (q->ppa->use_buff_mng) {
		mif_err_limited("Buffer manager is set\n");
		return -EPERM;
	}

	mif_info("Clear descriptors from %d to %d\n", q->done_ptr, *q->fore_ptr);
	memset(desc, 0, q->desc_size);

	return 0;
}

static int pktproc_fill_data_addr_without_bm(struct pktproc_queue *q)
{
	struct pktproc_desc_sktbuf *desc = q->desc_sktbuf;
	unsigned long dst_paddr;
	u32 fore;
	int i;
	unsigned long flags;

	if (q->ppa->desc_mode != DESC_MODE_SKTBUF) {
		mif_err_limited("Invalid desc_mode %d\n", q->ppa->desc_mode);
		return -EINVAL;
	}

	if (q->ppa->use_buff_mng) {
		mif_err_limited("Buffer manager is set\n");
		return -EPERM;
	}

	mif_info("Q%d:%d/%d/%d\n",
			q->q_idx, *q->fore_ptr, *q->rear_ptr, q->done_ptr);

	spin_lock_irqsave(&q->lock, flags);

	fore = *q->fore_ptr;
	for (i = 0; i < q->num_desc; i++) {
		dst_paddr = q->q_buff_pbase + (q->ppa->max_packet_size * fore);
		if (dst_paddr > (q->q_buff_pbase + q->q_buff_size))
			mif_err_limited("dst_paddr:0x%lx is over 0x%lx\n",
					dst_paddr, q->q_buff_pbase + q->q_buff_size);

		pp_debug("Q:%d fore_ptr:%d dst_paddr:0x%lx\n",
			q->q_idx, *q->fore_ptr, dst_paddr);

		if (q->ppa->use_36bit_data_addr)
			desc[fore].cp_data_paddr = dst_paddr +
							q->ppa->skb_padding_size;
		else
			desc[fore].cp_data_paddr = (dst_paddr - q->q_buff_pbase) +
							q->cp_buff_pbase +
							q->ppa->skb_padding_size;

		if (fore == 0)
			desc[fore].control |= (1 << 7);	/* HEAD */

		if (fore == (q->num_desc - 1)) {
			desc[fore].control |= (1 << 3);	/* RINGEND */
			continue;
		}

		*q->fore_ptr = circ_new_ptr(q->num_desc, *q->fore_ptr, 1);
		fore = circ_new_ptr(q->num_desc, fore, 1);
	}

	mif_info("Q:%d fore/rear/done:%d/%d/%d\n",
			q->q_idx, *q->fore_ptr, *q->rear_ptr, q->done_ptr);

	spin_unlock_irqrestore(&q->lock, flags);

	return 0;
}

static int pktproc_update_fore_ptr(struct pktproc_queue *q, u32 count)
{
	*q->fore_ptr = circ_new_ptr(q->num_desc, *q->fore_ptr, count);

	return 0;
}

static int pktproc_get_pkt_from_sktbuf_mode(struct pktproc_queue *q, struct sk_buff **new_skb)
{
	int ret = 0;
	u16 len;
	u16 ch_id;
	u8 *src;
	struct sk_buff *skb = NULL;
	struct pktproc_desc_sktbuf desc_done_ptr = q->desc_sktbuf[q->done_ptr];
	struct link_device *ld = &q->mld->link_dev;
	bool csum = false;

	if (!pktproc_check_active(q->ppa, q->q_idx)) {
		mif_err_limited("Queue %d not activated\n", q->q_idx);
		return -EACCES;
	}

	if (q->ppa->desc_mode != DESC_MODE_SKTBUF) {
		mif_err_limited("Invalid desc_mode %d\n", q->ppa->desc_mode);
		return -EINVAL;
	}

	/* Get data */
	len = desc_done_ptr.length;
	if (len > q->ppa->max_packet_size) {
		mif_err_limited("Length is invalid:%d\n", len);
		q->stat.err_len++;
		ret = -EPERM;
		goto rx_error_on_desc;
	}

	ch_id = desc_done_ptr.channel_id;
	if (ch_id == SIPC5_CH_ID_MAX) {
		mif_err_limited("Channel ID is invalid:%d\n", ch_id);
		q->stat.err_chid++;
		ret = -EPERM;
		goto rx_error_on_desc;
	}

	if (q->ppa->use_36bit_data_addr)
		src = desc_done_ptr.cp_data_paddr - q->q_buff_pbase +
				q->q_buff_vbase - q->ppa->skb_padding_size;
	else
		src = desc_done_ptr.cp_data_paddr - q->cp_buff_pbase +
				q->q_buff_vbase - q->ppa->skb_padding_size;
	/* Port: the vendor check allows a packet to end beyond the queue buffer */
	if ((src < q->q_buff_vbase) ||
	    (src + q->ppa->skb_padding_size + len > q->q_buff_vbase + q->q_buff_size)) {
		mif_err_limited("Data address is invalid:%pK data:%pK size:0x%08x\n",
					src, q->q_buff_vbase, q->q_buff_size);
		q->stat.err_addr++;
		ret = -EINVAL;
		goto rx_error_on_desc;
	}

	csum = pktproc_check_hw_checksum(desc_done_ptr.status);
	if (!csum)
		q->stat.err_csum++;

	pp_debug("Q:%d done_ptr:%d len:%d ch_id:%d src:%pK csum:%d\n",
			q->q_idx, q->done_ptr, len, ch_id, src, csum);

#ifdef PKTPROC_DEBUG_PKT
	pr_buffer("pktproc", (char *)src, (size_t)len, (size_t)40);
#endif

	/* Build skb: always a copy (vendor: "memcpy mode") */
	if (q->ppa->use_napi)
		skb = napi_alloc_skb(q->napi_ptr, len);
	else
		skb = dev_alloc_skb(len);
	if (unlikely(!skb)) {
		mif_err_limited("alloc_skb() error\n");
		q->stat.err_nomem++;
		ret = -ENOMEM;
		goto rx_error;
	}
	skb_put(skb, len);
	skb_copy_to_linear_data(skb, src + q->ppa->skb_padding_size, len);
	q->stat.use_memcpy_cnt++;

	if (csum)
		skb->ip_summed = CHECKSUM_UNNECESSARY;

	/* Set priv */
	skbpriv(skb)->lnk_hdr = 0;
	skbpriv(skb)->sipc_ch = ch_id;
	skbpriv(skb)->iod = link_get_iod_with_channel(ld, ch_id);
	skbpriv(skb)->ld = ld;
	if (q->ppa->use_napi)
		skbpriv(skb)->napi = q->napi_ptr;
	else
		skbpriv(skb)->napi = NULL;

	*new_skb = skb;

	q->stat.pass_cnt++;
	q->done_ptr = circ_new_ptr(q->num_desc, q->done_ptr, 1);

	return 0;

rx_error_on_desc:
	mif_err_limited("Skip invalid descriptor at %d\n", q->done_ptr);
	q->done_ptr = circ_new_ptr(q->num_desc, q->done_ptr, 1);

rx_error:
	if (skb)
		dev_kfree_skb_any(skb);

	return ret;
}

/*
 * Clean RX ring
 */
int pktproc_get_usage(struct pktproc_queue *q)
{
	u32 usage = 0;

	switch (q->ppa->desc_mode) {
	case DESC_MODE_RINGBUF:
		usage = circ_get_usage(q->num_desc, *q->fore_ptr, *q->rear_ptr);
		break;
	case DESC_MODE_SKTBUF:
		usage = circ_get_usage(q->num_desc, *q->rear_ptr, q->done_ptr);
		break;
	default:
		usage = 0;
		break;
	}

	return usage;
}

int pktproc_get_usage_fore_rear(struct pktproc_queue *q)
{
	u32 usage = 0;

	switch (q->ppa->desc_mode) {
	case DESC_MODE_RINGBUF:
		usage = circ_get_usage(q->num_desc, *q->fore_ptr, *q->rear_ptr);
		break;
	case DESC_MODE_SKTBUF:
		usage = circ_get_usage(q->num_desc, *q->rear_ptr, *q->fore_ptr);
		break;
	default:
		usage = 0;
		break;
	}

	return usage;
}

static int pktproc_clean_rx_ring(struct pktproc_queue *q, int budget, int *work_done)
{
	int ret = 0;
	u32 num_frames = 0;
	u32 rcvd = 0;

	if (!pktproc_check_active(q->ppa, q->q_idx))
		return -EACCES;

	if (q->ppa->use_napi)
		num_frames = min_t(unsigned int, pktproc_get_usage(q), budget);
	else
		num_frames = pktproc_get_usage(q);

	if (!num_frames)
		return 0;

	q->use_memcpy = true;

	pp_debug("Q%d num_frames:%d memcpy:%d %d/%d/%d\n",
			q->q_idx, num_frames, q->use_memcpy,
			*q->fore_ptr, *q->rear_ptr, q->done_ptr);

	while (rcvd < num_frames) {
		struct sk_buff *skb = NULL;

		ret = q->get_packet(q, &skb);
		if (unlikely(ret < 0)) {
			mif_err_limited("get_packet() error %d\n", ret);
			break;
		}

		if (unlikely(!skb)) {
			mif_err_limited("skb is null\n");
			ret = -ENOMEM;
			break;
		}

		rcvd++;

		ret = q->mld->pass_skb_to_net(q->mld, skb);
		if (ret < 0)
			break;
	}

	q->update_fore_ptr(q, rcvd);

	if (q->ppa->use_napi)
		*work_done = rcvd;

	return ret;
}

/*
 * NAPI
 */
static void pktproc_enable_irq(struct pktproc_queue *q)
{
	cp_mbox_enable_handler(q->irq_idx, q->mld->irq_cp2ap_msg);
}

static void pktproc_disable_irq(struct pktproc_queue *q)
{
	cp_mbox_disable_handler(q->irq_idx, q->mld->irq_cp2ap_msg);
}

static int pktproc_poll(struct napi_struct *napi, int budget)
{
	struct pktproc_queue *q = container_of(napi, struct pktproc_queue, napi);
	struct mem_link_device *mld = q->mld;
	struct link_device *ld = &mld->link_dev;
	struct modem_ctl *mc = ld->mc;

	int ret;
	u32 rcvd = 0;

	if (unlikely(!cp_online(mc)))
		goto poll_exit;

	if (!pktproc_check_active(q->ppa, q->q_idx))
		goto poll_exit;

	ret = q->clean_rx_ring(q, budget, &rcvd);
	if ((ret == -EBUSY) || (ret == -ENOMEM))
		goto poll_retry;

	if (atomic_read(&q->stop_napi_poll)) {
		atomic_set(&q->stop_napi_poll, 0);
		goto poll_exit;
	}

	if (rcvd < budget) {
		napi_complete_done(napi, rcvd);
		q->enable_irq(q);

		return rcvd;
	}

poll_retry:
	return budget;

poll_exit:
	napi_complete(napi);
	q->enable_irq(q);

	return 0;
}

/*
 * IRQ handler
 */
static irqreturn_t pktproc_irq_handler(int irq, void *arg)
{
	struct pktproc_queue *q = (struct pktproc_queue *)arg;
	int ret = 0;

	if (!q) {
		mif_err_limited("q is null\n");
		return IRQ_HANDLED;
	}

	if (!pktproc_get_usage(q))
		return IRQ_HANDLED;


	if (q->ppa->use_napi) {
		if (napi_schedule_prep(q->napi_ptr)) {
			q->disable_irq(q);
			q->flush_time = q->mld->link_dev.update_flush_time(q->flush_time);
			__napi_schedule(q->napi_ptr);
		}
	} else {
		ret = q->clean_rx_ring(q, 0, NULL);
		if ((ret == -EBUSY) || (ret == -ENOMEM))
			return IRQ_HANDLED;
	}

	return IRQ_HANDLED;
}

/*
 * Debug
 */
static ssize_t region_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct modem_ctl *mc = dev_get_drvdata(dev);
	struct link_device *ld = get_current_link(mc->iod);
	struct mem_link_device *mld = to_mem_link_device(ld);
	struct pktproc_adaptor *ppa = &mld->pktproc;
	ssize_t count = 0;
	int i;

	count += scnprintf(&buf[count], PAGE_SIZE - count, "Version:%d\n", ppa->version);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "CP base:0x%08x\n", ppa->cp_base);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Descriptor mode:%d\n", ppa->desc_mode);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Num of queue:%d\n", ppa->num_queue);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Buffer manager:%d\n",
		ppa->use_buff_mng);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "NAPI:%d\n", ppa->use_napi);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Exclusive interrupt:%d\n",
		ppa->use_exclusive_irq);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "HW cache coherency:%d\n",
		ppa->use_hw_iocc);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Max packet size:%d\n",
		ppa->max_packet_size);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Padding size:%d\n",
		ppa->skb_padding_size);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "Dedicated BAAW:%d\n",
		ppa->use_dedicated_baaw);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "36bit data addr:%d\n",
		ppa->use_36bit_data_addr);
	count += scnprintf(&buf[count], PAGE_SIZE - count, "info_desc:%s/buff:%s\n",
		ppa->info_desc_rgn_cached ? "C" : "NC",
		ppa->buff_rgn_cached ? "C" : "NC");
	count += scnprintf(&buf[count], PAGE_SIZE - count, "\n");

	for (i = 0; i < ppa->num_queue; i++) {
		struct pktproc_queue *q = ppa->q[i];

		if (!pktproc_check_active(ppa, q->q_idx)) {
			count += scnprintf(&buf[count], PAGE_SIZE - count,
				"Queue %d is not active\n", i);
			continue;
		}

		count += scnprintf(&buf[count], PAGE_SIZE - count, "Queue%d\n", i);
		count += scnprintf(&buf[count], PAGE_SIZE - count, "  num_desc:%d(0x%08x)\n",
			q->q_info_ptr->num_desc, q->q_info_ptr->num_desc);
		count += scnprintf(&buf[count], PAGE_SIZE - count, "  cp_desc_pbase:0x%08x\n",
			q->q_info_ptr->cp_desc_pbase);
		count += scnprintf(&buf[count], PAGE_SIZE - count, "  desc_size:0x%08x\n",
			q->desc_size);
		count += scnprintf(&buf[count], PAGE_SIZE - count, "  cp_buff_pbase:0x%08x\n",
			q->q_info_ptr->cp_buff_pbase);
		count += scnprintf(&buf[count], PAGE_SIZE - count, "  q_buff_size:0x%08x\n",
			q->q_buff_size);
	}

	return count;
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct modem_ctl *mc = dev_get_drvdata(dev);
	struct link_device *ld = get_current_link(mc->iod);
	struct mem_link_device *mld = to_mem_link_device(ld);
	struct pktproc_adaptor *ppa = &mld->pktproc;
	ssize_t count = 0;
	int i;

	for (i = 0; i < ppa->num_queue; i++) {
		struct pktproc_queue *q = ppa->q[i];

		if (!pktproc_check_active(ppa, q->q_idx)) {
			count += scnprintf(&buf[count], PAGE_SIZE - count,
				"Queue %d is not active\n", i);
			continue;
		}

		count += scnprintf(&buf[count], PAGE_SIZE - count, "Queue%d\n", i);
		count += scnprintf(&buf[count], PAGE_SIZE - count, "  num_desc:%d\n",
			q->num_desc);
		switch (ppa->desc_mode) {
		case DESC_MODE_RINGBUF:
			count += scnprintf(&buf[count], PAGE_SIZE - count, "  fore/rear:%d/%d\n",
				*q->fore_ptr, *q->rear_ptr);
			count += scnprintf(&buf[count], PAGE_SIZE - count, "  fore~rear:%d\n",
				circ_get_usage(q->num_desc, *q->fore_ptr, *q->rear_ptr));
			break;
		case DESC_MODE_SKTBUF:
			count += scnprintf(&buf[count], PAGE_SIZE - count,
				"  fore/rear/done:%d/%d/%d\n",
				*q->fore_ptr, *q->rear_ptr, q->done_ptr);
			count += scnprintf(&buf[count], PAGE_SIZE - count,
				"  fore~rear:%d rear~done:%d rear~fore:%d\n",
				circ_get_usage(q->num_desc, *q->fore_ptr, *q->rear_ptr),
				circ_get_usage(q->num_desc, *q->rear_ptr, q->done_ptr),
				circ_get_usage(q->num_desc, *q->rear_ptr, *q->fore_ptr));
			count += scnprintf(&buf[count], PAGE_SIZE - count,
				"  use memcpy:%d count:%lld\n",
				q->use_memcpy, q->stat.use_memcpy_cnt);
			break;
		default:
			break;
		}

		count += scnprintf(&buf[count], PAGE_SIZE - count, "  pass:%lld\n",
			q->stat.pass_cnt);
		count += scnprintf(&buf[count], PAGE_SIZE - count,
			"  fail:len%lld chid%lld addr%lld nomem%lld bmnomem%lld csum%lld\n",
			q->stat.err_len, q->stat.err_chid, q->stat.err_addr,
			q->stat.err_nomem, q->stat.err_bm_nomem, q->stat.err_csum);
	}

	return count;
}

static DEVICE_ATTR_RO(region);
static DEVICE_ATTR_RO(status);

static struct attribute *pktproc_attrs[] = {
	&dev_attr_region.attr,
	&dev_attr_status.attr,
	NULL,
};

static const struct attribute_group pktproc_group = {
	.attrs = pktproc_attrs,
	.name = "pktproc",
};

/*
 * Initialize PktProc
 */
int pktproc_init(struct pktproc_adaptor *ppa)
{
	int i;
	int ret = 0;

	if (!ppa) {
		mif_err("ppa is null\n");
		return -EPERM;
	}

	if (!pktproc_check_support(ppa))
		return 0;

	mif_info("version:%d cp_base:0x%08x desc_mode:%d num_queue:%d\n",
		ppa->version, ppa->cp_base, ppa->desc_mode, ppa->num_queue);
	mif_info("interrupt:%d napi:%d iocc:%d max_packet_size:%d\n",
		ppa->use_exclusive_irq, ppa->use_napi,
		ppa->use_hw_iocc, ppa->max_packet_size);

	for (i = 0; i < ppa->num_queue; i++) {
		struct pktproc_queue *q = ppa->q[i];

		mif_info("Q%d\n", i);

		if (ppa->use_napi)
			napi_synchronize(&q->napi);

		switch (ppa->desc_mode) {
		case DESC_MODE_SKTBUF:
			if (pktproc_check_active(q->ppa, q->q_idx))
				q->clear_data_addr(q);
			break;
		default:
			break;
		}

		*q->fore_ptr = 0;
		*q->rear_ptr = 0;
		q->done_ptr = 0;

		q->q_info_ptr->cp_desc_pbase = q->cp_desc_pbase;
		q->q_info_ptr->num_desc = q->num_desc;
		q->q_info_ptr->cp_buff_pbase = q->cp_buff_pbase;

		memset(&q->stat, 0, sizeof(struct pktproc_statistics));

		switch (ppa->desc_mode) {
		case DESC_MODE_SKTBUF:
			ret = q->alloc_rx_buf(q);
			if (ret) {
				mif_err_limited("alloc_rx_buf() error %d Q%d\n", ret, q->q_idx);
				continue;
			}
			break;
		default:
			break;
		}

		mif_info("num_desc:0x%08x cp_desc_pbase:0x%08x desc_size:0x%08x\n",
				q->num_desc, q->cp_desc_pbase, q->desc_size);
		mif_info("cp_buff_pbase:0x%08x q_buff_size:0x%08x\n",
				q->cp_buff_pbase, q->q_buff_size);
		mif_info("fore:%d rear:%d done:%d\n",
				*q->fore_ptr, *q->rear_ptr, q->done_ptr);

		atomic_set(&q->active, 1);
	}

	return 0;
}

/*
 * Create PktProc
 */
static int pktproc_get_info(struct pktproc_adaptor *ppa)
{
	const struct p3s_pktproc_cfg *cfg = &p3s_board_pktproc;
	int i;

	ppa->version = cfg->version;
	ppa->cp_base = cfg->cp_base;
	ppa->desc_mode = cfg->desc_mode;
	ppa->num_queue = cfg->num_queue;
	ppa->use_buff_mng = cfg->use_buff_mng;
	ppa->desc_num_ratio_percent = cfg->desc_num_ratio_percent;
	ppa->use_exclusive_irq = cfg->use_exclusive_irq;
	for (i = 0; i < PKTPROC_MAX_QUEUE; i++)
		ppa->exclusive_irq_idx[i] = cfg->exclusive_irq_idx[i];
	ppa->use_napi = cfg->use_napi;
	ppa->use_36bit_data_addr = cfg->use_36bit_data_addr;
	ppa->use_hw_iocc = cfg->use_hw_iocc;
	ppa->max_packet_size = cfg->max_packet_size;
	ppa->use_dedicated_baaw = cfg->use_dedicated_baaw;
	ppa->info_rgn_offset = cfg->info_rgn_offset;
	ppa->info_rgn_size = cfg->info_rgn_size;
	ppa->desc_rgn_offset = cfg->desc_rgn_offset;
	ppa->desc_rgn_size = cfg->desc_rgn_size;
	ppa->buff_rgn_offset = cfg->buff_rgn_offset;
	ppa->info_desc_rgn_cached = cfg->info_desc_rgn_cached;
	ppa->buff_rgn_cached = cfg->buff_rgn_cached;

	/* What this port implements; anything else is refused */
	if (ppa->version != PKTPROC_V2 || ppa->desc_mode != DESC_MODE_SKTBUF ||
	    ppa->use_buff_mng || ppa->info_desc_rgn_cached || ppa->buff_rgn_cached ||
	    !ppa->num_queue || ppa->num_queue > PKTPROC_MAX_QUEUE ||
	    !ppa->max_packet_size) {
		mif_err("Unsupported pktproc configuration\n");
		return -EINVAL;
	}

	mif_info("version:%d cp_base:0x%08x mode:%d num_queue:%d\n",
		ppa->version, ppa->cp_base, ppa->desc_mode, ppa->num_queue);
	mif_info("use_buff_mng:%d use_napi:%d exclusive_irq:%d\n",
		ppa->use_buff_mng, ppa->use_napi, ppa->use_exclusive_irq);
	mif_info("iocc:%d max_packet_size:%d baaw:%d 36bit_data:%d\n",
		ppa->use_hw_iocc, ppa->max_packet_size,
		ppa->use_dedicated_baaw, ppa->use_36bit_data_addr);
	mif_info("info_rgn 0x%08x 0x%08x desc_rgn 0x%08x 0x%08x %u buff_rgn 0x%08x\n",
		ppa->info_rgn_offset, ppa->info_rgn_size,
		ppa->desc_rgn_offset, ppa->desc_rgn_size,
		ppa->desc_num_ratio_percent, ppa->buff_rgn_offset);

	return 0;
}

int pktproc_create(struct platform_device *pdev, struct mem_link_device *mld,
					unsigned long memaddr, u32 memsize)
{
	struct pktproc_adaptor *ppa = &mld->pktproc;
	u32 buff_size, buff_size_by_q;
	int i;
	int ret = 0;

	ppa->dev = &pdev->dev;

	ppa->support = p3s_board_pktproc.support;
	if (!ppa->support) {
		mif_info("pktproc_support is 0. Just return\n");
		return 0;
	}

	/* Get info */
	ret = pktproc_get_info(ppa);
	if (ret != 0) {
		mif_err("pktproc_get_info() error %d\n", ret);
		goto create_error;
	}

	if (!memaddr || memsize <= ppa->buff_rgn_offset ||
	    ppa->info_rgn_size + ppa->desc_rgn_size > ppa->buff_rgn_offset) {
		mif_err("bad pktproc region 0x%lx 0x%08x\n", memaddr, memsize);
		ret = -EINVAL;
		goto create_error;
	}

	/* Get base addr */
	mif_info("memaddr:0x%lx memsize:0x%08x\n", memaddr, memsize);
	ppa->info_vbase = cp_shmem_get_nc_region(memaddr + ppa->info_rgn_offset,
			ppa->info_rgn_size + ppa->desc_rgn_size);
	if (!ppa->info_vbase) {
		mif_err("ppa->info_base error\n");
		ret = -ENOMEM;
		goto create_error;
	}
	ppa->desc_vbase = ppa->info_vbase + ppa->info_rgn_size;
	memset(ppa->info_vbase, 0, ppa->info_rgn_size + ppa->desc_rgn_size);
	mif_info("info + desc size:0x%08x\n", ppa->info_rgn_size + ppa->desc_rgn_size);

	buff_size = memsize - (ppa->info_rgn_size + ppa->desc_rgn_size);
	buff_size_by_q = buff_size / ppa->num_queue;
	ppa->buff_pbase = memaddr + ppa->buff_rgn_offset;
	ppa->buff_vbase = cp_shmem_get_nc_region(ppa->buff_pbase, buff_size);
	if (!ppa->buff_vbase) {
		mif_err("ppa->buff_vbase error\n");
		ret = -ENOMEM;
		goto create_error;
	}
	mif_info("Total buff buffer size:0x%08x Queue:%d Size by queue:0x%08x\n",
					buff_size, ppa->num_queue, buff_size_by_q);

	/* No buffer manager: fixed data slots, no skb headroom in the region */
	ppa->manager = NULL;
	ppa->skb_padding_size = 0;

	/* Create queue */
	for (i = 0; i < ppa->num_queue; i++) {
		struct pktproc_queue *q;

		mif_info("Create queue %d\n", i);

		ppa->q[i] = kzalloc(sizeof(struct pktproc_queue), GFP_KERNEL);
		if (ppa->q[i] == NULL) {
			mif_err_limited("kzalloc() error %d\n", i);
			ret = -ENOMEM;
			goto create_error;
		}
		q = ppa->q[i];

		atomic_set(&q->active, 0);
		atomic_set(&q->stop_napi_poll, 0);

		/* Info region */
		q->info_v2 = (struct pktproc_info_v2 *)ppa->info_vbase;
		q->info_v2->num_queues = ppa->num_queue;
		q->info_v2->desc_mode = ppa->desc_mode;
		q->info_v2->irq_mode = ppa->use_exclusive_irq;
		q->info_v2->max_packet_size = ppa->max_packet_size;

		q->q_info_ptr = &q->info_v2->q_info[i];

		/* Descriptor, data buffer region (sktbuf mode, no buffer manager) */
		q->manager = NULL;
		q->q_buff_pbase = ppa->buff_pbase + (i * buff_size_by_q);
		q->q_buff_vbase = ppa->buff_vbase + (i * buff_size_by_q);
		q->cp_buff_pbase = ppa->cp_base + ppa->buff_rgn_offset +
			(i * buff_size_by_q);
		q->q_buff_size = buff_size_by_q;
		q->num_desc = buff_size_by_q / ppa->max_packet_size;
		q->alloc_rx_buf = pktproc_fill_data_addr_without_bm;
		q->clear_data_addr = pktproc_clear_data_addr_without_bm;
		q->q_info_ptr->cp_buff_pbase = q->cp_buff_pbase;
		q->q_info_ptr->num_desc = q->num_desc;

		q->desc_sktbuf = ppa->desc_vbase +
				(i * sizeof(struct pktproc_desc_sktbuf) *
				 q->num_desc);
		q->cp_desc_pbase = ppa->cp_base + ppa->desc_rgn_offset +
				(i * sizeof(struct pktproc_desc_sktbuf) *
				 q->num_desc);
		q->q_info_ptr->cp_desc_pbase = q->cp_desc_pbase;
		q->desc_size = sizeof(struct pktproc_desc_sktbuf) * q->num_desc;

		q->get_packet = pktproc_get_pkt_from_sktbuf_mode;
		q->irq_handler = pktproc_irq_handler;
		q->update_fore_ptr = pktproc_update_fore_ptr;

		if ((q->cp_desc_pbase + q->desc_size) > q->cp_buff_pbase) {
			mif_err("Descriptor overflow:0x%08x 0x%08x 0x%08x\n",
				q->cp_desc_pbase, q->desc_size, q->cp_buff_pbase);
			ret = -EINVAL;
			goto create_error;
		}

		spin_lock_init(&q->lock);

		q->clean_rx_ring = pktproc_clean_rx_ring;

		q->q_idx = i;
		q->mld = mld;
		q->ppa = ppa;

		/* NAPI */
		if (ppa->use_napi) {
			if (ppa->use_exclusive_irq) {
				q->netdev = alloc_netdev_dummy(0);
				if (!q->netdev) {
					ret = -ENOMEM;
					goto create_error;
				}
				netif_napi_add(q->netdev, &q->napi, pktproc_poll);
				napi_enable(&q->napi);
				q->napi_ptr = &q->napi;
			} else {
				q->napi_ptr = &q->mld->mld_napi;
			}
		}

		/* IRQ handler */
		q->enable_irq = pktproc_enable_irq;
		q->disable_irq = pktproc_disable_irq;
		if (ppa->use_exclusive_irq) {
			q->irq_idx = ppa->exclusive_irq_idx[q->q_idx];
			ret = cp_mbox_register_handler(q->irq_idx,
							mld->irq_cp2ap_msg, q->irq_handler, q);
			if (ret) {
				mif_err("cp_mbox_register_handler() error:%d\n", ret);
				goto create_error;
			}
			q->irq_registered = true;
		}

		q->q_info_ptr->fore_ptr = 0;
		q->q_info_ptr->rear_ptr = 0;

		q->fore_ptr = &q->q_info_ptr->fore_ptr;
		q->rear_ptr = &q->q_info_ptr->rear_ptr;
		q->done_ptr = *q->rear_ptr;

		mif_info("num_desc:%d cp_desc_pbase:0x%08x desc_size:0x%08x\n",
			q->num_desc, q->cp_desc_pbase, q->desc_size);
		mif_info("cp_buff_pbase:0x%08x buff_size:0x%08x\n",
			q->cp_buff_pbase, q->q_buff_size);
	}

	/* Debug */
	ret = sysfs_create_group(&pdev->dev.kobj, &pktproc_group);
	if (ret != 0) {
		mif_err("sysfs_create_group() error %d\n", ret);
		goto create_error;
	}

	return 0;

create_error:
	for (i = 0; i < PKTPROC_MAX_QUEUE; i++) {
		struct pktproc_queue *q = ppa->q[i];

		if (!q)
			continue;

		if (q->irq_registered)
			cp_mbox_unregister_handler(q->irq_idx, mld->irq_cp2ap_msg,
						   q->irq_handler);
		if (q->netdev) {
			napi_disable(&q->napi);
			netif_napi_del(&q->napi);
			free_netdev(q->netdev);
		}
		kfree(q);
		ppa->q[i] = NULL;
	}

	cp_shmem_release_nc_region(ppa->buff_vbase);
	ppa->buff_vbase = NULL;
	cp_shmem_release_nc_region(ppa->info_vbase);
	ppa->info_vbase = NULL;

	/* Without the packet processor there is no downlink data path */
	ppa->support = false;

	return ret;
}
