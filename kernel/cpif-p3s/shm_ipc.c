// SPDX-License-Identifier: GPL-2.0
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

#include <linux/io.h>
#include <linux/module.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <asm/byteorder.h>

#include "shm_ipc.h"
#include "modem_utils.h"
#include "p3s_board.h"
#include "p3s_cal_cp.h"

/*
 * Port notes:
 *  - the reserved memory and the region table come from p3s_board.c instead
 *    of the "samsung,exynos-cp-shmem" node,
 *  - the regions are "no-map" reserved memory on this kernel, so they have no
 *    struct page and no linear mapping: every mapping is a write-combining
 *    memremap() instead of vmap()/phys_to_virt(),
 *  - cp_shmem_release_rmem() (hand the memory back to the page allocator) is
 *    gone, nothing in the kept code uses it.
 */

/*
 * Reserved memory
 */
#define MAX_CP_RMEM	10

struct cp_reserved_mem {
	const char *name;
	u32 index;
	unsigned long p_base;
	u32 size;
};

static struct cp_reserved_mem _cp_rmem[MAX_CP_RMEM];

static void cp_rmem_setup(void)
{
	int i;

	memset(_cp_rmem, 0, sizeof(_cp_rmem));

	for (i = 0; i < P3S_MAX_CP_RMEM; i++) {
		const struct p3s_cp_rmem *rmem = &p3s_board_rmem[i];

		_cp_rmem[rmem->index].index = rmem->index;
		_cp_rmem[rmem->index].name = rmem->name;
		_cp_rmem[rmem->index].p_base = rmem->base;
		_cp_rmem[rmem->index].size = rmem->size;

		mif_info("rmem %d %s 0x%08lx 0x%08x\n",
				rmem->index, rmem->name,
				_cp_rmem[rmem->index].p_base, rmem->size);
	}
}

/*
 * Shared memory
 */
struct cp_shared_mem {
	const char *name;
	u32 index;
	u32 rmem;
	u32 cp_num;
	unsigned long p_base;
	u32 size;
	bool cached;
	void __iomem *v_base;
};

static struct cp_shared_mem _cp_shmem[MAX_CP_NUM][MAX_CP_SHMEM];

static int cp_shmem_setup(void)
{
	u32 cp_num = p3s_board_shmem_cp_num;
	u32 shmem_index, rmem_index;
	unsigned int i;

	memset(_cp_shmem, 0, sizeof(_cp_shmem));

	for (i = 0; i < p3s_board_shmem_count; i++) {
		const struct p3s_cp_shmem_region *region = &p3s_board_shmem[i];

		shmem_index = region->index;
		if (shmem_index >= MAX_CP_SHMEM || region->rmem >= MAX_CP_RMEM) {
			mif_err("bad region %s\n", region->name);
			return -EINVAL;
		}
		_cp_shmem[cp_num][shmem_index].index = shmem_index;
		_cp_shmem[cp_num][shmem_index].cp_num = cp_num;
		_cp_shmem[cp_num][shmem_index].name = region->name;

		_cp_shmem[cp_num][shmem_index].rmem = region->rmem;
		rmem_index = region->rmem;
		if (!_cp_rmem[rmem_index].p_base) {
			mif_err("_cp_rmem[%d].p_base is null\n", rmem_index);
			return -ENOMEM;
		}

		_cp_shmem[cp_num][shmem_index].p_base = _cp_rmem[rmem_index].p_base + region->offset;
		_cp_shmem[cp_num][shmem_index].size = region->size;
		if ((_cp_shmem[cp_num][shmem_index].p_base + _cp_shmem[cp_num][shmem_index].size) >
			(_cp_rmem[rmem_index].p_base + _cp_rmem[rmem_index].size)) {
			mif_err("%d %d size error 0x%08lx 0x%08x 0x%08lx 0x%08x\n",
				rmem_index, shmem_index,
				_cp_shmem[cp_num][shmem_index].p_base,
				_cp_shmem[cp_num][shmem_index].size,
				_cp_rmem[rmem_index].p_base, _cp_rmem[rmem_index].size);
			return -ENOMEM;
		}

		_cp_shmem[cp_num][shmem_index].cached = region->cached;
	}

	return 0;
}

/*
 * Memory map on CP binary
 */
#define MAX_MAP_ON_CP		10
#define MAP_ON_CP_OFFSET	0xA0

struct ns_map_info {	/* Non secure map */
	u32 name;
	u32 offset;
	u32 size;
};

struct cp_mem_map {	/* Memory map on CP */
	u32 version;
	u32 secure_size;
	u32 ns_size;
	u32 ns_map_count;
	struct ns_map_info ns_map[MAX_MAP_ON_CP];
	u32 mem_guard;
};

struct cp_toc {		/* CP TOC */
	char name[12];
	u32 img_offset;
	u32 mem_offset;
	u32 size;
	u32 crc;
	u32 reserved;
} __packed;

static int _mem_map_on_cp[MAX_CP_NUM] = {};

/*
 * Vendor behaviour: read the memory map that the CP image carries from the
 * CP region itself (the image is expected to be there already when the
 * driver probes) and let it override the device tree layout.
 *
 * This reads RAM of the CP region. Once the secure world has taken that
 * memory for the CP a read may fault, so it is skipped while the CP is
 * powered and can be turned off altogether (module parameter).
 */
static int cp_shmem_check_mem_map_on_cp(void)
{
	u32 cp_num = p3s_board_shmem_cp_num;
	unsigned long cp_base = cp_shmem_get_base(cp_num, SHMEM_CP);
	u32 cp_size = cp_shmem_get_size(cp_num, SHMEM_CP);
	void *base = NULL;
	struct cp_toc toc;
	struct cp_mem_map map = {};
	u32 name;
	int i;
	u32 rmem_index = 0;
	u32 shmem_index = 0;
	long long base_diff = 0;
	int ret = 0;

	/* The second TOC entry is the boot loader image */
	base = memremap(cp_base, PAGE_SIZE, MEMREMAP_WC);
	if (!base) {
		mif_err("base is null\n");
		return -ENOMEM;
	}
	memcpy(&toc, base + sizeof(struct cp_toc), sizeof(toc));
	memunmap(base);

	mif_info("offset:0x%08x\n", toc.img_offset);

	if (toc.img_offset > (cp_size - MAP_ON_CP_OFFSET - sizeof(map))) {
		mif_info("Invalid img_offset:0x%08x. Use dt information\n", toc.img_offset);
		return 0;
	}

	base = memremap(cp_base + toc.img_offset + MAP_ON_CP_OFFSET,
			sizeof(map), MEMREMAP_WC);
	if (!base) {
		mif_err("map base is null\n");
		return -ENOMEM;
	}
	memcpy(&map, base, sizeof(struct cp_mem_map));
	memunmap(base);

	name = ntohl(map.version);
	if (strncmp((const char *)&name, "MEM\0", sizeof(name))) {
		mif_err("map.version error:0x%08x. Use dt information\n", map.version);
		return 0;
	}

	if (map.ns_map_count > MAX_MAP_ON_CP) {
		mif_err("map.ns_map_count error:%u. Use dt information\n", map.ns_map_count);
		return 0;
	}

	_mem_map_on_cp[cp_num] = 1;

	mif_info("secure_size:0x%08x ns_size:0x%08x count:%d\n",
			map.secure_size, map.ns_size, map.ns_map_count);
	_cp_shmem[cp_num][SHMEM_CP].size = map.secure_size;

	for (i = 0; i < map.ns_map_count; i++) {
		name = map.ns_map[i].name;
		if (!strncmp((const char *)&name, "CPI\0", sizeof(name)))
			shmem_index = SHMEM_IPC;
		else if (!strncmp((const char *)&name, "SSV\0", sizeof(name)))
			shmem_index = SHMEM_VSS;
		else if (!strncmp((const char *)&name, "GOL\0", sizeof(name)))
			shmem_index = SHMEM_BTL;
		else if (!strncmp((const char *)&name, "B2L\0", sizeof(name)))
			shmem_index = SHMEM_L2B;
		else if (!strncmp((const char *)&name, "PKP\0", sizeof(name)))
			shmem_index = SHMEM_PKTPROC;
		else if (!strncmp((const char *)&name, "UKP\0", sizeof(name)))
			shmem_index = SHMEM_PKTPROC_UL;
		else
			continue;

		rmem_index = _cp_shmem[cp_num][shmem_index].rmem;
		if (!_cp_rmem[rmem_index].p_base) {
			mif_err("_cp_rmem[%d].p_base is null\n", rmem_index);
			return -ENOMEM;
		}

		base_diff = _cp_rmem[rmem_index].p_base - _cp_rmem[0].p_base;
		_cp_shmem[cp_num][shmem_index].p_base =
			_cp_rmem[rmem_index].p_base + map.ns_map[i].offset - base_diff;
		_cp_shmem[cp_num][shmem_index].size = map.ns_map[i].size;

		if ((_cp_shmem[cp_num][shmem_index].p_base < _cp_rmem[rmem_index].p_base) ||
		    (_cp_shmem[cp_num][shmem_index].p_base + _cp_shmem[cp_num][shmem_index].size) >
			(_cp_rmem[rmem_index].p_base + _cp_rmem[rmem_index].size)) {
			mif_err("rmem:%d shmem_index:%d size error 0x%08lx 0x%08x 0x%08lx 0x%08x\n",
				rmem_index, shmem_index,
				_cp_shmem[cp_num][shmem_index].p_base,
				_cp_shmem[cp_num][shmem_index].size,
				_cp_rmem[rmem_index].p_base, _cp_rmem[rmem_index].size);
			return -ENOMEM;
		}

		mif_info("rmem:%d shmem_index:%d base:0x%08lx offset:0x%08x size:0x%08x\n",
				rmem_index, shmem_index, _cp_rmem[rmem_index].p_base,
				map.ns_map[i].offset, map.ns_map[i].size);
	}

	return ret;
}

/*
 * Export functions
 */
int cp_shmem_get_mem_map_on_cp_flag(u32 cp_num)
{
	mif_info("cp:%d flag:%d\n", cp_num, _mem_map_on_cp[cp_num]);

	return _mem_map_on_cp[cp_num];
}

void __iomem *cp_shmem_get_nc_region(unsigned long base, u32 size)
{
	void *v_addr;

	if (!base || !size)
		return NULL;

	v_addr = memremap(base, size, MEMREMAP_WC);
	if (v_addr == NULL)
		mif_err("%s: Failed to map 0x%08lx 0x%08x\n", __func__, base, size);

	return (void __iomem *)v_addr;
}

void cp_shmem_release_nc_region(void __iomem *v_addr)
{
	if (v_addr)
		memunmap((void __force *)v_addr);
}

void __iomem *cp_shmem_get_region(u32 cp, u32 idx)
{
	if (_cp_shmem[cp][idx].v_base)
		return _cp_shmem[cp][idx].v_base;

	/* "cached" regions would use the linear map; there is none here */
	_cp_shmem[cp][idx].v_base = cp_shmem_get_nc_region(_cp_shmem[cp][idx].p_base,
			_cp_shmem[cp][idx].size);

	return _cp_shmem[cp][idx].v_base;
}

void cp_shmem_release_region(u32 cp, u32 idx)
{
	if (_cp_shmem[cp][idx].v_base) {
		cp_shmem_release_nc_region(_cp_shmem[cp][idx].v_base);
		_cp_shmem[cp][idx].v_base = NULL;
	}
}

unsigned long cp_shmem_get_base(u32 cp, u32 idx)
{
	return _cp_shmem[cp][idx].p_base;
}

u32 cp_shmem_get_size(u32 cp, u32 idx)
{
	return _cp_shmem[cp][idx].size;
}

void cp_shmem_dump(struct seq_file *m)
{
	int i, j;

	for (i = 0; i < MAX_CP_NUM; i++) {
		for (j = 0; j < MAX_CP_SHMEM; j++) {
			if (!_cp_shmem[i][j].name)
				continue;

			seq_printf(m, "cp_num:%d rmem:%d index:%d %-10s 0x%09lx 0x%08x mapped:%d\n",
					_cp_shmem[i][j].cp_num, _cp_shmem[i][j].rmem,
					_cp_shmem[i][j].index, _cp_shmem[i][j].name,
					_cp_shmem[i][j].p_base, _cp_shmem[i][j].size,
					_cp_shmem[i][j].v_base ? 1 : 0);
		}
		seq_printf(m, "cp_num:%d mem_map_on_cp:%d\n", i, _mem_map_on_cp[i]);
	}
}

/*
 * Vendor: cp_shmem_probe().
 *
 * @mem_map_on_cp:
 *   0  use the layout of the board table, flag off
 *   1  vendor behaviour (the board table says use_mem_map_on_cp = 1): read the
 *      map from the CP region; skipped when the CP is powered
 *   2  use the layout of the board table but report the flag as set
 */
int cp_shmem_init(int mem_map_on_cp)
{
	int ret = 0;
	int i, j;

	mif_info("+++\n");

	memset(_mem_map_on_cp, 0, sizeof(_mem_map_on_cp));
	cp_rmem_setup();

	ret = cp_shmem_setup();
	if (ret) {
		mif_err("cp_shmem_setup() error:%d\n", ret);
		return ret;
	}

	if (!p3s_board_use_mem_map_on_cp || mem_map_on_cp == 0) {
		mif_info("use_mem_map_on_cp is disabled. Use dt information\n");
	} else if (mem_map_on_cp == 2) {
		_mem_map_on_cp[p3s_board_shmem_cp_num] = 1;
		mif_info("mem_map_on_cp flag forced on. Use dt information\n");
	} else if (cal_cp_status() != 0) {
		mif_err("CP is powered (or its state is unknown): not reading the CP region. Use dt information\n");
	} else {
		ret = cp_shmem_check_mem_map_on_cp();
		if (ret) {
			mif_err("cp_shmem_check_mem_map_on_cp() error:%d\n", ret);
			return ret;
		}
	}

	for (i = 0; i < MAX_CP_NUM; i++) {
		for (j = 0; j < MAX_CP_SHMEM; j++) {
			if (!_cp_shmem[i][j].name)
				continue;

			mif_info("cp_num:%d rmem:%d index:%d %s 0x%08lx 0x%08x %d\n",
					_cp_shmem[i][j].cp_num, _cp_shmem[i][j].rmem,
					_cp_shmem[i][j].index, _cp_shmem[i][j].name,
					_cp_shmem[i][j].p_base, _cp_shmem[i][j].size,
					_cp_shmem[i][j].cached);
		}
	}

	mif_info("---\n");

	return 0;
}

void cp_shmem_exit(void)
{
	int i, j;

	for (i = 0; i < MAX_CP_NUM; i++)
		for (j = 0; j < MAX_CP_SHMEM; j++)
			cp_shmem_release_region(i, j);
}
