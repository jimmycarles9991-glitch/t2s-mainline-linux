/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __LINK_DEVICE_H__
#define __LINK_DEVICE_H__

#include <linux/types.h>

#include "link_device_memory.h"

bool check_mem_link_tx_pending(struct mem_link_device *mld);


void shmem_pr_sbdcplog(struct timer_list *t);

#endif /* end of __LINK_DEVICE_H__ */

