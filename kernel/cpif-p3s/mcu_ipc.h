/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2014-2020, Samsung Electronics.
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

#ifndef __MCU_IPC_H__
#define __MCU_IPC_H__

#include <linux/interrupt.h>
#include <linux/types.h>

struct device;
struct seq_file;

int cp_mbox_register_handler(u32 idx, u32 int_num, irq_handler_t handler, void *data);
int cp_mbox_unregister_handler(u32 idx, u32 int_num, irq_handler_t handler);
int cp_mbox_enable_handler(u32 idx, u32 int_num);
int cp_mbox_disable_handler(u32 idx, u32 int_num);
int cp_mbox_check_handler(u32 idx, u32 int_num);

void cp_mbox_set_interrupt(u32 idx, u32 int_num);

u32 cp_mbox_get_sr(u32 sr_num);
u32 cp_mbox_extract_sr(u32 sr_num, u32 mask, u32 pos);
void cp_mbox_set_sr(u32 sr_num, u32 msg);
void cp_mbox_update_sr(u32 sr_num, u32 msg, u32 mask, u32 pos);
void cp_mbox_dump_sr(void);

void cp_mbox_reset(void);
int cp_mbox_get_affinity(u32 idx);
int cp_mbox_set_affinity(u32 idx, int affinity);

/* Added by the out-of-tree port (the vendor driver is a platform driver) */
int cp_mbox_init(struct device *dev);
void cp_mbox_exit(void);
void cp_mbox_resume(void);
void cp_mbox_arm(void);
bool cp_mbox_armed(void);
void cp_mbox_dump(struct seq_file *m);

#endif /* __MCU_IPC_H__ */
