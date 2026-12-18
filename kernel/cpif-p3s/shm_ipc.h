/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2014-2019, Samsung Electronics.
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

#ifndef __SHMEM_IPC_H__
#define __SHMEM_IPC_H__

#include <linux/types.h>

struct seq_file;

#define MAX_CP_NUM	2

int cp_shmem_get_mem_map_on_cp_flag(u32 cp_num);
void __iomem *cp_shmem_get_region(u32 cp, u32 idx);
void __iomem *cp_shmem_get_nc_region(unsigned long base, u32 size);
void cp_shmem_release_nc_region(void __iomem *v_addr);
void cp_shmem_release_region(u32 cp, u32 idx);
unsigned long cp_shmem_get_base(u32 cp, u32 idx);
u32 cp_shmem_get_size(u32 cp, u32 idx);

/* Added by the out-of-tree port (the vendor driver is a platform driver) */
int cp_shmem_init(int mem_map_on_cp);
void cp_shmem_exit(void);
void cp_shmem_dump(struct seq_file *m);

#endif /* __SHMEM_IPC_H__ */
